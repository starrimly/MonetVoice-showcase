#include "audio/StreamAudioPlayer.h"

#include <QDataStream>
#include <QFile>
#include <QMediaDevices>
#include <cmath>
#include <cstring>

namespace monetvoice {

namespace {
bool zeroIsSilence(const QAudioFormat& format) {
    // Unsigned PCM8 uses 128 for silence. Reject it instead of sending DC.
    const auto type = format.sampleFormat();
    return format.isValid() && (type == QAudioFormat::Int16 || type == QAudioFormat::Int32 ||
                                type == QAudioFormat::Float);
}
} // namespace

StreamAudioPlayer::StreamAudioPlayer(int inputSampleRate, QObject* parent)
    : QObject(parent), m_inputRate(inputSampleRate) {
    m_preopenTimer.setSingleShot(true);
    m_preopenExpiry.setSingleShot(true);
    connect(&m_preopenTimer, &QTimer::timeout, this, [this] {
        if ((m_playing && m_startedEmitted) || !m_ringBuffer.isEmpty()) return;
        // Keep QAudioSink and its QIODevice on their owning Qt thread. The
        // endpoint callback returns before native open, so ASR can run first.
        // Only change capacity on a drained endpoint, before any samples of
        // this turn. Never discard queued audio to change latency mid-reply.
        if (m_sink && m_openedBufferMs != m_targetBufferMs && m_sink->state() == QAudio::IdleState)
            releaseSink();
        ensureSink();
        if (m_sink && m_audioIo && m_sink->state() != QAudio::StoppedState)
            m_preopenExpiry.start(15000);
        else
            releaseSink(); // Optional preparation. Retry normally on real input.
    });
    connect(&m_preopenExpiry, &QTimer::timeout, this, &StreamAudioPlayer::releaseSink);
    m_pumpTimer.setTimerType(Qt::PreciseTimer);
    m_pumpTimer.setInterval(8);
    connect(&m_pumpTimer, &QTimer::timeout, this, &StreamAudioPlayer::pumpAudio);
}

StreamAudioPlayer::~StreamAudioPlayer() {
    interrupt();
}

bool StreamAudioPlayer::enableSilentTestMode() {
    QMutexLocker lk(&m_mutex);
    if (m_silentTest) return true;
    if (m_everStarted) return false;
    m_silentTest = true;
    return true;
}

void StreamAudioPlayer::setOutputDevice(const QAudioDevice& device) {
    if (device.id() == m_outputDevice.id()) return;
    interrupt();
    m_audioIo = nullptr;
    m_sink.reset();
    m_outputDevice = device;
}

void StreamAudioPlayer::preopenOutput(bool underLoad) {
    if ((m_playing && m_startedEmitted) || m_preopenTimer.isActive() || !m_ringBuffer.isEmpty()) return;
    m_targetBufferMs = underLoad ? 180 : 90;
    m_preopenTimer.start(0);
}

void StreamAudioPlayer::releaseSink() {
    const bool unused = m_preopenExpiry.isActive();
    m_preopenExpiry.stop();
    m_audioIo = nullptr;
    if (!m_sink) return;
    // A speculative endpoint has never accepted a byte. Avoid synchronously
    // resetting its driver in the middle of detecting a new utterance.
    if (!unused) m_sink->reset();
    m_sink->setParent(this);
    m_sink.release()->deleteLater();
}

void StreamAudioPlayer::ensureSink() {
    if (m_sink && m_audioIo && m_sink->state() != QAudio::StoppedState) return;

    const QAudioDevice dev = m_outputDevice.isNull() ? QMediaDevices::defaultAudioOutput() : m_outputDevice;

    if (dev.isNull()) {
        m_audioIo = nullptr;
        return;
    }
    QAudioFormat desired;
    desired.setSampleRate(m_inputRate);
    desired.setChannelCount(1);
    desired.setSampleFormat(QAudioFormat::Int16);

    if (dev.isFormatSupported(desired)) {
        m_sinkFormat = desired;
    } else {
        m_sinkFormat = dev.preferredFormat();
        if (!m_sinkFormat.isValid()) m_sinkFormat = desired;
    }

    m_audioIo = nullptr;
    if (m_silentTest && !zeroIsSilence(m_sinkFormat)) return;
    m_sink = std::make_unique<QAudioSink>(dev, m_sinkFormat);
    if (m_silentTest && !zeroIsSilence(m_sink->format())) {
        m_sink.reset();
        return;
    }
    const int bytesPerSec = qMax(16000, m_sinkFormat.bytesForDuration(1000000));
    // Give the device more scheduling headroom under inference load.
    // We push the first packet immediately, without a prefill delay.
    m_openedBufferMs = m_targetBufferMs;
    m_sink->setBufferSize(bytesPerSec * m_openedBufferMs / 1000);
    m_audioIo = m_sink->start();
}

QByteArray StreamAudioPlayer::convertToSinkFormat(const QByteArray& pcm32kMonoInt16) const {
    if (pcm32kMonoInt16.size() < 2) return {};
    if (m_sinkFormat.sampleRate() == m_inputRate && m_sinkFormat.channelCount() == 1 &&
        m_sinkFormat.sampleFormat() == QAudioFormat::Int16) {
        return pcm32kMonoInt16;
    }

    const int inSamples = pcm32kMonoInt16.size() / 2;
    const auto* src = reinterpret_cast<const qint16*>(pcm32kMonoInt16.constData());
    const int outRate = qMax(8000, m_sinkFormat.sampleRate());
    const int outCh = qMax(1, m_sinkFormat.channelCount());
    const int outFrames = qMax(1, static_cast<int>(std::llround(inSamples * (double(outRate) / m_inputRate))));
    const double ratio = static_cast<double>(inSamples) / static_cast<double>(outFrames);

    const auto sf = m_sinkFormat.sampleFormat();
    const int bps = qMax(1, m_sinkFormat.bytesPerSample());
    QByteArray out(outFrames * outCh * bps, Qt::Uninitialized);
    char* dst = out.data();

    for (int f = 0; f < outFrames; ++f) {
        const double srcPos = f * ratio;
        const int i0 = qMin(static_cast<int>(srcPos), inSamples - 1);
        const int i1 = qMin(i0 + 1, inSamples - 1);
        const double frac = srcPos - i0;
        const float sample = (src[i0] * static_cast<float>(1.0 - frac) + src[i1] * static_cast<float>(frac)) / 32768.0f;

        for (int c = 0; c < outCh; ++c) {
            char* p = dst + (f * outCh + c) * bps;
            if (sf == QAudioFormat::Float) {
                std::memcpy(p, &sample, sizeof(float));
            } else if (sf == QAudioFormat::Int16) {
                const qint16 iv = static_cast<qint16>(qBound(-32768.0f, sample * 32767.0f, 32767.0f));
                std::memcpy(p, &iv, sizeof(qint16));
            } else if (sf == QAudioFormat::Int32) {
                const qint32 iv = static_cast<qint32>(qBound(-2147483648.0, sample * 2147483647.0, 2147483647.0));
                std::memcpy(p, &iv, sizeof(qint32));
            } else if (sf == QAudioFormat::UInt8) {
                const unsigned char uv = static_cast<unsigned char>(qBound(0, static_cast<int>(sample * 127.0f + 128.0f), 255));
                *p = static_cast<char>(uv);
            }
        }
    }
    return out;
}

void StreamAudioPlayer::startStream() {
    QMutexLocker lk(&m_mutex);
    m_targetBufferMs = 90;
    m_pendingOddByte.clear();
    m_ringBuffer.clear();
    m_lastRecording.clear();
    m_everStarted = true;
    m_inputPeakPcm16 = 0;
    m_silentInputBytes = m_silentBytesWritten = 0;
    m_streamEnded = false;
    m_outputFailed = false;
    m_startedEmitted = false;
    m_idleTicks = m_underruns = 0;
    m_playbackClock.start();
    m_underrunUs = 0;
    m_gapStartUs = m_expectedDrainUs = -1;
    m_outputReference.reset();
    m_visualFrames = 0;
    m_playing = true;
}

QByteArray StreamAudioPlayer::acceptInput(const QByteArray& raw) {
    QMutexLocker lk(&m_mutex);
    m_everStarted = true;
    // Reassemble Int16 samples before measuring, even for odd TCP packets.
    QByteArray pcm = m_pendingOddByte.isEmpty() ? raw : m_pendingOddByte + raw;
    m_pendingOddByte.clear();
    if (pcm.size() & 1) {
        m_pendingOddByte = pcm.right(1);
        pcm.chop(1);
    }
    if (pcm.isEmpty()) return {};

    if (m_silentTest) {
        for (qsizetype i = 0; i < pcm.size(); i += 2) {
            qint16 sample;
            std::memcpy(&sample, pcm.constData() + i, sizeof(sample));
            m_inputPeakPcm16 = qMax(m_inputPeakPcm16, std::abs(static_cast<int>(sample)));
        }
        m_silentInputBytes += pcm.size();
        // Never pass the original PCM to PlaybackArchive (it can spill to disk),
        // the resampler, the speaker queue or the playback reference.
        return QByteArray(pcm.size(), 0);
    }
    m_lastRecording.append(pcm);
    return pcm;
}

void StreamAudioPlayer::enqueuePcm(const QByteArray& rawChunk) {
    if (rawChunk.isEmpty() || (m_streamEnded && !m_outputFailed)) return;
    const auto pcm32kMonoInt16 = acceptInput(rawChunk);
    if (pcm32kMonoInt16.isEmpty()) return;

    // Taking ownership of the endpoint cancels its speculative expiry.
    m_preopenTimer.stop();
    m_preopenExpiry.stop();
    if (m_sink && !m_startedEmitted && m_openedBufferMs != m_targetBufferMs &&
        m_sink->state() == QAudio::IdleState)
        releaseSink();
    if (!m_outputFailed) ensureSink();
    if (m_outputFailed || !m_audioIo) {
        if (!m_outputFailed) {
            interrupt();
            m_outputFailed = true;
            emit outputError();
        }
        return;
    }

    const QByteArray converted = convertToSinkFormat(pcm32kMonoInt16);
    {
        QMutexLocker lk(&m_mutex);
        m_ringBuffer.append(converted);
        m_playing = true;
        m_idleTicks = 0;
    }

    if (!m_pumpTimer.isActive()) m_pumpTimer.start();
    pumpAudio();
}

void StreamAudioPlayer::publishReference(const QByteArray& accepted) {
    const auto pcm = m_outputReference.convert(accepted, m_sinkFormat);
    if (pcm.isEmpty()) return;
    emit playbackReference(pcm);

    const int samples = pcm.size() / 2;
    m_visualFrames += samples;
    if (m_startedEmitted && m_visualFrames < 16000 / 25) return;
    m_visualFrames = 0;
    const auto* src = reinterpret_cast<const qint16*>(pcm.constData());
    QVector<float> bars(24, .06f);
    double energy = 0;
    for (int i = 0; i < samples; ++i) {
        const float value = src[i] / 32768.f;
        energy += value * value;
        const auto b = i * 24 / samples;
        bars[b] = qMax(bars[b], qMin(1.f, std::abs(value) * 2.5f));
    }
    emit audioLevelUpdated(qMin(1.f, static_cast<float>(std::sqrt(energy / samples) * 3.4)), bars);
}

void StreamAudioPlayer::markStreamEnd() {
    bool emitFinishedNow = false;
    {
        QMutexLocker lk(&m_mutex);
        m_streamEnded = true;
        if (m_ringBuffer.isEmpty() && !m_pumpTimer.isActive()) {
            if (m_playing) {
                m_playing = false;
                emitFinishedNow = true;
            }
        }
    }
    if (emitFinishedNow) {
        QVector<float> zeros(24, 0.05f);
        emit audioLevelUpdated(0.0f, zeros);
        emit playbackFinished();
    }
}

void StreamAudioPlayer::interrupt() {
    const bool wasPlaying = m_playing;
    m_preopenTimer.stop();
    m_pumpTimer.stop();
    m_gapStartUs = m_expectedDrainUs = -1;
    {
        QMutexLocker lk(&m_mutex);
        m_pendingOddByte.clear();
        m_outputReference.reset();
        m_ringBuffer.clear();
        m_streamEnded = true;
        m_playing = false;
        m_startedEmitted = false;
    }
    // An already drained stream may serve the next turn, but a cancelled
    // preopen or an active interruption must relinquish the endpoint.
    if (m_sink && (wasPlaying || m_preopenExpiry.isActive() || m_sink->state() != QAudio::IdleState))
        releaseSink();
    if (wasPlaying) emit playbackInterrupted();
    QVector<float> zeros(24, 0.04f);
    emit audioLevelUpdated(0.0f, zeros);
}

int StreamAudioPlayer::bufferedMs() const {
    if (!m_playing || !m_sink || !m_sinkFormat.isValid()) return 0;
    const auto deviceBytes = qMax<qsizetype>(0, m_sink->bufferSize() - m_sink->bytesFree());
    return static_cast<int>(m_sinkFormat.durationForBytes(m_ringBuffer.size() + deviceBytes) / 1000);
}

double StreamAudioPlayer::lastDurationSeconds() const {
    QMutexLocker lk(&m_mutex);
    const auto bytes = m_silentTest ? m_silentInputBytes : m_lastRecording.size();
    return static_cast<double>(bytes) / (m_inputRate * 2.0);
}

bool StreamAudioPlayer::saveLastAsWav(const QString& filePath) const {
    QMutexLocker lk(&m_mutex);
    return !m_silentTest && m_lastRecording.save(filePath, m_inputRate);
}

qint64 StreamAudioPlayer::writeToDevice(QIODevice& device, QByteArray& chunk) {
    if (m_silentTest) {
        // Last line of defense at the only device write site, including short
        // writes, interrupted streams, sink restarts and a changed output device.
        if (!zeroIsSilence(m_sinkFormat) || (m_sink && !zeroIsSilence(m_sink->format()))) return -1;
        chunk.fill(0);
    }
    const qint64 written = device.write(chunk);
    if (m_silentTest && written > 0) m_silentBytesWritten += written;
    return written;
}

void StreamAudioPlayer::observeDevice(qint64 nowUs, bool idleAndEmpty, qint64 queuedUs) {
    if (m_expectedDrainUs < 0) return; // No successful write yet.
    if (!idleAndEmpty || queuedUs > 0) {
        m_gapStartUs = -1;
        m_expectedDrainUs = qMax(m_expectedDrainUs, nowUs + queuedUs);
    } else if (nowUs >= m_expectedDrainUs && m_gapStartUs < 0) {
        // A delayed pump can discover an idle sink with a fresh chunk already
        // waiting. Reconstruct the drain point from the last observed occupancy.
        m_gapStartUs = m_expectedDrainUs;
    }
}

void StreamAudioPlayer::recordWrite(qint64 nowUs, qint64 bufferedUs) {
    // Count only a confirmed gap between writes, never startup, an unfinished
    // final packet awaiting EOS, interruption or a transient driver state.
    if (m_gapStartUs >= 0 && nowUs - m_gapStartUs >= 10000) {
        ++m_underruns;
        m_underrunUs += nowUs - m_gapStartUs;
    }
    m_gapStartUs = -1;
    m_expectedDrainUs = nowUs + bufferedUs;
}

void StreamAudioPlayer::pumpAudio() {
    if (!m_sink || !m_audioIo) return;

    QByteArray chunkToWrite;
    if (!m_playbackClock.isValid()) m_playbackClock.start();
    qint64 queuedBytes = 0;
    bool finishedNow = false;
    if (m_sink->state() == QAudio::StoppedState) {
        interrupt();
        m_outputFailed = true;
        emit outputError();
        return;
    }
    const int frameAlign = qMax(1, m_sinkFormat.bytesPerFrame());

    {
        QMutexLocker lk(&m_mutex);
        const qint64 freeBytes = m_sink->bytesFree();
        const auto capacity = m_sink->bufferSize();
        queuedBytes = qMax<qint64>(0, capacity - freeBytes);
        const bool idleAndEmpty = capacity > 0 && freeBytes >= capacity && m_sink->state() == QAudio::IdleState;
        observeDevice(m_playbackClock.nsecsElapsed() / 1000, idleAndEmpty,
                      m_sinkFormat.durationForBytes(queuedBytes));
        if (freeBytes > 0 && !m_ringBuffer.isEmpty()) {
            qint64 toWrite = qMin<qint64>(freeBytes, m_ringBuffer.size());
            toWrite -= (toWrite + m_outputReference.partialFrameBytes()) % frameAlign;
            if (toWrite > 0) {
                chunkToWrite = m_ringBuffer.left(static_cast<int>(toWrite));
                m_idleTicks = 0;
            }
        } else if (m_streamEnded && m_ringBuffer.isEmpty()) {
            ++m_idleTicks;
            const bool drained = m_sink->state() == QAudio::IdleState || freeBytes == m_sink->bufferSize();
            if ((drained && m_idleTicks >= 2) || m_idleTicks >= 60) {
                finishedNow = true;
                m_playing = false;
            }
        }
    }

    if (!chunkToWrite.isEmpty()) {
        const qint64 written = writeToDevice(*m_audioIo, chunkToWrite);
        if (written < 0) {
            interrupt();
            m_outputFailed = true;
            emit outputError();
            return;
        }
        if (written > 0) {
            m_ringBuffer.remove(0, written);
            recordWrite(m_playbackClock.nsecsElapsed() / 1000,
                        m_sinkFormat.durationForBytes(queuedBytes + written));
            publishReference(chunkToWrite.left(written));
            if (!m_startedEmitted && m_playing) {
                m_startedEmitted = true;
                emit playbackStarted();
            }
        }
    }

    if (finishedNow) {
        m_pumpTimer.stop();
        QVector<float> zeros(24, 0.05f);
        emit audioLevelUpdated(0.0f, zeros);
        emit playbackFinished();
    }
}

} // namespace monetvoice

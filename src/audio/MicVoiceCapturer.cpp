#include "audio/MicVoiceCapturer.h"

#include <QMediaDevices>
#include <cmath>
#include <cstring>

namespace monetvoice {

namespace {
constexpr int kTargetRate = 16000;
constexpr int kBytesPerMs = kTargetRate * 2 / 1000;
constexpr int kFrameMs = 10;
constexpr int kFrameBytes = kBytesPerMs * kFrameMs;
constexpr int kChunkBytes = kBytesPerMs * 100;
constexpr int kPreRollBytes = kBytesPerMs * 180;
constexpr int kMaxUtteranceBytes = kTargetRate * 2 * 12;
static_assert(kFrameBytes == 2 * EchoCanceller::frameSamples);

float rms(const auto& frame) {
    float power = 0.f;
    for (int16_t value : frame) {
        const auto sample = value / 32768.f;
        power += sample * sample;
    }
    return std::sqrt(power / frame.size());
}
} // namespace

MicVoiceCapturer::MicVoiceCapturer(QObject* parent) : QObject(parent) {
    m_device = QMediaDevices::defaultAudioInput();
    m_native.failed = [this](const QString& message) {
        stopListening();
        emit errorOccurred(message);
    };
    m_native.data = [this](const QByteArray& pcm, qint64) {
        if (m_opening) {
            m_opening = false;
            emit captureReady();
        }
        if (m_listening && !m_externalPcm && !m_opening) processPcm(pcm);
    };
    m_native.drained = [this] { finishManualBuffer(); };
}

MicVoiceCapturer::~MicVoiceCapturer() {
    m_inSpeech = false;
    stopListening();
}

void MicVoiceCapturer::setInputDevice(const QAudioDevice& device) {
    const auto next = device.isNull() ? QMediaDevices::defaultAudioInput() : device;
    if (m_device.id() == next.id()) return;
    const bool restart = m_listening && !m_externalPcm;
    const bool manual = m_manualMode;
    if (restart) stopListening();
    m_device = next;
    if (restart) {
        if (manual) startManualCapture();
        else startListening();
    }
}

void MicVoiceCapturer::setVadThreshold(float threshold) {
    m_vadThreshold = qBound(0.005f, threshold, 0.20f);
}

void MicVoiceCapturer::setSilenceTimeoutMs(int ms) {
    m_silenceTimeoutMs = qBound(250, ms, 2000);
}

void MicVoiceCapturer::setEchoDucking(bool aiSpeaking) {
    if (m_echoDucking && !aiSpeaking) m_echo.stopRender();
    m_echoDucking = aiSpeaking;
}

void MicVoiceCapturer::setEchoCancellationEnabled(bool enabled) {
    if (m_echoEnabled == enabled) return;
    m_echoEnabled = enabled;
    m_echo.reset();
    emit echoMetricsUpdated(0, 0, false);
}

void MicVoiceCapturer::setHeadphoneMode(bool enabled) {
    if (m_headphones == enabled) return;
    m_headphones = enabled;
    m_echo.reset();
    emit echoMetricsUpdated(0, 0, false);
}

void MicVoiceCapturer::addPlaybackReference(const QByteArray& pcm) {
    if (!m_listening || m_headphones || !m_echoEnabled || pcm.size() < 2) return;
    m_echo.pushRender({reinterpret_cast<const int16_t*>(pcm.constData()), static_cast<size_t>(pcm.size() / 2)});
}

QString MicVoiceCapturer::activeFormatSummary() const {
    if (!m_listening || !m_nativeFormat.isValid()) return QStringLiteral("未启动");
    if (m_opening) return QStringLiteral("正在打开设备");
    return QStringLiteral("%1 Hz · %2ch → 16kHz").arg(m_nativeFormat.sampleRate()).arg(m_nativeFormat.channelCount());
}

void MicVoiceCapturer::initializeCapture() {
    m_externalPcm = m_opening = false;
    m_frameRemainder.clear();
    m_preRoll.clear();
    m_speechBuf.clear();
    m_echo.reset();
    m_manualMode = m_inSpeech = false;
    m_noiseFloor = .005f;
    m_meterPeak = m_speechPeakRms = 0.f;
    m_frameNumber = m_attackMs = m_silenceAccumMs = m_speechAccumMs = 0;
    m_listening = true;
}

bool MicVoiceCapturer::startListening() {
    if (m_listening) return true;
    const auto dev = m_device.isNull() ? QMediaDevices::defaultAudioInput() : m_device;
    if (dev.isNull()) {
        emit errorOccurred(QStringLiteral("未检测到可用麦克风设备，请在「系统设置」中检查音频输入。"));
        return false;
    }
    m_nativeFormat = dev.preferredFormat();
    if (!m_nativeFormat.isValid() || m_nativeFormat.bytesPerFrame() <= 0) {
        emit errorOccurred(QStringLiteral("麦克风音频格式无效，请重新选择设备。"));
        return false;
    }
    initializeCapture();
    m_opening = true;
    m_native.start(dev, m_nativeFormat, NativeAudioInput::Mode::Pcm16k);
    return true;
}

void MicVoiceCapturer::startPcmStream(bool manual) {
    stopListening();
    m_nativeFormat.setSampleRate(kTargetRate);
    m_nativeFormat.setChannelCount(1);
    m_nativeFormat.setSampleFormat(QAudioFormat::Int16);
    initializeCapture();
    m_externalPcm = true;
    if (manual) {
        m_manualMode = true;
        beginUtterance();
    }
}

void MicVoiceCapturer::feedPcm16(const QByteArray& pcm) {
    if (m_listening && m_externalPcm) processPcm(pcm);
}

bool MicVoiceCapturer::startManualCapture() {
    if (m_listening) stopListening();
    if (!startListening()) return false;
    m_manualMode = true;
    beginUtterance();
    return true;
}

void MicVoiceCapturer::finishManualCapture() {
    if (!m_manualMode || !m_listening) return;
    if (m_externalPcm || m_opening) finishManualBuffer();
    else m_native.finish();
}

void MicVoiceCapturer::finishManualBuffer() {
    if (!m_manualMode || !m_listening) return;
    m_speechBuf.append(m_frameRemainder.constData(), m_frameRemainder.size() & ~qsizetype(1));
    completeUtterance(m_speechBuf.size() >= kBytesPerMs * 180);
}

void MicVoiceCapturer::stopListening() {
    const bool cancelled = m_inSpeech;
    m_listening = m_manualMode = m_inSpeech = false;
    if (!m_externalPcm) m_native.stop();
    m_opening = m_externalPcm = false;
    m_frameRemainder.clear();
    m_preRoll.clear();
    m_speechBuf.clear();
    m_echo.reset();
    if (cancelled) emit speechEnded(m_utteranceId, false);
}

void MicVoiceCapturer::beginUtterance() {
    ++m_utteranceId;
    m_stableEnding = false;
    m_endpointSilenceMs = 0;
    m_inSpeech = true;
    m_published = 0;
    m_silenceAccumMs = 0;
    m_speechAccumMs = m_attackMs;
    m_attackMs = 0;
    m_speechBuf.swap(m_preRoll);
    m_preRoll.clear();
    emit speechStarted();
    publishChunks(false);
}

void MicVoiceCapturer::publishChunks(bool flush) {
    while (m_inSpeech && m_published < m_speechBuf.size()) {
        const auto left = m_speechBuf.size() - m_published;
        if (left < kChunkBytes && !flush) break;
        const auto bytes = m_speechBuf.mid(m_published, qMin<qsizetype>(left, kChunkBytes));
        m_published += bytes.size();
        emit speechChunk(m_utteranceId, bytes);
    }
}

void MicVoiceCapturer::completeUtterance(bool accepted) {
    if (accepted) publishChunks(true);
    if (!m_inSpeech) return;
    const auto captured = m_speechBuf;
    m_speechBuf.clear();
    m_inSpeech = false;
    m_endpointSilenceMs = m_manualMode ? 0 : m_silenceAccumMs;
    m_attackMs = m_silenceAccumMs = m_speechAccumMs = 0;
    m_speechPeakRms = 0;
    if (m_manualMode) stopListening();
    emit speechEnded(m_utteranceId, accepted);
    if (accepted) emit speechCaptured(captured);
    else emit speechRejected();
}

void MicVoiceCapturer::processPcm(const QByteArray& pcm) {
    m_frameRemainder.append(pcm);
    while (m_listening && m_frameRemainder.size() >= kFrameBytes) {
        std::array<int16_t, EchoCanceller::frameSamples> frame;
        std::memcpy(frame.data(), m_frameRemainder.constData(), kFrameBytes);
        m_frameRemainder.remove(0, kFrameBytes);
        processFrame(frame);
    }
}

void MicVoiceCapturer::processFrame(std::array<int16_t, EchoCanceller::frameSamples>& frame) {
    const float raw = rms(frame);
    const auto echo = m_echoEnabled && !m_headphones ? m_echo.process(frame) : EchoCanceller::Metrics{};
    const float level = rms(frame);
    const bool playing = (m_echoDucking || echo.renderActive) && !m_headphones;

    // Estimate stationary noise only on quiet frames. A loud first syllable must
    // not calibrate the threshold above the speaker's own voice.
    if (!m_inSpeech && !playing && level < qMax(m_vadThreshold, m_noiseFloor * 1.8f))
        m_noiseFloor = qBound(.002f, .96f * m_noiseFloor + .04f * level, .024f);

    float gate = qMax(m_vadThreshold, m_noiseFloor * 2.f);
    if (playing && !m_inSpeech) {
        if (!m_echoEnabled) gate *= 3.f;
        else if (!echo.locked) gate *= 1.8f;
        else gate = qMax(gate * 1.12f, raw * .18f);
    }

    // 25 Hz UI metering and 10 Hz diagnostics, independent of driver packet size.
    ++m_frameNumber;
    m_meterPeak = qMax(m_meterPeak, raw);
    if (m_frameNumber % 4 == 0) {
        QVector<float> bars(24, .06f);
        for (int i = 0; i < EchoCanceller::frameSamples; ++i) {
            const int b = i * 24 / EchoCanceller::frameSamples;
            bars[b] = qMax(bars[b], qMin(1.f, std::abs(frame[i] / 32768.f) * 5.2f));
        }
        emit micLevelUpdated(qMin(1.f, m_meterPeak * 7.5f), bars);
        emit vadMetricsUpdated(level, gate, m_inSpeech);
        m_meterPeak = 0;
    }
    if (m_frameNumber % 10 == 0) emit echoMetricsUpdated(echo.reductionDb, echo.delayMs, echo.locked);

    const auto* bytes = reinterpret_cast<const char*>(frame.data());
    if (!m_inSpeech) {
        m_preRoll.append(bytes, kFrameBytes);
        if (m_preRoll.size() > kPreRollBytes) m_preRoll.remove(0, m_preRoll.size() - kPreRollBytes);
        m_attackMs = level >= gate ? m_attackMs + kFrameMs : 0;
        if (m_attackMs >= (playing ? 40 : 20)) {
            m_speechPeakRms = level;
            beginUtterance();
        }
        return;
    }

    m_speechBuf.append(bytes, kFrameBytes);
    publishChunks(false);
    if (!m_inSpeech) return;
    const bool limit = m_speechBuf.size() >= kMaxUtteranceBytes;
    if (m_manualMode) {
        if (limit) completeUtterance(true);
        return;
    }

    m_speechPeakRms = qMax(level, m_speechPeakRms);
    const float hold = qMax(gate * .72f, qMin(gate * 1.05f, m_speechPeakRms * .3f));
    if (level >= hold) {
        if (m_silenceAccumMs >= 100) m_stableEnding = false;
        m_silenceAccumMs = 0;
        m_speechAccumMs += kFrameMs;
    } else {
        m_silenceAccumMs += kFrameMs;
    }
    // A confirmed sentence ending can use a shorter quiet tail. Preserve all
    // custom silence settings, noisy tails, short sounds and manual recordings.
    const bool clearTail = m_stableEnding && m_silenceTimeoutMs == 480 && m_speechAccumMs >= 350
                           && level < gate * .45f;
    if (limit || m_silenceAccumMs >= (clearTail ? 350 : m_silenceTimeoutMs))
        completeUtterance(m_speechAccumMs >= 160);
}

} // namespace monetvoice

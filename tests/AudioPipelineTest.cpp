#include "audio/EchoCanceller.h"
#include "audio/MicVoiceCapturer.h"
#include "audio/StreamAudioPlayer.h"
#include <QBuffer>
#include <QFile>
#include <QTemporaryDir>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMediaDevices>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

using namespace monetvoice;

namespace monetvoice {
// Exercise both production boundaries without ever opening an audio endpoint.
struct StreamAudioPlayerTest {
    static bool preopenPending(const StreamAudioPlayer& player) {
        return player.m_preopenTimer.isActive();
    }

    static void observe(StreamAudioPlayer& player, qint64 ms, bool idle, qint64 queuedMs) {
        player.observeDevice(ms * 1000, idle, queuedMs * 1000);
    }

    static void written(StreamAudioPlayer& player, qint64 ms, qint64 bufferedMs) {
        player.recordWrite(ms * 1000, bufferedMs * 1000);
    }

    static QByteArray accept(StreamAudioPlayer& player, const QByteArray& input) {
        return player.acceptInput(input);
    }

    static qint64 archived(const StreamAudioPlayer& player) {
        return player.m_lastRecording.size();
    }

    static qint64 send(StreamAudioPlayer& player, QIODevice& device, QByteArray& bytes,
                       QAudioFormat::SampleFormat format) {
        player.m_sinkFormat.setSampleRate(32000);
        player.m_sinkFormat.setChannelCount(1);
        player.m_sinkFormat.setSampleFormat(format);
        const auto count = player.writeToDevice(device, bytes);
        if (count > 0) player.publishReference(bytes.left(count));
        return count;
    }
};
} // namespace monetvoice

namespace {
using Frame = std::array<int16_t, EchoCanceller::frameSamples>;
constexpr int kFrameMs = 10;

void check(bool ok, const char* message) {
    if (!ok) qFatal("%s", message);
}

QByteArray pcm(const Frame& frame) {
    return QByteArray(reinterpret_cast<const char*>(frame.data()), sizeof(frame));
}

// Synthetic speaker, delayed multipath room echo, independent near speaker
// and a low noise floor. No audio endpoint is opened.
struct Room {
    std::mt19937 rng{137};
    std::uniform_real_distribution<float> sample{-1.f, 1.f};
    std::vector<float> history = std::vector<float>(6000);
    Frame render{}, mic{}, nearVoice{};
    float source = 0;
    float other = 0;

    void generate(int lag, bool nearSpeech = false) {
        for (int i = 0; i < EchoCanceller::frameSamples; ++i) {
            source = .77f * source + .23f * sample(rng);
            other = .72f * other + .28f * sample(rng);
            render[i] = static_cast<int16_t>(source * 17500.f);
            history.push_back(render[i]);
            const auto j = history.size() - 1 - lag;
            const auto echo = .55f * history[j] - .15f * history[j-24] + .07f * history[j-57];
            nearVoice[i] = nearSpeech ? static_cast<int16_t>(other * 17000.f) : 0;
            mic[i] = static_cast<int16_t>(echo + nearVoice[i] + sample(rng) * 12.f);
        }
    }
};

void testRateConversion() {
    QAudioFormat format;
    format.setChannelCount(2);
    format.setSampleFormat(QAudioFormat::Float);
    for (const int rate : {44100, 48000}) {
        format.setSampleRate(rate);
        QByteArray stereo;
        const float pair[] = { .75f, -.25f };
        for (int n = 0; n < rate; ++n) stereo.append(reinterpret_cast<const char*>(pair), sizeof(pair));
        Pcm16kConverter converter;
        QByteArray pcm16;
        for (int i = 0; i < stereo.size(); i += 237) pcm16 += converter.convert(stereo.mid(i, 237), format);
        check(pcm16.size() == 32000 && converter.partialFrameBytes() == 0, "Fractional rate drift");
        for (int i = 0; i < pcm16.size(); i += 2) {
            int16_t sample;
            std::memcpy(&sample, pcm16.constData() + i, sizeof(sample));
            check(sample == 8192, "Incorrect stereo downmix");
        }
    }
}

void testEchoCancellation() {
    Room room;
    EchoCanceller echo;
    QElapsedTimer cpu;
    cpu.start();
    double original = 0, residual = 0, nearPower = 0, overlapError = 0;
    int locked = 0;
    for (int n = 0; n < 500; ++n) {
        const int lag = n < 250 ? 1043 : 2757;
        const bool overlap = n >= 140 && n < 190;
        room.generate(lag, overlap);
        echo.pushRender(room.render);
        Frame cleaned = room.mic;
        const auto metrics = echo.process(cleaned);
        if (n < 60 || (n >= 250 && n < 310)) continue;
        if (!overlap && metrics.locked && std::abs(metrics.delayMs - lag / 16.) <= 2) ++locked;
        for (int i = 0; i < EchoCanceller::frameSamples; ++i) {
            if (overlap) {
                nearPower += double(room.nearVoice[i]) * room.nearVoice[i];
                const double diff = cleaned[i] - room.nearVoice[i];
                overlapError += diff * diff;
            } else {
                original += double(room.mic[i]) * room.mic[i];
                residual += double(cleaned[i]) * cleaned[i];
            }
        }
    }
    const double erle = 10. * std::log10(original / (residual + 1.));
    const double overlapSnr = 10. * std::log10(nearPower / (overlapError + 1.));
    std::printf("Synthetic 5 s: ERLE %.2f dB, double-talk SNR %.2f dB, %d/330 aligned frames, elapsed %.2f ms\n",
                erle, overlapSnr, locked, cpu.nsecsElapsed() / 1.e6);
    std::fflush(stdout);
    check(locked > 295, "Lost the acoustic path");
    check(erle > 20, "Insufficient echo reduction");
    check(overlapSnr > 9, "Double-talk damaged the near speaker");
    echo.reset();
    Frame input = room.render;
    check(!echo.process(input).locked && input == room.render, "Reset changed an unrelated microphone frame");
}

void testRenderBurstsAndInterruption() {
    Room room;
    EchoCanceller echo;
    // A device accepting 60 ms at once must align with 10 ms capture
    // callbacks. Deliver one extra queued burst, then interrupt before it plays.
    int locked = 0;
    for (int burst = 0; burst < 30; ++burst) {
        std::array<Frame, 6> microphone;
        for (auto& frame : microphone) {
            room.generate(1219);
            echo.pushRender(room.render);
            frame = room.mic;
        }
        for (auto& frame : microphone) {
            const auto metrics = echo.process(frame);
            if (metrics.locked && std::abs(metrics.delayMs - 76) <= 1) ++locked;
        }
    }
    check(locked > 145, "Burst writes drifted out of alignment");
    for (int i = 0; i < 6; ++i) {
        room.generate(1219);
        echo.pushRender(room.render);
    }
    echo.stopRender();
    Frame silence{};
    for (int i = 0; i < 34; ++i) echo.process(silence);
    auto dry = room.render;
    const auto expired = echo.process(dry);
    check(!expired.renderActive && !expired.locked && dry == room.render,
          "Interrupted reference did not expire");
}

void testStreamingCapture() {
    MicVoiceCapturer mic;
    Room room;
    int frame = 0;
    int onset = -1, end = -1, accepted = 0, rejected = 0, chunkCount = 0;
    quint64 id = 0;
    QByteArray chunks, complete;
    QObject::connect(&mic, &MicVoiceCapturer::speechStarted, [&]() {
        check(mic.currentUtteranceId() > id, "Utterance ID was reused");
        id = mic.currentUtteranceId();
        onset = frame;
        chunks.clear();
    });
    QObject::connect(&mic, &MicVoiceCapturer::speechChunk, [&](quint64 current, const QByteArray& data) {
        check(current == id && !data.isEmpty() && data.size() <= 3200 && data.size() % 2 == 0, "Invalid incremental PCM");
        chunks += data;
        ++chunkCount;
    });
    QObject::connect(&mic, &MicVoiceCapturer::speechEnded, [&](quint64 current, bool ok) {
        check(current == id, "Final ID does not match start");
        end = frame;
        if (ok) ++accepted;
        else ++rejected;
    });
    QObject::connect(&mic, &MicVoiceCapturer::speechCaptured, [&](const QByteArray& data) {
        check(accepted > 0 && data == chunks, "Incremental PCM differs from full utterance");
        complete = data;
    });

    mic.startPcmStream();
    mic.setEchoDucking(true);
    for (frame = 0; frame < 100; ++frame) {
        room.generate(1024);
        mic.addPlaybackReference(pcm(room.render));
        mic.feedPcm16(pcm(room.mic));
    }
    check(onset < 0, "Echo triggered a false barge-in");
    for (; frame < 153; ++frame) {
        room.generate(1024, true);
        mic.addPlaybackReference(pcm(room.render));
        mic.feedPcm16(pcm(room.mic));
    }
    check(onset >= 100 && onset <= 104, "Near speaker did not interrupt in time");
    check(chunkCount >= 4 && accepted == 0, "Partial recognition cannot start before the endpoint");
    mic.setEchoDucking(false);
    for (; frame < 210; ++frame) mic.feedPcm16(pcm(Frame{}));
    check(accepted == 1 && end == 200 && rejected == 0, "Unexpected VAD silence latency");
    std::printf("Synthetic VAD: barge-in %d ms, trailing silence %d ms, %d chunks\n",
                (onset - 99) * kFrameMs, (end - 152) * kFrameMs, chunkCount);

    // Manual mode and irregular byte boundaries preserve even a sub-frame tail.
    mic.setHeadphoneMode(true);
    mic.startPcmStream(true);
    const QByteArray raw(9234, 'x');
    for (int i = 0; i < raw.size(); i += 79) mic.feedPcm16(raw.mid(i, 79));
    mic.finishManualCapture();
    check(accepted == 2 && complete == raw && !mic.isListening(), "Manual capture lost a partial frame");

    mic.startPcmStream();
    mic.setEchoDucking(true);
    for (int i = 0; i < 2; ++i) {
        room.generate(1024);
        mic.addPlaybackReference(pcm(room.render));
        mic.feedPcm16(pcm(room.render));
    }
    check(id == 3, "Headphone mode failed to bypass the far-end gate");
    mic.stopListening();
    mic.stopListening();
    check(rejected == 1 && accepted == 2, "Duplicate or missing cancellation");
}

void testPreopenAndUnderruns() {
    using Probe = StreamAudioPlayerTest;
    StreamAudioPlayer player;
    int starts = 0;
    QObject::connect(&player, &StreamAudioPlayer::playbackStarted, [&] { ++starts; });
    check(player.enableSilentTestMode(), "Cannot lock the preopen test");
    // No event loop iteration. Cancel the scheduled task before any hardware is opened.
    player.preopenOutput();
    player.preopenOutput();
    check(Probe::preopenPending(player) && !player.isPlaying() && starts == 0 &&
          !player.silentBytesWritten(), "Preopen acted like actual playback");
    player.interrupt();
    check(!Probe::preopenPending(player) && player.silentTestModeEnabled() &&
          !player.silentBytesWritten() && !starts, "Interrupt left a pending open or lost silence");

    player.startStream();
    Probe::observe(player, 500, true, 0);    // Waiting for the first audio.
    Probe::written(player, 600, 90);
    Probe::observe(player, 630, true, 60);   // Still buffered despite an idle report.
    Probe::observe(player, 670, false, 20);
    Probe::written(player, 680, 70);
    Probe::observe(player, 755, true, 0);
    Probe::written(player, 756, 60);         // Six ms of driver jitter.
    check(!player.underrunCount() && !player.underrunMs(), "Counted startup, buffering or jitter");

    Probe::observe(player, 842, true, 0);    // Pump delayed past the 816 ms drain.
    Probe::observe(player, 850, true, 0);
    Probe::written(player, 860, 90);
    check(player.underrunCount() == 1 && player.underrunMs() == 44,
          "Missed a late pump or double-counted an idle period");
    Probe::observe(player, 970, false, 10);  // Device still busy past the projection.
    Probe::observe(player, 990, true, 0);
    Probe::written(player, 1020, 60);
    check(player.underrunCount() == 2 && player.underrunMs() == 84, "Incorrect cumulative underrun");
    Probe::observe(player, 1600, true, 0);
    player.markStreamEnd();
    player.interrupt();
    check(player.underrunCount() == 2 && player.underrunMs() == 84, "Final silence counted as a gap");
    player.startStream();
    check(!player.underrunCount() && !player.underrunMs(), "Previous turn's underrun leaked");
    player.interrupt();
}

void testSilentPlayback() {
    using Probe = StreamAudioPlayerTest;
    const qint16 samples[] = {0, -32768, 32767, 1234, -4321, 0};
    const QByteArray speech(reinterpret_cast<const char*>(samples), sizeof(samples));
    const QByteArray silence(speech.size(), 0);
    QTemporaryDir temp;
    check(temp.isValid(), "Missing test workspace");
    const auto path = temp.filePath("must-not-exist.wav");
    StreamAudioPlayer player;
    check(player.enableSilentTestMode(), "Cannot enable silent playback");
    player.setOutputDevice(QMediaDevices::defaultAudioOutput());
    int interrupts = 0, references = 0;
    QObject::connect(&player, &StreamAudioPlayer::playbackInterrupted, [&] { ++interrupts; });
    QObject::connect(&player, &StreamAudioPlayer::playbackReference, [&](const QByteArray& pcm) {
        ++references;
        check(pcm == QByteArray(pcm.size(), 0), "Reference exposed nonzero PCM");
    });

    for (const auto type : {QAudioFormat::Int16, QAudioFormat::Int32, QAudioFormat::Float}) {
        player.startStream();
        check(player.silentTestModeEnabled() && !player.inputPeakPcm16() && !player.silentBytesWritten(),
              "New stream lost the silence lock or retained old telemetry");
        const auto first = Probe::accept(player, speech.left(3));
        const auto second = Probe::accept(player, speech.mid(3));
        check(first + second == silence && player.inputPeakPcm16() == 32768,
              "Odd packet boundaries damaged peak measurement or leaked input");
        check(std::abs(player.lastDurationSeconds() - speech.size() / 64000.) < 1e-9,
              "Silent stream duration changed");
        check(!Probe::archived(player) && !player.saveLastAsWav(path) && !QFile::exists(path),
              "Silent input reached WAV storage");

        // Even a corrupted queue containing raw samples cannot bypass the final gate.
        QBuffer target;
        check(target.open(QIODevice::WriteOnly), "Cannot open fake sink");
        auto unsafe = speech.repeated(4);
        const auto count = Probe::send(player, target, unsafe, type);
        check(count == unsafe.size() && target.data() == QByteArray(count, 0) &&
              player.silentBytesWritten() == count, "Device received nonzero PCM");
        player.interrupt();
        check(player.silentTestModeEnabled() && player.inputPeakPcm16() == 32768 &&
              player.silentBytesWritten() == count, "Interruption lost silent mode or diagnostics");
    }
    check(interrupts == 3 && references == 3, "Silent mode dropped playback signals");

    player.startStream();
    check(Probe::accept(player, silence) == silence && !player.inputPeakPcm16(),
          "All-zero input incorrectly reported speech");
    QBuffer blocked;
    check(blocked.open(QIODevice::WriteOnly), "Cannot open fake unsigned sink");
    auto unsafe = speech;
    check(Probe::send(player, blocked, unsafe, QAudioFormat::UInt8) < 0 &&
          Probe::send(player, blocked, unsafe, QAudioFormat::Unknown) < 0 &&
          blocked.data().isEmpty() && !player.silentBytesWritten(), "Unsafe sample format was written");
    player.interrupt();

    StreamAudioPlayer normal;
    normal.startStream();
    check(!normal.enableSilentTestMode() && !normal.silentTestModeEnabled(),
          "A late opt-in claimed prior output was silent");
    auto unchanged = Probe::accept(normal, speech);
    QBuffer output;
    check(output.open(QIODevice::WriteOnly) && Probe::archived(normal) == speech.size() &&
          Probe::send(normal, output, unchanged, QAudioFormat::Int16) == speech.size() &&
          output.data() == speech, "Normal playback changed");
}

void enumerateDevices(const QList<QAudioDevice>& devices, const char* kind) {
    std::printf("%s devices: %lld\n", kind, static_cast<long long>(devices.size()));
    for (const auto& device : devices) {
        const auto fmt = device.preferredFormat();
        std::printf("  %s%s: %d Hz, %d channels\n", device.isDefault() ? "* " : "",
                    device.description().toUtf8().constData(), fmt.sampleRate(), fmt.channelCount());
    }
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    enumerateDevices(QMediaDevices::audioInputs(), "input");
    enumerateDevices(QMediaDevices::audioOutputs(), "output");
    testRateConversion();
    testEchoCancellation();
    testRenderBurstsAndInterruption();
    testStreamingCapture();
    testPreopenAndUnderruns();
    testSilentPlayback();
    QTemporaryDir temp;
    PlaybackArchive archive(512);
    QByteArray sample(480, 'x');
    archive.append(sample);
    archive.append(sample);
    const QString wav = temp.filePath("archive.wav");
    check(archive.save(wav, 32000), "Archive spill failed");
    archive.append(sample);
    check(archive.save(wav, 32000), "Appending after export failed");
    QFile data(wav);
    check(data.open(QIODevice::ReadOnly) && data.read(44).startsWith("RIFF")
          && data.readAll() == sample.repeated(3), "WAV missing audio");
    archive.clear();
    check(!archive.size(), "Archive not cleared");
    StreamAudioPlayer player;
    for (int i = 0; i < 100; ++i) {
        player.startStream();
        player.interrupt();
        player.enqueuePcm(QByteArray(320, 0)); // Late network delivery must not reopen the device.
        check(player.lastDurationSeconds() == 0 && !player.isPlaying() && player.bufferedMs() == 0, "Empty stream cancellation left stale state");
    }
    std::puts("Audio pipeline tests passed");
    return 0;
}

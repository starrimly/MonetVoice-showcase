// Local-only Qt audio device smoke test. Default output is digital silence.
// The input is skipped at the QIODevice boundary unless --acoustic is explicit.
#include "audio/EchoCanceller.h"
#include "audio/NativeAudioInput.h"
#include "audio/StreamAudioPlayer.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMediaDevices>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace monetvoice;

namespace {
double ms(const QElapsedTimer& timer) {
    return timer.nsecsElapsed() / 1.e6;
}

template<class Condition>
bool waitFor(Condition done, int timeoutMs) {
    if (done()) return true;
    QEventLoop loop;
    QTimer timer;
    timer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
        if (done()) loop.quit();
    });
    timer.start(5);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    loop.exec();
    return done();
}

void delay(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

const char* name(QAudioFormat::SampleFormat format) {
    switch (format) {
    case QAudioFormat::Int16: return "Int16";
    case QAudioFormat::Int32: return "Int32";
    case QAudioFormat::UInt8: return "UInt8";
    case QAudioFormat::Float: return "Float";
    default: return "Unknown";
    }
}

void showDevices(const QList<QAudioDevice>& devices, const char* kind) {
    for (int i = 0; i < devices.size(); ++i) {
        const auto& device = devices[i];
        const auto fmt = device.preferredFormat();
        std::printf("%s[%d] %s%s | %d Hz %d ch %s\n", kind, i, device.isDefault() ? "* " : "",
                    device.description().toUtf8().constData(), fmt.sampleRate(), fmt.channelCount(),
                    name(fmt.sampleFormat()));
    }
}

QAudioDevice selectDevice(const QList<QAudioDevice>& devices, const QString& key,
                          const QCommandLineParser& parser, const QAudioDevice& fallback) {
    if (!parser.isSet(key)) return fallback;
    bool ok = false;
    const int index = parser.value(key).toInt(&ok);
    if (!ok || index < 0 || index >= devices.size()) return {};
    return devices[index];
}

// Short band-limited test signal with soft edges. Never changes host volume.
QByteArray probeSignal() {
    constexpr int count = 3 * 32000;
    std::mt19937 random(42);
    std::uniform_real_distribution<float> noise(-1.f, 1.f);
    QByteArray signal;
    signal.reserve(count * 2);
    float lowpass = 0;
    for (int i = 0; i < count; ++i) {
        lowpass = .7f * lowpass + .3f * noise(random);
        const double edge = std::min({1., i / 1600., (count - i - 1) / 1600.});
        const int16_t v = static_cast<int16_t>(lowpass * edge * 3800.);
        signal.append(reinterpret_cast<const char*>(&v), sizeof(v));
    }
    return signal;
}

struct AcousticMeasurement {
    EchoCanceller canceller;
    QByteArray pending;
    int frames = 0;
    int locked = 0;
    int delays = 0;
    double before = 0;
    double after = 0;
    bool probing = false;

    void input(const QByteArray& pcm) {
        pending.append(pcm);
        using Frame = std::array<int16_t, EchoCanceller::frameSamples>;
        while (pending.size() >= static_cast<qsizetype>(sizeof(Frame))) {
            Frame samples;
            std::memcpy(samples.data(), pending.constData(), sizeof(Frame));
            pending.remove(0, sizeof(Frame));
            const auto original = samples;
            const auto state = canceller.process(samples);
            if (!probing || ++frames < 50) continue;
            if (state.locked) {
                ++locked;
                delays += state.delayMs;
            }
            for (int i = 0; i < EchoCanceller::frameSamples; ++i) {
                before += static_cast<double>(original[i]) * original[i];
                after += static_cast<double>(samples[i]) * samples[i];
            }
        }
    }

    bool report() const {
        const int measured = std::max(0, frames - 49);
        if (locked < 10 || measured < 100 || !before) {
            std::printf("Acoustic result inconclusive: %d/%d frames aligned. Check device pairing and the room.\n",
                        locked, measured);
            return false;
        }
        std::printf("Acoustic ERLE %.2f dB, mean reference lag %.1f ms, %d/%d frames aligned.\n",
                    10 * std::log10(before / std::max(1., after)), double(delays) / locked, locked, measured);
        return true;
    }
};

int fail(const char* cause) {
    std::fprintf(stderr, "DEVICE_CHECK_FAIL: %s\n", cause);
    return 1;
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Local Qt audio check. Silent by default. No audio is saved or sent.");
    parser.addHelpOption();
    parser.addOption({"list", "List devices only. No capture or playback."});
    parser.addOption({"input", "Input device index from --list.", "index"});
    parser.addOption({"output", "Output device index from --list.", "index"});
    parser.addOption({"interrupts", "Number of silent interruption trials (1..100).", "count", "20"});
    parser.addOption({"acoustic", "AUDIBLE: play a 3 s test sound and measure acoustic echo locally."});
    parser.process(app);

    const auto inputs = QMediaDevices::audioInputs();
    const auto outputs = QMediaDevices::audioOutputs();
    std::printf("Qt %s\n", qVersion());
    showDevices(inputs, "input");
    showDevices(outputs, "output");
    if (parser.isSet("list")) return 0;
    const auto in = selectDevice(inputs, "input", parser, QMediaDevices::defaultAudioInput());
    const auto out = selectDevice(outputs, "output", parser, QMediaDevices::defaultAudioOutput());
    const bool acoustic = parser.isSet("acoustic");
    const int trials = parser.value("interrupts").toInt();
    if (trials < 1 || trials > 100) return fail("Expected --interrupts 1..100");
    if (in.isNull() || out.isNull()) return fail("Missing selected endpoint");
    const auto format = in.preferredFormat();
    if (!format.isValid()) return fail("Invalid native input format");
    std::printf("Selected %s -> %s\n", in.description().toUtf8().constData(), out.description().toUtf8().constData());
    if (acoustic) {
        std::puts("AUDIBLE acoustic test begins in 3 seconds. Use speakers in a quiet room. Ctrl+C cancels.");
        std::fflush(stdout);
        delay(3000);
    } else {
        std::puts("Silent mode. Microphone input discarded at device boundary.");
    }
    std::fflush(stdout);

    AcousticMeasurement meter;
    StreamAudioPlayer player;
    player.setOutputDevice(out);
    bool started = false, finished = false, error = false, interrupted = false;
    double firstWrite = -1;
    QElapsedTimer playback;
    QObject::connect(&player, &StreamAudioPlayer::playbackStarted, [&] {
        firstWrite = ms(playback);
        started = true;
    });
    QObject::connect(&player, &StreamAudioPlayer::playbackFinished, [&] { finished = true; });
    QObject::connect(&player, &StreamAudioPlayer::playbackInterrupted, [&] { interrupted = true; });
    QObject::connect(&player, &StreamAudioPlayer::outputError, [&] { error = true; });
    QObject::connect(&player, &StreamAudioPlayer::playbackReference, [&](const QByteArray& pcm) {
        if (meter.probing)
            meter.canceller.pushRender({reinterpret_cast<const int16_t*>(pcm.constData()), size_t(pcm.size() / 2)});
    });

    qint64 bytes = 0;
    int packets = 0;
    double firstInput = -1;
    QElapsedTimer input;
    NativeAudioInput source;
    double inputOpen = -1;
    source.opened = [&] { inputOpen = ms(input); };
    source.failed = [&](const QString& reason) {
        std::fprintf(stderr, "%s\n", reason.toUtf8().constData());
        error = true;
    };
    source.data = [&](const QByteArray& pcm, qint64 count) {
        if (firstInput < 0) firstInput = ms(input);
        if (meter.probing) meter.input(pcm);
        if (!acoustic && !pcm.isEmpty()) error = true;
        bytes += count;
        ++packets;
    };
    input.start();
    source.start(in, format, acoustic ? NativeAudioInput::Mode::Pcm16k : NativeAudioInput::Mode::Discard);
    const double request = ms(input);
    if (!waitFor([&] { return error || bytes > 0; }, 12000) || error || inputOpen < 0)
        return fail("Input device returned no data");
    std::printf("Input request %.2f ms, open %.2f ms, first input %.2f ms, %d Hz %d ch %s\n",
                request, inputOpen, firstInput, format.sampleRate(), format.channelCount(), name(format.sampleFormat()));

    const auto bytesBeforePlayback = bytes;
    const QByteArray silence(32000 * 2 * 300 / 1000, 0);
    const auto test = acoustic ? probeSignal() : silence;
    meter.probing = acoustic;
    playback.start();
    player.startStream();
    player.enqueuePcm(test);
    player.markStreamEnd();
    if (!waitFor([&] { return finished || error; }, 8500) || error || !started)
        return fail("Playback failed to open or drain");
    const auto sink = player.outputFormat();
    const auto processed = player.processedMicroseconds();
    std::printf("Output first write %.2f ms, drain %.2f ms, sink processed %.2f ms, %d Hz %d ch %s\n",
                firstWrite, ms(playback), processed / 1000., sink.sampleRate(), sink.channelCount(), name(sink.sampleFormat()));
    if (processed <= 0) return fail("Output driver reported no processed frames");
    meter.probing = false;
    if (bytes <= bytesBeforePlayback || error)
        return fail("Input stalled during playback");
    const bool conclusive = !acoustic || meter.report();

    std::vector<double> latencies;
    latencies.reserve(trials);
    for (int n = 0; n < trials; ++n) {
        started = finished = interrupted = false;
        playback.restart();
        player.startStream();
        player.enqueuePcm(silence);
        if (!waitFor([&] { return started || error; }, 2000) || error) return fail("Silent stream did not start");
        delay(45);
        if (error || finished || player.bufferedMs() <= 0) return fail("No queued audio before interrupt");
        QElapsedTimer stop;
        stop.start();
        player.interrupt();
        latencies.push_back(ms(stop));
        if (!interrupted || player.isPlaying() || player.bufferedMs() != 0)
            return fail("Stale playback state after interrupt");
    }
    if (error) return fail("Input stopped during interruptions");
    source.stop();
    std::printf("Input %d packets, %lld bytes discarded\n", packets, static_cast<long long>(bytes));
    std::sort(latencies.begin(), latencies.end());
    const double median = .5 * (latencies[(trials - 1) / 2] + latencies[trials / 2]);
    const auto p95 = latencies[static_cast<size_t>(std::ceil(trials * .95)) - 1];
    std::printf("Qt interrupt return n=%d median %.2f ms p95 %.2f ms max %.2f ms (not acoustic stop time)\n",
                trials, median, p95, latencies.back());
    std::puts(conclusive ? "DEVICE_CHECK_PASS" : "ACOUSTIC_INCONCLUSIVE");
    return conclusive ? 0 : 3;
}

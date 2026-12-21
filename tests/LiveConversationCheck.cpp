// Opt-in live check. External synthetic PCM only. The actual device accepts digital silence only.
#include "audio/MicVoiceCapturer.h"
#include "audio/StreamAudioPlayer.h"
#include "core/ConversationController.h"
#include "core/LlmChatClient.h"
#include "core/SecurityAndLog.h"
#include "core/TtsStreamClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QMediaDevices>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <cstdio>
#include <cstdlib>

using namespace monetvoice;

namespace {
void require(bool ok, const char* reason) {
    if (!ok) {
        std::fprintf(stderr, "CHECK_FAILED %s\n", reason);
        std::exit(1);
    }
}

void report(const QJsonObject& data) {
    const auto bytes = QJsonDocument(data).toJson(QJsonDocument::Compact);
    std::printf("%s\n", bytes.constData());
    std::fflush(stdout);
}

void pump(int ms) {
    QEventLoop loop;
    QTimer::singleShot(qMax(0, ms), Qt::PreciseTimer, &loop, &QEventLoop::quit);
    loop.exec();
}

template<class P> void until(P condition, const char* message, int timeout = 35000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeout) pump(3);
    require(condition(), message);
}

// No settings, credentials or cloud client are accessed on this path.
int localPlayback(int port, const QString& token) {
    require(port > 0 && port <= 65535 && !token.isEmpty(), "invalid local backend");
    StreamAudioPlayer player;
    require(player.enableSilentTestMode(), "digital silence lock failed");
    TtsStreamClient client(&player);
    client.setBaseUrl(QString("http://127.0.0.1:%1").arg(port));
    client.setAuthToken(token);
    TtsParams voice;
    voice.character = "xishi";
    QElapsedTimer clock;
    int finished = 0, segments = 0;
    qint64 first = -1;
    QObject::connect(&client, &TtsStreamClient::synthesisFinished, [&] { ++segments; });
    QObject::connect(&client, &TtsStreamClient::errorOccurred, [] { require(false, "local synthesis error"); });
    QObject::connect(&player, &StreamAudioPlayer::outputError, [] { require(false, "local endpoint error"); });
    QObject::connect(&player, &StreamAudioPlayer::playbackStarted, [&] { first = clock.elapsed(); });
    QObject::connect(&player, &StreamAudioPlayer::playbackFinished, [&] { ++finished; });
    const QStringList parts{"太好了！", "这份努力终于有了回报。", "给自己放个小假吧。", "今晚早点休息。"};
    for (int i = 0; i < 4; ++i) {
        voice.liveSpeech = (i == 1 || i == 2);
        voice.turnId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        client.prepareVoice(voice);
        pump(650);
        client.beginDialogueSession(voice);
        pump(360);
        require(!player.silentBytesWritten(), "preopen wrote audio");
        segments = 0;
        first = -1;
        clock.restart();
        for (int j = 0; j < parts.size(); ++j) {
            client.enqueueDialogueClause(parts[j], j < 2 ? "开心" : "温柔");
            if (j < parts.size() - 1) pump(75);
        }
        client.finishDialogueSession();
        until([&] { return finished == i + 1; }, "local test timeout", 70000);
        require(player.silentTestModeEnabled() && first >= 0 && player.inputPeakPcm16() > 100 &&
                player.silentBytesWritten() > 0 && segments >= 2 &&
                segments + client.joinedClauses() == parts.size(), "incomplete local playback");
        report({{"case", i}, {"adaptive", voice.liveSpeech}, {"first_write_ms", first},
                {"cpu_pct", client.speechLoadPercent()}, {"joined", client.joinedClauses()},
                {"segments", segments}, {"prefetch_ms", client.prefetchMs()},
                {"audio_sec", player.lastDurationSeconds()}, {"zero_bytes", player.silentBytesWritten()},
                {"underruns", player.underrunCount()}, {"underrun_ms", player.underrunMs()}});
    }
    return 0;
}

LlmConfig configuredChat() {
    QSettings settings("MonetVoice", "Client");
    const auto preset = LlmChatClient::presetById("opencode_go");
    require(settings.value("llm/activeProvider").toString() == preset.id, "OpenCode Go is not active");
    settings.beginGroup("providers/opencode_go");
    LlmConfig cfg;
    cfg.providerId = preset.id;
    cfg.baseUrl = settings.value("baseUrl", preset.defaultBaseUrl).toString().trimmed();
    while (cfg.baseUrl.endsWith('/')) cfg.baseUrl.chop(1);
    require(cfg.baseUrl == "https://opencode.ai/zen/go/v1", "unexpected provider URL");
    cfg.model = settings.value("model", preset.defaultModel).toString();
    cfg.apiKey = SecurityUtils::decryptSecret(settings.value("apiKeyEnc").toString());
    require(!cfg.apiKey.isEmpty() && !cfg.model.isEmpty(), "missing provider configuration");
    cfg.maxTokens = 128;
    cfg.firstChunkChars = 10;
    cfg.systemPrompt = QStringLiteral("用简短、自然的中文接话，先回应对方的心情，最多两句共二十个字。"
                                    "不要解释标签，不要用表情符号或列表。");
    cfg.applyLiveSpeechStyle(true);
    return cfg;
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == "--local-playback")
        return localPlayback(args[2].toInt(), qEnvironmentVariable("MONETVOICE_CHECK_TOKEN"));
    require(args.size() >= 5 && args[1] == "--use-opencode-go", "invoke through verify_conversation.py");
    const int port = args[2].toInt();
    const auto phases = args[3].split(',');
    require(port > 0 && port <= 65535 && phases.size() <= 12 && phases.last() == "complete", "invalid plan");
    const QString url = QString("http://127.0.0.1:%1").arg(port);
    const QString token = qEnvironmentVariable("MONETVOICE_CHECK_TOKEN");
    require(!token.isEmpty(), "missing test token");
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName("MonetVoiceCheck");
    app.setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
    const auto cfg = configuredChat();
    const bool compare = qEnvironmentVariable("MONETVOICE_COMPARE") == "1";
    StreamAudioPlayer player;
    require(player.enableSilentTestMode() && player.silentTestModeEnabled(), "silence lock unavailable");
    MicVoiceCapturer mic;
    mic.setHeadphoneMode(true);
    mic.setSilenceTimeoutMs(480);
    TtsStreamClient tts(&player);
    tts.setBaseUrl(url);
    tts.setAuthToken(token);
    LlmChatClient llm;
    ConversationController controller(&mic, &player, &llm, &tts);
    controller.configureEndpoint(url, token);
    controller.setStreamingAvailable(true);
    controller.setFastSpeech(true);
    TtsParams voice;
    voice.character = "xishi";
    voice.firstChunkChars = cfg.firstChunkChars;
    report({{"provider", cfg.providerId}, {"model", cfg.model}, {"output", QMediaDevices::defaultAudioOutput().description()},
            {"silent", true}, {"turns", phases.size()}});
    QVector<QByteArray> clips;
    for (int i = 4; i < args.size(); ++i) {
        QFile file(args[i]);
        require(file.open(QIODevice::ReadOnly) && file.size() >= 6400 && file.size() < 10 * 32000
                && file.size() % 320 == 0, "invalid test input");
        clips.append(file.readAll());
    }

    QElapsedTimer clock;
    clock.start();
    int started = 0, submissions = 0, endpoints = 0, firstWrites = 0, synthesis = 0;
    qint64 lastFrame = 0, endpoint = 0, firstWrite = 0, lastSynth = 0;
    QVector<QJsonObject> records;
    bool waiting = false, gotText = false;
    QObject::connect(&mic, &MicVoiceCapturer::speechStarted, [&] {
        ++started;
        waiting = true;
        require(!player.isPlaying() && !player.bufferedMs(), "interrupted player still active");
        tts.prepareVoice(voice);
    });
    QObject::connect(&controller, &ConversationController::recognitionPending, [&] {
        ++endpoints;
        endpoint = clock.elapsed();
    });
    QObject::connect(&controller, &ConversationController::noSpeech, [] { require(false, "empty ASR text"); });
    QObject::connect(&controller, &ConversationController::transcribed, [&](const QString& text, double) {
        require(waiting && submissions < phases.size() && text.size() >= 2 && text.size() <= 45,
                "unexpected transcript or submission count");
        waiting = false;
        gotText = false;
        ++submissions;
        const auto topic = (submissions - 1) % clips.size() == 0 ? QStringLiteral("考试") : QStringLiteral("累");
        report({{"request", submissions}, {"asr_chars", text.size()}, {"topic_ok", text.contains(topic)}});
        llm.clearHistory();
        controller.beginReply(voice, true);
        auto request = cfg;
        if (compare && (submissions == 1 || submissions == 4)) request.liveSpeech = false;
        llm.sendUserMessage(text, request);
    });
    QObject::connect(&llm, &LlmChatClient::deltaReceived, [&] {
        require(!waiting, "stale SSE after barge-in");
        gotText = true;
    });
    QObject::connect(&tts, &TtsStreamClient::synthesisStarted, [&] {
        require(!waiting && gotText, "unexpected synthesis");
        ++synthesis;
        lastSynth = clock.elapsed();
    });
    QObject::connect(&player, &StreamAudioPlayer::playbackStarted, [&] {
        require(!waiting && player.silentTestModeEnabled() && player.silentBytesWritten() > 0,
                "unexpected write after cancellation");
        firstWrite = clock.elapsed();
        ++firstWrites;
    });
    QObject::connect(&player, &StreamAudioPlayer::outputError, [] { require(false, "audio endpoint failed"); });
    QObject::connect(&controller, &ConversationController::measured, [&](const QJsonObject& row) {
        records.append(row);
    });
    QObject::connect(&llm, &LlmChatClient::modelUnavailableDetected, [] { require(false, "configured model unavailable"); });
    auto failed = [](const QString& reason) {
        auto code = QRegularExpression("HTTP ([0-9]+)").match(reason).captured(1);
        report({{"failure", "request"}, {"http", code}, {"timeout", reason.contains("timeout", Qt::CaseInsensitive)},
                {"empty", reason.contains("正文")}, {"closed", reason.contains("closed", Qt::CaseInsensitive)},
                {"tls", reason.contains("SSL", Qt::CaseInsensitive)}});
        require(false, "LLM or TTS request failed");
    };
    QObject::connect(&llm, &LlmChatClient::errorOccurred, failed);
    QObject::connect(&tts, &TtsStreamClient::errorOccurred, failed);

    // The source was trimmed to voiced 10 ms frames. Feed the actual desktop VAD at wall-clock speed.
    mic.startPcmStream();
    qint64 onset = 0;
    int offset = 0;
    auto frame = [&](const QByteArray& bytes) {
        offset += 320;
        auto remaining = onset + offset / 32 - clock.elapsed();
        if (remaining > 0) pump(int(remaining));
        mic.feedPcm16(bytes);
    };
    auto begin = [&](int i) {
        const auto& pcm = clips.at(i % clips.size());
        onset = clock.elapsed();
        offset = 0;
        while (started == i && offset < pcm.size() && offset < 6400) frame(pcm.mid(offset, 320));
        require(started == i + 1, "VAD failed to detect new speech");
    };
    begin(0);
    for (int i = 0; i < phases.size(); ++i) {
        const QString phase = phases[i];
        const auto& pcm = clips.at(i % clips.size());
        const int oldStarts = synthesis, oldWrites = firstWrites;
        while (offset < pcm.size()) frame(pcm.mid(offset, 320));
        lastFrame = clock.elapsed();
        require(endpoints == i, "input was split before final voiced frame");
        for (int j = 0; j < 80 && endpoints == i; ++j) frame(QByteArray(320, 0));
        require(endpoints == i + 1 && started == i + 1, "VAD did not finalize once");
        until([&] { return submissions == i + 1; }, "ASR timeout");
        const auto thisEnd = lastFrame;
        const auto thisEndpoint = endpoint;
        if (phase == "llm") {
            pump(100);
            require(!gotText && synthesis == oldStarts, "LLM already replied before interruption");
        } else if (phase == "tts") {
            until([&] { return synthesis > oldStarts; }, "no TTS start");
            pump(60);
            require(firstWrites == oldWrites && clock.elapsed() >= lastSynth, "TTS already started playback");
        } else if (phase == "playing") {
            until([&] { return firstWrites > oldWrites; }, "no playback start");
            pump(230);
            require(player.isPlaying() && player.bufferedMs() > 0, "nothing to interrupt");
        } else {
            require(phase == "complete", "unknown plan step");
            until([&] { return records.size() > i; }, "playback drain timeout", 60000);
        }
        const bool played = firstWrites > oldWrites;
        const auto write = firstWrite;
        double interruptMs = -1;
        if (phase != "complete") {
            require(records.size() == i, "old turn ended before barge-in");
            begin(i + 1);
            interruptMs = clock.elapsed() - onset;
            until([&] { return records.size() > i; }, "missing interrupted turn", 2000);
        }
        auto result = records.at(i);
        if (result["input"] != "streaming" ||
            result["status"].toString() != (phase == "complete" ? "completed" : "interrupted"))
            report({{"failure", "turn"}, {"input", result["input"]}, {"status", result["status"]},
                    {"asr_ms", result["asr_ms"]}, {"llm_first_ms", result["llm_first_ms"]}});
        require(result["input"] == "streaming" &&
                result["status"].toString() == (phase == "complete" ? "completed" : "interrupted"),
                "incorrect turn termination");
        if (phase == "complete" || phase == "playing") {
            require(played && player.inputPeakPcm16() > 100 && player.silentBytesWritten() > 0, "silent input or empty write");
            result["stop_to_write_ms"] = write - thisEnd;
            result["input_peak"] = player.inputPeakPcm16();
            result["zero_bytes"] = player.silentBytesWritten();
        } else require(!played, "playback after early interruption");
        if (interruptMs >= 0) result["barge_ms"] = interruptMs;
        result["phase"] = phase;
        if (compare) result["profile"] = (i == 0 || i == 3) ? "previous" : "live";
        result["stop_to_endpoint_ms"] = thisEndpoint - thisEnd;
        report(result);
        if (phase == "complete" && i + 1 < phases.size()) begin(i + 1);
    }
    mic.stopListening();
    require(records.size() == phases.size() && submissions == phases.size(), "wrong turn count");
    return 0;
}

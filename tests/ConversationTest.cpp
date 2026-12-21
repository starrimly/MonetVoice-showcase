// Loopback HTTP, deterministic external PCM, no live devices, models or external services.
#include "audio/MicVoiceCapturer.h"
#include "audio/StreamAudioPlayer.h"
#include "core/ConversationController.h"
#include "core/LlmChatClient.h"
#include "core/TtsStreamClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>
#include <cstdio>
#include <cstdlib>
#include <functional>

using namespace monetvoice;

namespace {
void check(bool condition, const char* reason) {
    if (!condition) {
        std::fprintf(stderr, "ConversationTest failure: %s\n", reason);
        std::exit(1);
    }
}

void pauseFor(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

template <class Predicate>
void awaitResult(Predicate ready, const char* reason, int timeout = 3000) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready() && elapsed.elapsed() < timeout) pauseFor(5);
    check(ready(), reason);
}

QByteArray json(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

struct Request {
    QTcpSocket* socket;
    QByteArray method;
    QUrl url;
    QByteArray body;

    QString sid() const { return url.path().section('/', -1); }
    int sequence() const { return QUrlQuery(url).queryItemValue("seq").toInt(); }
    bool final() const { return QUrlQuery(url).queryItemValue("final") == "true"; }
    QJsonObject payload() const { return QJsonDocument::fromJson(body).object(); }

    void begin(const QByteArray& type, qsizetype size, int code = 200) const {
        QByteArray header = code == 200 ? "HTTP/1.1 200 OK" : "HTTP/1.1 503 Service Unavailable";
        header += "\r\nConnection: close\r\nContent-Type: " + type +
                  "\r\nContent-Length: " + QByteArray::number(size) + "\r\n\r\n";
        socket->write(header);
    }
    void respond(const QByteArray& data, int code = 200) const {
        if (socket->state() != QAbstractSocket::ConnectedState) return;
        begin("application/json", data.size(), code);
        socket->write(data);
        socket->disconnectFromHost();
    }
    void speech(const QString& text) const {
        respond(json({{"utterance_id", sid()}, {"seq", sequence()}, {"final", final()}, {"text", text}}));
    }
};

struct Loopback {
    QTcpServer server;
    QVector<Request> incoming;

    Loopback() {
        check(server.listen(QHostAddress::LocalHost, 0), "Cannot listen on localhost");
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (auto* socket = server.nextPendingConnection()) {
                // Keep server-side sockets alive until teardown to simulate late replies after abort.
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, raw = QByteArray()]() mutable {
                    raw += socket->readAll();
                    const auto split = raw.indexOf("\r\n\r\n");
                    if (split < 0) return;
                    const auto header = raw.left(split);
                    const auto lines = header.split('\n');
                    const auto first = lines.first().split(' ');
                    check(first.size() == 3, "Bad HTTP request line");
                    int length = 0;
                    for (const auto& line : lines)
                        if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toInt();
                    if (raw.size() - split - 4 < length) return;
                    const QUrl url = QUrl::fromEncoded(first[1]);
                    if (url.path().startsWith("/api/v1/")) {
                        check(header.toLower().contains("x-monet-token: local-test"), "Missing speech auth token");
                    } else {
                        check(!header.toLower().contains("x-monet-token:"), "Speech token leaked to chat endpoint");
                    }
                    incoming.append(Request{socket, first[0], url, raw.mid(split + 4, length)});
                    raw.clear();
                });
            }
        });
    }
    QString base() const { return QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()); }

    Request take(const QString& path, const QByteArray& method = "POST") {
        auto index = [&]() -> int {
            for (int i = 0; i < incoming.size(); ++i) {
                const auto& req = incoming.at(i);
                if (req.method == method && req.url.path().startsWith(path)) return i;
            }
            return -1;
        };
        const auto reason = QStringLiteral("Missing %1 %2").arg(QString::fromLatin1(method), path).toUtf8();
        awaitResult([&] { return index() >= 0; }, reason.constData());
        return incoming.takeAt(index());
    }
};

QByteArray event(const QString& value, const QString& field = "content") {
    const QJsonObject delta{{field, value}};
    return "data: " + json({{"choices", QJsonArray{QJsonObject{{"delta", delta}}}}});
}

void testSpokenPhrases() {
    auto streamed = [](const QString& text) {
        DialogueSpeech speech(6);
        QVector<SpeechClause> phrases;
        for (const auto ch : text) phrases += speech.push(QString(ch));
        phrases += speech.push({}, true);
        return phrases;
    };
    const auto split = streamed("【 情绪：温柔 】别着急。[开心]太好了！[自然]明天见。[悲");
    check(split.size() == 3 && split.front().emotion == "温柔" && split[1].emotion == "开心" &&
          split.back().text == "明天见。" && split.back().emotion == "default", "Split emotion command leaked");
    const auto mood = [](const QString& sentence) {
        const auto result = DialogueSpeech().push(sentence, true);
        check(result.size() == 1, "Unexpected extra phrase");
        return result.first().emotion;
    };
    check(mood("你先别生气。") == "温柔" && mood("我知道你很难过。") == "温柔" &&
          mood("今天辛苦啦。") == "温柔", "Reassurance should be gentle");
    check(mood("我不是不开心。").isEmpty() && mood("我并不生气。").isEmpty() &&
          mood("你开心吗？").isEmpty() && mood("这个词是温柔。").isEmpty(), "False emotional cue");
    check(mood("恭喜你！") == "开心" && mood("我今天不开心。") == "悲伤" &&
          mood("太过分了！") == "愤怒" && mood("太厉害了！") == "激动", "Lost unambiguous emotional cue");
    check(mood("[平静]太厉害了！") == "平静", "Explicit emotion must take priority");
    for (const auto& token : QStringList{"09:30", "3.14159", "12,345.67", "GPT-SoVITS", "v2.1.0"}) {
        const auto phrases = streamed("这次建议大家使用" + token + "来完成后面的内容。");
        bool preserved = false;
        for (const auto& p : phrases) preserved |= p.text.contains(token);
        check(preserved, "Split numeric or identifier token");
    }
    const auto title = DialogueSpeech(24).push("Ask Dr. Smith in the U.S. now.", true);
    check(title.size() == 1, "Split at an abbreviation");
    const auto quotes = DialogueSpeech().push("她说：“明天见！”然后挥了挥手。", true);
    check(quotes.size() == 2 && quotes.first().text.endsWith("！”"), "Closing quote detached");
    DialogueSpeech particle;
    particle.push("让我先了解一下");
    check(particle.flushFirst().isEmpty(), "Deadline split a word at a false particle");
    particle.push("吧");
    const auto natural = particle.flushFirst();
    check(natural.size() == 1 && natural.front().text == "让我先了解一下吧", "Missed phrase-final particle");
}

void testFastProfile(Loopback& http) {
    LlmChatClient client;
    int ended = 0;
    QObject::connect(&client, &LlmChatClient::responseFinished, [&] { ++ended; });
    for (int i = 0; i < 4; ++i) {
        LlmConfig cfg;
        cfg.baseUrl = http.base() + "/v1";
        cfg.providerId = "opencode_go";
        cfg.model = i == 3 ? "other" : "deepseek-v4.1-flash";
        if (i == 2) cfg.reasoningEffort = "high";
        if (i != 1) cfg.applyLiveSpeechStyle(true);
        client.sendUserMessage("你好", cfg);
        const auto req = http.take("/v1/chat/completions");
        const auto payload = req.payload();
        check((payload["thinking"].toObject()["type"] == "disabled") == (i == 0),
              "Live reasoning override escaped its provider, model or mode");
        req.respond(event("您好！") + "\n\ndata: [DONE]\n\n");
        awaitResult([&] { return ended > i; }, "Missing live SSE result");
    }
}

void testLiveQueue(Loopback& http) {
    TtsStreamClient client(nullptr);
    client.setBaseUrl(http.base());
    client.setAuthToken("local-test");
    TtsParams params;
    params.liveSpeech = true;
    int finished = 0;
    QObject::connect(&client, &TtsStreamClient::synthesisFinished, [&] { ++finished; });
    const QString path = "/api/v1/tts/stream";
    const QByteArray speech(6400, '\x11');
    client.beginDialogueSession(params);
    client.enqueueDialogueClause("用这个比较长的句子测量合成。");
    client.finishDialogueSession();
    auto primer = http.take(path);
    pauseFor(1390);
    primer.respond(speech);
    awaitResult([&] { return finished == 1; }, "Pacing primer failed");
    client.beginDialogueSession(params);
    client.enqueueDialogueClause("太好了！", "开心");
    pauseFor(15);
    check(http.incoming.isEmpty(), "First brief clause skipped the bounded join window");
    client.enqueueDialogueClause("真替你高兴。", "开心");
    client.enqueueDialogueClause("辛苦啦。", "温柔");
    client.finishDialogueSession();
    auto both = http.take(path);
    check(both.payload()["text"] == "太好了！真替你高兴。" && client.joinedClauses() == 1,
          "Short lines with the same mood weren't joined");
    both.respond(speech);
    auto gentle = http.take(path);
    check(gentle.payload()["emotion"] == "温柔" && gentle.payload()["text"] == "辛苦啦。",
          "Prefetch crossed a mood boundary");
    gentle.respond(speech);
    awaitResult([&] { return finished == 3; }, "Prefetch stalled");
    client.beginDialogueSession(params);
    client.enqueueDialogueClause("好的。");
    client.finishDialogueSession();
    http.take(path).respond(speech);
    awaitResult([&] { return finished == 4; }, "A single short final answer was lost");
}

void testEndpoint() {
    for (int timeout : {480, 670, 300}) {
        MicVoiceCapturer input;
        input.setHeadphoneMode(true);
        input.setSilenceTimeoutMs(timeout);
        input.startPcmStream();
        QByteArray speech;
        for (int i = 0; i < 8000; ++i) speech += i % 2 ? QByteArray("\0\x30", 2) : QByteArray("\0\xd0", 2);
        input.feedPcm16(speech);
        input.setStableEnding(true);
        input.feedPcm16(QByteArray(24000, 0));
        check(input.endpointSilenceMs() == (timeout == 480 ? 350 : timeout), "Unexpected adaptive endpoint");
        input.feedPcm16(speech);
        input.feedPcm16(QByteArray(24000, 0));
        check(input.endpointSilenceMs() == timeout, "Old sentence ending carried into next turn");
    }
}

void testFilteredOutput(Loopback& http, LlmConfig config) {
    LlmChatClient client;
    QString displayed, spoken, response;
    int thought = 0;
    QObject::connect(&client, &LlmChatClient::thinkingDeltaReceived, [&] { ++thought; });
    QObject::connect(&client, &LlmChatClient::deltaReceived, [&](const QString& text) { displayed += text; });
    QObject::connect(&client, &LlmChatClient::clauseReady, [&](const QString& text) { spoken += text; });
    QObject::connect(&client, &LlmChatClient::responseFinished, [&](const QString& text) { response = text; });
    config.maxTokens = 73;
    client.sendUserMessage("测试", config);
    const auto req = http.take("/v1/chat/completions");
    check(req.payload()["max_tokens"].toInt() == 73, "Missing explicit response length");
    QByteArray bytes;
    for (const auto& part : QStringList{"<thi", "nk>内部说明。<analysis>隐私。</ana", "lysis></th", "ink>",
                                        "<tool_call name=\"demo\">参数。</tool_call>",
                                        "<|chan", "nel|>analysis<|message|>细节。<|end|>",
                                        "<|start|>assistant<|channel|>final<|message|>", "结果是 2 < 3。"}) {
        bytes += event(part) + "\n\n";
    }
    const QJsonArray parts{QJsonObject{{"type", "reasoning"}, {"text", "不可见内容。"}},
                           QJsonObject{{"type", "text"}, {"text", "可以确认"}}};
    const QJsonObject delta{{"content", parts}};
    bytes += "data: " + json({{"choices", QJsonArray{QJsonObject{{"delta", delta}}}}}) + "\n\n";
    bytes += "data: [DONE]\n\n" + event("结束后的多余正文。") + "\n\n";
    req.begin("text/event-stream", bytes.size());
    req.socket->write(bytes);
    req.socket->disconnectFromHost();
    awaitResult([&] { return !response.isEmpty(); }, "Filtered SSE never completed");
    const QString expected = "结果是 2 < 3。可以确认";
    check(thought > 0 && displayed == expected && spoken == expected && response == expected &&
          client.history().last().toObject()["content"].toString() == expected,
          "Private reasoning or control tokens escaped into the transcript, speech or history");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    app.setOrganizationName("MonetVoiceTest");
    app.setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
    const auto root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    check(!root.isEmpty() && !QDir(root).exists(), "Test data location already exists");
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);

    Loopback http;
    testSpokenPhrases();
    MicVoiceCapturer mic;
    mic.setEchoCancellationEnabled(false);
    StreamAudioPlayer player;
    TtsStreamClient tts(nullptr); // Keep the controller's player idle. No audio sink will be created.
    tts.setBaseUrl(http.base());
    tts.setAuthToken("local-test");
    LlmChatClient llm;
    ConversationController controller(&mic, &player, &llm, &tts);
    controller.configureEndpoint(http.base(), "local-test");
    controller.setStreamingAvailable(true);

    QStringList partials, finals, clauses, responses, tokens;
    QVector<QJsonObject> measurements;
    int pending = 0, silence = 0, audio = 0, thinking = 0;
    QObject::connect(&controller, &ConversationController::recognitionPending, [&] { ++pending; });
    QObject::connect(&controller, &ConversationController::partialText, [&](const QString& t) { partials << t; });
    QObject::connect(&controller, &ConversationController::transcribed, [&](const QString& t) { finals << t; });
    QObject::connect(&controller, &ConversationController::noSpeech, [&] { ++silence; });
    QObject::connect(&controller, &ConversationController::measured, [&](const QJsonObject& r) { measurements << r; });
    QObject::connect(&tts, &TtsStreamClient::errorOccurred, [](const QString& e) { check(false, qPrintable(e)); });
    QObject::connect(&tts, &TtsStreamClient::synthesisFinished, [&] { ++audio; });
    QObject::connect(&llm, &LlmChatClient::errorOccurred, [](const QString& e) { check(false, qPrintable(e)); });
    QObject::connect(&llm, &LlmChatClient::thinkingDeltaReceived, [&] { ++thinking; });
    QObject::connect(&llm, &LlmChatClient::deltaReceived, [&](const QString& t) { tokens << t; });
    QObject::connect(&llm, &LlmChatClient::clauseReady, [&](const QString& t, const QString&) {
        clauses << t;
    });
    QObject::connect(&llm, &LlmChatClient::responseFinished, [&](const QString& t) {
        responses << t;
    });

    const QString stream = "/api/v1/asr/stream/";
    const QString batch = "/api/v1/asr/transcribe";
    const QByteArray pcm = QByteArray(3200, '\x11') + QByteArray(3200, '\x22') + QByteArray(544, '\x33');

    // 217 ms split across non-frame-aligned writes. Only one ASR block may be in flight.
    mic.startPcmStream(true);
    mic.feedPcm16(pcm.left(151));
    mic.feedPcm16(pcm.mid(151));
    const auto first = http.take(stream);
    check(first.sequence() == 0 && !first.final() && first.body == pcm.left(3200), "Incorrect first audio chunk");
    check(http.incoming.isEmpty() && finals.isEmpty(), "Concurrent ASR block or early final");
    first.speech("先");
    const auto second = http.take(stream);
    check(second.sid() == first.sid() && second.sequence() == 1 && !second.final(), "Wrong stream or sequence");
    check(partials == QStringList{"先"} && pending == 0, "Partial did not arrive while speaking");
    mic.finishManualCapture();
    check(pending == 1 && finals.isEmpty(), "Capture endpoint did not wait for final result");
    second.speech("先听");
    const auto last = http.take(stream);
    check(last.sid() == first.sid() && last.sequence() == 2 && last.final(), "Missing ASR final flag");
    check(first.body + second.body + last.body == pcm, "Lost or duplicated PCM in ASR stream");
    last.speech("先听我说");
    awaitResult([&] { return finals.size() == 1; }, "No streaming final");
    check(finals.last() == "先听我说" && partials.size() == 2, "Streaming text mismatch");

    // An HTTP failure after the first request must replay all PCM exactly once to batch ASR.
    mic.startPcmStream(true);
    mic.feedPcm16(pcm);
    mic.finishManualCapture();
    const auto broken = http.take(stream);
    check(first.sid() != broken.sid(), "Utterance ID reused");
    broken.respond("{}", 503);
    const auto dispose = http.take(stream, "DELETE");
    check(dispose.sid() == broken.sid(), "Wrong stream deleted on fallback");
    dispose.respond("{}");
    const auto fallback = http.take(batch);
    check(fallback.url.query() == "recover_stream=true", "Missing stream recovery preference");
    check(fallback.body == pcm, "Batch fallback did not contain the entire utterance");
    fallback.respond(json({{"text", "后备识别"}, {"asr_ms", 20}}));
    awaitResult([&] { return finals.size() == 2; }, "No batch fallback callback");
    check(finals.last() == "后备识别" && pending == 2, "Unexpected fallback transcript");

    // Keep SSE open. A delayed continuation must not block the first speakable phrase.
    LlmConfig config;
    LlmConfig phone;
    phone.providerId = "opencode_go";
    phone.model = "deepseek-v4.1-flash";
    phone.applyLiveSpeechStyle(true);
    check(phone.reasoningEffort == "none" && phone.systemPrompt.contains("[温柔]"), "Voice style not applied");
    phone.reasoningEffort = "high";
    phone.applyLiveSpeechStyle(false);
    check(phone.reasoningEffort == "high", "Voice mode ignored explicit reasoning");
    config.providerId = "custom";
    config.baseUrl = http.base() + "/v1";
    config.model = "loopback";
    controller.beginReply({}, true);
    llm.sendUserMessage(finals.last(), config);
    const auto chat = http.take("/v1/chat/completions");
    check(!chat.payload().contains("max_tokens"), "Default chat length changed");
    const auto head = event("私有推理", "reasoning_content") + "\n\n" + event("[温柔]今天真的辛苦啦") + "\r\n\r\n";
    const auto tail = event("早点休息。"); // intentionally no trailing newline
    chat.begin("text/event-stream", head.size() + tail.size());
    chat.socket->write(head);
    awaitResult([&] { return tokens.size() == 1; }, "Missing SSE content");
    check(thinking == 1 && clauses.isEmpty(), "Reasoning leaked or premature phrase boundary");
    awaitResult([&] { return !clauses.isEmpty(); }, "First-clause deadline did not fire while SSE open");
    check(clauses == QStringList{"今天真的辛苦啦"} && responses.isEmpty(), "Unexpected first spoken phrase");
    const auto lead = http.take("/api/v1/tts/stream");
    const auto id = lead.payload()["turn_id"].toString();
    check(!id.isEmpty() && lead.payload()["emotion"].toString() == "温柔", "Missing turn ID or emotion");
    lead.respond(QByteArray(1280, '\x01'));
    awaitResult([&] { return audio == 1; }, "Speech unavailable before SSE finished");
    chat.socket->write(tail);
    chat.socket->disconnectFromHost();
    const auto rest = http.take("/api/v1/tts/stream");
    check(rest.payload()["turn_id"].toString() == id && rest.payload()["text"].toString() == "早点休息。",
          "Missing last SSE event or changed turn ID");
    check(responses.size() == 1 && responses.last() == "[温柔]今天真的辛苦啦早点休息。", "Truncated assistant response");

    // Speaking again interrupts the outstanding TTS request by ID and records only timing fields.
    mic.startPcmStream(true);
    const auto stop = http.take("/api/v1/tts/cancel");
    check(stop.payload()["request_id"] == rest.payload()["request_id"], "Wrong TTS request interrupted");
    stop.respond("{}");
    rest.respond(QByteArray(1280, '\x01'));
    awaitResult([&] { return measurements.size() == 1; }, "Missing turn measurement");
    const auto metrics = measurements.first();
    check(metrics["turn_id"].toString() == id && metrics["input"].toString() == "fallback" &&
          metrics["status"].toString() == "interrupted" && metrics.contains("first_token_ms") &&
          metrics.contains("first_clause_ms") && metrics.contains("first_audio_ms") &&
          !json(metrics).contains("辛苦") && !json(metrics).contains("后备识别"), "Invalid turn report");

    // Cancel an in-flight incremental request, then an outstanding batch request, then accept silence.
    mic.feedPcm16(pcm);
    mic.finishManualCapture();
    const auto stale = http.take(stream);
    tts.interrupt();
    const auto deleted = http.take(stream, "DELETE");
    check(deleted.sid() == stale.sid(), "Interrupted stream not deleted");
    deleted.respond("{}");
    controller.setStreamingEnabled(false);
    mic.startPcmStream(true);
    mic.feedPcm16(pcm);
    mic.finishManualCapture();
    const auto oldBatch = http.take(batch);
    check(oldBatch.url.query().isEmpty(), "Manual batch ASR should not use the streaming decoder");
    stale.speech("过期字幕");
    mic.startPcmStream(true);
    mic.feedPcm16(pcm);
    mic.finishManualCapture();
    const auto silent = http.take(batch);
    oldBatch.respond(json({{"text", "过期识别"}}));
    silent.respond(json({{"text", ""}}));
    awaitResult([&] { return silence == 1; }, "Missing silent utterance");

    // Aborting while waiting for the first-clause deadline must suppress both timer and trailing SSE.
    controller.beginReply({}, false);
    llm.sendUserMessage("中止测试", config);
    const auto abandoned = http.take("/v1/chat/completions");
    const auto prefix = event("这是一段旧回复啦") + "\n\n";
    abandoned.begin("text/event-stream", prefix.size() + tail.size());
    abandoned.socket->write(prefix);
    awaitResult([&] { return tokens.size() == 3; }, "Did not start the aborted SSE reply");
    mic.startPcmStream(true);
    mic.finishManualCapture(); // too short for recognition
    if (abandoned.socket->state() == QAbstractSocket::ConnectedState) abandoned.socket->write(tail);
    pauseFor(480);
    check(clauses.size() == 2 && responses.size() == 1 && audio == 1 && finals.size() == 2 &&
          partials.size() == 2 && silence == 1 && pending == 5 && http.incoming.isEmpty(),
          "Stale partial, transcript, TTS, SSE or request after interruption");
    check(measurements.size() == 2 && !measurements.last().contains("first_clause_ms") &&
          llm.history().size() == 2, "Aborted reply leaked into metrics or chat history");
    testFilteredOutput(http, config);
    testFastProfile(http);
    testLiveQueue(http);
    testEndpoint();

    // The real player finishes empty streams synchronously. A failed request
    // must report an error exactly once and leave no playback queue behind.
    {
        MicVoiceCapturer input;
        StreamAudioPlayer output;
        check(output.enableSilentTestMode(), "Cannot lock silent playback");
        LlmChatClient model;
        TtsStreamClient synthesis(&output);
        synthesis.setBaseUrl(http.base());
        synthesis.setAuthToken("local-test");
        ConversationController turn(&input, &output, &model, &synthesis);
        int completed = 0;
        QObject::connect(&output, &StreamAudioPlayer::playbackFinished, [&] { ++completed; });
        QObject::connect(&turn, &ConversationController::measured, [&](const QJsonObject& r) { measurements << r; });
        turn.beginReply({}, false);
        synthesis.enqueueDialogueClause("测试");
        synthesis.finishDialogueSession();
        http.take("/api/v1/tts/stream").respond({});
        awaitResult([&] { return measurements.size() == 3; }, "Missing empty stream report");
        check(measurements.last()["status"].toString() == "error" && !completed && !output.isPlaying(),
              "Failed synthesis was recorded as successful");
    }

    // Only files made by this run in the UUID-scoped test directory.
    for (const auto& name : {QStringLiteral("logs"), QStringLiteral("history")}) {
        QDir dir(root + "/" + name);
        if (!dir.exists()) continue;
        for (const auto& file : dir.entryList(QDir::Files)) dir.remove(file);
        QDir(root).rmdir(name);
    }
    QDir().rmdir(root);
    std::puts("Streaming ASR, fallback, barge-in, first-clause deadline and turn tracing passed");
    return 0;
}

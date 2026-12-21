#include "core/DialogueSpeech.h"
#include "core/TtsStreamClient.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <cmath>

using namespace monetvoice;

static void check(bool ok, const char* reason) {
    if (!ok) qFatal("%s", reason);
}

static void testSegmentation() {
    DialogueSpeech speech;
    const auto story = QStringLiteral("[开心]太好了！终于见面了。【温柔】慢慢来。[自然]明天见");
    QVector<SpeechClause> clauses;
    for (const QChar ch : story) clauses += speech.push(QString(ch));
    clauses += speech.push({}, true);
    check(clauses.size() == 4, "Expected four clauses");
    check(clauses.at(0).emotion == QStringLiteral("开心") && clauses.at(1).emotion == clauses.at(0).emotion,
          "An explicit tag must persist across clauses");
    check(clauses.at(2).emotion == QStringLiteral("温柔") && clauses.at(2).text == QStringLiteral("慢慢来。"),
          "Emotion tag leaked into speech");
    check(clauses.at(3).emotion == QStringLiteral("default"), "Reset did not take effect");
    const auto two = DialogueSpeech().push(QStringLiteral("[开心]你好[温柔]晚安"), true);
    check(two.size() == 2 && two.last().text == QStringLiteral("晚安"), "Two tags in one delta");
    const auto sad = DialogueSpeech().push(QStringLiteral("我今天不开心。"), true);
    check(sad.size() == 1 && sad.first().emotion == QStringLiteral("悲伤"), "Incorrect cue priority");
    DialogueSpeech boundary(6);
    check(boundary.push(QString(13, QChar(0x4e00)) + QStringLiteral("[")).isEmpty(), "Premature hard cut");
    const auto split = boundary.push(QStringLiteral("开心]这就出发！"), true);
    check(split.size() == 2 && split.last().emotion == QStringLiteral("开心"), "Fragmented tag at hard limit");

    DialogueSpeech lead;
    check(lead.push(QStringLiteral("嗯。")).isEmpty(), "A one-syllable lead should join its continuation");
    const auto joined = lead.push(QStringLiteral("你慢慢说吧。"));
    check(joined.size() == 1 && joined.first().text == QStringLiteral("嗯。你慢慢说吧。") &&
          joined.first().emotion == QStringLiteral("温柔"), "Broken acknowledgement or comfort cue");
    DialogueSpeech shortAnswer;
    shortAnswer.push(QStringLiteral("好的！"));
    const auto reply = shortAnswer.flushFirst();
    check(reply.size() == 1 && reply.first().text == QStringLiteral("好的！"), "Deadline held a complete short answer");
    const auto change = DialogueSpeech().push(QStringLiteral("[开心]好！[温柔]别着急。"), true);
    check(change.size() == 2 && change[0].emotion != change[1].emotion, "Joined phrases across an explicit cue");
    const auto list = DialogueSpeech().push(QStringLiteral("明天带苹果、牛奶、面包。"), true);
    check(list.size() == 1, "Enumeration punctuation caused a fragmented first sentence");
    for (const auto& sentence : QStringList{"情况不太好了。", "这个词是恭喜。", "你生气了？", "我并不遗憾。"}) {
        const auto neutral = DialogueSpeech().push(sentence, true);
        check(neutral.size() == 1 && neutral.first().emotion.isEmpty(), "Mention, negation or question misclassified");
    }
    for (const auto& token : QStringList{"2026年12月19日", "09：30：00", "12，345.67", "20～30℃",
                                         "USB-C", "OpenAI", "GPT-SoVITS", "don't"}) {
        const auto sentence = QStringLiteral("这次约定的内容是") + token + QStringLiteral("请记好。");
        DialogueSpeech mixed(6);
        QVector<SpeechClause> parts;
        for (const auto ch : sentence) parts += mixed.push(QString(ch));
        parts += mixed.push({}, true);
        bool intact = false;
        QString combined;
        for (const auto& part : parts) {
            intact |= part.text.contains(token);
            combined += part.text;
        }
        check(intact && combined == sentence, "A mixed-language token was split or text was lost");
    }
    const auto transition = DialogueSpeech(6).push(QStringLiteral("先把材料准备好了然后我们一起去厨房做晚饭。"), true);
    check(transition.size() == 2 && transition.last().text.startsWith(QStringLiteral("然后")),
          "Missed a natural phrase boundary near the length limit");
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    testSegmentation();
    // Exercise actual Qt POSTs and signal sequencing without a GPU, microphone or external provider.
    QTcpServer server;
    check(server.listen(QHostAddress::LocalHost, 0), "Cannot bind loopback test server");
    TtsStreamClient client(nullptr);
    client.setBaseUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    QString oldId;
    bool cancelled = false;
    int first = 0, finished = 0;
    QObject::connect(&client, &TtsStreamClient::firstAudioArrived, [&]() { ++first; });
    QObject::connect(&client, &TtsStreamClient::synthesisFinished, [&](double, double seconds, double) {
        ++finished;
        check(std::abs(seconds - .02 * finished) < .0001, "Expected cumulative audio duration");
        if (finished == 2) QTimer::singleShot(0, [&]() {
            TtsParams manual;
            manual.followEmotion = false;
            manual.topK = 22;
            client.speakRealtime(QStringLiteral("empty"), manual);
        });
    });
    QObject::connect(&client, &TtsStreamClient::errorOccurred, [&](const QString& message) {
        check(cancelled && finished == 2 && first == 1 && message.contains(QStringLiteral("为空")), "Unexpected error or metrics");
        app.quit();
    });
    QObject::connect(&server, &QTcpServer::newConnection, [&]() {
        auto* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket, buf = QByteArray()]() mutable {
            buf += socket->readAll();
            const auto split = buf.indexOf("\r\n\r\n");
            if (split < 0) return;
            const auto json = QJsonDocument::fromJson(buf.mid(split + 4));
            if (!json.isObject()) return;
            const auto body = json.object();
            const auto id = body.value("request_id").toString();
            check(!id.isEmpty(), "Missing scoped request ID");
            const auto text = body.value("text").toString();
            QByteArray pcm(1280, '\x01');
            if (text == "old") {
                oldId = id;
                client.beginDialogueSession({});
                client.enqueueDialogueClause("one", QStringLiteral("温柔"));
                client.enqueueDialogueClause("two", QStringLiteral("开心"));
                client.finishDialogueSession();
                return;
            } else if (buf.startsWith("POST /api/v1/tts/cancel ")) {
                check(oldId == id, "Cancellation targeted the wrong request");
                cancelled = true;
                pcm = "{}";
            } else if (text == "empty") {
                check(body.value("top_k").toInt() == 22, "Manual controls lost");
                pcm.clear();
            } else {
                check(id != oldId && !body.contains("top_k") && !body.contains("speed_factor") &&
                      !body.contains("fragment_interval") && !body.contains("temperature"), "Preset overwritten");
                check(body.value("presegmented").toBool(), "LLM clause would be split twice");
                check(body.value("emotion").toString() == (text == "one" ? QStringLiteral("温柔") : QStringLiteral("开心")),
                      "Wrong queued emotion");
            }
            socket->write("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                          QByteArray::number(pcm.size()) + "\r\n\r\n" + pcm);
            socket->disconnectFromHost();
        });
    });
    QTimer::singleShot(8000, [] { qFatal("Client test timed out"); });
    client.speakRealtime(QStringLiteral("old"), {});
    return app.exec();
}

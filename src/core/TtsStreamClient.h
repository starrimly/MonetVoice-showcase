#pragma once

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QQueue>
#include <QTimer>
#include <QStringList>
#include <QVector>
#include <functional>

namespace monetvoice {

class StreamAudioPlayer;

struct VoiceCharacter {
    QString key;
    QString name;
    QString provider;
    QStringList languages;
    QJsonArray references;
    bool hasDefaultRef = false;
    QStringList emotions;
    QString defaultRefWav;
    QString defaultRefText;
};

struct TtsParams {
    QString character = QStringLiteral("ying");
    QString emotion = QStringLiteral("default");
    QString language = QStringLiteral("auto");
    QString turnId;
    bool liveSpeech = false;
    QString textLang = QStringLiteral("zh");
    QString promptLang;
    bool followEmotion = true;
    QString customRefWav;
    QString customRefText;
    double speedFactor = 1.0;
    double temperature = 1.0;
    int topK = 15;
    double fragmentInterval = 0.12;
    int firstChunkChars = 12;
    int nextChunkChars = 34;
};

class TtsStreamClient : public QObject {
    Q_OBJECT
public:
    explicit TtsStreamClient(StreamAudioPlayer* player, QObject* parent = nullptr);

    void setBaseUrl(const QString& url) { m_baseUrl = url; }
    void setAuthToken(const QString& token) { m_authToken = token; }
    void fetchVoices();
    void switchCharacter(const QString& charKey);
    void prepareVoice(const TtsParams& params);

    // Immediate speech (preempts any active speech for instant barge-in)
    void speakRealtime(const QString& text, const TtsParams& params);

    // Pipelined dialogue queue (used when LLM streams clause by clause)
    void beginDialogueSession(const TtsParams& params);
    void enqueueDialogueClause(const QString& clause, const QString& emotionOverride = {}, const QString& characterOverride = {});
    void finishDialogueSession();
    int joinedClauses() const { return m_joinedClauses; }
    int prefetchMs() const { return m_prefetchMs; }
    int speechLoadPercent() const { return m_cpuLoad; }

    // Local CPU FunASR transcription for live microphone voice chat
    void cancelTranscription();
    void transcribePcm16k(const QByteArray& pcm16k, bool recoverStream = false);

    // Lightweight real-time web search for any LLM provider
    void webSearch(const QString& query, std::function<void(const QString& formattedContext)> callback);

    // Live 5-point backend self-check & auto-heal
    void runDoctor(bool live, std::function<void(bool allOk, const QString& reportText)> callback);

    // Register or remove a GPT-SoVITS v2 community character model
    void registerVoice(const QString& key, const QString& name, const QString& gptPath,
                       const QString& sovitsPath, const QString& refWav, const QString& refText,
                       std::function<void(bool ok, const QString& msg)> callback);
    void bindReference(const TtsParams& params, std::function<void(bool, const QString&)> callback);
    void deleteVoice(const QString& key, std::function<void(bool ok, const QString& msg)> callback);

    // E-Book & Audiobook Workshop + Voice Notifications
    void parseEbook(const QString& filePath, std::function<void(bool ok, const QJsonObject& bookOrErr)> callback);
    void exportAudiobook(const QJsonObject& payload, std::function<void(bool ok, const QJsonObject& jobOrErr)> callback);
    void pollAudiobookJob(const QString& jobId, std::function<void(bool ok, const QJsonObject& job)> callback);
    void pollNotifications(std::function<void(const QJsonArray& items)> callback);

    void interrupt();

signals:
    void interrupted();
    void catalogFailed();
    void voicesLoaded(const QVector<VoiceCharacter>& characters, const QStringList& emotionPresets, const QString& currentKey);
    void characterSwitched(const QString& key, const QString& name, double switchMs);
    void synthesisStarted();
    void firstAudioArrived(double ttfaMs);
    void synthesisFinished(double totalMs, double audioSec, double rtf);
    void asrTranscribed(const QString& text, double asrMs);
    void asrNoSpeech(double asrMs);
    void authMismatchDetected();
    void errorOccurred(const QString& message);

private:
    struct QueuedClause {
        QString text;
        QString emotion;
        QString character;
    };
    void startNextQueuedClause();
    void sendStreamRequest(const QString& text, const TtsParams& params, bool preempt, bool keepPlayerOpen);

    StreamAudioPlayer* m_player = nullptr;
    QNetworkAccessManager m_nam;
    QString m_baseUrl = QStringLiteral("http://127.0.0.1:9890");
    QString m_authToken;
    QNetworkReply* m_activeReply = nullptr;
    QNetworkReply* m_asrReply = nullptr;
    QNetworkReply* m_searchReply = nullptr;
    bool m_switching = false;
    QString m_pendingVoice;
    QString m_requestId;
    qint64 m_dialogueMs = 0;
    qint64 m_dialogueBytes = 0;

    QElapsedTimer m_reqTimer;
    qint64 m_firstByteMs = -1;
    bool m_firstChunkSeen = false;
    qint64 m_bytesReceived = 0;

    // Dialogue pipelining state
    bool m_dialogueMode = false;
    bool m_dialogueTextFinished = false;
    bool m_dialogueFirstSent = false;
    TtsParams m_dialogueParams;
    // Backpressure is based on device time, not on the size of the UTF-8 text.
    int m_prefetchMs = 2400;
    int m_lastCostMs = 0;
    int m_joinedClauses = 0;
    int m_cpuLoad = -1;
    quint64 m_cpuTotal = 0, m_cpuIdle = 0;
    QTimer m_joinDeadline;
    QTimer m_resume;
    QQueue<QueuedClause> m_clauseQueue;
};

} // namespace monetvoice

#pragma once

#include "core/DialogueSpeech.h"
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

namespace monetvoice {

struct AiProviderPreset {
    QString id;
    QString displayName;
    QString defaultBaseUrl;
    QString defaultModel;
    QString keyHint;
};

struct LlmConfig {
    int firstChunkChars = 10;
    QString providerId = QStringLiteral("deepseek");
    QString baseUrl = QStringLiteral("https://api.deepseek.com/v1");
    QString apiKey;
    QString model = QStringLiteral("deepseek-chat");
    QString reasoningEffort = QStringLiteral("auto"); // auto / none / low / medium / high
    QString systemPrompt = QStringLiteral("你是一个自然、温暖、反应敏捷的实时语音对话伙伴。请用口语化、简短自然的中文回复，避免使用 Markdown 列表或特殊符号。");
    int maxTokens = 0;
    bool liveSpeech = false;
    void applyLiveSpeechStyle(bool emotions);
};

class LlmChatClient : public QObject {
    Q_OBJECT
public:
    explicit LlmChatClient(QObject* parent = nullptr);

    static QVector<AiProviderPreset> presets();
    static AiProviderPreset presetById(const QString& id);

    void fetchModels(const QString& providerId, const QString& baseUrl, const QString& apiKey);
    void sendUserMessage(const QString& userText, const LlmConfig& cfg);
    void abort();
    void clearHistory();
    void setHistory(const QJsonArray& history);
    QJsonArray history() const { return m_history; }

signals:
    void requestStarted();
    void requestSent();
    void headersReceived();
    void modelsFetched(const QString& providerId, const QStringList& models);
    void modelsFetchFailed(const QString& providerId, const QString& reason);
    void modelUnavailableDetected(const QString& providerId, const QString& badModel, const QString& detail);
    void thinkingDeltaReceived();
    void deltaReceived(const QString& deltaText);
    void clauseReady(const QString& clause, const QString& detectedEmotion);
    void responseFinished(const QString& fullText);
    void errorOccurred(const QString& message);

private:
    void fetchOllamaNativeTags(const QString& providerId, const QString& baseUrl);
    void consumeEvents(const QByteArray& bytes, bool final);
    QString visibleContent(const QString& content, bool& thinking);
    static QString normalizeBaseUrl(QString url, const QString& providerId = {});
    static QString ollamaNativeTagsUrl(QString url);
    static bool isLocalEndpoint(const QString& providerId, const QString& baseUrl);
    static QStringList parseModelIds(const QByteArray& body);

    QNetworkAccessManager m_nam;
    QNetworkReply* m_reply = nullptr;
    QNetworkReply* m_modelsReply = nullptr;
    QString m_sessionId;
    QJsonArray m_history;
    QByteArray m_sseBuffer;
    QString m_tagFragment;
    QStringList m_hiddenTags;
    QString m_channelHeader;
    bool m_inHeader = false;
    bool m_hiddenChannel = false;
    bool m_streamEnded = false;
    bool m_firstOverdue = false;
    QString m_fullAssistantText;
    DialogueSpeech m_speech;
    QTimer m_firstDeadline;
};

} // namespace monetvoice

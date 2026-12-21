#pragma once

#include <QJsonArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace monetvoice {

struct ChatMessage {
    QString speaker;
    QString text;
    bool isUser = false;
    bool fromMic = false;
    QString ts;
};

struct ChatSession {
    QString id;
    QString title;
    QString createdAt;
    QString updatedAt;
    QString providerId;
    QString model;
    QString characterKey;
    QVector<ChatMessage> messages;
};

struct CompanionProfile {
    bool enabled = false;
    bool allowRemote = false;
    QString nickname;
    QString style;
    QString notes;
};

struct StorageStats {
    int sessionCount = 0;
    int totalMessages = 0;
    qint64 sessionsBytes = 0;
    qint64 logsBytes = 0;
    int logFileCount = 0;
    qint64 audiobooksBytes = 0;
    int audiobookFileCount = 0;
};

class SessionStore {
public:
    static SessionStore& instance();

    QString sessionsDirPath() const { return m_sessionsDir; }
    QString audiobooksDirPath() const;

    QVector<ChatSession> listSessions() const;
    QVector<ChatSession> searchSessions(const QString& keyword) const;
    ChatSession loadSession(const QString& id) const;
    ChatSession createNewSession(const QString& providerId, const QString& model, const QString& charKey);

    bool saveSession(const ChatSession& session);
    CompanionProfile companion(const QString& voiceKey) const;
    bool saveCompanion(const QString& voiceKey, const CompanionProfile& profile) const;
    bool forgetCompanion(const QString& voiceKey) const;
    QString companionPrompt(const QString& voiceKey, const QString& endpoint) const;
    bool renameSession(const QString& id, const QString& newTitle);
    bool deleteSession(const QString& id);
    void clearAllSessions();

    bool exportSessionMarkdown(const ChatSession& session, const QString& filePath) const;
    bool exportSessionJson(const ChatSession& session, const QString& filePath) const;
    bool exportSessionText(const ChatSession& session, const QString& filePath) const;

    StorageStats computeStorageStats() const;
    void clearLogsOnly();

    bool exportNonSensitiveConfig(const QString& filePath) const;
    bool importNonSensitiveConfig(const QString& filePath) const;

    static QJsonArray toLlmHistory(const ChatSession& session, int maxMessages = 20);
    static QString formatByteSize(qint64 bytes);

private:
    SessionStore();
    QString sessionFilePath(const QString& id) const;
    static ChatSession fromJson(const QByteArray& raw);
    static QByteArray toJson(const ChatSession& session);

    QString m_sessionsDir;
};

} // namespace monetvoice

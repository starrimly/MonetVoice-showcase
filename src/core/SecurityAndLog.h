#pragma once

#include <QMutex>
#include <QObject>
#include <QString>

namespace monetvoice {

namespace SecurityUtils {

// Encrypt / decrypt sensitive strings (e.g., API Keys) using Windows DPAPI
// scoped to the current Windows user account. Never stores plaintext on disk.
QString encryptSecret(const QString& plainText);
QString decryptSecret(const QString& storedValue);

// Generate a cryptographically strong random session token (32 hex chars).
QString generateSessionToken();

// Redact API keys, Bearer tokens, and auth headers from any log text.
QString redactSecrets(const QString& input);

} // namespace SecurityUtils

class AppLogger : public QObject {
    Q_OBJECT
public:
    static AppLogger& instance();

    QString logDirPath() const;
    QString historyDirPath() const;
    QString currentLogFilePath() const;

    void log(const QString& level, const QString& category, const QString& message);
    void info(const QString& category, const QString& message);
    void perf(const QString& category, const QString& message);
    void warn(const QString& category, const QString& message);
    void error(const QString& category, const QString& message);

    // Appends a privacy-redacted chat exchange to local JSONL history
    void recordChatTurn(const QString& providerId, const QString& model,
                        const QString& role, const QString& text);
    void clearLocalRecords();

signals:
    void entryLogged(const QString& formattedLine);

private:
    AppLogger();
    void pruneOldLogs();

    mutable QMutex m_mutex;
    QString m_logDir;
    QString m_historyDir;
};

} // namespace monetvoice

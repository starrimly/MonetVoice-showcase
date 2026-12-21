#pragma once

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QTimer>

namespace monetvoice {

struct EngineHealth {
    bool online = false;
    bool ready = false;
    bool warmedUp = false;
    bool streamingAsr = false;
    bool keepWarm = false;
    QString gpuName;
    double vramUsedMb = 0.0;
    double vramTotalMb = 0.0;
    QString currentCharacter;
    double lastTtfaMs = 0.0;
    double lastRtf = 0.0;
};

class BackendManager : public QObject {
    Q_OBJECT
public:
    explicit BackendManager(QObject* parent = nullptr);
    ~BackendManager() override;

    void startOrAttach();
    static QString pythonPath();
    void setProsodyPath(const QString& path) { m_prosody = path; }
    void stopOwnedBackend();
    void restartBackend();
    QString baseUrl() const { return QStringLiteral("http://127.0.0.1:9890"); }
    QString sessionToken() const { return m_sessionToken; }
    const EngineHealth& health() const { return m_health; }

signals:
    void healthUpdated(const EngineHealth& health);
    void sessionTokenUpdated(const QString& token);
    void logLine(const QString& line);

private:
    void pollHealth();
    void spawnBackendProcess();

    QNetworkAccessManager m_nam;
    QProcess* m_proc = nullptr;
    QTimer m_pollTimer;
    EngineHealth m_health;
    QString m_sessionToken;
    QString m_prosody;
    bool m_spawnAttempted = false;
    int m_offlineCount = 0;
};

} // namespace monetvoice

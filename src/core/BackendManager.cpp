#include "core/BackendManager.h"
#include "core/SecurityAndLog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QTcpServer>

namespace monetvoice {

namespace {
constexpr const char* kGsvRoot = "C:/GPT-SoVITS-v2-240821";

QString tokenFilePath() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(dir);
    return dir + QStringLiteral("/engine.token");
}

QString readSavedToken() {
    QFile f(tokenFilePath());
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString::fromUtf8(f.readAll()).trimmed();
    }
    return QString();
}

void writeSavedToken(const QString& tok) {
    QFile f(tokenFilePath());
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        f.write(tok.toUtf8());
    }
}
} // namespace

BackendManager::BackendManager(QObject* parent)
    : QObject(parent), m_sessionToken(SecurityUtils::generateSessionToken()) {
    m_pollTimer.setInterval(1200);
    connect(&m_pollTimer, &QTimer::timeout, this, &BackendManager::pollHealth);
}

BackendManager::~BackendManager() {
    stopOwnedBackend();
}

void BackendManager::startOrAttach() {
    pollHealth();
    m_pollTimer.start();
}

void BackendManager::stopOwnedBackend() {
    m_pollTimer.stop();
    if (m_proc) {
        if (m_proc->state() != QProcess::NotRunning) {
            m_proc->terminate();
            if (!m_proc->waitForFinished(1800)) {
                m_proc->kill();
                m_proc->waitForFinished(800);
            }
        }
        m_proc->deleteLater();
        m_proc = nullptr;
    }
}

void BackendManager::restartBackend() {
    if (!m_proc && m_health.online) {
        emit logLine(QStringLiteral("当前连接的是外部语音引擎，请在其启动位置重启。"));
        return;
    }
    stopOwnedBackend();
    m_spawnAttempted = false;
    m_offlineCount = 0;
    m_sessionToken = SecurityUtils::generateSessionToken();
    emit sessionTokenUpdated(m_sessionToken);
    spawnBackendProcess();
    m_pollTimer.setInterval(1200);
    m_pollTimer.start();
}

void BackendManager::pollHealth() {
    QNetworkRequest req(QUrl(baseUrl() + QStringLiteral("/api/v1/health")));
    req.setTransferTimeout(1500);
    QNetworkReply* reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            m_health.online = false;
            m_health.ready = false;
            ++m_offlineCount;
            emit healthUpdated(m_health);
            if (!m_spawnAttempted && !m_proc) {
                QTcpServer portCheck;
                if (portCheck.listen(QHostAddress::LocalHost, 9890)) {
                    portCheck.close();
                    spawnBackendProcess();
                } else if (m_offlineCount == 1) {
                    emit logLine(QStringLiteral("本地端口 9890 已占用，等待语音引擎响应。"));
                }
            }
            return;
        }

        // A successful HTTP response alone does not establish ownership of a process.
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        const QJsonObject obj = doc.object();
        if (!m_proc) {
            const QString apiVer = obj.value(QStringLiteral("api_version")).toString();
            const QString existingTok = readSavedToken();
            if (apiVer != QStringLiteral("2.0") || existingTok.isEmpty()) {
                if (++m_offlineCount == 1) emit logLine(QStringLiteral("9890 已被占用，无法确认语音引擎版本或会话。请检查端口。"));
                m_health.online = m_health.ready = false;
                emit healthUpdated(m_health);
                return;
            }
            if (existingTok != m_sessionToken) {
                m_sessionToken = existingTok;
                emit sessionTokenUpdated(m_sessionToken);
            }
        }

        m_offlineCount = 0;
        const QJsonObject stats = obj.value(QStringLiteral("stats")).toObject();

        m_health.online = true;
        m_health.ready = (obj.value(QStringLiteral("status")).toString() == QStringLiteral("ready"));
        m_health.warmedUp = obj.value(QStringLiteral("warmed_up")).toBool();
        m_health.streamingAsr = obj.value("asr_mode").toString() == "streaming";
        m_health.keepWarm = obj.value(QStringLiteral("keep_warm")).toBool();
        m_health.gpuName = obj.value(QStringLiteral("gpu_name")).toString();
        m_health.vramUsedMb = obj.value(QStringLiteral("vram_used_mb")).toDouble();
        m_health.vramTotalMb = obj.value(QStringLiteral("vram_total_mb")).toDouble();
        m_health.currentCharacter = obj.value(QStringLiteral("current_character")).toString();
        m_health.lastTtfaMs = stats.value(QStringLiteral("last_ttfa_ms")).toDouble();
        m_health.lastRtf = stats.value(QStringLiteral("last_rtf")).toDouble();

        // Slow down health polling once warmed up to save CPU
        if (m_health.ready && m_health.warmedUp && m_pollTimer.interval() < 4000) {
            m_pollTimer.setInterval(4000);
        }
        emit healthUpdated(m_health);
    });
}

QString BackendManager::pythonPath() {
    return QDir::cleanPath(qEnvironmentVariable("MONETVOICE_GSV_ROOT", QString::fromUtf8(kGsvRoot))) +
           QStringLiteral("/runtime/python.exe");
}

void BackendManager::spawnBackendProcess() {
    m_spawnAttempted = true;
    const QString root = QDir::cleanPath(qEnvironmentVariable("MONETVOICE_GSV_ROOT", QString::fromUtf8(kGsvRoot)));
    const auto pyExe = pythonPath();

    // Locate backend/realtime_tts_server.py: portable sibling -> dev parent -> fixed workspace path
    QString scriptPath = QCoreApplication::applicationDirPath() + QStringLiteral("/backend/realtime_tts_server.py");
    if (!QFileInfo::exists(scriptPath)) {
        scriptPath = QCoreApplication::applicationDirPath() + QStringLiteral("/../backend/realtime_tts_server.py");
    }
    if (!QFileInfo::exists(scriptPath)) {
        scriptPath = QStringLiteral("backend/realtime_tts_server.py");
    }

    if (!QFileInfo::exists(pyExe) || !QFileInfo::exists(scriptPath)) {
        emit logLine(QStringLiteral("未找到 GPT-SoVITS 运行时或后端脚本：%1").arg(scriptPath));
        return;
    }

    writeSavedToken(m_sessionToken);
    emit sessionTokenUpdated(m_sessionToken);
    m_proc = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (!m_prosody.isEmpty()) env.insert("MONETVOICE_PROSODY_PATH", m_prosody);
    env.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
    env.insert(QStringLiteral("TQDM_DISABLE"), QStringLiteral("1"));
    if (!env.contains(QStringLiteral("GPTSOVITS_KEEP_WARM")))
        env.insert(QStringLiteral("GPTSOVITS_KEEP_WARM"), QStringLiteral("1"));
    env.insert(QStringLiteral("PYTORCH_CUDA_ALLOC_CONF"), QStringLiteral("max_split_size_mb:128"));
    env.insert(QStringLiteral("MONETVOICE_GSV_ROOT"), root);
    env.insert(QStringLiteral("MONETVOICE_AUTH_TOKEN"), m_sessionToken);
    m_proc->setProcessEnvironment(env);
    m_proc->setWorkingDirectory(root);
    m_proc->setProcessChannelMode(QProcess::MergedChannels);

    connect(m_proc, &QProcess::readyReadStandardOutput, this, [this]() {
        if (!m_proc) return;
        // The upstream TTS console includes verbatim input, reference text and
        // progress frames. Only forward service diagnostics to persistent logs.
        while (m_proc->canReadLine()) {
            const auto line = QString::fromUtf8(m_proc->readLine()).trimmed();
            if (line.startsWith("[MonetVoice]") || line.startsWith("[ASR]") ||
                line.startsWith("ERROR:") || line.startsWith("RuntimeError:") ||
                line.startsWith("ModuleNotFoundError:") || line.startsWith("ImportError:"))
                emit logLine(line.left(512));
        }
    });

    emit logLine(QStringLiteral("正在启动本机低延迟 GPT-SoVITS v2 实时流式引擎 (port 9890)..."));
    m_proc->start(pyExe, {QStringLiteral("-u"), scriptPath, QStringLiteral("--host"), QStringLiteral("127.0.0.1"),
                          QStringLiteral("--port"), QStringLiteral("9890")});
}

} // namespace monetvoice

#include "core/SecurityAndLog.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace monetvoice {

namespace SecurityUtils {

namespace {
QMutex g_dpapiCacheMutex;
QHash<QString, QString> g_dpapiEncCache; // plaintext -> "dpapi:..."
} // namespace

QString encryptSecret(const QString& plainText) {
    if (plainText.isEmpty()) return QString();
    {
        QMutexLocker lock(&g_dpapiCacheMutex);
        const auto it = g_dpapiEncCache.constFind(plainText);
        if (it != g_dpapiEncCache.constEnd()) {
            return it.value();
        }
    }
#ifdef Q_OS_WIN
    const QByteArray utf8 = plainText.toUtf8();
    DATA_BLOB inBlob;
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(utf8.constData()));
    inBlob.cbData = static_cast<DWORD>(utf8.size());
    DATA_BLOB outBlob{};
    if (CryptProtectData(&inBlob, L"MonetVoiceApiKey", nullptr, nullptr, nullptr,
                         CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        const QByteArray cipher(reinterpret_cast<const char*>(outBlob.pbData), static_cast<int>(outBlob.cbData));
        LocalFree(outBlob.pbData);
        const QString encoded = QStringLiteral("dpapi:") + QString::fromLatin1(cipher.toBase64());
        QMutexLocker lock(&g_dpapiCacheMutex);
        g_dpapiEncCache.insert(plainText, encoded);
        return encoded;
    }
#endif
    return plainText;
}

QString decryptSecret(const QString& storedValue) {
    if (storedValue.isEmpty()) return QString();
    if (!storedValue.startsWith(QStringLiteral("dpapi:"))) {
        // Backward compatibility for any legacy plaintext value (re-encrypted on next save)
        return storedValue;
    }
#ifdef Q_OS_WIN
    const QByteArray cipher = QByteArray::fromBase64(storedValue.mid(6).toLatin1());
    if (cipher.isEmpty()) return QString();
    DATA_BLOB inBlob;
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(cipher.constData()));
    inBlob.cbData = static_cast<DWORD>(cipher.size());
    DATA_BLOB outBlob{};
    if (CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        const QString plain = QString::fromUtf8(reinterpret_cast<const char*>(outBlob.pbData),
                                                static_cast<int>(outBlob.cbData));
        SecureZeroMemory(outBlob.pbData, outBlob.cbData);
        LocalFree(outBlob.pbData);
        if (!plain.isEmpty()) {
            QMutexLocker lock(&g_dpapiCacheMutex);
            g_dpapiEncCache.insert(plain, storedValue);
        }
        return plain;
    }
#endif
    return QString();
}

QString generateSessionToken() {
    QByteArray raw(16, Qt::Uninitialized);
    for (int i = 0; i < 4; ++i) {
        const quint32 v = QRandomGenerator::system()->generate();
        raw[i * 4 + 0] = static_cast<char>((v >> 24) & 0xFF);
        raw[i * 4 + 1] = static_cast<char>((v >> 16) & 0xFF);
        raw[i * 4 + 2] = static_cast<char>((v >> 8) & 0xFF);
        raw[i * 4 + 3] = static_cast<char>(v & 0xFF);
    }
    return QString::fromLatin1(raw.toHex());
}

QString redactSecrets(const QString& input) {
    QString s = input;
    static const QRegularExpression kBearer(QStringLiteral("(Bearer\\s+)[A-Za-z0-9._\\-]{8,}"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kSk(QStringLiteral("\\b(sk|oc_sk|cg|ds|pk)[_-][A-Za-z0-9._\\-]{10,}"));
    static const QRegularExpression kKeyParam(QStringLiteral("((?:api[_-]?key|token|authorization)\\s*[:=]\\s*\"?)[^\\s\",;]{8,}"),
                                              QRegularExpression::CaseInsensitiveOption);
    s.replace(kBearer, QStringLiteral("\\1[REDACTED]"));
    s.replace(kSk, QStringLiteral("[REDACTED_KEY]"));
    s.replace(kKeyParam, QStringLiteral("\\1[REDACTED]"));
    return s;
}

} // namespace SecurityUtils

AppLogger& AppLogger::instance() {
    static AppLogger logger;
    return logger;
}

AppLogger::AppLogger() {
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    m_logDir = appData + QStringLiteral("/logs");
    m_historyDir = appData + QStringLiteral("/history");
    QDir().mkpath(m_logDir);
    QDir().mkpath(m_historyDir);
    pruneOldLogs();
}

QString AppLogger::logDirPath() const { return m_logDir; }
QString AppLogger::historyDirPath() const { return m_historyDir; }

QString AppLogger::currentLogFilePath() const {
    return m_logDir + QStringLiteral("/monetvoice-") + QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")) +
           QStringLiteral(".log");
}

void AppLogger::log(const QString& level, const QString& category, const QString& message) {
    const QString safeMsg = SecurityUtils::redactSecrets(message).trimmed();
    if (safeMsg.isEmpty()) return;
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    const QString line = QStringLiteral("[%1][%2][%3] %4").arg(ts, level, category, safeMsg);

    {
        QMutexLocker lk(&m_mutex);
        QFile f(currentLogFilePath());
        if (f.open(QIODevice::Append | QIODevice::Text)) {
            QTextStream out(&f);
            out.setEncoding(QStringConverter::Utf8);
            out << line << "\n";
        }
    }
    emit entryLogged(line);
}

void AppLogger::info(const QString& c, const QString& m) { log(QStringLiteral("INFO"), c, m); }
void AppLogger::perf(const QString& c, const QString& m) { log(QStringLiteral("PERF"), c, m); }
void AppLogger::warn(const QString& c, const QString& m) { log(QStringLiteral("WARN"), c, m); }
void AppLogger::error(const QString& c, const QString& m) { log(QStringLiteral("ERR"), c, m); }

void AppLogger::recordChatTurn(const QString& providerId, const QString& model,
                               const QString& role, const QString& text) {
    QJsonObject obj;
    obj[QStringLiteral("ts")] = QDateTime::currentDateTime().toString(Qt::ISODate);
    obj[QStringLiteral("provider")] = providerId;
    obj[QStringLiteral("model")] = model;
    obj[QStringLiteral("role")] = role;
    obj[QStringLiteral("text")] = SecurityUtils::redactSecrets(text);

    QMutexLocker lk(&m_mutex);
    const QString path = m_historyDir + QStringLiteral("/chat-") +
                         QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")) + QStringLiteral(".jsonl");
    QFile f(path);
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.write("\n");
    }
}

void AppLogger::clearLocalRecords() {
    QMutexLocker lk(&m_mutex);
    for (const QString& dirPath : {m_logDir, m_historyDir}) {
        QDir dir(dirPath);
        for (const QFileInfo& fi : dir.entryInfoList(QDir::Files)) {
            QFile::remove(fi.absoluteFilePath());
        }
    }
}

void AppLogger::pruneOldLogs() {
    const QDate cutoff = QDate::currentDate().addDays(-14);
    for (const QString& dirPath : {m_logDir, m_historyDir}) {
        QDir dir(dirPath);
        for (const QFileInfo& fi : dir.entryInfoList(QDir::Files)) {
            if (fi.lastModified().date() < cutoff) {
                QFile::remove(fi.absoluteFilePath());
            }
        }
    }
}

} // namespace monetvoice

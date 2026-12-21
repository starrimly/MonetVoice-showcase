#include "core/SessionStore.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>

using namespace monetvoice;

#define CHECK(test) do { if (!(test)) { qCritical() << "Failed at line" << __LINE__ << #test; return 1; } } while (0)

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("MonetVoiceTest"));
    QCoreApplication::setApplicationName(QUuid::createUuid().toString(QUuid::Id128));
    const auto root = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    CHECK(!root.isEmpty() && !QDir(root).exists());
    QTemporaryDir temp;
    CHECK(temp.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
    auto& store = SessionStore::instance();
    const QString id = QStringLiteral("sapi:tone/voiceA");
    const QString local = QStringLiteral("http://127.0.0.1:11222/v1");
    const QString cloud = QStringLiteral("https://example.invalid/v1");
    const QString marker = QStringLiteral("p4-check-夜间读书");
    CHECK(store.companionPrompt(id, local).isEmpty());
    CompanionProfile p{true, false, QStringLiteral("小宁"), QStringLiteral("先倾听"), marker};
    CHECK(store.saveCompanion(id, p));
    CHECK(store.companion(id).nickname == p.nickname);
    CHECK(store.companionPrompt(id, local).contains(marker));
    CHECK(store.companionPrompt(id, QStringLiteral("http://[::1]:8080")).contains(marker));
    CHECK(store.companionPrompt(id, QStringLiteral("http://localhost:11434/v1")).contains(marker));
    CHECK(store.companionPrompt(id, QStringLiteral("http://localhost.example.com")).isEmpty());
    CHECK(store.companionPrompt(id, QStringLiteral("http://localhost@example.com")).isEmpty());
    CHECK(store.companionPrompt(id, QStringLiteral("file:///etc/config")).isEmpty());
    CHECK(store.companionPrompt(id, cloud).isEmpty());
    CHECK(store.companionPrompt("voiceB", local).isEmpty());
    QDir memory(root + "/companion");
    const auto paths = memory.entryList(QDir::Files);
    CHECK(paths.size() == 1);
    QFile saved(memory.filePath(paths.first()));
    CHECK(saved.open(QIODevice::ReadOnly));
    const auto data = saved.readAll();
    saved.close();
#ifdef Q_OS_WIN
    CHECK(data.startsWith("dpapi:") && !data.contains(marker.toUtf8()));
#endif
    p.allowRemote = true;
    CHECK(store.saveCompanion(id, p));
    CHECK(store.companionPrompt(id, cloud).contains(marker));
    p.enabled = false;
    CHECK(store.saveCompanion(id, p));
    CHECK(store.companionPrompt(id, local).isEmpty());
    p.notes = QString(1801, QLatin1Char('x'));
    CHECK(!store.saveCompanion(id, p));
    CHECK(store.companion(id).notes == marker);

    auto session = store.createNewSession("local", "example", id);
    CHECK(store.saveSession(session));
    CHECK(store.loadSession(session.id).characterKey == id);
    store.clearAllSessions();
    CHECK(store.listSessions().isEmpty() && store.companion(id).notes == marker);
    CHECK(store.forgetCompanion(id));
    CHECK(!store.companion(id).enabled && store.companion(id).notes.isEmpty());
    CHECK(memory.entryList(QDir::Files).isEmpty());
    CHECK(QDir(root).rmdir("sessions"));
    CHECK(QDir(root).rmdir("companion"));
    CHECK(QDir().rmdir(root));
    qInfo() << "Companion memory isolation, endpoint permissions, deletion and Windows encryption passed";
    return 0;
}

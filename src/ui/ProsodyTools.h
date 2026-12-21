#pragma once
#include <QFrame>
#include <QProcess>

class QLabel;
namespace monetvoice {
class BackendManager;
class ProsodyTools final : public QFrame {
public:
    explicit ProsodyTools(BackendManager* backend, QWidget* parent);
    void selectProfile(const QString& path);
    QString selectedProfile() const { return m_selected; }
private:
    void run(const QString& manifest, const QString& output);
    BackendManager* m_backend;
    QString m_selected;
    QLabel* m_status;
    QLabel* m_path;
    QProcess m_worker;
};
} // namespace monetvoice

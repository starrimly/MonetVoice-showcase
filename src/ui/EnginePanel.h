#pragma once
#include <QFrame>
#include <QJsonArray>
#include <QNetworkAccessManager>

class QComboBox;
class QLabel;
class QTableWidget;

namespace monetvoice {
class BackendManager;
class EnginePanel final : public QFrame {
public:
    explicit EnginePanel(BackendManager* backend, QWidget* parent);
    void setConversationModel(const QString& provider, const QString& model);
protected:
    void showEvent(QShowEvent* event) override;
private:
    void refresh();
    void showStatus(const QJsonObject& data);
    void showRows();
    void exportRecords();
    BackendManager* m_backend;
    QNetworkAccessManager m_net;
    int m_pending = 0;
    QLabel *m_llm, *m_heading, *m_runtime, *m_stats, *m_jobs, *m_info;
    QComboBox* m_source;
    QTableWidget* m_table;
    QJsonArray m_recent, m_plugins, m_data;
};
} // namespace monetvoice

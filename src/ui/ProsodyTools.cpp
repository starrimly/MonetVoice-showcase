#include "ui/ProsodyTools.h"
#include "core/BackendManager.h"
#include "theme/MaterialWidgets.h"
#include "theme/ThemeManager.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QVBoxLayout>

namespace monetvoice {
ProsodyTools::ProsodyTools(BackendManager* backend, QWidget* parent) : QFrame(parent), m_backend(backend) {
    setObjectName("MdCard");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(22, 14, 22, 14);
    auto* row = new QHBoxLayout;
    auto* title = new QLabel(QStringLiteral("多语言情绪韵律训练"), this);
    title->setFont(ThemeManager::uiFont(13, QFont::DemiBold));
    row->addWidget(title, 1);
    auto* train = new MdButton(QStringLiteral("训练与验证"), MdButton::Variant::Tonal, icons::Id::Sparkles, this);
    auto* load = new MdButton(QStringLiteral("选择配置"), MdButton::Variant::Outlined, icons::Id::Folder, this);
    auto* reset = new MdButton(QStringLiteral("恢复默认"), MdButton::Variant::Outlined, icons::Id::Refresh, this);
    for (auto* button : {train, load, reset}) row->addWidget(button);
    layout->addLayout(row);
    m_path = new QLabel(this);
    m_status = new QLabel(QStringLiteral("选择已授权录音的 JSONL 清单。每种语言至少两条自然录音和两条目标情绪录音，可另留验证集。训练语速与停顿，保留原有权重。"), this);
    for (auto* label : {m_path, m_status}) {
        label->setWordWrap(true);
        label->setTextFormat(Qt::PlainText);
        label->setProperty("muted", true);
        layout->addWidget(label);
    }
    connect(train, &QPushButton::clicked, this, [this] {
        const auto file = QFileDialog::getOpenFileName(this, QStringLiteral("选择录音标注清单"), {}, "JSON Lines (*.jsonl)");
        if (file.isEmpty()) return;
        const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("保存为新的韵律配置"),
            QFileInfo(file).dir().filePath("prosody-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".json"),
            "JSON (*.json)");
        if (path.isEmpty()) return;
        if (QFileInfo::exists(path)) {
            m_status->setText(QStringLiteral("已保留原配置，请换一个新文件名。"));
            return;
        }
        run(file, path);
    });
    connect(load, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("验证并选择韵律配置"), {}, "JSON (*.json)");
        if (!path.isEmpty()) run({}, path);
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        selectProfile({});
        m_status->setText(QStringLiteral("下次启动引擎时使用默认配置。原训练文件仍保留。"));
    });
    connect(&m_worker, &QProcess::stateChanged, this, [=](QProcess::ProcessState state) {
        for (auto* button : {train, load, reset}) button->setEnabled(state == QProcess::NotRunning);
    });
    connect(&m_worker, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) m_status->setText(QStringLiteral("未找到本地 Python 运行时，请检查 GPT-SoVITS 目录。"));
    });
    connect(&m_worker, &QProcess::finished, this, [this](int code, QProcess::ExitStatus state) {
        const auto result = QJsonDocument::fromJson(m_worker.readAllStandardOutput()).object();
        if (code || state != QProcess::NormalExit || result["profiles"].toObject().isEmpty()) {
            m_status->setText(QStringLiteral("未切换配置。%1").arg(QString::fromUtf8(m_worker.readAllStandardError()).trimmed().section('\n', -1).left(160)));
            return;
        }
        const auto profiles = result["profiles"].toObject();
        QStringList parts;
        for (const auto& lang : profiles.keys()) {
            const auto emotions = profiles.value(lang).toObject();
            for (const auto& emotion : emotions.keys()) {
                const auto values = emotions[emotion].toObject();
                parts << QStringLiteral("%1 %2 ×%3").arg(lang, emotion == "default" ? QStringLiteral("自然") : emotion)
                    .arg(values["speed_factor"].toDouble(), 0, 'f', 2);
            }
        }
        auto msg = parts.join(QStringLiteral("    "));
        if (result["validation_count"].toInt())
            msg += QStringLiteral("\n验证样本 %1 条，语速倍率平均绝对误差 %2")
                .arg(result["validation_count"].toInt()).arg(result["validation_rate_mae"].toDouble(), 0, 'f', 3);
        m_status->setText(msg);
        if (QMessageBox::question(this, QStringLiteral("应用韵律配置"),
                msg + QStringLiteral("\n下次启动本地引擎时使用这份配置？可在系统设置的运行日志页重启引擎。")) == QMessageBox::Yes)
            selectProfile(m_worker.property("output").toString());
    });
}

void ProsodyTools::selectProfile(const QString& path) {
    m_selected = path;
    m_backend->setProsodyPath(path);
    m_path->setText(path.isEmpty() ? QStringLiteral("下次启动    默认配置") :
                    QStringLiteral("下次启动    %1").arg(QDir::toNativeSeparators(path)));
}

void ProsodyTools::run(const QString& manifest, const QString& output) {
    QDir app(QCoreApplication::applicationDirPath());
    auto script = app.filePath("scripts/provider_train.py");
    if (!QFileInfo::exists(script)) script = app.filePath("../scripts/provider_train.py");
    if (!QFileInfo::exists(script)) {
        m_status->setText(QStringLiteral("缺少 scripts/provider_train.py，请重新打包。"));
        return;
    }
    QStringList args{script};
    if (manifest.isEmpty()) args << "--check" << output;
    else args << manifest << "--output" << output;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("PYTHONUTF8", "1");
    m_worker.setProcessEnvironment(env);
    m_worker.setProperty("output", output);
    m_worker.setWorkingDirectory(QFileInfo(script).absolutePath());
    m_worker.start(BackendManager::pythonPath(), args);
    m_status->setText(QStringLiteral("正在本机分析与校验…"));
}
} // namespace monetvoice

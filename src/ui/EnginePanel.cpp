#include "ui/EnginePanel.h"
#include "core/BackendManager.h"
#include "core/SecurityAndLog.h"
#include "theme/MaterialWidgets.h"
#include "theme/ThemeManager.h"
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkReply>
#include <QSaveFile>
#include <QTableWidget>
#include <QVBoxLayout>

namespace monetvoice {
namespace {
QString str(const QJsonObject& row, const QString& key) {
    const auto value = row[key].toVariant().toString();
    return value.isEmpty() ? QStringLiteral("—") : value;
}

QJsonArray turnHistory() {
    QJsonArray result;
    const QDir logs(AppLogger::instance().logDirPath());
    for (const auto& name : logs.entryList({"turns-*.jsonl"}, QDir::Files, QDir::Name | QDir::Reversed)) {
        QFile file(logs.filePath(name));
        if (!file.open(QIODevice::ReadOnly)) continue;
        if (file.size() > 256 * 1024) file.seek(file.size() - 256 * 1024);
        const auto lines = file.readAll().split('\n');
        for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
            const auto row = QJsonDocument::fromJson(*it).object();
            if (row.contains("turn_id")) result.append(row);
            if (result.size() >= 200) return result;
        }
    }
    return result;
}
}

EnginePanel::EnginePanel(BackendManager* backend, QWidget* parent) : QFrame(parent), m_backend(backend) {
    setObjectName("MdCard");
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(20, 16, 20, 16);
    v->setSpacing(10);
    auto label = [this](int size = 12) {
        auto* l = new QLabel(this);
        l->setTextFormat(Qt::PlainText);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        l->setWordWrap(true);
        l->setFont(ThemeManager::uiFont(size, size > 13 ? QFont::DemiBold : QFont::Normal));
        return l;
    };
    auto* bar = new QHBoxLayout;
    m_heading = label(16);
    m_heading->setText(QStringLiteral("等待本地语音服务启动…"));
    bar->addWidget(m_heading, 1);
    auto* reload = new MdButton(QStringLiteral("刷新"), MdButton::Variant::Tonal, icons::Id::Refresh, this);
    bar->addWidget(reload);
    connect(reload, &QPushButton::clicked, this, &EnginePanel::refresh);
    v->addLayout(bar);
    m_llm = label();
    m_llm->setProperty("muted", true);
    v->addWidget(m_llm);
    m_runtime = label();
    m_stats = label(13);
    m_jobs = label();
    for (auto* l : {m_runtime, m_stats, m_jobs}) v->addWidget(l);
    m_jobs->setProperty("muted", true);
    auto* controls = new QHBoxLayout;
    m_source = new QComboBox(this);
    m_source->addItems({QStringLiteral("合成请求"), QStringLiteral("对话延迟"), QStringLiteral("引擎插件")});
    controls->addWidget(m_source);
    m_info = label(11);
    m_info->setProperty("muted", true);
    controls->addWidget(m_info, 1);
    auto* save = new MdButton(QStringLiteral("导出记录"), MdButton::Variant::Outlined, icons::Id::Save, this);
    controls->addWidget(save);
    connect(save, &QPushButton::clicked, this, &EnginePanel::exportRecords);
    v->addLayout(controls);
    m_table = new QTableWidget(this);
    m_table->setMinimumHeight(164);
    m_table->horizontalHeader()->setMinimumSectionSize(46);
    m_table->horizontalHeader()->setDefaultSectionSize(74);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_table->setShowGrid(false);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setFont(ThemeManager::uiFont(12));
    v->addWidget(m_table, 1);
    connect(m_source, &QComboBox::currentIndexChanged, this, &EnginePanel::showRows);
    connect(m_backend, &BackendManager::healthUpdated, this, [this] {
        if (isVisible()) refresh();
    });
    showRows();
}

void EnginePanel::setConversationModel(const QString& provider, const QString& model) {
    m_llm->setText(QStringLiteral("对话模型配置    %1    ·    %2").arg(provider, model.isEmpty() ? QStringLiteral("待选择") : model));
}

void EnginePanel::showEvent(QShowEvent* event) {
    QFrame::showEvent(event);
    showRows();
    refresh();
}

void EnginePanel::refresh() {
    if (m_pending) return;
    for (const auto& path : {QString("diagnostics"), QString("integrations/stats")}) {
        QNetworkRequest req(QUrl(m_backend->baseUrl() + "/api/v1/" + path));
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setRawHeader("X-Monet-Token", m_backend->sessionToken().toUtf8());
        req.setTransferTimeout(3500);
        ++m_pending;
        auto* reply = m_net.get(req);
        connect(reply, &QNetworkReply::finished, this, [this, reply, path] {
            --m_pending;
            reply->deleteLater();
            auto obj = QJsonDocument::fromJson(reply->readAll()).object();
            const bool ok = reply->error() == QNetworkReply::NoError && !obj.isEmpty();
            if (path == "diagnostics") {
                if (ok) showStatus(obj);
                else {
                    m_heading->setText(QStringLiteral("诊断暂不可用 · %1").arg(reply->errorString()));
                    m_runtime->setText(QStringLiteral("请检查本地服务、版本与会话令牌。可在「运行日志」中重启本地引擎。"));
                    m_stats->clear();
                    m_plugins = m_recent = QJsonArray();
                    showRows();
                }
            } else {
                m_jobs->setText(ok ? QStringLiteral("外部应用    排队 %1    运行 %2    完成 %3    取消 %4    失败 %5     ·     有声书任务 %6")
                    .arg(str(obj,"queued"), str(obj,"running"), str(obj,"completed"), str(obj,"cancelled"), str(obj,"failed"))
                    .arg(obj["books"].toArray().size()) : QStringLiteral("外部协作服务暂不可用"));
            }
        });
    }
}

void EnginePanel::showStatus(const QJsonObject& d) {
    const auto v = d["versions"].toObject();
    const auto s = d["stats"].toObject();
    m_heading->setText(QStringLiteral("%1 %2    ·    %3    ·    %4")
        .arg(str(d,"provider_name"), str(d,"provider_version"), str(d,"current_character"),
             d["warmed_up"].toBool() ? QStringLiteral("已就绪") : QStringLiteral("预热中")));
    const auto mode = d["asr_mode"].toString();
    QStringList lines;
    const auto accel = d["acceleration"].toObject();
    const auto startup = d["startup_ms"].toObject();
    const QMap<QString,QString> batchStates{{"deferred","按需加载"},{"loading","载入中"},{"ready","已加载"},
                                           {"missing","未安装"},{"error","加载失败"}};
    const QString idle = d["keep_warm_mode"] == "adaptive"
        ? (d["keep_warm"].toBool() ? QStringLiteral("空闲 %1 秒后暂停保活").arg(str(d,"keep_warm_idle_sec"))
                                  : QStringLiteral("已暂停保活"))
        : d["keep_warm"].toBool() ? QStringLiteral("持续保活") : QStringLiteral("保活关闭");
    if (!startup.isEmpty()) {
        const auto seconds = [&](const char* key) { return QString::number(startup[key].toDouble()/1000., 'f', 2); };
        lines << QStringLiteral("启动    模型就绪 %1 s    ·    预热完成 %2 s    ·    GPU %3    ·    预加载录音 %4")
            .arg(seconds("ready"), seconds("total"), idle, str(s,"references_prepared"));
        if (!d["warmup_error"].toString().isEmpty()) lines << "预热异常    " + d["warmup_error"].toString();
    }
    const auto method = accel["mode"] == "cuda_graph" ? QStringLiteral("CUDA Graph · %1 步").arg(str(accel,"steps"))
        : (accel["mode"] == "pending" ? QStringLiteral("预热中") : QStringLiteral("常规推理"));
    lines << QStringLiteral("模型    %1    ·    %2    ·    显存 %3 / %4 MB")
        .arg(str(d,"model_name"), str(d,"gpu_name"), str(d,"vram_used_mb"), str(d,"vram_total_mb"));
    auto frontend = str(d,"mandarin_frontend");
    if (frontend == "pypinyin") frontend += " " + str(v,"pypinyin");
    lines << QStringLiteral("GPT-SoVITS    %1    ·    驻留角色 %2 / %3    ·    普通话 %4    %5")
        .arg(method, str(d, "resident_gsv_character"), str(d, "resident_sovits_version"),
             frontend, accel["error"].toString());
    lines << QStringLiteral("识别    %1    %2    ·    部分结果 %3 ms    最终块 %4 ms    ·    已完成 %5 句")
        .arg(mode == "streaming" ? "Zipformer 流式" : (mode == "loading" ? "载入中" : "FunASR 整句"),
             str(d,"asr_model"), str(d,"asr_partial_ms"), str(d,"asr_final_ms"), str(d,"asr_finals"));
    if (!d["asr_error"].toString().isEmpty()) lines << d["asr_error"].toString();
    lines << QStringLiteral("客户端 %1  /  Qt %2    ·    后端 %3  /  API %4    ·    Python %5  /  FastAPI %6  /  Torch %7  /  CUDA %8")
        .arg(QCoreApplication::applicationVersion(), qVersion(), str(d,"backend_version"), str(d,"api_version"),
             str(v,"python"), str(v,"fastapi"), str(v,"torch"), str(v,"cuda"));
    lines << QStringLiteral("FunASR %1    ·    ONNX Runtime %2    ·    sherpa-onnx %3  /  ORT %4    ·    韵律配置 %5")
        .arg(str(v,"funasr") + " " + batchStates.value(str(d,"funasr_state")), str(v,"onnxruntime"), str(v,"sherpa_onnx"), str(v,"sherpa_ort"),
             d["prosody_languages"].toArray().isEmpty() ? QStringLiteral("内置") : d["prosody_languages"].toVariant().toStringList().join(", "));
    if (!d["prosody_error"].toString().isEmpty()) lines << d["prosody_error"].toString();
    m_runtime->setMinimumHeight(m_runtime->fontMetrics().lineSpacing() * lines.size() + 6);
    m_stats->setMinimumHeight(m_stats->fontMetrics().lineSpacing() * 2 + 4);
    m_runtime->setTextFormat(Qt::RichText);
    m_runtime->setText(QStringLiteral("<div style='line-height:128%'>%1</div>")
        .arg(lines.join('\n').toHtmlEscaped().replace("\n", "<br>")));
    m_runtime->setMinimumHeight(qMax(m_runtime->minimumHeight(), m_runtime->heightForWidth(width() - 52)));
    m_stats->setText(QStringLiteral("本次启动    请求 %1    完成 %2    取消 %3    失败 %4    回退 %5    排队 %6    ·    参考缓存命中 %7 / %8\n")
        .arg(str(s,"total_requests"), str(s,"completed"), str(s,"cancelled"), str(s,"errors"), str(s,"fallbacks"),
             str(s,"waiting"), str(s,"prompt_hits")).arg(s["prompt_hits"].toInt() + s["prompt_misses"].toInt()) +
        QStringLiteral("首包 P50 / P95    %1 / %2 ms    ·    最近 RTF %3    排队 %4 ms    推理 %5 ms    取消 %6 ms")
        .arg(str(s,"ttfa_p50_ms"), str(s,"ttfa_p95_ms"), str(s,"last_rtf"), str(s,"last_queue_ms"),
             str(s,"last_infer_ms"), str(s,"last_cancel_ms")));
    m_recent = d["recent"].toArray();
    m_plugins = d["providers"].toArray();
    showRows();
}

void EnginePanel::showRows() {
    const int source = m_source->currentIndex();
    QStringList fields, labels;
    if (source == 0) {
        m_info->setText(QStringLiteral("最近 200 次请求，耗时单位为毫秒。RTF 小于 1 表示合成快于播放。"));
        fields = {"time","provider","character","emotion","status","ttfa_ms","queue_ms","infer_ms","cancel_ms","switch_ms","rtf","language","fallback","error","turn_id","request_id"};
        labels = {"时间","引擎","角色","情绪","状态","首包","排队","推理","取消","切换","RTF","语言","回退","错误","对话 ID","请求 ID"};
        m_data = m_recent;
    } else if (source == 1) {
        m_info->setText(QStringLiteral("毫秒。首播指设备首写。模型首字从发起请求起算，包含发送、等响应头和等正文。"));
        fields = {"time","input","voice","status","voice_to_playback_ms","llm_first_ms","clause_audio_ms","underruns","underrun_ms",
                  "asr_ms","llm_setup_ms","llm_wait_ms","llm_body_ms","first_token_ms","first_clause_ms","first_audio_ms","playback_ms",
                  "audio_write_ms","silence_ms","partial_ms","first_emotion","cpu_pct","merged_clauses","prefetch_ms","turn_id"};
        labels = {"时间","识别","角色","状态","停说至首播","模型首字","首句到音频","断流次数","断流时长",
                  "识别完成","请求发送","等响应头","等正文","判停到首字","首句","首包","首播",
                  "音频到首播","判停等待","首字幕","情绪","CPU %","合并短句","预取上限","对话 ID"};
        m_data = turnHistory();
    } else {
        m_info->setText(QStringLiteral("可用状态由后端检测。在线引擎需联网才能朗读。"));
        fields = {"name","version","available","online","languages","count","features","reason"};
        labels = {"引擎","版本","可用","联网","语言","音色数","能力","说明"};
        m_data = m_plugins;
    }
    const QMap<QString,QString> translations{{"interrupted","打断"},{"completed","完成"},{"cancelled","取消"},
        {"error","错误"},{"llm_error","对话失败"},{"output_error","播放失败"},{"streaming","流式"},{"batch","整句"},{"fallback","回退"},{"text","文字"}};
    const auto fingerprint = QJsonDocument(m_data).toJson(QJsonDocument::Compact);
    if (m_table->property("lastData").toByteArray() == fingerprint && m_table->columnCount() == fields.size()) return;
    m_table->setProperty("lastData", fingerprint);
    m_table->setUpdatesEnabled(false);
    m_table->setColumnCount(fields.size());
    m_table->setHorizontalHeaderLabels(labels);
    m_table->clearSpans();
    m_table->setRowCount(qMax<qsizetype>(1, m_data.size()));
    if (m_data.isEmpty()) {
        const auto text = source == 0 ? QStringLiteral("在语音台朗读一段文字后，这里会显示每次合成的耗时。")
            : source == 1 ? QStringLiteral("完成一次带语音回复的对话后，这里会显示各阶段耗时。")
                          : QStringLiteral("等待后端返回插件信息…");
        auto* item = new QTableWidgetItem(text);
        item->setTextAlignment(Qt::AlignCenter);
        m_table->setItem(0, 0, item);
        m_table->setSpan(0, 0, 1, fields.size());
    }
    for (int r = 0; r < m_data.size(); ++r) {
        auto row = m_data.at(r).toObject();
        for (int c = 0; c < fields.size(); ++c) {
            const auto& key = fields[c];
            const auto val = row.value(key);
            QString value = str(row, key);
            if (val.isBool()) value = val.toBool() ? "是" : "否";
            if (val.isArray()) value = val.toVariant().toStringList().join(" / ");
            if (key == "count") value = QString::number(row["voices"].toArray().size());
            if (key == "time") value = value.mid(5, 14).replace("T"," ");
            if ((key == "emotion" || key == "first_emotion") && value == "default") value = QStringLiteral("自然");
            if (key == "input" || key == "status") value = translations.value(value,value);
            auto* item = new QTableWidgetItem(value);
            item->setToolTip(value);
            m_table->setItem(r, c, item);
        }
    }
    m_table->resizeColumnsToContents();
    for (int i = 0; i < fields.size(); ++i) m_table->setColumnWidth(i, qBound(54, m_table->columnWidth(i) + 10, 210));
    m_table->setUpdatesEnabled(true);
}

void EnginePanel::exportRecords() {
    const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出当前记录"),
        m_source->currentText() + "-" + QDate::currentDate().toString(Qt::ISODate) + ".json", "JSON (*.json)");
    if (path.isEmpty()) return;
    QSaveFile out(path);
    const auto bytes = QJsonDocument(m_data).toJson();
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit())
        QMessageBox::warning(this, QStringLiteral("导出失败"), out.errorString());
}
} // namespace monetvoice

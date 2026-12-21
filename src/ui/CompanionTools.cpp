#include "ui/CompanionTools.h"

#include "core/BackendManager.h"
#include "core/SessionStore.h"
#include "core/TtsStreamClient.h"
#include "theme/MaterialWidgets.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace monetvoice::CompanionTools {
namespace {

QString castPath(const QString& title) {
    const auto name = QCryptographicHash::hash(title.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) +
           QStringLiteral("/casts/") + QString::fromLatin1(name) + QStringLiteral(".json");
}

QDialogButtonBox* saveButtons(QDialog* dialog) {
    auto* box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, dialog);
    box->button(QDialogButtonBox::Save)->setText(QStringLiteral("保存"));
    box->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    QObject::connect(box, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    return box;
}

void editCast(QWidget* parent, QComboBox* voices, const QString& title, const QString& text) {
    if (title.isEmpty() || !voices->count()) {
        QMessageBox::information(parent, QStringLiteral("角色分配"), QStringLiteral("请先导入书籍并配置本地角色的默认录音。"));
        return;
    }
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("《%1》 · 角色分配").arg(title));
    dialog.resize(600, 440);
    auto* layout = new QVBoxLayout(&dialog);
    auto* hint = new QLabel(QStringLiteral("按书名保存，适用于全书。下方列出本章的候选人名，可手动增删。"
                                          "为人名选择音色后，支持「姓名：台词」和「姓名说道：“台词”」。"
                                          "没有分配的人名不保存。"), &dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* table = new QTableWidget(0, 2, &dialog);
    table->setHorizontalHeaderLabels({QStringLiteral("人物名"), QStringLiteral("角色音色")});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(table);
    auto append = [table, voices](const QString& name, const QString& key) {
        const int row = table->rowCount();
        table->insertRow(row);
        table->setItem(row, 0, new QTableWidgetItem(name));
        auto* box = new QComboBox(table);
        box->addItem(QStringLiteral("未分配"), QString());
        for (int i = 0; i < voices->count(); ++i) box->addItem(voices->itemText(i), voices->itemData(i));
        if (!key.isEmpty() && box->findData(key) < 0)
            box->addItem(QStringLiteral("缺失 · %1（请重新选择）").arg(key), key);
        if (!key.isEmpty()) box->setCurrentIndex(box->findData(key));
        table->setCellWidget(row, 1, box);
        table->setRowHeight(row, qMax(40, box->sizeHint().height() + 4));
    };
    const auto saved = cast(title);
    for (auto it = saved.constBegin(); it != saved.constEnd(); ++it) append(it.key(), it.value().toString());
    static const QRegularExpression names(
        QStringLiteral(R"((?:^|\n)[ \t]*([\p{L}\p{N}·_-]{1,16}?)(?:(?:笑|怒|轻声)?(?:说|问|答|喊|道)道?)?[：:])"),
        QRegularExpression::UseUnicodePropertiesOption);
    auto matches = names.globalMatch(text);
    auto seen = saved.keys();
    while (matches.hasNext() && seen.size() < 64) {
        const auto name = matches.next().captured(1);
        if (name == QStringLiteral("旁白") || seen.contains(name)) continue;
        seen.append(name);
        append(name, {});
    }
    auto* bar = saveButtons(&dialog);
    auto* add = bar->addButton(QStringLiteral("添加角色"), QDialogButtonBox::ActionRole);
    auto* remove = bar->addButton(QStringLiteral("移除选中行"), QDialogButtonBox::ActionRole);
    QObject::connect(add, &QPushButton::clicked, table, [table, append]() {
        append({}, {});
        table->setCurrentCell(table->rowCount() - 1, 0);
        table->editItem(table->currentItem());
    });
    QObject::connect(remove, &QPushButton::clicked, table, [table]() {
        for (int row = table->rowCount() - 1; row >= 0; --row)
            if (table->item(row, 0)->isSelected()) table->removeRow(row);
    });
    QObject::connect(bar, &QDialogButtonBox::accepted, &dialog, [&]() {
        QJsonObject result;
        for (int i = 0; i < table->rowCount(); ++i) {
            const auto key = qobject_cast<QComboBox*>(table->cellWidget(i, 1))->currentData().toString();
            if (key.isEmpty()) continue;
            const auto name = table->item(i, 0)->text().trimmed();
            if (name.isEmpty() || name.size() > 32 || name.contains(QLatin1Char(':')) ||
                name.contains(QStringLiteral("：")) || name == QStringLiteral("旁白") ||
                name == QStringLiteral("角色") || result.contains(name) || voices->findData(key) < 0) {
                QMessageBox::warning(&dialog, QStringLiteral("请检查第 %1 行").arg(i + 1),
                                     QStringLiteral("请选择有效音色。人名需唯一，最多 32 字，不能包含冒号或使用「旁白」「角色」。"));
                return;
            }
            result.insert(name, key);
        }
        QSaveFile file(castPath(title));
        const auto data = QJsonDocument(result).toJson(QJsonDocument::Compact);
        if (!QDir().mkpath(QFileInfo(file.fileName()).absolutePath()) || !file.open(QIODevice::WriteOnly) ||
            file.write(data) != data.size() || !file.commit()) {
            QMessageBox::warning(&dialog, QStringLiteral("保存失败"), QStringLiteral("请检查本地应用数据目录权限。"));
            return;
        }
        dialog.accept();
    });
    layout->addWidget(bar);
    dialog.exec();
}

using Result = std::function<void(const QJsonObject&, const QString&)>;

// One short-lived connection per operation, owned by the panel that displays its result.
QNetworkReply* request(QObject* owner, BackendManager* backend, const QString& path,
                       const QJsonObject& body, Result done, bool get = false) {
    auto* manager = new QNetworkAccessManager(owner);
    manager->setProxy(QNetworkProxy::NoProxy);
    QNetworkRequest req(QUrl(backend->baseUrl() + QStringLiteral("/api/v1/") + path));
    req.setTransferTimeout(12000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setRawHeader("X-Monet-Token", backend->sessionToken().toUtf8());
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    auto* reply = get ? manager->get(req) : manager->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QObject::connect(reply, &QNetworkReply::finished, owner, [manager, reply, done]() {
        manager->deleteLater();
        if (reply->error() == QNetworkReply::OperationCanceledError) return;
        const auto obj = QJsonDocument::fromJson(reply->readAll()).object();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString error;
        if (reply->error() != QNetworkReply::NoError || status < 200 || status >= 300 || obj.isEmpty())
            error = obj.value("detail").toString(QStringLiteral("后端请求失败 · %1").arg(reply->errorString()));
        done(obj, error);
    });
    return reply;
}

QJsonObject scriptBody(QComboBox* narrators, QComboBox* voices, const QString& title, const QString& text) {
    return {{"chapter_text", text}, {"narrator_voice", narrators->currentData().toString()},
            {"dialogue_voice", voices->currentData().toString()}, {"character_map", cast(title)}};
}

void showTable(QWidget* parent, const QString& title, const QStringList& labels,
               const QStringList& fields, const QJsonArray& records) {
    auto* dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title);
    dialog->resize(830, 510);
    auto* layout = new QVBoxLayout(dialog);
    auto* table = new QTableWidget(records.size(), fields.size(), dialog);
    table->setHorizontalHeaderLabels(labels);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setTextElideMode(Qt::ElideRight);
    for (int i = 0; i < records.size(); ++i) {
        const auto item = records.at(i).toObject();
        for (int j = 0; j < fields.size(); ++j) {
            const QString value = item.value(fields[j]).toVariant().toString();
            auto* cell = new QTableWidgetItem(value);
            cell->setToolTip(value.toHtmlEscaped());
            table->setItem(i, j, cell);
        }
    }
    for (int i = 0; i + 1 < fields.size(); ++i) {
        table->resizeColumnToContents(i);
        table->setColumnWidth(i, qBound(72, table->columnWidth(i), 200));
    }
    layout->addWidget(table);
    dialog->open();
}
} // namespace

QWidget* memoryButton(QWidget* parent, QComboBox* voices, QTextBrowser* transcript) {
    auto* button = new MdButton(QStringLiteral("陪伴记忆"), MdButton::Variant::Tonal, icons::Id::Sparkles, parent);
    button->setToolTip(QStringLiteral("编辑当前角色的称呼、说话风格与长期记忆"));
    QObject::connect(button, &QPushButton::clicked, button, [button, voices, transcript]() {
        const QString key = voices->currentData().toString();
        if (key.isEmpty()) {
            QMessageBox::information(button, QStringLiteral("陪伴记忆"), QStringLiteral("请先选择当前对话角色。"));
            return;
        }
        const QString selected = transcript ? transcript->textCursor().selectedText().trimmed() : QString();
        const auto profile = SessionStore::instance().companion(key);
        QDialog dialog(button);
        dialog.setWindowTitle(QStringLiteral("陪伴记忆 · %1").arg(voices->currentText()));
        dialog.resize(510, 470);
        auto* layout = new QVBoxLayout(&dialog);
        auto* enabled = new QCheckBox(QStringLiteral("在当前角色的对话中启用陪伴与记忆"), &dialog);
        auto* remote = new QCheckBox(QStringLiteral("允许向非本机的主用和备用对话接口发送这份资料"), &dialog);
        enabled->setChecked(profile.enabled);
        remote->setChecked(profile.allowRemote);
        layout->addWidget(enabled);
        layout->addWidget(remote);
        auto* hint = new QLabel(QStringLiteral("默认只在请求本机对话接口时附带资料。请确认本机接口是否继续转发。"
                                              "只有你保存的内容会成为长期记忆。删除会话不会清除这里的资料。"), &dialog);
        hint->setWordWrap(true);
        hint->setProperty("muted", true);
        layout->addWidget(hint);
        auto* form = new QFormLayout;
        auto* name = new QLineEdit(profile.nickname, &dialog);
        auto* style = new QLineEdit(profile.style, &dialog);
        name->setMaxLength(64);
        style->setMaxLength(240);
        style->setPlaceholderText(QStringLiteral("例如，语速舒缓，先倾听，需要时再给建议"));
        form->addRow(QStringLiteral("如何称呼我"), name);
        form->addRow(QStringLiteral("表达偏好"), style);
        layout->addLayout(form);
        auto* notes = new QPlainTextEdit(profile.notes, &dialog);
        notes->setPlaceholderText(QStringLiteral("写下希望角色记住的喜好或近况。请勿填写密码和密钥。"));
        layout->addWidget(notes, 1);
        auto* row = new QHBoxLayout();
        auto* take = new QPushButton(QStringLiteral("加入对话选文"), &dialog);
        take->setEnabled(!selected.isEmpty());
        take->setToolTip(QStringLiteral("打开此窗口前，在聊天区选中一段要记住的内容。"));
        auto* count = new QLabel(&dialog);
        row->addWidget(take);
        row->addStretch();
        row->addWidget(count);
        layout->addLayout(row);
        auto* buttons = saveButtons(&dialog);
        auto* forget = buttons->addButton(QStringLiteral("忘记当前角色资料"), QDialogButtonBox::DestructiveRole);
        layout->addWidget(buttons);
        auto updateCount = [notes, count, buttons]() {
            const auto n = notes->toPlainText().size();
            count->setText(QStringLiteral("%1 / 1800").arg(n));
            buttons->button(QDialogButtonBox::Save)->setEnabled(n <= 1800);
        };
        updateCount();
        QObject::connect(notes, &QPlainTextEdit::textChanged, notes, updateCount);
        QObject::connect(take, &QPushButton::clicked, notes, [notes, selected, take]() {
            notes->appendPlainText(selected);
            take->setEnabled(false);
        });
        QObject::connect(forget, &QPushButton::clicked, &dialog, [&]() {
            if (QMessageBox::question(&dialog, QStringLiteral("忘记资料"),
                                      QStringLiteral("删除当前角色在本机保存的陪伴资料？已有聊天记录会保留。"),
                                      QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
            if (SessionStore::instance().forgetCompanion(key)) dialog.accept();
            else QMessageBox::warning(&dialog, QStringLiteral("删除失败"), QStringLiteral("无法删除本地记忆文件。"));
        });
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
            CompanionProfile value{enabled->isChecked(), remote->isChecked(), name->text(), style->text(), notes->toPlainText()};
            if (SessionStore::instance().saveCompanion(key, value)) dialog.accept();
            else QMessageBox::warning(&dialog, QStringLiteral("保存失败"), QStringLiteral("无法加密或写入本地资料。"));
        });
        dialog.exec();
    });
    return button;
}

QJsonObject cast(const QString& title) {
    QFile file(castPath(title));
    if (title.isEmpty() || !file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QWidget* castBar(QWidget* parent, QComboBox* narrators, QComboBox* voices, BackendManager* backend,
                 TextGetter chapterText, TextGetter title, TextGetter activeJob) {
    auto* panel = new QWidget(parent);
    auto* row = new QHBoxLayout(panel);
    row->setContentsMargins(0, 0, 0, 0);
    auto button = [panel, row](const QString& name, icons::Id icon) {
        auto* result = new MdButton(name, MdButton::Variant::Outlined, icon, panel);
        row->addWidget(result);
        return result;
    };
    auto* edit = button(QStringLiteral("角色分配"), icons::Id::Tune);
    auto* preview = button(QStringLiteral("预览剧本"), icons::Id::Book);
    row->addStretch();
    auto* history = button(QStringLiteral("导出记录"), icons::Id::Database);
    auto* cancel = button(QStringLiteral("取消导出"), icons::Id::Stop);
    QObject::connect(edit, &QPushButton::clicked, panel, [=]() {
        editCast(panel, voices, title(), chapterText());
    });
    QObject::connect(preview, &QPushButton::clicked, panel, [=]() {
        const auto text = chapterText();
        if (text.isEmpty() || !voices->count()) {
            QMessageBox::information(panel, QStringLiteral("预览剧本"), QStringLiteral("请先选择章节和本地音色。"));
            return;
        }
        preview->setEnabled(false);
        request(panel, backend, QStringLiteral("ebook/script"), scriptBody(narrators, voices, title(), text),
                [panel, preview](const QJsonObject& obj, const QString& error) {
            preview->setEnabled(true);
            if (!error.isEmpty()) {
                QMessageBox::warning(panel, QStringLiteral("预览失败"), error);
                return;
            }
            showTable(panel, QStringLiteral("本章剧本"),
                      {QStringLiteral("人物"), QStringLiteral("音色"), QStringLiteral("情绪"), QStringLiteral("台词")},
                      {"role", "character", "emotion", "text"}, obj.value("segments").toArray());
        });
    });
    QObject::connect(history, &QPushButton::clicked, panel, [=]() {
        history->setEnabled(false);
        request(panel, backend, QStringLiteral("integrations/stats"), {},
                [panel, history](const QJsonObject& obj, const QString& error) {
            history->setEnabled(true);
            if (!error.isEmpty()) {
                QMessageBox::warning(panel, QStringLiteral("读取失败"), error);
                return;
            }
            showTable(panel, QStringLiteral("导出记录 · 本次服务运行期间最近 20 次"),
                      {QStringLiteral("开始时间"), QStringLiteral("状态"), QStringLiteral("格式"), QStringLiteral("完成"),
                       QStringLiteral("共计"), QStringLiteral("复用"), QStringLiteral("书名")},
                      {"created_at", "status", "format", "done_chapters", "total_chapters", "reused_chapters", "book"},
                      obj.value("books").toArray());
        }, true);
    });
    QObject::connect(cancel, &QPushButton::clicked, panel, [=]() {
        const auto id = activeJob();
        if (id.isEmpty()) {
            QMessageBox::information(panel, QStringLiteral("取消导出"), QStringLiteral("当前没有导出任务。"));
            return;
        }
        cancel->setEnabled(false);
        request(panel, backend, QStringLiteral("ebook/jobs/%1/cancel").arg(id), {},
                [panel, cancel](const QJsonObject&, const QString& error) {
            cancel->setEnabled(true);
            if (!error.isEmpty()) QMessageBox::warning(panel, QStringLiteral("取消失败"), error);
        });
    });
    return panel;
}

void readChapter(QComboBox* narrators, QComboBox* voices, BackendManager* backend, TtsStreamClient* tts,
                 TtsParams params, const QString& text, const QString& title, QLabel* status) {
    if (text.isEmpty() || narrators->currentIndex() < 0 || voices->currentIndex() < 0) {
        status->setText(QStringLiteral("请先选择章节和本地音色。"));
        return;
    }
    const auto body = scriptBody(narrators, voices, title, text);
    const auto mapped = body.value("character_map").toObject();
    for (auto it = mapped.constBegin(); it != mapped.constEnd(); ++it) {
        if (voices->findData(it.value().toString()) < 0) {
            status->setText(QStringLiteral("角色音色缺失，请重新分配 · %1").arg(it.key()));
            return;
        }
    }
    tts->interrupt();
    status->setText(QStringLiteral("正在分析本章人物与台词…"));
    params.character = narrators->currentData().toString();
    params.emotion = QStringLiteral("default");
    params.customRefWav.clear();
    params.customRefText.clear();
    params.promptLang.clear();
    params.followEmotion = true;
    auto* reply = request(status, backend, QStringLiteral("ebook/script"), body,
                         [status, target = QPointer<TtsStreamClient>(tts), params](const QJsonObject& obj, const QString& error) {
        if (!target) return;
        const auto segments = obj.value("segments").toArray();
        if (!error.isEmpty() || segments.isEmpty()) {
            status->setText(error.isEmpty() ? QStringLiteral("本章没有可朗读的内容。") : error);
            return;
        }
        target->beginDialogueSession(params);
        for (const auto& entry : segments) {
            const auto segment = entry.toObject();
            target->enqueueDialogueClause(segment.value("text").toString(), segment.value("emotion").toString(),
                                          segment.value("character").toString());
        }
        target->finishDialogueSession();
        status->setText(QStringLiteral("已加入朗读队列 · 共 %1 段").arg(segments.size()));
    });
    QObject::connect(tts, &TtsStreamClient::interrupted, reply, [reply, status]() {
        if (reply->isRunning()) {
            reply->abort();
            status->setText(QStringLiteral("朗读已停止。"));
        }
    });
}

} // namespace monetvoice::CompanionTools

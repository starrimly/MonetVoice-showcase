#pragma once

#include <QJsonObject>
#include <QString>
#include <functional>

class QComboBox;
class QLabel;
class QTextBrowser;
class QWidget;

namespace monetvoice {
class BackendManager;
class TtsStreamClient;
struct TtsParams;

namespace CompanionTools {
using TextGetter = std::function<QString()>;

QWidget* memoryButton(QWidget* parent, QComboBox* voices, QTextBrowser* transcript);
QJsonObject cast(const QString& title);
QWidget* castBar(QWidget* parent, QComboBox* narrators, QComboBox* voices, BackendManager* backend,
                 TextGetter chapterText, TextGetter title, TextGetter activeJob);
void readChapter(QComboBox* narrators, QComboBox* voices, BackendManager* backend, TtsStreamClient* tts,
                 TtsParams params, const QString& text, const QString& title, QLabel* status);
} // namespace CompanionTools
} // namespace monetvoice

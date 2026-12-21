#include "theme/ThemeManager.h"

#include <QApplication>
#include <QFontDatabase>
#include <QHash>

namespace monetvoice {

namespace {

QString pickFamily(const QStringList& candidates, const QString& fallback) {
    const QStringList installed = QFontDatabase::families();
    for (const QString& c : candidates) {
        if (installed.contains(c, Qt::CaseInsensitive)) return c;
    }
    return fallback;
}

QString expandTokens(QString tmpl, const QHash<QString, QString>& tokens) {
    for (auto it = tokens.constBegin(); it != tokens.constEnd(); ++it) {
        tmpl.replace(QStringLiteral("{{") + it.key() + QStringLiteral("}}"), it.value());
    }
    return tmpl;
}

} // namespace

ThemeManager& ThemeManager::instance() {
    static ThemeManager mgr;
    return mgr;
}

ThemeManager::ThemeManager() {
    m_palette = MonetPalette::create(m_seed, m_dark);
}

void ThemeManager::setSeed(MonetSeed seed) {
    if (m_seed == seed) return;
    m_seed = seed;
    m_palette = MonetPalette::create(m_seed, m_dark);
    applyGlobalStyleSheet();
    emit themeChanged();
}

void ThemeManager::setDark(bool dark) {
    if (m_dark == dark) return;
    m_dark = dark;
    m_palette = MonetPalette::create(m_seed, m_dark);
    applyGlobalStyleSheet();
    emit themeChanged();
}

void ThemeManager::toggleDark() {
    setDark(!m_dark);
}

void ThemeManager::applyGlobalStyleSheet() {
    if (qApp) {
        qApp->setStyleSheet(buildStyleSheet(m_palette));
    }
}

QFont ThemeManager::displayFont(int px, QFont::Weight w) {
    static const QString family = pickFamily(
        {QStringLiteral("Segoe UI Variable Display"), QStringLiteral("Microsoft YaHei UI"),
         QStringLiteral("Segoe UI")},
        QStringLiteral("Microsoft YaHei UI"));
    QFont f(family);
    f.setPixelSize(px);
    f.setWeight(w);
    return f;
}

QFont ThemeManager::uiFont(int px, QFont::Weight w) {
    static const QString family = pickFamily(
        {QStringLiteral("Microsoft YaHei UI"), QStringLiteral("Segoe UI Variable Text"),
         QStringLiteral("Segoe UI")},
        QStringLiteral("Microsoft YaHei UI"));
    QFont f(family);
    f.setPixelSize(px);
    f.setWeight(w);
    return f;
}

QFont ThemeManager::monoFont(int px, QFont::Weight w) {
    static const QString family = pickFamily(
        {QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"), QStringLiteral("Courier New")},
        QStringLiteral("Consolas"));
    QFont f(family);
    f.setPixelSize(px);
    f.setWeight(w);
    return f;
}

QString ThemeManager::buildStyleSheet(const MonetPalette& p) const {
    const QHash<QString, QString> tokens = {
        {QStringLiteral("surface"), p.surface.name()},
        {QStringLiteral("surfaceLowest"), p.surfaceContainerLowest.name()},
        {QStringLiteral("surfaceLow"), p.surfaceContainerLow.name()},
        {QStringLiteral("surfaceContainer"), p.surfaceContainer.name()},
        {QStringLiteral("surfaceHigh"), p.surfaceContainerHigh.name()},
        {QStringLiteral("surfaceHighest"), p.surfaceContainerHighest.name()},
        {QStringLiteral("primary"), p.primary.name()},
        {QStringLiteral("primaryHover"), p.primaryHover.name()},
        {QStringLiteral("onPrimary"), p.onPrimary.name()},
        {QStringLiteral("primaryContainer"), p.primaryContainer.name()},
        {QStringLiteral("onPrimaryContainer"), p.onPrimaryContainer.name()},
        {QStringLiteral("secondaryContainer"), p.secondaryContainer.name()},
        {QStringLiteral("onSecondaryContainer"), p.onSecondaryContainer.name()},
        {QStringLiteral("onSurface"), p.onSurface.name()},
        {QStringLiteral("onSurfaceVariant"), p.onSurfaceVariant.name()},
        {QStringLiteral("outline"), p.outline.name()},
        {QStringLiteral("outlineVariant"), p.outlineVariant.name()},
        {QStringLiteral("error"), p.error.name()},
        {QStringLiteral("errorContainer"), p.errorContainer.name()},
    };

    static const QString kTemplate = QStringLiteral(R"(
        QMainWindow, QWidget#RootCanvas {
            background-color: {{surface}};
            color: {{onSurface}};
            font-family: "Microsoft YaHei UI", "Segoe UI Variable", "Segoe UI";
            font-size: 13px;
        }
        QLabel {
            color: {{onSurface}};
            background: transparent;
        }
        QLabel[muted="true"] {
            color: {{onSurfaceVariant}};
        }
        QFrame#NavRail {
            background-color: {{surfaceLow}};
            border-right: 1px solid {{outlineVariant}};
        }
        QFrame#TopBar {
            background-color: {{surface}};
            border-bottom: 1px solid {{outlineVariant}};
        }
        QFrame#MdCard {
            background-color: {{surfaceLowest}};
            border: 1px solid {{outlineVariant}};
            border-radius: 20px;
        }
        QFrame#MdTonalCard {
            background-color: {{surfaceContainer}};
            border: 1px solid transparent;
            border-radius: 18px;
        }
        QPlainTextEdit, QTextEdit, QLineEdit {
            background-color: {{surfaceLow}};
            color: {{onSurface}};
            border: 1px solid {{outlineVariant}};
            border-radius: 14px;
            padding: 10px 14px;
            selection-background-color: {{primaryContainer}};
            selection-color: {{onPrimaryContainer}};
        }
        QPlainTextEdit:focus, QTextEdit:focus, QLineEdit:focus {
            border: 2px solid {{primary}};
            background-color: {{surfaceLowest}};
        }
        QComboBox {
            background-color: {{surfaceLow}};
            color: {{onSurface}};
            border: 1px solid {{outlineVariant}};
            border-radius: 12px;
            padding: 6px 28px 6px 12px;
            min-height: 22px;
        }
        QComboBox:hover {
            border-color: {{primary}};
        }
        QComboBox::drop-down {
            subcontrol-origin: padding;
            subcontrol-position: top right;
            width: 26px;
            border: none;
            background: transparent;
        }
        QComboBox::down-arrow {
            width: 0px;
            height: 0px;
            border-left: 5px solid transparent;
            border-right: 5px solid transparent;
            border-top: 6px solid {{onSurfaceVariant}};
            margin-right: 8px;
        }
        QComboBox::down-arrow:hover {
            border-top-color: {{primary}};
        }
        QComboBox QAbstractItemView {
            background-color: {{surfaceLowest}};
            color: {{onSurface}};
            border: 1px solid {{outlineVariant}};
            border-radius: 10px;
            selection-background-color: {{primaryContainer}};
            selection-color: {{onPrimaryContainer}};
            padding: 4px;
        }
        QSlider::groove:horizontal {
            height: 6px;
            border-radius: 3px;
            background: {{surfaceHighest}};
        }
        QSlider::sub-page:horizontal {
            height: 6px;
            border-radius: 3px;
            background: {{primary}};
        }
        QSlider::handle:horizontal {
            background: {{primary}};
            border: 2px solid {{surfaceLowest}};
            width: 16px;
            height: 16px;
            margin: -6px 0;
            border-radius: 9px;
        }
        QSlider::handle:horizontal:hover {
            background: {{primaryHover}};
        }
        QSlider::sub-page:horizontal:disabled, QSlider::handle:horizontal:disabled {
            background: {{outlineVariant}};
        }
        QTabWidget::pane { border: none; padding-top: 10px; }
        QTabBar::tab {
            padding: 9px 18px; margin-right: 6px; border-radius: 15px;
            color: {{onSurfaceVariant}}; background: {{surfaceContainer}};
        }
        QTabBar::tab:selected { color: {{onPrimaryContainer}}; background: {{primaryContainer}}; }
        QTableWidget {
            border: 1px solid {{outlineVariant}}; border-radius: 10px;
            background: {{surfaceLowest}}; color: {{onSurface}};
            selection-color: {{onPrimaryContainer}}; selection-background-color: {{primaryContainer}};
        }
        QHeaderView::section {
            padding: 6px; border: none; background: {{surfaceContainer}}; color: {{onSurfaceVariant}};
        }
        QCheckBox { color: {{onSurface}}; spacing: 6px; }
        QCheckBox:disabled { color: {{outlineVariant}}; }
        QScrollArea {
            background: transparent;
            border: none;
        }
        QScrollBar:vertical {
            background: transparent;
            width: 8px;
            margin: 4px 2px;
        }
        QScrollBar::handle:vertical {
            background: {{outlineVariant}};
            border-radius: 4px;
            min-height: 28px;
        }
        QScrollBar::handle:vertical:hover {
            background: {{outline}};
        }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
            background: transparent;
            height: 0px;
        }
        QToolTip {
            background-color: {{surfaceHighest}};
            color: {{onSurface}};
            border: 1px solid {{outlineVariant}};
            border-radius: 8px;
            padding: 6px 10px;
        }
    )");

    return expandTokens(kTemplate, tokens);
}

} // namespace monetvoice

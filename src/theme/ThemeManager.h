#pragma once

#include <QFont>
#include <QObject>
#include <QString>

#include "theme/MonetPalette.h"

namespace monetvoice {

class ThemeManager : public QObject {
    Q_OBJECT
public:
    static ThemeManager& instance();

    const MonetPalette& palette() const { return m_palette; }
    MonetSeed seed() const { return m_seed; }
    bool isDark() const { return m_dark; }

    void setSeed(MonetSeed seed);
    void setDark(bool dark);
    void toggleDark();
    void applyGlobalStyleSheet();

    static QFont displayFont(int px, QFont::Weight w = QFont::DemiBold);
    static QFont uiFont(int px, QFont::Weight w = QFont::Normal);
    static QFont monoFont(int px, QFont::Weight w = QFont::Normal);

signals:
    void themeChanged();

private:
    ThemeManager();
    QString buildStyleSheet(const MonetPalette& p) const;

    MonetSeed m_seed = MonetSeed::WaterLilies;
    bool m_dark = false;
    MonetPalette m_palette;
};

} // namespace monetvoice

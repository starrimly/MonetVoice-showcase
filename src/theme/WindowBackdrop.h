#pragma once

#include "theme/MonetPalette.h"

class QWidget;

namespace monetvoice {

class WindowBackdrop {
public:
    static void applyTitleBarTheme(QWidget* window, const MonetPalette& palette);
};

} // namespace monetvoice

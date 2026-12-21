#include "theme/WindowBackdrop.h"

#include <QWidget>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#endif

namespace monetvoice {

void WindowBackdrop::applyTitleBarTheme(QWidget* window, const MonetPalette& palette) {
#ifdef Q_OS_WIN
    if (!window) return;
    HWND hwnd = reinterpret_cast<HWND>(window->winId());
    if (!hwnd) return;

    const BOOL dark = palette.dark ? TRUE : FALSE;
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmwaBorderColor = 34;
    constexpr DWORD kDwmwaCaptionColor = 35;
    constexpr DWORD kDwmwaTextColor = 36;

    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));

    const COLORREF captionRef = RGB(palette.surface.red(), palette.surface.green(), palette.surface.blue());
    const COLORREF textRef = RGB(palette.onSurface.red(), palette.onSurface.green(), palette.onSurface.blue());
    const COLORREF borderRef = RGB(palette.outlineVariant.red(), palette.outlineVariant.green(), palette.outlineVariant.blue());

    DwmSetWindowAttribute(hwnd, kDwmwaCaptionColor, &captionRef, sizeof(captionRef));
    DwmSetWindowAttribute(hwnd, kDwmwaTextColor, &textRef, sizeof(textRef));
    DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderRef, sizeof(borderRef));
#else
    Q_UNUSED(window);
    Q_UNUSED(palette);
#endif
}

} // namespace monetvoice

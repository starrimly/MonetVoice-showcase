#pragma once

#include <QColor>
#include <QString>

namespace monetvoice {

enum class MonetSeed {
    WaterLilies = 0,   // 睡莲 · 雾蓝莲池与青黛
    Sunrise = 1,       // 日出 · 莫奈暖橘与晨灰
    GivernyGarden = 2, // 吉维尼花园 · 鼠尾草绿与鸢尾
    RouenLavender = 3  // 鲁昂大教堂 · 薰衣草紫与暖金
};

struct MonetPalette {
    MonetSeed seed = MonetSeed::WaterLilies;
    bool dark = false;

    // Material Design 3 Tonal Surface Ladder
    QColor surface;                 // Main canvas background
    QColor surfaceContainerLowest;  // Elevated cards / inputs
    QColor surfaceContainerLow;     // Sidebar / navigation rail
    QColor surfaceContainer;        // Standard container
    QColor surfaceContainerHigh;    // Hover / chip container
    QColor surfaceContainerHighest; // Strong tonal container

    // Primary (Monet dominant accent)
    QColor primary;
    QColor primaryHover;
    QColor onPrimary;
    QColor primaryContainer;
    QColor onPrimaryContainer;

    // Secondary (Monet harmonic complement)
    QColor secondary;
    QColor secondaryContainer;
    QColor onSecondaryContainer;

    // Tertiary (Monet Impressionist highlight for Voice Orb & waveforms)
    QColor tertiary;
    QColor tertiaryContainer;
    QColor onTertiaryContainer;

    // Text & Outline
    QColor onSurface;
    QColor onSurfaceVariant;
    QColor outline;
    QColor outlineVariant;

    // Semantic
    QColor success;
    QColor successContainer;
    QColor warning;
    QColor error;
    QColor errorContainer;

    // Orb / Ambient gradient colors
    QColor orbCore;
    QColor orbMid;
    QColor orbHalo;

    static QString seedDisplayName(MonetSeed s) {
        switch (s) {
        case MonetSeed::WaterLilies:   return QStringLiteral("睡莲 · 雾蓝");
        case MonetSeed::Sunrise:       return QStringLiteral("日出 · 晨橘");
        case MonetSeed::GivernyGarden: return QStringLiteral("吉维尼 · 浅绿");
        case MonetSeed::RouenLavender: return QStringLiteral("鲁昂 · 薰衣草");
        }
        return QStringLiteral("睡莲 · 雾蓝");
    }

    static MonetPalette create(MonetSeed seed, bool dark) {
        MonetPalette p;
        p.seed = seed;
        p.dark = dark;

        switch (seed) {
        case MonetSeed::WaterLilies:
            if (!dark) {
                p.surface                 = QColor(0xF6, 0xF9, 0xFC);
                p.surfaceContainerLowest  = QColor(0xFF, 0xFF, 0xFF);
                p.surfaceContainerLow     = QColor(0xEE, 0xF3, 0xF8);
                p.surfaceContainer        = QColor(0xE8, 0xEF, 0xF6);
                p.surfaceContainerHigh    = QColor(0xE1, 0xE9, 0xF2);
                p.surfaceContainerHighest = QColor(0xD8, 0xE2, 0xED);

                p.primary            = QColor(0x3F, 0x5F, 0x85);
                p.primaryHover       = QColor(0x34, 0x51, 0x74);
                p.onPrimary          = QColor(0xFF, 0xFF, 0xFF);
                p.primaryContainer   = QColor(0xD4, 0xE4, 0xFA);
                p.onPrimaryContainer = QColor(0x13, 0x2F, 0x4E);

                p.secondary            = QColor(0x4B, 0x67, 0x62);
                p.secondaryContainer   = QColor(0xCE, 0xE8, 0xE2);
                p.onSecondaryContainer = QColor(0x16, 0x34, 0x2F);

                p.tertiary            = QColor(0x74, 0x58, 0x7A);
                p.tertiaryContainer   = QColor(0xF6, 0xDA, 0xFB);
                p.onTertiaryContainer = QColor(0x2E, 0x18, 0x34);

                p.onSurface        = QColor(0x19, 0x1C, 0x20);
                p.onSurfaceVariant = QColor(0x46, 0x4E, 0x58);
                p.outline          = QColor(0x76, 0x80, 0x8C);
                p.outlineVariant   = QColor(0xCE, 0xD7, 0xE2);

                p.orbCore = QColor(0x4A, 0x73, 0xA8);
                p.orbMid  = QColor(0x69, 0x9B, 0x96);
                p.orbHalo = QColor(0x9E, 0x7B, 0xA8);
            } else {
                p.surface                 = QColor(0x11, 0x14, 0x18);
                p.surfaceContainerLowest  = QColor(0x0C, 0x0F, 0x13);
                p.surfaceContainerLow     = QColor(0x18, 0x1C, 0x22);
                p.surfaceContainer        = QColor(0x1E, 0x23, 0x2A);
                p.surfaceContainerHigh    = QColor(0x27, 0x2D, 0x36);
                p.surfaceContainerHighest = QColor(0x31, 0x38, 0x43);

                p.primary            = QColor(0xA4, 0xC8, 0xF5);
                p.primaryHover       = QColor(0xB8, 0xD6, 0xFA);
                p.onPrimary          = QColor(0x0D, 0x2D, 0x4E);
                p.primaryContainer   = QColor(0x27, 0x46, 0x6B);
                p.onPrimaryContainer = QColor(0xD4, 0xE4, 0xFA);

                p.secondary            = QColor(0x9F, 0xC7, 0xBF);
                p.secondaryContainer   = QColor(0x2B, 0x4A, 0x45);
                p.onSecondaryContainer = QColor(0xCE, 0xE8, 0xE2);

                p.tertiary            = QColor(0xDA, 0xB9, 0xE1);
                p.tertiaryContainer   = QColor(0x55, 0x3D, 0x5B);
                p.onTertiaryContainer = QColor(0xF6, 0xDA, 0xFB);

                p.onSurface        = QColor(0xE3, 0xE8, 0xEE);
                p.onSurfaceVariant = QColor(0xA7, 0xB1, 0xBE);
                p.outline          = QColor(0x7B, 0x85, 0x92);
                p.outlineVariant   = QColor(0x36, 0x3F, 0x4B);

                p.orbCore = QColor(0x88, 0xB8, 0xF2);
                p.orbMid  = QColor(0x78, 0xB5, 0xAC);
                p.orbHalo = QColor(0xC2, 0x97, 0xCE);
            }
            break;

        case MonetSeed::Sunrise:
            if (!dark) {
                p.surface                 = QColor(0xFC, 0xF8, 0xF5);
                p.surfaceContainerLowest  = QColor(0xFF, 0xFF, 0xFF);
                p.surfaceContainerLow     = QColor(0xF6, 0xEE, 0xE9);
                p.surfaceContainer        = QColor(0xF1, 0xE7, 0xE0);
                p.surfaceContainerHigh    = QColor(0xEA, 0xDF, 0xD7);
                p.surfaceContainerHighest = QColor(0xE2, 0xD5, 0xCC);

                p.primary            = QColor(0x9B, 0x52, 0x34);
                p.primaryHover       = QColor(0x86, 0x44, 0x29);
                p.onPrimary          = QColor(0xFF, 0xFF, 0xFF);
                p.primaryContainer   = QColor(0xFF, 0xDB, 0xCB);
                p.onPrimaryContainer = QColor(0x3A, 0x15, 0x05);

                p.secondary            = QColor(0x5A, 0x64, 0x73);
                p.secondaryContainer   = QColor(0xDE, 0xE4, 0xEE);
                p.onSecondaryContainer = QColor(0x1C, 0x24, 0x30);

                p.tertiary            = QColor(0x7D, 0x63, 0x35);
                p.tertiaryContainer   = QColor(0xFA, 0xE2, 0xB4);
                p.onTertiaryContainer = QColor(0x2B, 0x1E, 0x04);

                p.onSurface        = QColor(0x21, 0x1A, 0x17);
                p.onSurfaceVariant = QColor(0x54, 0x46, 0x3F);
                p.outline          = QColor(0x86, 0x75, 0x6D);
                p.outlineVariant   = QColor(0xDC, 0xCE, 0xC6);

                p.orbCore = QColor(0xD4, 0x73, 0x4B);
                p.orbMid  = QColor(0xE0, 0xA8, 0x62);
                p.orbHalo = QColor(0x7E, 0x8F, 0xA6);
            } else {
                p.surface                 = QColor(0x17, 0x13, 0x11);
                p.surfaceContainerLowest  = QColor(0x12, 0x0E, 0x0C);
                p.surfaceContainerLow     = QColor(0x20, 0x1A, 0x17);
                p.surfaceContainer        = QColor(0x26, 0x1F, 0x1C);
                p.surfaceContainerHigh    = QColor(0x30, 0x28, 0x24);
                p.surfaceContainerHighest = QColor(0x3B, 0x32, 0x2D);

                p.primary            = QColor(0xFF, 0xB5, 0x97);
                p.primaryHover       = QColor(0xFF, 0xC6, 0xAE);
                p.onPrimary          = QColor(0x52, 0x20, 0x0B);
                p.primaryContainer   = QColor(0x76, 0x38, 0x1E);
                p.onPrimaryContainer = QColor(0xFF, 0xDB, 0xCB);

                p.secondary            = QColor(0xBD, 0xC6, 0xD6);
                p.secondaryContainer   = QColor(0x3B, 0x44, 0x52);
                p.onSecondaryContainer = QColor(0xDE, 0xE4, 0xEE);

                p.tertiary            = QColor(0xDF, 0xC5, 0x93);
                p.tertiaryContainer   = QColor(0x5D, 0x47, 0x1E);
                p.onTertiaryContainer = QColor(0xFA, 0xE2, 0xB4);

                p.onSurface        = QColor(0xF0, 0xE6, 0xE0);
                p.onSurfaceVariant = QColor(0xC0, 0xB0, 0xA7);
                p.outline          = QColor(0x8F, 0x7F, 0x76);
                p.outlineVariant   = QColor(0x49, 0x3D, 0x37);

                p.orbCore = QColor(0xF2, 0x9B, 0x74);
                p.orbMid  = QColor(0xE6, 0xC0, 0x7A);
                p.orbHalo = QColor(0x95, 0xA5, 0xBC);
            }
            break;

        case MonetSeed::GivernyGarden:
            if (!dark) {
                p.surface                 = QColor(0xF5, 0xFA, 0xF5);
                p.surfaceContainerLowest  = QColor(0xFF, 0xFF, 0xFF);
                p.surfaceContainerLow     = QColor(0xEC, 0xF4, 0xED);
                p.surfaceContainer        = QColor(0xE6, 0xEF, 0xE7);
                p.surfaceContainerHigh    = QColor(0xDE, 0xE9, 0xE0);
                p.surfaceContainerHighest = QColor(0xD5, 0xE2, 0xD7);

                p.primary            = QColor(0x38, 0x6A, 0x4B);
                p.primaryHover       = QColor(0x2C, 0x59, 0x3D);
                p.onPrimary          = QColor(0xFF, 0xFF, 0xFF);
                p.primaryContainer   = QColor(0xC2, 0xED, 0xCE);
                p.onPrimaryContainer = QColor(0x0D, 0x35, 0x1D);

                p.secondary            = QColor(0x50, 0x63, 0x57);
                p.secondaryContainer   = QColor(0xD3, 0xE8, 0xDA);
                p.onSecondaryContainer = QColor(0x16, 0x2B, 0x1F);

                p.tertiary            = QColor(0x58, 0x5C, 0x8A);
                p.tertiaryContainer   = QColor(0xE0, 0xE0, 0xFF);
                p.onTertiaryContainer = QColor(0x1A, 0x1E, 0x45);

                p.onSurface        = QColor(0x18, 0x1D, 0x19);
                p.onSurfaceVariant = QColor(0x43, 0x4E, 0x46);
                p.outline          = QColor(0x73, 0x7F, 0x76);
                p.outlineVariant   = QColor(0xCB, 0xD7, 0xCD);

                p.orbCore = QColor(0x4D, 0x8A, 0x63);
                p.orbMid  = QColor(0x79, 0xA8, 0x88);
                p.orbHalo = QColor(0x7D, 0x81, 0xB8);
            } else {
                p.surface                 = QColor(0x11, 0x15, 0x12);
                p.surfaceContainerLowest  = QColor(0x0C, 0x10, 0x0D);
                p.surfaceContainerLow     = QColor(0x18, 0x1D, 0x19);
                p.surfaceContainer        = QColor(0x1E, 0x24, 0x1F);
                p.surfaceContainerHigh    = QColor(0x27, 0x2E, 0x29);
                p.surfaceContainerHighest = QColor(0x31, 0x39, 0x33);

                p.primary            = QColor(0x9E, 0xD4, 0xAE);
                p.primaryHover       = QColor(0xB2, 0xE0, 0xBF);
                p.onPrimary          = QColor(0x0C, 0x38, 0x1E);
                p.primaryContainer   = QColor(0x21, 0x51, 0x35);
                p.onPrimaryContainer = QColor(0xC2, 0xED, 0xCE);

                p.secondary            = QColor(0xB4, 0xCA, 0xBA);
                p.secondaryContainer   = QColor(0x36, 0x4B, 0x3E);
                p.onSecondaryContainer = QColor(0xD3, 0xE8, 0xDA);

                p.tertiary            = QColor(0xC0, 0xC3, 0xF5);
                p.tertiaryContainer   = QColor(0x3F, 0x43, 0x6E);
                p.onTertiaryContainer = QColor(0xE0, 0xE0, 0xFF);

                p.onSurface        = QColor(0xE1, 0xE8, 0xE2);
                p.onSurfaceVariant = QColor(0xA7, 0xB5, 0xAA);
                p.outline          = QColor(0x7A, 0x88, 0x7D);
                p.outlineVariant   = QColor(0x37, 0x42, 0x3A);

                p.orbCore = QColor(0x7E, 0xC4, 0x95);
                p.orbMid  = QColor(0x6D, 0xA8, 0x9B);
                p.orbHalo = QColor(0x9F, 0xA3, 0xE0);
            }
            break;

        case MonetSeed::RouenLavender:
            if (!dark) {
                p.surface                 = QColor(0xFA, 0xF7, 0xFD);
                p.surfaceContainerLowest  = QColor(0xFF, 0xFF, 0xFF);
                p.surfaceContainerLow     = QColor(0xF3, 0xEE, 0xF9);
                p.surfaceContainer        = QColor(0xED, 0xE7, 0xF5);
                p.surfaceContainerHigh    = QColor(0xE6, 0xDF, 0xF0);
                p.surfaceContainerHighest = QColor(0xDE, 0xD6, 0xEA);

                p.primary            = QColor(0x67, 0x50, 0xA4);
                p.primaryHover       = QColor(0x57, 0x41, 0x92);
                p.onPrimary          = QColor(0xFF, 0xFF, 0xFF);
                p.primaryContainer   = QColor(0xEA, 0xDD, 0xFF);
                p.onPrimaryContainer = QColor(0x22, 0x0F, 0x56);

                p.secondary            = QColor(0x62, 0x5B, 0x71);
                p.secondaryContainer   = QColor(0xE8, 0xDE, 0xF8);
                p.onSecondaryContainer = QColor(0x1E, 0x19, 0x2B);

                p.tertiary            = QColor(0x82, 0x55, 0x66);
                p.tertiaryContainer   = QColor(0xFF, 0xD8, 0xE4);
                p.onTertiaryContainer = QColor(0x35, 0x11, 0x1F);

                p.onSurface        = QColor(0x1D, 0x1B, 0x20);
                p.onSurfaceVariant = QColor(0x49, 0x45, 0x4F);
                p.outline          = QColor(0x7A, 0x75, 0x7F);
                p.outlineVariant   = QColor(0xD3, 0xCC, 0xDC);

                p.orbCore = QColor(0x7B, 0x61, 0xBD);
                p.orbMid  = QColor(0xA8, 0x79, 0x9A);
                p.orbHalo = QColor(0xC9, 0xA4, 0x78);
            } else {
                p.surface                 = QColor(0x14, 0x12, 0x18);
                p.surfaceContainerLowest  = QColor(0x0F, 0x0D, 0x13);
                p.surfaceContainerLow     = QColor(0x1C, 0x1A, 0x22);
                p.surfaceContainer        = QColor(0x22, 0x1F, 0x28);
                p.surfaceContainerHigh    = QColor(0x2C, 0x28, 0x33);
                p.surfaceContainerHighest = QColor(0x36, 0x32, 0x3E);

                p.primary            = QColor(0xD0, 0xBC, 0xFF);
                p.primaryHover       = QColor(0xDC, 0xCC, 0xFF);
                p.onPrimary          = QColor(0x38, 0x1E, 0x72);
                p.primaryContainer   = QColor(0x4F, 0x37, 0x8B);
                p.onPrimaryContainer = QColor(0xEA, 0xDD, 0xFF);

                p.secondary            = QColor(0xCC, 0xC2, 0xDC);
                p.secondaryContainer   = QColor(0x4A, 0x44, 0x58);
                p.onSecondaryContainer = QColor(0xE8, 0xDE, 0xF8);

                p.tertiary            = QColor(0xEF, 0xB8, 0xC8);
                p.tertiaryContainer   = QColor(0x63, 0x3B, 0x48);
                p.onTertiaryContainer = QColor(0xFF, 0xD8, 0xE4);

                p.onSurface        = QColor(0xE6, 0xE0, 0xE9);
                p.onSurfaceVariant = QColor(0xB7, 0xAF, 0xC2);
                p.outline          = QColor(0x88, 0x80, 0x92);
                p.outlineVariant   = QColor(0x44, 0x3E, 0x4E);

                p.orbCore = QColor(0xB8, 0x9C, 0xF5);
                p.orbMid  = QColor(0xD9, 0x9B, 0xB4);
                p.orbHalo = QColor(0xE0, 0xBE, 0x8E);
            }
            break;
        }

        // Shared semantic accents tuned for light/dark readability
        if (!dark) {
            p.success          = QColor(0x2E, 0x7D, 0x52);
            p.successContainer = QColor(0xD6, 0xF1, 0xE1);
            p.warning          = QColor(0xB2, 0x6A, 0x1B);
            p.error            = QColor(0xBA, 0x1A, 0x1A);
            p.errorContainer   = QColor(0xFF, 0xDA, 0xD6);
        } else {
            p.success          = QColor(0x7E, 0xD6, 0xA2);
            p.successContainer = QColor(0x1D, 0x44, 0x2E);
            p.warning          = QColor(0xF0, 0xB4, 0x69);
            p.error            = QColor(0xFF, 0xB4, 0xAB);
            p.errorContainer   = QColor(0x69, 0x00, 0x05);
        }
        return p;
    }
};

} // namespace monetvoice

// SPDX-License-Identifier: MIT
#include "theme.h"

// V3 palette: indigo/violet accent on a deep blue canvas. Deliberately
// different from the teal V2 look, but still high contrast on a TV.
static const UiTheme kThemes[] = {
    {
        .name = "Aurora",
        .background = RGBA8(9, 12, 20, 255),
        .background_alt = RGBA8(17, 20, 38, 255),
        .surface = RGBA8(15, 19, 30, 250),
        .surface_alt = RGBA8(23, 28, 43, 255),
        .card = RGBA8(23, 28, 43, 255),
        .card_hover = RGBA8(33, 41, 62, 255),
        .outline = RGBA8(52, 62, 90, 255),
        .text = RGBA8(238, 242, 252, 255),
        .text_dim = RGBA8(146, 157, 182, 255),
        .accent = RGBA8(112, 140, 255, 255),
        .accent_soft = RGBA8(112, 140, 255, 46),
        .accent_alt = RGBA8(178, 124, 255, 255),
        .success = RGBA8(86, 222, 168, 255),
        .warning = RGBA8(255, 184, 76, 255),
        .danger = RGBA8(255, 110, 116, 255),
        .radius_small = 8,
        .radius_medium = 14,
        .radius_large = 22,
        .radius_pill = 999,
        .space_small = 8,
        .space = 16,
        .space_large = 28,
    },
    {
        .name = "Midnight",
        .background = RGBA8(6, 6, 8, 255),
        .background_alt = RGBA8(14, 14, 18, 255),
        .surface = RGBA8(12, 12, 16, 250),
        .surface_alt = RGBA8(20, 20, 26, 255),
        .card = RGBA8(20, 20, 26, 255),
        .card_hover = RGBA8(32, 32, 40, 255),
        .outline = RGBA8(46, 46, 58, 255),
        .text = RGBA8(244, 244, 248, 255),
        .text_dim = RGBA8(142, 142, 156, 255),
        .accent = RGBA8(226, 232, 240, 255),
        .accent_soft = RGBA8(226, 232, 240, 40),
        .accent_alt = RGBA8(148, 163, 184, 255),
        .success = RGBA8(110, 231, 183, 255),
        .warning = RGBA8(251, 191, 36, 255),
        .danger = RGBA8(248, 113, 113, 255),
        .radius_small = 6,
        .radius_medium = 12,
        .radius_large = 18,
        .radius_pill = 999,
        .space_small = 8,
        .space = 16,
        .space_large = 28,
    },
    {
        .name = "Sunset",
        .background = RGBA8(20, 10, 16, 255),
        .background_alt = RGBA8(42, 16, 28, 255),
        .surface = RGBA8(28, 14, 22, 250),
        .surface_alt = RGBA8(40, 20, 30, 255),
        .card = RGBA8(40, 20, 30, 255),
        .card_hover = RGBA8(58, 29, 42, 255),
        .outline = RGBA8(84, 44, 60, 255),
        .text = RGBA8(255, 240, 244, 255),
        .text_dim = RGBA8(198, 156, 172, 255),
        .accent = RGBA8(255, 122, 89, 255),
        .accent_soft = RGBA8(255, 122, 89, 48),
        .accent_alt = RGBA8(255, 196, 87, 255),
        .success = RGBA8(120, 224, 156, 255),
        .warning = RGBA8(255, 196, 87, 255),
        .danger = RGBA8(255, 92, 110, 255),
        .radius_small = 10,
        .radius_medium = 16,
        .radius_large = 26,
        .radius_pill = 999,
        .space_small = 8,
        .space = 16,
        .space_large = 28,
    },
    {
        .name = "Daylight",
        .background = RGBA8(242, 245, 250, 255),
        .background_alt = RGBA8(226, 232, 244, 255),
        .surface = RGBA8(255, 255, 255, 248),
        .surface_alt = RGBA8(236, 240, 248, 255),
        .card = RGBA8(255, 255, 255, 255),
        .card_hover = RGBA8(232, 238, 250, 255),
        .outline = RGBA8(196, 204, 220, 255),
        .text = RGBA8(24, 28, 40, 255),
        .text_dim = RGBA8(96, 106, 128, 255),
        .accent = RGBA8(60, 92, 220, 255),
        .accent_soft = RGBA8(60, 92, 220, 34),
        .accent_alt = RGBA8(128, 84, 220, 255),
        .success = RGBA8(22, 150, 108, 255),
        .warning = RGBA8(190, 118, 12, 255),
        .danger = RGBA8(200, 48, 60, 255),
        .radius_small = 8,
        .radius_medium = 14,
        .radius_large = 22,
        .radius_pill = 999,
        .space_small = 8,
        .space = 16,
        .space_large = 28,
    },
};

#define THEME_COUNT ((int)(sizeof(kThemes) / sizeof(kThemes[0])))

int theme_count(void) {
    return THEME_COUNT;
}

const UiTheme* theme_at(int index) {
    if (index < 0)
        index = 0;
    if (index >= THEME_COUNT)
        index = THEME_COUNT - 1;
    return &kThemes[index];
}

const UiTheme* theme_default(void) {
    return &kThemes[0];
}

const char* theme_name(int index) {
    return theme_at(index)->name;
}

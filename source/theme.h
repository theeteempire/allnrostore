// SPDX-License-Identifier: MIT
// SW2 Store v3 design tokens.
//
// The V2 screens hard-coded their colors and spacing. V3 widgets read these
// tokens instead so a theme switch only touches one place and the layout stays
// consistent across screens.
#pragma once

#include <switch.h>

typedef struct {
    const char* name;

    u32 background;      // app canvas
    u32 background_alt;  // canvas gradient end
    u32 surface;         // side bar / header
    u32 surface_alt;     // raised surface
    u32 card;            // package card
    u32 card_hover;      // focused card
    u32 outline;         // hairline borders
    u32 text;
    u32 text_dim;
    u32 accent;          // primary action / selection
    u32 accent_soft;     // 18% accent wash
    u32 accent_alt;      // gradient partner
    u32 success;
    u32 warning;
    u32 danger;

    int radius_small;
    int radius_medium;
    int radius_large;
    int radius_pill;
    int space_small;
    int space;
    int space_large;
} UiTheme;

/// Number of built-in themes.
int theme_count(void);

/// Returns the theme at index, clamping out-of-range values. Never NULL.
const UiTheme* theme_at(int index);

/// The default V3 theme.
const UiTheme* theme_default(void);

/// Human readable name for the theme at index.
const char* theme_name(int index);

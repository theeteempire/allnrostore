// SPDX-License-Identifier: MIT
#pragma once

#include <switch.h>

#include <stdbool.h>
#include <stddef.h>

#define UI_WIDTH 1280
#define UI_HEIGHT 720

typedef struct {
    Framebuffer framebuffer;
    PlFontData font_data;
    struct stbtt_fontinfo* font;
    u32* pixels;
    u32 stride;
    bool active;
    bool framebuffer_open;
    bool pl_open;
    bool clip_active;
    int clip_x0;
    int clip_y0;
    int clip_x1;
    int clip_y1;
    /// Milliseconds the last complete ui_begin()..ui_end() pair took to draw.
    float last_frame_ms;
    double frame_start_ms;
} Ui;

int ui_init(Ui* ui, char* err, size_t err_size);
void ui_exit(Ui* ui);

void ui_begin(Ui* ui);
void ui_end(Ui* ui);
void ui_clear(Ui* ui, u32 color);
void ui_clip_set(Ui* ui, int x, int y, int width, int height);
void ui_clip_clear(Ui* ui);
void ui_rect(Ui* ui, int x, int y, int width, int height, u32 color);
void ui_text(Ui* ui, int x, int y, const char* text, int pixel_height, u32 color);
int ui_text_width(Ui* ui, const char* text, int pixel_height);
void ui_text_wrap(Ui* ui, int x, int y, const char* text, int pixel_height,
                  u32 color, int max_width, int max_lines, int line_height);
void ui_markdown_wrap(Ui* ui, int x, int y, const char* text, int pixel_height,
                      u32 color, int max_width, int max_lines, int line_height);
void ui_text_truncated(Ui* ui, int x, int y, const char* text, int pixel_height,
                       u32 color, int max_width);
void ui_image(Ui* ui, int x, int y, int width, int height,
              const u32* pixels, int image_width, int image_height);

// --- V3 shape primitives -------------------------------------------------
// All of these clip through the active clip rectangle and blend through each
// pixel's alpha channel, so they can be layered without extra buffers.

/// Fills a rounded rectangle. `radius` is clamped to half the shorter side.
void ui_rect_rounded(Ui* ui, int x, int y, int width, int height, int radius,
                     u32 color);
/// Draws a rounded-rectangle border of `thickness` pixels.
void ui_rect_rounded_outline(Ui* ui, int x, int y, int width, int height,
                             int radius, int thickness, u32 color);
/// Vertical gradient, optionally rounded.
void ui_fill_gradient(Ui* ui, int x, int y, int width, int height, int radius,
                      u32 top, u32 bottom);
/// Soft drop shadow behind a rounded rectangle.
void ui_shadow(Ui* ui, int x, int y, int width, int height, int radius,
               int spread, int alpha);
/// Anti-aliased line with the given thickness.
void ui_line(Ui* ui, int x0, int y0, int x1, int y1, int thickness, u32 color);
/// Filled anti-aliased circle.
void ui_circle(Ui* ui, int center_x, int center_y, int radius, u32 color);
/// Draws an image scaled to fit, clipped to a rounded rectangle. Used for the
/// round icon tiles on cards and the detail screen.
void ui_image_rounded(Ui* ui, int x, int y, int width, int height, int radius,
                      const u32* pixels, int image_width, int image_height);

typedef struct {
    u32* pixels;
    int* delays;
    int width;
    int height;
    int frame_count;
} UiGif;

/// Decodes an animated GIF held in memory into RGBA8 frames. Caller frees with
/// ui_gif_free().
int ui_gif_load_memory(const unsigned char* data, size_t size, UiGif* out);
void ui_gif_free(UiGif* gif);

/// Loads a PNG/JPEG from SD into an RGBA8 buffer. Caller frees pixels.
int ui_load_image(const char* path, u32** pixels, int* width, int* height);

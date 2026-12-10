// SPDX-License-Identifier: MIT
// Minimal framebuffer UI: shapes, shared-font text, and decoded PNG/JPEG icons.
#define STB_IMAGE_IMPLEMENTATION
#define STB_TRUETYPE_IMPLEMENTATION
#include "ui.h"

#include "stb_image.h"
#include "stb_truetype.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define GLYPH_CACHE_SIZE 256

typedef struct {
    unsigned codepoint;
    int pixel_height;
    int width;
    int height;
    int xoff;
    int yoff;
    unsigned char* bitmap;
    bool valid;
} GlyphCacheEntry;

static GlyphCacheEntry g_glyphs[GLYPH_CACHE_SIZE];
static int g_glyph_count;
static int g_glyph_next;

static void glyph_cache_clear(void) {
    for (int i = 0; i < GLYPH_CACHE_SIZE; i++) {
        if (g_glyphs[i].bitmap)
            stbtt_FreeBitmap(g_glyphs[i].bitmap, NULL);
        g_glyphs[i].bitmap = NULL;
        g_glyphs[i].valid = false;
    }
    g_glyph_count = 0;
    g_glyph_next = 0;
}

static const GlyphCacheEntry* glyph_for(Ui* ui, unsigned codepoint, int pixel_height,
                                        float scale) {
    for (int i = 0; i < g_glyph_count; i++) {
        if (g_glyphs[i].valid && g_glyphs[i].codepoint == codepoint &&
            g_glyphs[i].pixel_height == pixel_height)
            return &g_glyphs[i];
    }
    GlyphCacheEntry* slot;
    if (g_glyph_count < GLYPH_CACHE_SIZE) {
        slot = &g_glyphs[g_glyph_count++];
    } else {
        slot = &g_glyphs[g_glyph_next];
        g_glyph_next = (g_glyph_next + 1) % GLYPH_CACHE_SIZE;
        if (slot->bitmap)
            stbtt_FreeBitmap(slot->bitmap, NULL);
    }
    memset(slot, 0, sizeof(*slot));
    slot->codepoint = codepoint;
    slot->pixel_height = pixel_height;
    slot->bitmap = stbtt_GetCodepointBitmap(ui->font, scale, scale, (int)codepoint,
                                            &slot->width, &slot->height,
                                            &slot->xoff, &slot->yoff);
    slot->valid = true;
    return slot;
}

static unsigned utf8_next(const char** cursor) {
    const unsigned char* text = (const unsigned char*)*cursor;
    if (!*text)
        return 0;
    unsigned codepoint;
    int length;
    if (text[0] < 0x80) {
        codepoint = text[0];
        length = 1;
    } else if ((text[0] & 0xe0) == 0xc0) {
        codepoint = text[0] & 0x1f;
        length = 2;
    } else if ((text[0] & 0xf0) == 0xe0) {
        codepoint = text[0] & 0x0f;
        length = 3;
    } else if ((text[0] & 0xf8) == 0xf0) {
        codepoint = text[0] & 0x07;
        length = 4;
    } else {
        (*cursor)++;
        return '?';
    }
    for (int i = 1; i < length; i++) {
        if ((text[i] & 0xc0) != 0x80) {
            (*cursor)++;
            return '?';
        }
        codepoint = (codepoint << 6) | (text[i] & 0x3f);
    }
    *cursor += length;
    return codepoint;
}

static void put_pixel(Ui* ui, int x, int y, u32 color) {
    if (x < 0 || y < 0 || x >= UI_WIDTH || y >= UI_HEIGHT)
        return;
    if (ui->clip_active &&
        (x < ui->clip_x0 || y < ui->clip_y0 || x >= ui->clip_x1 || y >= ui->clip_y1))
        return;
    const u32 alpha = color >> 24;
    if (alpha == 0)
        return;
    u32* destination = &ui->pixels[(u32)y * (ui->stride / 4) + (u32)x];
    if (alpha == 0xff) {
        *destination = color;
        return;
    }
    const u32 old = *destination;
    const u32 old_r = old & 0xff;
    const u32 old_g = (old >> 8) & 0xff;
    const u32 old_b = (old >> 16) & 0xff;
    const u32 new_r = color & 0xff;
    const u32 new_g = (color >> 8) & 0xff;
    const u32 new_b = (color >> 16) & 0xff;
    const u32 inverse = 255 - alpha;
    *destination = RGBA8((new_r * alpha + old_r * inverse) / 255,
                         (new_g * alpha + old_g * inverse) / 255,
                         (new_b * alpha + old_b * inverse) / 255,
                         0xff);
}

/* -------------------------------------------------------------------------
 * V3 rendering helpers.
 *
 * V2 filled every shape pixel by pixel through put_pixel(), which is fine for
 * a handful of cards but too slow once a screen has gradients, shadows and
 * rounded corners. Everything below fills horizontal runs instead: one bounds
 * check per row, then a tight loop over the span.
 * ---------------------------------------------------------------------- */

static double monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0.0;
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

static int clamp_int(int value, int low, int high) {
    if (value < low)
        return low;
    if (value > high)
        return high;
    return value;
}

static u32 color_lerp(u32 from, u32 to, float t) {
    if (t <= 0.0f)
        return from;
    if (t >= 1.0f)
        return to;
    const int fr = (int)(from & 0xff);
    const int fg = (int)((from >> 8) & 0xff);
    const int fb = (int)((from >> 16) & 0xff);
    const int fa = (int)((from >> 24) & 0xff);
    const int tr = (int)(to & 0xff);
    const int tg = (int)((to >> 8) & 0xff);
    const int tb = (int)((to >> 16) & 0xff);
    const int ta = (int)((to >> 24) & 0xff);
    return RGBA8(fr + (int)((float)(tr - fr) * t),
                 fg + (int)((float)(tg - fg) * t),
                 fb + (int)((float)(tb - fb) * t),
                 fa + (int)((float)(ta - fa) * t));
}

/// Fills [x0, x1) on one row, honouring the clip rectangle and alpha.
static void fill_span(Ui* ui, int x0, int x1, int y, u32 color) {
    if (!ui->active || y < 0 || y >= UI_HEIGHT)
        return;
    int start = x0 < 0 ? 0 : x0;
    int end = x1 > UI_WIDTH ? UI_WIDTH : x1;
    if (ui->clip_active) {
        if (y < ui->clip_y0 || y >= ui->clip_y1)
            return;
        if (start < ui->clip_x0)
            start = ui->clip_x0;
        if (end > ui->clip_x1)
            end = ui->clip_x1;
    }
    if (end <= start)
        return;
    const u32 alpha = color >> 24;
    if (!alpha)
        return;
    u32* row = ui->pixels + (u32)y * (ui->stride / 4);
    if (alpha == 0xff) {
        for (int x = start; x < end; x++)
            row[x] = color;
        return;
    }
    const u32 inverse = 255 - alpha;
    const u32 sr = color & 0xff;
    const u32 sg = (color >> 8) & 0xff;
    const u32 sb = (color >> 16) & 0xff;
    for (int x = start; x < end; x++) {
        const u32 old = row[x];
        row[x] = RGBA8((sr * alpha + (old & 0xff) * inverse) / 255,
                       (sg * alpha + ((old >> 8) & 0xff) * inverse) / 255,
                       (sb * alpha + ((old >> 16) & 0xff) * inverse) / 255, 0xff);
    }
}

/// Blends `color` at `coverage` (0..1) into one pixel.
static void blend_cov(Ui* ui, int x, int y, u32 color, float coverage) {
    if (coverage <= 0.0f)
        return;
    if (coverage > 1.0f)
        coverage = 1.0f;
    const unsigned alpha = (unsigned)((float)(color >> 24) * coverage + 0.5f);
    if (!alpha)
        return;
    put_pixel(ui, x, y, (color & 0x00ffffffu) | (alpha << 24));
}

/// Fills a float span with a one-pixel anti-aliased edge on both sides.
static void fill_span_f(Ui* ui, float left, float right, int y, u32 color) {
    if (right <= left)
        return;
    const int left_pixel = (int)floorf(left);
    const int right_pixel = (int)ceilf(right);
    if (right_pixel - left_pixel <= 1) {
        blend_cov(ui, left_pixel, y, color, right - left);
        return;
    }
    blend_cov(ui, left_pixel, y, color, (float)left_pixel + 1.0f - left);
    blend_cov(ui, right_pixel - 1, y, color, right - (float)(right_pixel - 1));
    fill_span(ui, left_pixel + 1, right_pixel - 1, y, color);
}

/// Horizontal inset of a rounded rectangle at `row`, sub-pixel accurate.
static float rounded_inset(int row, int height, int radius) {
    if (radius <= 0)
        return 0.0f;
    const int top = row;
    const int bottom = height - 1 - row;
    float dy;
    if (top < radius)
        dy = (float)(radius - top) - 0.5f;
    else if (bottom < radius)
        dy = (float)(radius - bottom) - 0.5f;
    else
        return 0.0f;
    if (dy < 0.0f)
        dy = 0.0f;
    const float r = (float)radius;
    if (dy >= r)
        return r;
    return r - sqrtf(r * r - dy * dy);
}

static void fill_rounded(Ui* ui, int x, int y, int width, int height, int radius,
                         u32 top, u32 bottom) {
    if (width <= 0 || height <= 0)
        return;
    radius = clamp_int(radius, 0, (width < height ? width : height) / 2);
    const bool gradient = top != bottom;
    const float denominator = height > 1 ? (float)(height - 1) : 1.0f;
    for (int row = 0; row < height; row++) {
        const float inset = rounded_inset(row, height, radius);
        const u32 color = gradient
                              ? color_lerp(top, bottom, (float)row / denominator)
                              : top;
        fill_span_f(ui, (float)x + inset, (float)(x + width) - inset, y + row,
                    color);
    }
}

void ui_rect_rounded(Ui* ui, int x, int y, int width, int height, int radius,
                     u32 color) {
    fill_rounded(ui, x, y, width, height, radius, color, color);
}

void ui_rect_rounded_outline(Ui* ui, int x, int y, int width, int height,
                             int radius, int thickness, u32 color) {
    if (width <= 0 || height <= 0 || thickness <= 0)
        return;
    radius = clamp_int(radius, 0, (width < height ? width : height) / 2);
    if (thickness * 2 >= width || thickness * 2 >= height) {
        fill_rounded(ui, x, y, width, height, radius, color, color);
        return;
    }
    const int inner_width = width - thickness * 2;
    const int inner_height = height - thickness * 2;
    const int inner_radius = radius > thickness ? radius - thickness : 0;
    for (int row = 0; row < height; row++) {
        const float outer = rounded_inset(row, height, radius);
        const int inner_row = row - thickness;
        if (inner_row >= 0 && inner_row < inner_height) {
            const float inner = rounded_inset(inner_row, inner_height, inner_radius) +
                                (float)thickness;
            fill_span_f(ui, (float)x + outer, (float)x + inner, y + row, color);
            fill_span_f(ui, (float)(x + width) - inner,
                        (float)(x + width) - outer, y + row, color);
        } else {
            fill_span_f(ui, (float)x + outer, (float)(x + width) - outer, y + row,
                        color);
        }
    }
}

void ui_fill_gradient(Ui* ui, int x, int y, int width, int height, int radius,
                      u32 top, u32 bottom) {
    fill_rounded(ui, x, y, width, height, radius, top, bottom);
}

typedef struct {
    int width, height, radius, spread;
    int mask_w, mask_h;
    unsigned char* mask;
    bool built;
} ShadowMask;

static ShadowMask g_shadow_mask;

/* The mask depends only on the card geometry, so it is built once and reused
 * for every card of the same size instead of running sqrtf per pixel per frame. */
static void shadow_mask_prepare(ShadowMask* c, int width, int height, int radius,
                                int spread) {
    if (c->built && c->width == width && c->height == height &&
        c->radius == radius && c->spread == spread)
        return;
    free(c->mask);
    memset(c, 0, sizeof(*c));
    c->width = width;
    c->height = height;
    c->radius = radius;
    c->spread = spread;
    c->mask_w = width + spread * 2;
    c->mask_h = height + spread * 2;
    c->built = true;
    const size_t bytes = (size_t)c->mask_w * (size_t)c->mask_h;
    c->mask = malloc(bytes);
    if (!c->mask) {
        c->mask_w = c->mask_h = 0;
        return;
    }
    const float r = (float)radius;
    const float half_w = (float)width * 0.5f;
    const float half_h = (float)height * 0.5f;
    const float spread_f = (float)spread;
    for (int my = 0; my < c->mask_h; my++) {
        const float dy = fabsf((float)my + 0.5f - half_h) - (half_h - r);
        for (int mx = 0; mx < c->mask_w; mx++) {
            const float dx = fabsf((float)mx + 0.5f - half_w) - (half_w - r);
            const float outside_x = dx > 0.0f ? dx : 0.0f;
            const float outside_y = dy > 0.0f ? dy : 0.0f;
            const float inside_x = dx < 0.0f ? dx : 0.0f;
            const float inside_y = dy < 0.0f ? dy : 0.0f;
            const float inside = inside_x > inside_y ? inside_x : inside_y;
            const float distance =
                outside_x * outside_x + outside_y * outside_y > 0.0f
                    ? sqrtf(outside_x * outside_x + outside_y * outside_y) + inside - r
                    : inside - r;
            unsigned char value = 0;
            if (distance > 0.0f && distance < spread_f) {
                float falloff = 1.0f - distance / spread_f;
                falloff *= falloff;
                const int a = clamp_int((int)(falloff * 255.0f + 0.5f), 0, 255);
                value = (unsigned char)a;
            }
            c->mask[(size_t)my * (size_t)c->mask_w + (size_t)mx] = value;
        }
    }
}

void ui_shadow(Ui* ui, int x, int y, int width, int height, int radius,
               int spread, int alpha) {
    if (width <= 0 || height <= 0 || spread <= 0 || alpha <= 0)
        return;
    radius = clamp_int(radius, 0, (width < height ? width : height) / 2);
    shadow_mask_prepare(&g_shadow_mask, width, height, radius, spread);
    if (!g_shadow_mask.mask || g_shadow_mask.mask_w <= 0)
        return;
    for (int my = 0; my < g_shadow_mask.mask_h; my++) {
        const int py = y - spread + my;
        if (py < 0 || py >= UI_HEIGHT)
            continue;
        const unsigned char* row =
            g_shadow_mask.mask + (size_t)my * (size_t)g_shadow_mask.mask_w;
        for (int mx = 0; mx < g_shadow_mask.mask_w; mx++) {
            if (!row[mx])
                continue;
            const int px = x - spread + mx;
            if (px < 0 || px >= UI_WIDTH)
                continue;
            const int a = (int)row[mx] * alpha / 255;
            if (a > 0)
                put_pixel(ui, px, py, RGBA8(0, 0, 0, (u32)a));
        }
    }
}
void ui_line(Ui* ui, int x0, int y0, int x1, int y1, int thickness, u32 color) {
    if (thickness <= 0)
        return;
    const float dx = (float)(x1 - x0);
    const float dy = (float)(y1 - y0);
    const float length_sq = dx * dx + dy * dy;
    const float half = (float)thickness * 0.5f;
    const int pad = thickness + 1;
    const int min_x = clamp_int((x0 < x1 ? x0 : x1) - pad, 0, UI_WIDTH - 1);
    const int max_x = clamp_int((x0 > x1 ? x0 : x1) + pad, 0, UI_WIDTH - 1);
    const int min_y = clamp_int((y0 < y1 ? y0 : y1) - pad, 0, UI_HEIGHT - 1);
    const int max_y = clamp_int((y0 > y1 ? y0 : y1) + pad, 0, UI_HEIGHT - 1);
    for (int py = min_y; py <= max_y; py++) {
        for (int px = min_x; px <= max_x; px++) {
            float t = 0.0f;
            if (length_sq > 0.0f) {
                t = (((float)px + 0.5f - (float)x0) * dx +
                     ((float)py + 0.5f - (float)y0) * dy) / length_sq;
                if (t < 0.0f) t = 0.0f;
                if (t > 1.0f) t = 1.0f;
            }
            const float qx = (float)x0 + t * dx;
            const float qy = (float)y0 + t * dy;
            const float ddx = (float)px + 0.5f - qx;
            const float ddy = (float)py + 0.5f - qy;
            const float distance = sqrtf(ddx * ddx + ddy * ddy) - half;
            blend_cov(ui, px, py, color, 0.5f - distance);
        }
    }
}

void ui_circle(Ui* ui, int center_x, int center_y, int radius, u32 color) {
    if (radius <= 0)
        return;
    const float r = (float)radius;
    for (int row = -radius; row <= radius; row++) {
        const float dy = (float)row + 0.5f;
        const float remaining = r * r - dy * dy;
        if (remaining <= 0.0f)
            continue;
        const float half = sqrtf(remaining);
        fill_span_f(ui, (float)center_x - half, (float)center_x + half,
                    center_y + row, color);
    }
}

int ui_init(Ui* ui, char* err, size_t err_size) {
    glyph_cache_clear();
    memset(ui, 0, sizeof(*ui));
    Result rc = plInitialize(PlServiceType_User);
    if (R_FAILED(rc)) {
        if (err && err_size)
            snprintf(err, err_size, "plInitialize failed 0x%x", rc);
        return -1;
    }
    ui->pl_open = true;
    rc = plGetSharedFontByType(&ui->font_data, PlSharedFontType_Standard);
    if (R_FAILED(rc)) {
        if (err && err_size)
            snprintf(err, err_size, "shared font failed 0x%x", rc);
        ui_exit(ui);
        return -1;
    }
    ui->font = calloc(1, sizeof(stbtt_fontinfo));
    if (!ui->font || !stbtt_InitFont(ui->font, ui->font_data.address, 0)) {
        if (err && err_size)
            snprintf(err, err_size, "cannot parse shared font");
        ui_exit(ui);
        return -1;
    }
    rc = framebufferCreate(&ui->framebuffer, nwindowGetDefault(), UI_WIDTH, UI_HEIGHT,
                           PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) {
        if (err && err_size)
            snprintf(err, err_size, "framebufferCreate failed 0x%x", rc);
        ui_exit(ui);
        return -1;
    }
    framebufferMakeLinear(&ui->framebuffer);
    ui->framebuffer_open = true;
    return 0;
}

void ui_exit(Ui* ui) {
    if (ui->framebuffer_open) {
        framebufferClose(&ui->framebuffer);
        ui->framebuffer_open = false;
    }
    free(ui->font);
    ui->font = NULL;
    glyph_cache_clear();
    if (ui->pl_open) {
        plExit();
        ui->pl_open = false;
    }
}

void ui_clip_set(Ui* ui, int x, int y, int width, int height) {
    if (!ui)
        return;
    if (width <= 0 || height <= 0) {
        ui_clip_clear(ui);
        return;
    }
    int x0 = x;
    int y0 = y;
    int x1 = x + width;
    int y1 = y + height;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > UI_WIDTH) x1 = UI_WIDTH;
    if (y1 > UI_HEIGHT) y1 = UI_HEIGHT;
    ui->clip_x0 = x0;
    ui->clip_y0 = y0;
    ui->clip_x1 = x1 > x0 ? x1 : x0;
    ui->clip_y1 = y1 > y0 ? y1 : y0;
    ui->clip_active = true;
}

void ui_clip_clear(Ui* ui) {
    if (!ui)
        return;
    ui->clip_active = false;
    ui->clip_x0 = 0;
    ui->clip_y0 = 0;
    ui->clip_x1 = UI_WIDTH;
    ui->clip_y1 = UI_HEIGHT;
}

void ui_begin(Ui* ui) {
    ui->frame_start_ms = monotonic_ms();
    ui->pixels = framebufferBegin(&ui->framebuffer, &ui->stride);
    ui->active = ui->pixels != NULL;
    ui_clip_clear(ui);
}

void ui_end(Ui* ui) {
    if (ui->active) {
        framebufferEnd(&ui->framebuffer);
        ui->active = false;
    }
    ui->last_frame_ms = (float)(monotonic_ms() - ui->frame_start_ms);
}

void ui_clear(Ui* ui, u32 color) {
    if (!ui->active)
        return;
    const u32 pitch = ui->stride / 4;
    const unsigned char b0 = (unsigned char)(color & 0xff);
    const bool uniform = b0 == (unsigned char)((color >> 8) & 0xff) &&
                         b0 == (unsigned char)((color >> 16) & 0xff) &&
                         b0 == (unsigned char)((color >> 24) & 0xff);
    for (u32 y = 0; y < UI_HEIGHT; y++) {
        u32* row = ui->pixels + (size_t)y * pitch;
        if (uniform) {
            memset(row, b0, (size_t)UI_WIDTH * sizeof(u32));
            continue;
        }
        for (u32 x = 0; x + 1 < UI_WIDTH; x += 2) {
            row[x] = color;
            row[x + 1] = color;
        }
    }
}

void ui_rect(Ui* ui, int x, int y, int width, int height, u32 color) {
    if (width <= 0 || height <= 0)
        return;
    for (int row = y; row < y + height; row++)
        fill_span(ui, x, x + width, row, color);
}

static float font_scale(const Ui* ui, int pixel_height) {
    return stbtt_ScaleForPixelHeight(ui->font, (float)pixel_height);
}

int ui_text_width(Ui* ui, const char* text, int pixel_height) {
    if (!text || !*text)
        return 0;
    const float scale = font_scale(ui, pixel_height);
    const char* cursor = text;
    float width = 0;
    unsigned previous = 0;
    for (;;) {
        const unsigned codepoint = utf8_next(&cursor);
        if (!codepoint)
            break;
        int advance = 0;
        int bearing = 0;
        stbtt_GetCodepointHMetrics(ui->font, (int)codepoint, &advance, &bearing);
        width += advance * scale;
        if (previous)
            width += stbtt_GetCodepointKernAdvance(ui->font, (int)previous, (int)codepoint) * scale;
        previous = codepoint;
    }
    return (int)(width + 0.5f);
}

void ui_text(Ui* ui, int x, int y, const char* text, int pixel_height, u32 color) {
    if (!text || !*text)
        return;
    const float scale = font_scale(ui, pixel_height);
    int ascent = 0;
    int descent = 0;
    int line_gap = 0;
    stbtt_GetFontVMetrics(ui->font, &ascent, &descent, &line_gap);
    const int baseline = y + (int)(ascent * scale + 0.5f);
    const char* cursor = text;
    float pen = (float)x;
    unsigned previous = 0;
    for (;;) {
        const unsigned codepoint = utf8_next(&cursor);
        if (!codepoint)
            break;
        int advance = 0;
        int bearing = 0;
        stbtt_GetCodepointHMetrics(ui->font, (int)codepoint, &advance, &bearing);
        if (previous)
            pen += stbtt_GetCodepointKernAdvance(ui->font, (int)previous, (int)codepoint) * scale;
        const GlyphCacheEntry* glyph = glyph_for(ui, codepoint, pixel_height, scale);
        if (glyph && glyph->bitmap) {
            const int draw_x = (int)(pen + 0.5f) + glyph->xoff;
            const int draw_y = baseline + glyph->yoff;
            for (int row = 0; row < glyph->height; row++) {
                for (int column = 0; column < glyph->width; column++) {
                    const u32 coverage = glyph->bitmap[row * glyph->width + column];
                    if (!coverage)
                        continue;
                    const u32 alpha = (coverage * (color >> 24)) / 255;
                    put_pixel(ui, draw_x + column, draw_y + row,
                              (color & 0x00ffffff) | (alpha << 24));
                }
            }
        }
        pen += advance * scale;
        previous = codepoint;
    }
}

void ui_text_truncated(Ui* ui, int x, int y, const char* text, int pixel_height,
                       u32 color, int max_width) {
    if (!text)
        return;
    const float scale = font_scale(ui, pixel_height);
    const char* cursor = text;
    char output[256];
    size_t used = 0;
    float width = 0;
    unsigned previous = 0;
    for (;;) {
        const char* start = cursor;
        const unsigned codepoint = utf8_next(&cursor);
        if (!codepoint)
            break;
        int advance = 0;
        int bearing = 0;
        stbtt_GetCodepointHMetrics(ui->font, (int)codepoint, &advance, &bearing);
        float add = advance * scale;
        if (previous)
            add += stbtt_GetCodepointKernAdvance(ui->font, (int)previous, (int)codepoint) * scale;
        if (width + add > (float)max_width && used)
            break;
        const size_t bytes = (size_t)(cursor - start);
        if (used + bytes >= sizeof(output))
            break;
        memcpy(output + used, start, bytes);
        used += bytes;
        width += add;
        previous = codepoint;
    }
    output[used] = '\0';
    ui_text(ui, x, y, output, pixel_height, color);
}

void ui_text_wrap(Ui* ui, int x, int y, const char* text, int pixel_height,
                  u32 color, int max_width, int max_lines, int line_height) {
    if (!text)
        return;
    const float scale = font_scale(ui, pixel_height);
    char line[256];
    size_t used = 0;
    float width = 0;
    unsigned previous = 0;
    int lines = 0;
    const char* cursor = text;
    while (*cursor && lines < max_lines) {
        const char* start = cursor;
        const unsigned codepoint = utf8_next(&cursor);
        if (codepoint == '\n') {
            line[used] = '\0';
            ui_text(ui, x, y + lines * line_height, line, pixel_height, color);
            used = 0;
            width = 0;
            previous = 0;
            lines++;
            continue;
        }
        int advance = 0;
        int bearing = 0;
        stbtt_GetCodepointHMetrics(ui->font, (int)codepoint, &advance, &bearing);
        float add = advance * scale;
        if (previous)
            add += stbtt_GetCodepointKernAdvance(ui->font, (int)previous, (int)codepoint) * scale;
        if (width + add > (float)max_width && used) {
            line[used] = '\0';
            ui_text(ui, x, y + lines * line_height, line, pixel_height, color);
            lines++;
            used = 0;
            width = 0;
            previous = 0;
            if (lines >= max_lines)
                break;
        }
        const size_t bytes = (size_t)(cursor - start);
        if (used + bytes >= sizeof(line))
            break;
        memcpy(line + used, start, bytes);
        used += bytes;
        width += add;
        previous = codepoint;
    }
    if (used && lines < max_lines) {
        line[used] = '\0';
        ui_text(ui, x, y + lines * line_height, line, pixel_height, color);
    }
}

void ui_markdown_wrap(Ui* ui, int x, int y, const char* text, int pixel_height,
                      u32 color, int max_width, int max_lines, int line_height) {
    if (!text)
        return;
    char plain[1024];
    size_t used = 0;
    int line_start = 1;
    for (const char* p = text; *p && used + 1 < sizeof(plain); p++) {
        if (*p == '\n') {
            plain[used++] = '\n';
            line_start = 1;
            continue;
        }
        if (line_start) {
            while (*p == ' ' || *p == '\t' || *p == '#' || *p == '>')
                p++;
            if (*p == '-' || *p == '*') {
                while (*p == '-' || *p == '*')
                    p++;
                if (*p == ' ') {
                    plain[used++] = '\xE2';
                    if (used + 2 < sizeof(plain)) {
                        plain[used++] = '\x80';
                        plain[used++] = '\xA2';
                    }
                }
            }
            line_start = 0;
        }
        if ((p[0] == '*' && p[1] == '*') || (p[0] == '_' && p[1] == '_')) {
            p++;
            continue;
        }
        if (*p == '`')
            continue;
        if (p[0] == '!' && p[1] == '[') {
            while (*p && *p != ')' && *p != '\n')
                p++;
            continue;
        }
        if (*p == '[') {
            const char* close = strchr(p, ']');
            if (close && close[1] == '(') {
                for (const char* label = p + 1; label < close && used + 1 < sizeof(plain); label++)
                    plain[used++] = *label;
                p = close;
                while (*p && *p != ')' && *p != '\n')
                    p++;
                continue;
            }
        }
        if (*p == '<') {
            const char* close = strchr(p, '>');
            if (close) {
                if (strncmp(p + 1, "http://", 7) == 0 || strncmp(p + 1, "https://", 8) == 0) {
                    for (const char* label = p + 1; label < close && used + 1 < sizeof(plain); label++)
                        plain[used++] = *label;
                }
                p = close;
                continue;
            }
        }
        plain[used++] = *p;
    }
    plain[used] = '\0';
    ui_text_wrap(ui, x, y, plain, pixel_height, color, max_width, max_lines, line_height);
}

void ui_image(Ui* ui, int x, int y, int width, int height,
              const u32* pixels, int image_width, int image_height) {
    if (!pixels || image_width <= 0 || image_height <= 0 || width <= 0 || height <= 0)
        return;
    if (width == image_width && height == image_height) {
        for (int row = 0; row < height; row++)
            for (int column = 0; column < width; column++)
                put_pixel(ui, x + column, y + row,
                          pixels[row * image_width + column]);
        return;
    }
    const float scale_x = (float)width / (float)image_width;
    const float scale_y = (float)height / (float)image_height;
    const float scale = scale_x < scale_y ? scale_x : scale_y;
    const int draw_width = (int)(image_width * scale);
    const int draw_height = (int)(image_height * scale);
    const int offset_x = x + (width - draw_width) / 2;
    const int offset_y = y + (height - draw_height) / 2;
    for (int row = 0; row < draw_height; row++) {
        const int source_y = row * image_height / draw_height;
        for (int column = 0; column < draw_width; column++) {
            const int source_x = column * image_width / draw_width;
            put_pixel(ui, offset_x + column, offset_y + row,
                      pixels[source_y * image_width + source_x]);
        }
    }
}

void ui_image_rounded(Ui* ui, int x, int y, int width, int height, int radius,
                      const u32* pixels, int image_width, int image_height) {
    if (!pixels || image_width <= 0 || image_height <= 0 || width <= 0 ||
        height <= 0)
        return;
    radius = clamp_int(radius, 0, (width < height ? width : height) / 2);
    if (radius == 0) {
        ui_image(ui, x, y, width, height, pixels, image_width, image_height);
        return;
    }
    const float scale_x = (float)width / (float)image_width;
    const float scale_y = (float)height / (float)image_height;
    const float scale = scale_x < scale_y ? scale_x : scale_y;
    const int draw_width = (int)(image_width * scale);
    const int draw_height = (int)(image_height * scale);
    const int offset_x = x + (width - draw_width) / 2;
    const int offset_y = y + (height - draw_height) / 2;
    for (int row = 0; row < draw_height; row++) {
        const int source_y = row * image_height / draw_height;
        const int target_y = offset_y + row;
        const float inset = rounded_inset(target_y - y, height, radius);
        const float left = (float)x + inset;
        const float right = (float)(x + width) - inset;
        for (int column = 0; column < draw_width; column++) {
            const int source_x = column * image_width / draw_width;
            const int target_x = offset_x + column;
            const float center = (float)target_x + 0.5f;
            float coverage = 1.0f;
            if (center < left)
                continue;
            if (center > right)
                continue;
            if (center < left + 1.0f)
                coverage = center - left;
            else if (center > right - 1.0f)
                coverage = right - center;
            blend_cov(ui, target_x, target_y,
                      pixels[source_y * image_width + source_x], coverage);
        }
    }
}

int ui_gif_load_memory(const unsigned char* data, size_t size, UiGif* out) {
    memset(out, 0, sizeof(*out));
    if (!data || !size || size > 16 * 1024 * 1024)
        return -1;
    int* delays = NULL;
    int width = 0;
    int height = 0;
    int frames = 0;
    int channels = 0;
    unsigned char* decoded = stbi_load_gif_from_memory(
        data, (int)size, &delays, &width, &height, &frames, &channels, 4);
    if (!decoded || !delays || width <= 0 || height <= 0 || frames <= 0 ||
        width > 640 || height > 640 || frames > 512) {
        stbi_image_free(decoded);
        free(delays);
        return -1;
    }
    const size_t count = (size_t)width * (size_t)height * (size_t)frames;
    u32* pixels = malloc(count * sizeof(u32));
    if (!pixels) {
        stbi_image_free(decoded);
        free(delays);
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        pixels[i] = RGBA8(decoded[i * 4 + 0], decoded[i * 4 + 1],
                          decoded[i * 4 + 2], decoded[i * 4 + 3]);
    }
    stbi_image_free(decoded);
    out->pixels = pixels;
    out->delays = delays;
    out->width = width;
    out->height = height;
    out->frame_count = frames;
    return 0;
}

void ui_gif_free(UiGif* gif) {
    if (!gif)
        return;
    free(gif->pixels);
    free(gif->delays);
    memset(gif, 0, sizeof(*gif));
}

int ui_load_image(const char* path, u32** pixels, int* width, int* height) {
    *pixels = NULL;
    *width = 0;
    *height = 0;
    struct stat status;
    if (stat(path, &status) != 0 || status.st_size > 8 * 1024 * 1024)
        return -1;
    int image_width = 0;
    int image_height = 0;
    int channels = 0;
    if (!stbi_info(path, &image_width, &image_height, &channels))
        return -1;
    if (image_width <= 0 || image_height <= 0 ||
        image_width > 2048 || image_height > 2048)
        return -1;
    unsigned char* decoded = stbi_load(path, &image_width, &image_height, &channels, 4);
    if (!decoded)
        return -1;
    u32* output = malloc((size_t)image_width * (size_t)image_height * sizeof(u32));
    if (!output) {
        stbi_image_free(decoded);
        return -1;
    }
    for (int i = 0; i < image_width * image_height; i++) {
        output[i] = RGBA8(decoded[i * 4 + 0], decoded[i * 4 + 1],
                          decoded[i * 4 + 2], decoded[i * 4 + 3]);
    }
    stbi_image_free(decoded);
    *pixels = output;
    *width = image_width;
    *height = image_height;
    return 0;
}

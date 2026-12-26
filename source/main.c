// SPDX-License-Identifier: MIT
// All NRO Store: a homebrew package browser for SD-card NROs and assets.
// It downloads GitHub releases/archives, verifies optional SHA-256, and installs
// them under sdmc:/switch (or an explicit /iz2s module path). No NSP/NAND content.
#include <switch.h>
#include <switch/arm/counter.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "archive.h"
#include "favorites.h"
#include "file_browser.h"
#include "safe_update.h"
#include "catalog.h"
#include "github.h"
#include "http.h"
#include "transfer_server.h"
#include "mtp_server.h"
#include "usbmtp/status.h"
#include "json_util.h"
#include "manifest.h"
#include "release.h"
#include "readme.h"
#include "repos.h"
#include "settings.h"
#include "shortcuts.h"
#include "text_util.h"
#include "theme.h"
#include "ui.h"
#include "version.h"
#include "zip.h"

/* Public brand. The on-disk folder, catalog name and update repository stay
 * "allnrostore" is the canonical name. Legacy "sw2store" paths are migrated. */
#define APP_BRAND "All NRO Store v" APP_VERSION
#define APP_BRAND_TOP "ALL NRO"
#define APP_BRAND_BOTTOM "STORE"

#define BREWSTORE_ROOT "sdmc:/allnrostore"
#define LEGACY_SW2STORE_ROOT "sdmc:/sw2store"
#define LEGACY_BREWSTORE_ROOT "sdmc:/brewstore"
#define LEGACY_BREWSTORE_ROOT_2 "sdmc:/switch/brewstore"
#define MANIFEST_PATH BREWSTORE_ROOT "/packages.json"
#define CACHE_DIR BREWSTORE_ROOT "/cache"
#define ICON_DIR CACHE_DIR "/icons"
#define ASSET_CACHE_DIR CACHE_DIR "/assets"
#define REPO_CACHE_DIR CACHE_DIR "/repos"
#define REPOS_PATH BREWSTORE_ROOT "/repos.json"
#define TEST_REPO_PATH BREWSTORE_ROOT "/test-repo.json"
#define INSTALLED_DIR BREWSTORE_ROOT "/installed"
#define ERROR_LOG_PATH BREWSTORE_ROOT "/allnrostore.log"
#define LEGACY_ERROR_LOG_PATH LEGACY_SW2STORE_ROOT "/sw2store.log"
#define README_DIR CACHE_DIR "/readme"
#define SETTINGS_PATH BREWSTORE_ROOT "/settings.json"
#define SHORTCUTS_PATH "sdmc:/switch/shortcuts.txt"
/* hbMenu lists every /switch subfolder as a folder tile and has no hide
 * option, so each app keeps the standard layout /switch/<name>/<name>.nro with
 * its data next to it. The self-update still targets the file that was really
 * launched. */
#define SELF_NRO_PATH "sdmc:/switch/allnrostore/allnrostore.nro"
#define LEGACY_SELF_NRO_PATH_2 "sdmc:/switch/sw2store/sw2store.nro"
#define DEFAULT_REPO_URL "https://raw.githubusercontent.com/theeteempire/allnrostore-catalog/refs/heads/main/catalog.json"
#define LEGACY_DEFAULT_REPO_URL_2 "https://raw.githubusercontent.com/theeteempire/allnrostore-catalog/refs/heads/main/catalog.json"
#define LEGACY_DEFAULT_REPO_URL "https://raw.githubusercontent.com/HerXayah/brewstore-repo/main/catalog.json"
#define ASSET_URL_BASE "https://raw.githubusercontent.com/HerXayah/brewstore/main/assets/"
#define PROGRESS_ASSET_COUNT 6
static const char* const kProgressAssets[PROGRESS_ASSET_COUNT] = {
    "lisa-imai.gif",
    "lisa-imai-imai-lisa.gif",
    "lisa-imai-bang-dream.gif",
    "lisa-imai-bandori.gif",
    "lisa-imai-bang-dream-2.gif",
    "lisa-imai-yukina-minato.gif",
};
#define VISIBLE_COLUMNS 3
#define VISIBLE_ROWS 2
#define VISIBLE_COUNT (VISIBLE_COLUMNS * VISIBLE_ROWS)
#define LIST_VISIBLE_COUNT 8
#define REPO_VISIBLE_ROWS 10
#define VERSION_VISIBLE_ROWS 8
#define CONTENT_TOP 112
#define CONTENT_HEIGHT 512
#define LIST_ROW_HEIGHT 64
#define CARD_ROW_HEIGHT 264
#define CARD_HEIGHT 248
/* V3 shop layout: a persistent navigation rail on the left, the package grid
 * in the middle and the detail column on the right. */
#define SIDEBAR_WIDTH 168
#define CONTENT_X SIDEBAR_WIDTH
#define CONTENT_VIEW_WIDTH 740
#define GRID_X (CONTENT_X + 14)
#define CARD_WIDTH 232
#define CARD_GAP 14
#define GRID_PITCH (CARD_WIDTH + CARD_GAP)
#define DETAIL_X 936
#define DETAIL_WIDTH 312
#define CARD_RADIUS 18
/* Small catalogs load every icon behind a progress screen. Larger ones only
 * load the visible page plus one page ahead while scrolling. */
#define ICON_LAZY_THRESHOLD 150
#define MAX_NRO_PATH 1024

extern const u8 lisa_imai_gif[];
extern const u32 lisa_imai_gif_size;
extern const u8 app_icon_jpg[];
extern const u32 app_icon_jpg_size;
static u32* g_app_icon_pixels;
static int g_app_icon_w;
static int g_app_icon_h;
static bool g_app_icon_loaded;

/* V3 "Aurora" palette. Every screen reads these, so the whole app moves to the
 * new indigo/violet identity instead of only the shop page. */
static u32 COLOR_BACKGROUND = RGBA8(9, 12, 20, 255);
static u32 COLOR_BACKGROUND_ALT = RGBA8(20, 24, 44, 255);
static u32 COLOR_PANEL = RGBA8(15, 19, 30, 255);
static u32 COLOR_PANEL_ALT = RGBA8(23, 28, 43, 255);
static u32 COLOR_CARD = RGBA8(23, 28, 43, 255);
static u32 COLOR_CARD_HOVER = RGBA8(36, 45, 68, 255);
static u32 COLOR_OUTLINE = RGBA8(52, 62, 90, 255);
static u32 COLOR_ACCENT = RGBA8(112, 140, 255, 255);
static u32 COLOR_ACCENT_ALT = RGBA8(178, 124, 255, 255);
static u32 COLOR_ACCENT_DIM = RGBA8(43, 54, 112, 255);
static u32 COLOR_TEXT = RGBA8(238, 242, 252, 255);
static u32 COLOR_MUTED = RGBA8(146, 157, 182, 255);
static u32 COLOR_GREEN = RGBA8(86, 222, 168, 255);
static u32 COLOR_RED = RGBA8(255, 110, 116, 255);
static u32 COLOR_UPDATE = RGBA8(255, 184, 76, 255);
static u32 COLOR_UPDATE_DIM = RGBA8(90, 58, 16, 255);
static u32 COLOR_REINSTALL = RGBA8(96, 200, 255, 255);
static u32 COLOR_REINSTALL_DIM = RGBA8(28, 62, 96, 255);

typedef struct {
    const char* name;
    u32 bg;
    u32 bg_alt;
    u32 panel;
    u32 panel_alt;
    u32 card;
    u32 card_hover;
    u32 outline;
    u32 accent;
    u32 accent_alt;
    u32 accent_dim;
    u32 muted;
} UiThemePreset;

static const UiThemePreset kUiThemes[] = {
    {"Aurora",      RGBA8(10,12,28,255),  RGBA8(28,18,52,255),  RGBA8(16,20,38,255), RGBA8(26,28,52,255), RGBA8(24,28,48,255), RGBA8(42,44,78,255), RGBA8(70,72,120,255), RGBA8(112,140,255,255), RGBA8(255,120,200,255), RGBA8(48,44,96,255),  RGBA8(156,160,196,255)},
    {"Ocean",       RGBA8(6,14,26,255),   RGBA8(10,34,56,255),  RGBA8(10,22,38,255), RGBA8(14,34,56,255), RGBA8(14,30,50,255), RGBA8(22,52,82,255), RGBA8(40,90,130,255), RGBA8(80,200,255,255),  RGBA8(120,255,220,255), RGBA8(20,70,100,255), RGBA8(140,180,200,255)},
    {"Sunset",      RGBA8(30,10,18,255),  RGBA8(60,20,28,255),  RGBA8(40,16,24,255), RGBA8(58,24,34,255), RGBA8(52,22,32,255), RGBA8(82,34,46,255), RGBA8(120,60,70,255), RGBA8(255,140,100,255), RGBA8(255,210,120,255), RGBA8(100,44,40,255), RGBA8(210,160,150,255)},
    {"Forest",      RGBA8(8,18,12,255),   RGBA8(14,40,28,255),  RGBA8(12,26,20,255), RGBA8(18,38,30,255), RGBA8(18,36,28,255), RGBA8(30,60,46,255), RGBA8(50,96,74,255),  RGBA8(120,230,150,255), RGBA8(220,230,120,255), RGBA8(30,80,54,255),  RGBA8(150,185,160,255)},
    {"Candy",       RGBA8(26,10,28,255),  RGBA8(52,18,54,255),  RGBA8(38,16,42,255), RGBA8(56,24,60,255), RGBA8(52,22,56,255), RGBA8(78,34,82,255), RGBA8(120,58,126,255),RGBA8(255,120,210,255), RGBA8(120,210,255,255), RGBA8(90,40,100,255), RGBA8(210,160,210,255)},
    {"Graphite",    RGBA8(14,14,16,255),  RGBA8(28,28,34,255),  RGBA8(20,20,24,255), RGBA8(30,30,36,255), RGBA8(28,28,34,255), RGBA8(44,44,54,255), RGBA8(78,78,92,255),  RGBA8(255,190,90,255),  RGBA8(255,120,120,255), RGBA8(80,60,40,255),  RGBA8(170,170,180,255)},
};
#define UI_THEME_COUNT ((int)(sizeof(kUiThemes) / sizeof(kUiThemes[0])))

static void apply_ui_theme(int index) {
    if (index < 0) index = 0;
    if (index >= UI_THEME_COUNT) index = index % UI_THEME_COUNT;
    const UiThemePreset* t = &kUiThemes[index];
    COLOR_BACKGROUND = t->bg;
    COLOR_BACKGROUND_ALT = t->bg_alt;
    COLOR_PANEL = t->panel;
    COLOR_PANEL_ALT = t->panel_alt;
    COLOR_CARD = t->card;
    COLOR_CARD_HOVER = t->card_hover;
    COLOR_OUTLINE = t->outline;
    COLOR_ACCENT = t->accent;
    COLOR_ACCENT_ALT = t->accent_alt;
    COLOR_ACCENT_DIM = t->accent_dim;
    COLOR_MUTED = t->muted;
}

#define CARD_ICON_SIZE 88

static bool is_protected_path(const char* path) {
    static const char* const protected_paths[] = {
        "sdmc:/hbmenu.nro",
        "sdmc:/switch/ounceshell/ounceshell.nro",
        "sdmc:/switch/sw2transfer/sw2transfer.nro",
        "sdmc:/switch/allnrostore/allnrostore.nro",
    };
    for (size_t i = 0; i < sizeof(protected_paths) / sizeof(protected_paths[0]); i++) {
        if (strcasecmp(path, protected_paths[i]) == 0)
            return true;
    }
    return false;
}

typedef struct {
    char name[64];
    u32* pixels;
    int width;
    int height;
} CachedIcon;

static HbPackageList g_manifest;
static RepoList g_repos;
static int g_selected;
enum { FILTER_ALL = 0, FILTER_UPDATES, FILTER_INSTALLED, FILTER_NOT_INSTALLED, FILTER_FAVORITES, FILTER_DISCOVER, FILTER_COUNT };
static Favorites g_favorites;
static bool g_favorites_ready;
static Favorites g_queue_saved;
static bool g_queue_ready;
#define QUEUE_PATH BREWSTORE_ROOT "/queue.txt"
static bool package_is_new(const HbPackage* package);
#define FAVORITES_PATH BREWSTORE_ROOT "/favorites.txt"
static int g_filter;
enum {
    CAT_ALL = 0, CAT_SYSTEM, CAT_EMULATORS, CAT_MEDIA,
    CAT_NETWORK, CAT_PORTS, CAT_OTHER, CAT_COUNT
};
static int g_category;
static const char* const kCategoryIds[CAT_COUNT] = {
    "all", "system", "emulator", "media", "network", "ports", "other"
};
static const char* const kCategoryNames[CAT_COUNT] = {
    "All", "System", "Emulators", "Media", "Network", "Ports", "Other"
};
static u32 kCategoryColors[CAT_COUNT] = {
    RGBA8(112, 140, 255, 255), RGBA8(120, 180, 255, 255), RGBA8(196, 150, 255, 255),
    RGBA8(255, 190, 110, 255), RGBA8(110, 220, 255, 255),
    RGBA8(255, 140, 190, 255), RGBA8(146, 157, 182, 255)
};
static HbPackage** g_visible;
static int g_visible_count;
static int g_visible_capacity;
static bool g_visible_dirty = true;
static char (*g_marked)[64];
static int g_marked_count;
static int g_marked_capacity;
enum { SORT_NAME = 0, SORT_AUTHOR, SORT_UPDATED, SORT_CATEGORY, SORT_DOWNLOADS };
static int g_sort;
static bool g_sort_reverse;
static bool g_context_menu;
static int g_context_selected;
static bool g_sort_picker;
static int g_sort_picker_selected;
static void save_nav_state_now(void);
static PadState* g_pad;
static bool g_return_to_repos;
static bool g_batch_active;
static bool g_batch_stop;
static int g_batch_index;
static int g_batch_total;
static int g_batch_completed;
static int g_scroll_page;
static bool g_list_view;
static bool g_repo_manager;
static bool g_versions_screen;
static bool g_icon_load_all_screen;
static int g_version_selected;
static int g_version_scroll;
static int g_version_count;
static ReleaseChoice g_version_choices[RELEASE_CHOICES_MAX];
static HbPackage* g_version_package;
static bool g_settings_screen;
static int g_setting_row;
static char g_search[96];
enum {
    CONFIRM_NONE = 0,
    CONFIRM_DISABLE_REPO,
    CONFIRM_ENABLE_REPO,
    CONFIRM_REMOVE_TEST,
    CONFIRM_DELETE_LOG,
    CONFIRM_DELETE_APP,
    CONFIRM_SELF_UPDATE,
    CONFIRM_UPDATE_ALL,
    CONFIRM_RESTART_SELF_UPDATE
};
static int g_confirm_action;
static int g_confirm_index;
static bool g_confirm_yes;
static int g_pending_update_count;
static bool g_update_prompt_shown;
static HbPackage* g_delete_package;
static char g_delete_path[MAX_NRO_PATH];
static AppSettings g_settings;
static FILE* g_catalog_log;
static FILE* g_error_log;
static bool g_log_screen;
static int g_log_scroll;

#ifndef APP_VERSION
#define APP_VERSION "5.1.0"
#endif
#define SELF_UPDATE_REPO "https://github.com/theeteempire/allnrostore"
#define LEGACY_SELF_UPDATE_REPO "https://github.com/theeteempire/sw2store"
static char g_self_update_url[1024];
static char g_self_update_version[64];
static char g_self_update_asset[128];
/* Real path of the .nro currently running. Self-update and relaunch always
 * target this file, so updates follow the app wherever the user keeps it. */
static char g_self_nro_path[MAX_NRO_PATH] = SELF_NRO_PATH;
static bool self_update_prompt_seen_for(const char* version) {
    char path[768];
    snprintf(path, sizeof(path), "%s/seen_self_update.txt", BREWSTORE_ROOT);
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    char buf[64] = {0};
    fgets(buf, sizeof(buf), f);
    fclose(f);
    buf[strcspn(buf, "\r\n")] = 0;
    return version && version[0] && strcmp(buf, version) == 0;
}
static void mark_self_update_prompt_seen(const char* version) {
    char path[768];
    snprintf(path, sizeof(path), "%s/seen_self_update.txt", BREWSTORE_ROOT);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fputs(version ? version : "", f);
    fclose(f);
}

static char g_self_update_sha[65];
static bool g_self_update_available;
static unsigned long long g_su_received;
static unsigned long long g_su_total;
static u64 g_su_start_tick;
static u64 g_su_last_draw_tick;
static int g_su_last_percent;
static bool g_quit;
static bool g_ignore_b;
static int g_repo_selected;
static int g_repo_scroll;
static bool g_network_ready;
static TransferServer* g_transfer_server;
static bool g_transfer_enabled = false;
/* Set while the HTTP server is paused so USB device mode gets the whole CPU. */
static bool g_wifi_paused_for_usb;
static bool g_show_transfer_panel = false;
static int g_workspace_view; /* 1 queue, 2 files, 3 diagnostics */
static int g_workspace_selected;
static FileBrowser g_files;
static MtpServerStatus g_mtp_status;
static int g_transfer_scroll = 0;
/* 0 = Wi-Fi (HTTP, port 7777), 1 = USB device mode (MTP). */
static int g_transfer_tab = 0;
/* USB link meter sampled from the MTP counters on every panel redraw. */
#define USB_HISTORY_SAMPLES 48
typedef struct {
    uint64_t last_tick;
    unsigned long long last_bytes;
    float bps;
    float peak;
    float history[USB_HISTORY_SAMPLES];
    int head;
    int count;
} UsbLinkMeter;
static UsbLinkMeter g_usb_meter;
static uint64_t g_remote_buttons_down = 0;
static bool g_remote_touch_pending = false;
static int g_remote_touch_x;
static int g_remote_touch_y;
static float g_auto_sync_elapsed_ms = 0.0f;
static char g_status[256];
static char g_manifest_error[256];
static bool g_cache_corrupt;
static UiGif g_progress_gif;
static bool g_progress_gif_loaded;
static int g_progress_gif_frame;
static u64 g_progress_gif_next_tick;
/* Keep decoded icons for the whole catalog. Each entry is 96x96 RGBA, so a
 * few hundred icons still fit comfortably and pointers stay valid while the
 * background worker adds more. */
#define ICON_MAX_CACHE 768
#define ICON_SNAPSHOT_MAX (LIST_VISIBLE_COUNT * 2 + 4)
#define AUTO_SYNC_INTERVAL_MS (1u * 60u * 60u * 1000u) /* hourly */
static CachedIcon g_icons[ICON_MAX_CACHE];
static int g_icon_count;
static Mutex g_icon_lock;
static Mutex g_icon_snapshot_lock;
static char g_icon_targets[ICON_SNAPSHOT_MAX][64];
static int g_icon_target_count;
static Ui* g_ui;
static u64 g_previous_keys[4];
/* Screen lock: the applet keeps running (HTTP + MTP workers are untouched)
 * while the LCD backlight is off, so a USB copy continues with the screen
 * dark. Any controller/touch input turns it back on. */
static bool g_keep_awake;
static bool g_screen_off;
static bool g_screen_off_requested;
static bool g_touch_down;
static bool g_touch_moved;
static bool g_touch_handled;
static int g_touch_start_x;
static int g_touch_start_y;
static int g_touch_last_x;
static int g_touch_last_y;
static int g_touch_drag_dy;
static int g_touch_drag_dx;
static int g_touch_scroll_accum;
static int g_touch_category_swipe;
/* Continuous, fractional page position. Positive values reveal the previous
 * page; negative values reveal the next page. All writes happen on the UI
 * thread so draw and hit-test code always sees one coherent value. */
static float g_scroll_pixels;
static float g_scroll_velocity;
static bool g_scroll_settling;
static u64 g_touch_last_tick;

#define MAX_TOUCH_REGIONS 320
typedef enum {
    TCH_NONE = 0,
    TCH_CATEGORY,
    TCH_FILTER,
    TCH_NAV_SETTINGS,
    TCH_TRANSFER_TOGGLE,
    TCH_TRANSFER_TAB_NET,
    TCH_TRANSFER_TAB_USB,
    TCH_TRANSFER_CLOSE,
    TCH_USB_TOGGLE,
    TCH_WIFI_TOGGLE,
    TCH_SCREEN_OFF,
    TCH_ITEM,
    TCH_ITEM_ACTION,
    TCH_SCROLLBAR,
    TCH_DETAIL_INSTALL,
    TCH_DETAIL_DELETE,
    TCH_DETAIL_INFO,
    TCH_CONFIRM_YES,
    TCH_CONFIRM_NO,
    TCH_CONTEXT,
    TCH_CONTEXT_CLOSE,
    TCH_VERSION,
    TCH_VERSION_INSTALL,
    TCH_VERSION_BACK,
    TCH_SETTING,
    TCH_SETTING_REPOS,
    TCH_SETTING_BACK,
    TCH_REPO,
    TCH_REPO_BACK,
    TCH_REPO_ADD,
    TCH_REPO_TEST,
    TCH_REPO_DELETE_LOG,
    TCH_REPO_SUGGEST,
    TCH_FOOTER_INSTALL,
    TCH_FOOTER_DELETE,
    TCH_FOOTER_SYNC,
    TCH_FOOTER_MENU,
    TCH_FOOTER_STATUS,
    TCH_FOOTER_SELECT,
    TCH_FOOTER_VIEW,
    TCH_FOOTER_FIND,
    TCH_FOOTER_VERSIONS,
    TCH_FOOTER_CATEGORY,
    TCH_FOOTER_ICONS,
    TCH_FOOTER_UPDATE_ALL,
    TCH_FOOTER_EXIT,
    TCH_WORKSPACE, TCH_WORKSPACE_TAB, TCH_WORKSPACE_ROW, TCH_WORKSPACE_ACTION,
} TouchKind;

static TouchKind g_touch_start_kind = TCH_NONE;

typedef struct {
    int x;
    int y;
    int width;
    int height;
    TouchKind kind;
    int index;
} TouchRegion;

static TouchRegion g_touch_regions[MAX_TOUCH_REGIONS];
static int g_touch_region_count;
/* Snapshot of the control that was under the finger when it went down. The
 * hit map is rebuilt on every redraw, so a tap must be resolved against this
 * snapshot instead of whatever happens to be at those coordinates later. */
static TouchRegion g_touch_start_region;
static bool g_touch_start_valid;
/* True once this gesture actually moved the list; taps are suppressed then. */
static bool g_touch_scrolled;
/* True when a second finger was seen; a resting thumb is not a tap. */
static bool g_touch_multi;
/* Ignore taps for a moment after a drag/scroll so a finger landing on a
 * sidebar chip right as the list gesture ends cannot activate it. */
static u64 g_tap_suppress_until_tick;

static void touch_targets_clear(void) {
    g_touch_region_count = 0;
}

static void touch_add(int x, int y, int width, int height, TouchKind kind, int index) {
    if (g_touch_region_count >= MAX_TOUCH_REGIONS || width <= 0 || height <= 0)
        return;
    /* Scrolled cards/rows may be drawn partly outside the content viewport;
     * never let those offscreen parts steal taps from the header/footer. */
    if (kind == TCH_ITEM || kind == TCH_ITEM_ACTION || kind == TCH_SCROLLBAR) {
        const int bottom = CONTENT_TOP + CONTENT_HEIGHT;
        if (y < CONTENT_TOP) {
            height -= CONTENT_TOP - y;
            y = CONTENT_TOP;
        }
        if (y + height > bottom)
            height = bottom - y;
    }
    if (height <= 0)
        return;
    TouchRegion* region = &g_touch_regions[g_touch_region_count++];
    region->x = x;
    region->y = y;
    region->width = width;
    region->height = height;
    region->kind = kind;
    region->index = index;
}

static const TouchRegion* touch_hit(int x, int y) {
    for (int i = g_touch_region_count - 1; i >= 0; i--) {
        const TouchRegion* region = &g_touch_regions[i];
        if (x >= region->x && x < region->x + region->width &&
            y >= region->y && y < region->y + region->height)
            return region;
    }
    return NULL;
}

static void touch_mark_handled(void) {
    g_touch_handled = true;
}

/// True when the current gesture began inside the scrollable results viewport.
/// Dragging there always scrolls the list; it can never reach a chip or button.
static bool touch_started_in_list(void) {
    return g_touch_start_x >= CONTENT_X && g_touch_start_x < DETAIL_X - 8 &&
           g_touch_start_y >= CONTENT_TOP &&
           g_touch_start_y < CONTENT_TOP + CONTENT_HEIGHT;
}

static bool touch_poll(int* x, int* y) {
    /* Remote view click -> tap (from web UI). */
    if (g_remote_touch_pending) {
        g_remote_touch_pending = false;
        if (x) *x = g_remote_touch_x;
        if (y) *y = g_remote_touch_y;
        /* mark as handled tap by returning true with coordinates; caller will
         * resolve hit-test normally. */
        return true;
    }
    /* Read every queued sample so a second finger is noticed. Using only one
     * state hid multi-touch completely, which let a resting thumb be treated
     * as a fresh tap on whatever control it happened to cover. */
    HidTouchScreenState batch[8];
    memset(batch, 0, sizeof(batch));
    const s32 got = hidGetTouchScreenStates(batch, 8);
    const HidTouchScreenState* state = NULL;
    for (s32 i = 0; i < got; i++) {
        if (!state || batch[i].sampling_number > state->sampling_number)
            state = &batch[i];
    }
    if (state && state->count > 0) {
        const int tx = (int)state->touches[0].x;
        const int ty = (int)state->touches[0].y;
        const u64 tick = svcGetSystemTick();
        if (!g_touch_down) {
            const TouchRegion* start = touch_hit(tx, ty);
            g_touch_down = true;
            g_touch_moved = false;
            g_touch_handled = false;
            g_touch_scrolled = false;
            g_touch_multi = state->count > 1;
            g_touch_start_x = tx;
            g_touch_start_y = ty;
            g_touch_last_x = tx;
            g_touch_last_y = ty;
            g_touch_drag_dy = 0;
            g_touch_drag_dx = 0;
            g_touch_category_swipe = 0;
            g_touch_scroll_accum = 0;
            g_scroll_velocity = 0.0f;
            g_scroll_settling = false;
            g_touch_last_tick = tick;
            g_touch_start_kind = start ? start->kind : TCH_NONE;
            g_touch_start_valid = start != NULL;
            if (start)
                g_touch_start_region = *start;
            else
                memset(&g_touch_start_region, 0, sizeof(g_touch_start_region));
        } else {
            if (state->count > 1)
                g_touch_multi = true;
            const int delta_y = ty - g_touch_last_y;
            g_touch_drag_dy += delta_y;
            g_touch_drag_dx += tx - g_touch_last_x;
            float elapsed_ms = (float)(tick - g_touch_last_tick) * 1000.0f /
                               (float)armGetSystemTickFreq();
            if (elapsed_ms < 1.0f)
                elapsed_ms = 1.0f;
            if (elapsed_ms > 100.0f)
                elapsed_ms = 100.0f;
            const float instant = (float)delta_y / elapsed_ms;
            g_scroll_velocity = g_scroll_velocity * 0.65f + instant * 0.35f;
            g_touch_last_x = tx;
            g_touch_last_y = ty;
            g_touch_last_tick = tick;
            if (abs(tx - g_touch_start_x) > 12 || abs(ty - g_touch_start_y) > 12)
                g_touch_moved = true;
        }
        return false;
    }
    if (!g_touch_down)
        return false;
    g_touch_down = false;
    const bool shop_drag = touch_started_in_list() ||
                           g_touch_start_kind == TCH_ITEM ||
                           g_touch_start_kind == TCH_ITEM_ACTION ||
                           g_touch_start_kind == TCH_SCROLLBAR ||
                           g_touch_start_kind == TCH_DETAIL_INFO;
    if (g_touch_moved && shop_drag) {
        const u64 idle = svcGetSystemTick() - g_touch_last_tick;
        const float idle_ms = (float)idle * 1000.0f / (float)armGetSystemTickFreq();
        if (idle_ms > 80.0f)
            g_scroll_velocity = 0.0f;
        /* Bound the fling: a fast flick used to keep sliding for several
         * seconds after the finger was already gone. */
        if (g_scroll_velocity > 3.0f)
            g_scroll_velocity = 3.0f;
        if (g_scroll_velocity < -3.0f)
            g_scroll_velocity = -3.0f;
        g_scroll_settling = true;
        /* Category swipe is a deliberate horizontal gesture from the sidebar/
         * header area. Never infer it from a vertical scroll inside the results
         * list (that was causing "Other" to be selected by itself). */
        if (!touch_started_in_list() &&
            abs(g_touch_drag_dx) > 96 &&
            abs(g_touch_drag_dx) > abs(g_touch_drag_dy) * 2) {
            g_touch_category_swipe = g_touch_drag_dx < 0 ? 1 : -1;
            g_scroll_velocity = 0.0f;
            g_scroll_settling = false;
        }
        /* The list moved: nothing under the finger may fire as a tap for a
         * short while, so a chip that ends up under the finger stays inert. */
        g_tap_suppress_until_tick =
            svcGetSystemTick() + armNsToTicks(250000000ULL);
    } else {
        g_scroll_velocity = 0.0f;
        if (g_touch_multi)
            g_tap_suppress_until_tick =
                svcGetSystemTick() + armNsToTicks(250000000ULL);
    }
    if (g_touch_moved || g_touch_handled || g_touch_scrolled || g_touch_multi)
        return false;
    if (svcGetSystemTick() < g_tap_suppress_until_tick)
        return false;
    if (!g_touch_start_valid ||
        g_touch_start_x < 0 || g_touch_start_x >= UI_WIDTH ||
        g_touch_start_y < 0 || g_touch_start_y >= UI_HEIGHT)
        return false;
    /* Resolve the tap against the control that was under the finger at
     * press time. If the hit map changed (scroll, redraw, filter), drop it
     * instead of activating a different button. */
    {
        const TouchRegion* release = touch_hit(g_touch_start_x, g_touch_start_y);
        if (!release || release->kind != g_touch_start_region.kind ||
            release->index != g_touch_start_region.index)
            return false;
    }
    if (x)
        *x = g_touch_start_x;
    if (y)
        *y = g_touch_start_y;
    return true;
}

static int touch_take_drag_dy(void) {
    const int dy = g_touch_drag_dy;
    g_touch_drag_dy = 0;
    return dy;
}

static TouchKind touch_gesture_kind(void) {
    return g_touch_start_kind;
}

static int touch_take_category_swipe(void) {
    const int delta = g_touch_category_swipe;
    g_touch_category_swipe = 0;
    return delta;
}

static int visible_count(void);

static int view_page_size(void) {
    return g_list_view ? LIST_VISIBLE_COUNT : VISIBLE_COUNT;
}

static int scroll_row_height(void) {
    return g_list_view ? LIST_ROW_HEIGHT : CARD_ROW_HEIGHT;
}

static int scroll_page_height(void) {
    /* The visible page is rows x columns, not rows x item count. Card mode has
     * 2 rows of 3 cards; using view_page_size() here made the page height far
     * larger than the area actually drawn and left black gaps while dragging. */
    return g_list_view ? LIST_ROW_HEIGHT * LIST_VISIBLE_COUNT
                       : CARD_ROW_HEIGHT * VISIBLE_ROWS;
}

/* Draw exactly the rows that can intersect the clipped viewport, plus one row
 * of margin. The earlier fixed wide window kept continuity but redrew dozens
 * of offscreen cards per frame, which cost smoothness during fast drags. */
static void scroll_visible_slots(int shift, int* out_start, int* out_end) {
    const int page_size = view_page_size();
    if (g_list_view) {
        *out_start = (int)floorf((float)(-shift - LIST_ROW_HEIGHT) /
                                 (float)LIST_ROW_HEIGHT);
        *out_end = (int)ceilf((float)(CONTENT_HEIGHT - shift) /
                              (float)LIST_ROW_HEIGHT);
    } else {
        const int row_start = (int)floorf((float)(-shift - CARD_HEIGHT) /
                                          (float)CARD_ROW_HEIGHT);
        const int row_end = (int)ceilf((float)(CONTENT_HEIGHT - shift) /
                                       (float)CARD_ROW_HEIGHT);
        *out_start = row_start * VISIBLE_COLUMNS;
        *out_end = (row_end + 1) * VISIBLE_COLUMNS - 1;
    }
    if (*out_start < -page_size - 2)
        *out_start = -page_size - 2;
    if (*out_end > page_size * 2 + VISIBLE_COLUMNS + 1)
        *out_end = page_size * 2 + VISIBLE_COLUMNS + 1;
}

static int max_scroll_page(void) {
    const int count = visible_count();
    const int page_size = view_page_size();
    return count > page_size ? (count - 1) / page_size : 0;
}

static void refresh_catalogs(bool fetch);
static bool name_contains_ci(const char* text, const char* needle);
static bool prompt_text(const char* header, const char* guide, const char* initial,
                        char* out, size_t out_size);
static void draw_confirm(Ui* ui);
static void draw_settings(Ui* ui);
static void remove_package(const HbPackage* package);
static void add_test_repo(void);
static void add_repository(void);
static void repo_cache_path(const char* url, char* out, size_t out_size);
static void prune_empty_parents(char* path);
static void clamp_selection(void);
static void draw_shop(Ui* ui);
static void save_nav_state_throttled(void);
static void catalog_sync_request(void);

static void canonical_repo_key(const char* url, char* out, size_t out_size) {
    size_t used = 0;
    for (const char* p = url; *p && used + 1 < out_size; p++)
        out[used++] = (char)tolower((unsigned char)*p);
    out[used] = '\0';
    while (used && out[used - 1] == '/')
        out[--used] = '\0';
    if (used > 4 && strcmp(out + used - 4, ".git") == 0)
        out[used - 4] = '\0';
}

static bool same_variant(const HbPackage* left, const HbPackage* right) {
    if (!left->variant[0] || !right->variant[0])
        return true;
    return strcasecmp(left->variant, right->variant) == 0;
}

/* Canonical installed NRO path. One package => one predictable location.
 * This prevents archive extracts / fuzzy scans from scattering files where
 * hbmenu cannot find them, and lets update/delete target the same file. */
static bool hbmenu_visible_nro_path(const char* path) {
    if (!path || strncmp(path, "sdmc:/", 6) != 0)
        return false;
    if (strcasecmp(path, "sdmc:/hbmenu.nro") == 0)
        return true;
    if (strncmp(path, "sdmc:/switch/", 13) == 0)
        return true;
    if (strncmp(path, "sdmc:/iz2s/", 11) == 0)
        return true;
    if (strncmp(path, "sdmc:/kaihen/", 13) == 0)
        return true;
    return false;
}

static void package_canonical_nro(const HbPackage* package, char* out, size_t out_size) {
    const char* plugin = catalog_plugin_path(package);
    if (plugin) { snprintf(out,out_size,"%s",plugin); return; }
    out[0] = '\0';
    if (package->install_as[0] && strncmp(package->install_as, "sdmc:/", 6) == 0) {
        if (hbmenu_visible_nro_path(package->install_as) || ends_with_ci(package->install_as, ".nro")) {
            /* Respect explicit absolute install path, but prefer hbMenu-visible locations. */
            if (hbmenu_visible_nro_path(package->install_as)) {
                snprintf(out, out_size, "%s", package->install_as);
                return;
            }
        }
        /* Fall through: absolute path outside hbMenu-visible areas is relocated below. */
    }

    const char* source = package->install_as[0] ? package->install_as
                         : package->member[0]    ? package->member
                                                  : package->asset;
    const char* base = strrchr(source, '/');
    base = base ? base + 1 : source;
    char filename[256];
    snprintf(filename, sizeof(filename), "%.255s", base && base[0] ? base : package->name);
    if (!ends_with_ci(filename, ".nro")) {
        char safe[96];
        sanitize_name_component(package->name[0] ? package->name : "app", safe, sizeof(safe));
        snprintf(filename, sizeof(filename), "%s.nro", safe);
    }

    char dir[512];
    dir[0] = '\0';
    const bool generic_target = (!package->target[0] ||
                                 strcmp(package->target, "sdmc:/") == 0 ||
                                 strcmp(package->target, "sdmc:/switch") == 0 ||
                                 strcmp(package->target, "sdmc:/switch/") == 0);
    const bool archive = archive_is_archive(package->asset);
    const bool target_visible = (package->target[0] &&
        (strncmp(package->target, "sdmc:/switch/", 13) == 0 ||
         strncmp(package->target, "sdmc:/switch", 12) == 0 ||
         strncmp(package->target, "sdmc:/iz2s/", 11) == 0 ||
         strncmp(package->target, "sdmc:/kaihen/", 13) == 0 ||
         strcasecmp(package->target, "sdmc:/") == 0));
    if (!generic_target && target_visible) {
        /* Explicit app-specific folder (e.g. sdmc:/switch/foo, /iz2s/modules/...) - keep it. */
        snprintf(dir, sizeof(dir), "%s", package->target);
    } else if (!generic_target && !target_visible) {
        /* Explicit but not hbMenu-visible (e.g. /brewstore/apps/...): relocate into /switch. */
        char safe[96];
        sanitize_name_component(package->name[0] ? package->name : "app", safe, sizeof(safe));
        snprintf(dir, sizeof(dir), "sdmc:/switch/%s", safe);
    } else if (archive && !package->member[0]) {
        /* Full-archive extract must be contained so it can't litter /switch. */
        char safe[96];
        sanitize_name_component(package->name[0] ? package->name : "app", safe, sizeof(safe));
        snprintf(dir, sizeof(dir), "sdmc:/switch/%s", safe);
    } else {
        /* Plain NRO (or archive with explicit member): respect generic/root target
         * for backward compat; hbmenu finds NROs in /switch root fine. */
        snprintf(dir, sizeof(dir), "%s",
                 (package->target[0] && strcmp(package->target, "sdmc:/") != 0) ? package->target : "sdmc:/switch");
    }
    size_t dlen = strlen(dir);
    while (dlen > 1 && dir[dlen - 1] == '/') {
        dir[--dlen] = '\0';
    }
    snprintf(out, out_size, "%s/%s", dir, filename);
    /* Hard rule: installs/updates must end up hbMenu-visible (or explicit iz2s module). */
    if (!hbmenu_visible_nro_path(out)) {
        char safe[96];
        sanitize_name_component(package->name[0] ? package->name : "app", safe, sizeof(safe));
        snprintf(out, out_size, "sdmc:/switch/%s/%s.nro", safe, safe);
    }
}

static void package_install_path(const HbPackage* package, char* out, size_t out_size) {
    out[0] = '\0';
    if (package->alias[0]) {
        snprintf(out, out_size, "%s", package->alias);
        return;
    }
    /* Use one canonical path everywhere (install/update/delete/state/shortcut). */
    package_canonical_nro(package, out, out_size);
}

static void package_install_location(const HbPackage* package, char* target,
                                     size_t target_size, char* filename,
                                     size_t filename_size) {
    target[0] = '\0';
    filename[0] = '\0';
    char path[MAX_NRO_PATH];
    /* Prefer the canonical path so install/update/delete all agree on one place. */
    package_canonical_nro(package, path, sizeof(path));
    if (!path[0])
        package_install_path(package, path, sizeof(path));
    if (path[0]) {
        const char* slash = strrchr(path, '/');
        if (slash && slash[1]) {
            snprintf(target, target_size, "%.*s", (int)(slash - path), path);
            snprintf(filename, filename_size, "%s", slash + 1);
            return;
        }
    }
    snprintf(target, target_size, "%s",
             package->target[0] ? package->target : "sdmc:/switch");
    const char* source = package->install_as[0] ? package->install_as
                         : package->member[0] ? package->member
                                              : package->asset;
    const char* base = strrchr(source, '/');
    base = base ? base + 1 : source;
    snprintf(filename, filename_size, "%.*s", (int)filename_size - 1, base);
}

static bool packages_are_duplicates(const HbPackage* left, const HbPackage* right) {
    if (strcasecmp(left->name, right->name) == 0 ||
        strcasecmp(left->title, right->title) == 0)
        return true;
    if (!same_variant(left, right))
        return false;
    char a[512];
    char b[512];
    canonical_repo_key(left->url, a, sizeof(a));
    canonical_repo_key(right->url, b, sizeof(b));
    if (path_equal_ci(a, b))
        return true;
    if (left->download_url[0] && right->download_url[0]) {
        canonical_repo_key(left->download_url, a, sizeof(a));
        canonical_repo_key(right->download_url, b, sizeof(b));
        if (path_equal_ci(a, b))
            return true;
    }
    if (path_equal_ci(left->sha256, right->sha256))
        return true;
    if (left->archive_sha256[0] && right->archive_sha256[0] &&
        path_equal_ci(left->archive_sha256, right->archive_sha256))
        return true;
    package_install_path(left, a, sizeof(a));
    package_install_path(right, b, sizeof(b));
    if (!a[0] || !b[0])
        return false;
    if (path_equal_ci(a, b))
        return true;
    const char* slash_a = strrchr(a, '/');
    const char* slash_b = strrchr(b, '/');
    if (slash_a && slash_b && strcasecmp(slash_a, slash_b) == 0)
        return true;
    return slash_a && slash_b && strcasecmp(slash_a + 1, slash_b + 1) == 0;
}

static void set_status(const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(g_status, sizeof(g_status), format, args);
    va_end(args);
}

/* Persistent diagnostic log at /allnrostore/allnrostore.log. Install, update,
 * self-update and delete failures are written here so they can be reviewed
 * after the console status line has come and gone. */
static void log_event(const char* format, ...) {
    /* Reopen if the file was cleared while we held it open (clear_logs
     * unlinks it), otherwise writes would go to an unlinked file. */
    if (g_error_log && access(ERROR_LOG_PATH, F_OK) != 0) {
        fclose(g_error_log);
        g_error_log = NULL;
    }
    if (!g_error_log) {
        path_mkdirs(BREWSTORE_ROOT);
        g_error_log = fopen(ERROR_LOG_PATH, "a");
        if (!g_error_log)
            return;
    }
    const time_t now = time(NULL);
    struct tm parts;
    char stamp[32] = "";
    if (localtime_r(&now, &parts))
        strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &parts);
    fprintf(g_error_log, "[%s] ", stamp);
    va_list args;
    va_start(args, format);
    vfprintf(g_error_log, format, args);
    va_end(args);
    fputc('\n', g_error_log);
    fflush(g_error_log);
}

static void log_close(void) {
    if (g_error_log) {
        fclose(g_error_log);
        g_error_log = NULL;
    }
}

static void log_status_failure(const char* action, const char* detail) {
    log_event("FAIL %s: %s", action, detail && detail[0] ? detail : "unknown error");
}

/* --- Self NRO location -------------------------------------------------- */
static void self_nro_set_path(const char* path) {
    if (!path || strncmp(path, "sdmc:/", 6) != 0 || !ends_with_ci(path, ".nro"))
        return;
    snprintf(g_self_nro_path, sizeof(g_self_nro_path), "%s", path);
}

static void self_nro_detect(int argc, char** argv) {
    if (argc > 0 && argv && argv[0] && argv[0][0])
        self_nro_set_path(argv[0]);
    if (access(g_self_nro_path, F_OK) == 0)
        return;
    static const char* const candidates[] = {
        SELF_NRO_PATH, LEGACY_SELF_NRO_PATH_2
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (access(candidates[i], F_OK) == 0) {
            self_nro_set_path(candidates[i]);
            return;
        }
    }
    self_nro_set_path(SELF_NRO_PATH);
}

static void clear_logs(void) {
    log_close();
    remove(ERROR_LOG_PATH);
    remove(CACHE_DIR "/catalog.log");
    set_status("Logs cleared.");
}

/* Downloads are written to the SD card cache. A crash or a cancelled batch can
 * leave hundreds of megabytes behind, so sweep the fixed temp names at launch. */
static void clean_stale_cache(void) {
    static const char* const fixed[] = {
        CACHE_DIR "/release-asset",
        CACHE_DIR "/package.zip",
        CACHE_DIR "/allnrostore-update.nro",
    };
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++)
        remove(fixed[i]);
    DIR* dir = opendir(CACHE_DIR);
    if (!dir)
        return;
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, "batch-", 6) != 0)
            continue;
        char path[512];
        const int written = snprintf(path, sizeof(path), CACHE_DIR "/%s", entry->d_name);
        if (written > 0 && (size_t)written < sizeof(path))
            remove(path);
    }
    closedir(dir);
}

static int state_path(const HbPackage* package, char* out, size_t out_size) {
    const int written = snprintf(out, out_size, INSTALLED_DIR "/%s", package->name);
    return written > 0 && (size_t)written < out_size ? 0 : -1;
}

static bool file_sha256(const char* path, char out[65]) {
    FILE* file = fopen(path, "rb");
    if (!file)
        return false;
    Sha256Context sha;
    sha256ContextCreate(&sha);
    unsigned char buffer[8192];
    size_t read_bytes;
    while ((read_bytes = fread(buffer, 1, sizeof(buffer), file)) > 0)
        sha256ContextUpdate(&sha, buffer, (u32)read_bytes);
    fclose(file);
    u8 digest[SHA256_HASH_SIZE];
    sha256ContextGetHash(&sha, digest);
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < SHA256_HASH_SIZE; i++) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 15];
    }
    out[SHA256_HASH_SIZE * 2] = '\0';
    return true;
}

static void write_state(const HbPackage* package, const char* hash,
                        const char* installed_file, unsigned long long installed_at,
                        unsigned long long updated_at) {
    char path[512];
    if (state_path(package, path, sizeof(path)) != 0)
        return;
    FILE* file = fopen(path, "wb");
    if (!file)
        return;
    fprintf(file, "%s\nsha256=%s\n", package->version, hash ? hash : "");
    if (installed_file && installed_file[0])
        fprintf(file, "file=%s\n", installed_file);
    fprintf(file, "installed=%llu\nupdated=%llu\n", installed_at, updated_at);
    fclose(file);
}

static bool read_state(const HbPackage* package, char* version, size_t version_size,
                       char* hash, size_t hash_size, char* installed_file,
                       size_t installed_file_size, unsigned long long* installed_at,
                       unsigned long long* updated_at) {
    char path[512];
    if (state_path(package, path, sizeof(path)) != 0)
        return false;
    FILE* file = fopen(path, "rb");
    if (!file)
        return false;
    version[0] = '\0';
    hash[0] = '\0';
    if (installed_file && installed_file_size)
        installed_file[0] = '\0';
    if (installed_at)
        *installed_at = 0;
    if (updated_at)
        *updated_at = 0;
    if (!fgets(version, (int)version_size, file)) {
        fclose(file);
        return false;
    }
    trim_newline(version);
    /* Some old state files were saved with a UTF-8 BOM. */
    if ((unsigned char)version[0] == 0xEF && (unsigned char)version[1] == 0xBB &&
        (unsigned char)version[2] == 0xBF)
        memmove(version, version + 3, strlen(version + 3) + 1);
    char line[256];
    while (fgets(line, sizeof(line), file)) {
        trim_newline(line);
        if (strncmp(line, "sha256=", 7) == 0) {
            if (strlen(line + 7) >= hash_size) {
                fclose(file);
                return false;
            }
            strcpy(hash, line + 7);
            continue;
        }
        if (strncmp(line, "file=", 5) == 0 && installed_file && installed_file_size) {
            if (strlen(line + 5) >= installed_file_size) {
                fclose(file);
                return false;
            }
            strcpy(installed_file, line + 5);
        }
        if (strncmp(line, "installed=", 10) == 0 && installed_at)
            *installed_at = strtoull(line + 10, NULL, 10);
        if (strncmp(line, "updated=", 8) == 0 && updated_at)
            *updated_at = strtoull(line + 8, NULL, 10);
    }
    fclose(file);
    return true;
}

static bool directory_nonempty(const char* path) {
    DIR* dir = opendir(path);
    if (!dir)
        return false;
    struct dirent* entry;
    bool found = false;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            found = true;
            break;
        }
    }
    closedir(dir);
    return found;
}

static bool file_list_has_existing(const HbPackage* package) {
    char list_path[512];
    snprintf(list_path, sizeof(list_path), INSTALLED_DIR "/%s.files", package->name);
    FILE* list = fopen(list_path, "rb");
    if (!list)
        return 0;
    char line[1024];
    bool found = false;
    while (fgets(line, sizeof(line), list)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "sdmc:/", 6) == 0 && !strstr(line, "..") &&
            access(line, F_OK) == 0) {
            found = true;
            break;
        }
    }
    fclose(list);
    return found;
}

#define MAX_DISCOVERED_NROS 512

static char g_nro_paths[MAX_DISCOVERED_NROS][MAX_NRO_PATH];
static int g_nro_count;
static bool g_nro_index_ready = false;

static bool skip_scan_dir(const char* name) {
    return strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
           strcasecmp(name, "cache") == 0 || strcasecmp(name, "installed") == 0 ||
           strcasecmp(name, ".git") == 0;
}

static void scan_nros(const char* directory, int depth) {
    if (depth > 8 || g_nro_count >= MAX_DISCOVERED_NROS)
        return;
    DIR* dir = opendir(directory);
    if (!dir)
        return;
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        if (g_nro_count >= MAX_DISCOVERED_NROS)
            break;
        if (skip_scan_dir(entry->d_name))
            continue;
        char path[MAX_NRO_PATH];
        const int written = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(path))
            continue;
        struct stat status;
        if (lstat(path, &status) != 0)
            continue;
        if (S_ISDIR(status.st_mode)) {
            scan_nros(path, depth + 1);
        } else if (S_ISREG(status.st_mode) && ends_with_ci(path, ".nro")) {
            snprintf(g_nro_paths[g_nro_count], sizeof(g_nro_paths[g_nro_count]), "%s", path);
            g_nro_count++;
        }
    }
    closedir(dir);
}

static void rebuild_nro_index(void) {
    g_nro_count = 0;
    scan_nros("sdmc:/switch", 0);
    scan_nros("sdmc:/brewstore", 0);
    scan_nros("sdmc:/iz2s", 0);
    /* Top-level NROs such as /hbmenu.nro. */
    DIR* root = opendir("sdmc:");
    if (root) {
        struct dirent* entry;
        while ((entry = readdir(root)) && g_nro_count < MAX_DISCOVERED_NROS) {
            if (skip_scan_dir(entry->d_name) || !ends_with_ci(entry->d_name, ".nro"))
                continue;
            char path[MAX_NRO_PATH];
            const int written = snprintf(path, sizeof(path), "sdmc:/%s", entry->d_name);
            if (written > 0 && (size_t)written < sizeof(path)) {
                snprintf(g_nro_paths[g_nro_count], sizeof(g_nro_paths[g_nro_count]), "%s", path);
                g_nro_count++;
            }
        }
        closedir(root);
    }
    g_nro_index_ready = true;
}

static int nro_match_score(const HbPackage* package, const char* path) {
    const char* base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!ends_with_ci(base, ".nro"))
        return 0;

    char expected[MAX_NRO_PATH];
    package_install_path(package, expected, sizeof(expected));
    if (expected[0] && strcasecmp(expected, path) == 0)
        return 100;

    int score = 0;
    if (package->asset[0] && strcasecmp(base, package->asset) == 0) {
        score = 4;
    } else {
        char stem[256];
        size_t length = strlen(base) - 4;
        if (length >= sizeof(stem))
            length = sizeof(stem) - 1;
        memcpy(stem, base, length);
        stem[length] = '\0';
        if (package->name[0] && strcasecmp(stem, package->name) == 0)
            score = 3;
        else if (package->name[0] && name_contains_ci(stem, package->name))
            score = 2;
    }
    if (!score)
        return 0;
    if (package->target[0] &&
        strncasecmp(path, package->target, strlen(package->target)) == 0)
        score++;
    if (expected[0]) {
        const char* expected_base = strrchr(expected, '/');
        expected_base = expected_base ? expected_base + 1 : expected;
        if (strcasecmp(base, expected_base) == 0)
            score += 3;
    }
    return score;
}

static bool find_installed_nro(const HbPackage* package, char* out, size_t out_size) {
    char expected[MAX_NRO_PATH];
    package_install_path(package, expected, sizeof(expected));
    if (expected[0] && access(expected, F_OK) == 0) {
        snprintf(out, out_size, "%s", expected);
        return true;
    }
    if (catalog_plugin_path(package)) return false;
    if (!g_nro_index_ready)
        rebuild_nro_index();
    int best = 0;
    const char* best_path = NULL;
    for (int i = 0; i < g_nro_count; i++) {
        const int score = nro_match_score(package, g_nro_paths[i]);
        if (score > best) {
            best = score;
            best_path = g_nro_paths[i];
        }
    }
    if (!best_path)
        return false;
    if (out_size > 0) {
        size_t length = strlen(best_path);
        if (length >= out_size)
            length = out_size - 1;
        memcpy(out, best_path, length);
        out[length] = '\0';
    }
    return true;
}

static bool is_installed(const HbPackage* package) {
    const char* plugin = catalog_plugin_path(package);
    if (plugin) return access(plugin,F_OK)==0;
    char path[512];
    const bool has_state =
        state_path(package, path, sizeof(path)) == 0 && access(path, F_OK) == 0;
    if (has_state) {
        char version[64];
        char hash[65];
        char file[512];
        if (read_state(package, version, sizeof(version), hash, sizeof(hash),
                       file, sizeof(file), NULL, NULL)) {
            if (file[0] && access(file, F_OK) == 0)
                return true;
        }
    }
    /* Canonical path is the source of truth for managed installs. */
    char canonical[MAX_NRO_PATH] = "";
    package_canonical_nro(package, canonical, sizeof(canonical));
    if (canonical[0] && access(canonical, F_OK) == 0)
        return true;
    if (package->marker[0] && access(package->marker, F_OK) == 0)
        return true;
    /* Cheap state checks only on UI path. Deep scans are skipped for responsiveness. */
    return false;
}

static bool is_installed_deep(const HbPackage* package) {
    if (catalog_plugin_path(package)) return is_installed(package);
    if (is_installed(package))
        return true;
    char path[512];
    const bool has_state =
        state_path(package, path, sizeof(path)) == 0 && access(path, F_OK) == 0;
    if (file_list_has_existing(package))
        return true;
    char found[MAX_NRO_PATH];
    if (find_installed_nro(package, found, sizeof(found)))
        return true;
    if (has_state && package->target[0] &&
        strcmp(package->target, "sdmc:/switch") != 0 &&
        strcmp(package->target, "sdmc:/") != 0 &&
        strcmp(package->target, "sdmc:/switch/") != 0 &&
        directory_nonempty(package->target))
        return true;
    return false;
}

static bool package_delete_target(const HbPackage* package, char* out, size_t out_size) {
    char expected[MAX_NRO_PATH];
    package_install_path(package, expected, sizeof(expected));
    if (expected[0] && access(expected, F_OK) == 0) {
        snprintf(out, out_size, "%s", expected);
        return true;
    }
    if (catalog_plugin_path(package)) return false;
    char version[64];
    char hash[65];
    char file[512];
    if (read_state(package, version, sizeof(version), hash, sizeof(hash),
                   file, sizeof(file), NULL, NULL) &&
        file[0] && access(file, F_OK) == 0) {
        snprintf(out, out_size, "%s", file);
        return true;
    }
    char found[MAX_NRO_PATH];
    if (find_installed_nro(package, found, sizeof(found))) {
        snprintf(out, out_size, "%s", found);
        return true;
    }
    if (package->marker[0] && access(package->marker, F_OK) == 0) {
        snprintf(out, out_size, "%s", package->marker);
        return true;
    }
    return false;
}

static void format_installed_time(unsigned long long timestamp, char* out, size_t out_size) {
    out[0] = '\0';
    if (!timestamp)
        return;
    const time_t value = (time_t)timestamp;
    struct tm parts;
    if (localtime_r(&value, &parts))
        strftime(out, out_size, "%Y-%m-%d %H:%M", &parts);
}

typedef struct {
    bool checked;
    bool installed;
    bool update;
    bool times_known;
    bool found_external;
    bool hash_checked;
    char found_path[MAX_NRO_PATH];
    char found_hash[65];
    unsigned long long installed_at;
    unsigned long long updated_at;
} InstalledState;

static void check_external_update(const HbPackage* package, InstalledState* state);

static InstalledState* g_installed;
static int g_installed_capacity;

static void invalidate_visible(void) {
    g_visible_dirty = true;
    g_nro_index_ready = false;
    if (g_installed && g_installed_capacity > 0)
        memset(g_installed, 0, sizeof(*g_installed) * (size_t)g_installed_capacity);
}

static unsigned long long package_published_timestamp(const HbPackage* package) {
    if (!package->published[0])
        return 0;
    char* end = NULL;
    const unsigned long long published = strtoull(package->published, &end, 10);
    return published && end && *end == '\0' ? published : 0;
}

static int ensure_installed_capacity(int needed);
static const InstalledState* package_state(const HbPackage* package) {
    const int index = (int)(package - g_manifest.items);
    if (index < 0 || index >= g_manifest.count)
        return NULL;
    if (ensure_installed_capacity(g_manifest.count) != 0)
        return NULL;
    if (!g_installed[index].checked) {
        InstalledState* state = &g_installed[index];
        state->installed = is_installed(package);
        if (state->installed) {
            if (find_installed_nro(package, state->found_path, sizeof(state->found_path)))
                state->found_external = true;
            char installed_version[64];
            char installed_hash[65];
            if (read_state(package, installed_version, sizeof(installed_version),
                           installed_hash, sizeof(installed_hash), NULL, 0,
                           &state->installed_at, &state->updated_at)) {
                state->times_known = true;
                if (version_is_newer(package->version, installed_version) ||
                    (package->sha256[0] && installed_hash[0] &&
                     strcasecmp(package->sha256, installed_hash) != 0))
                    state->update = true;
                /* Trust store state. External hash scan can false-positive when the
                   catalog hash refers to an archive/member different from the file on SD. */
            } else {
                const unsigned long long published = package_published_timestamp(package);
                struct stat installed_status;
                if (published && package->marker[0] &&
                    stat(package->marker, &installed_status) == 0 &&
                    installed_status.st_mtime > 0 &&
                    (unsigned long long)installed_status.st_mtime < published)
                    state->update = true;
                /* No store state: avoid hashing large files on UI thread.
                 * External hash hint is deferred; keep UI responsive. */
            }
        } else {
            state->times_known = true;
        }
        state->checked = true;
    }
    return &g_installed[index];
}

/* Called once per package while the visible list is rebuilt at startup, so
   update badges and the Updates filter are ready without opening a card. */
static void check_external_update(const HbPackage* package, InstalledState* state) {
    if (!state || !state->found_external || !state->found_path[0] || state->hash_checked)
        return;
    state->hash_checked = true;
    if (!file_sha256(state->found_path, state->found_hash))
        return;
    if (package->sha256[0] && strcasecmp(package->sha256, state->found_hash) != 0)
        state->update = true;
}

static int compare_packages(const void* left, const void* right);

static int package_category_index(const HbPackage* package) {
    const char* category = package && package->category[0]
                               ? package->category : "other";
    for (int i = CAT_SYSTEM; i < CAT_COUNT; i++) {
        if (strcasecmp(category, kCategoryIds[i]) == 0)
            return i;
    }
    return CAT_OTHER;
}

static const char* package_category_name(const HbPackage* package) {
    return kCategoryNames[package_category_index(package)];
}

static bool package_matches_status(const HbPackage* package) {
    const InstalledState* state = package_state(package);
    switch (g_filter) {
        case FILTER_UPDATES: return state->update;
        case FILTER_INSTALLED: return state->installed;
        case FILTER_NOT_INSTALLED: return !state->installed;
        case FILTER_FAVORITES: return favorites_has(&g_favorites, package->name);
        case FILTER_DISCOVER: return package_is_new(package);
        default: return true;
    }
}

/* Case-insensitive substring test that does not rely on strcasestr(), so the
 * filter behaves identically on every toolchain/libc combination. */
static bool text_contains_nocase(const char* haystack, const char* needle) {
    if (!needle || !needle[0])
        return true;
    if (!haystack || !haystack[0])
        return false;
    const size_t need = strlen(needle);
    for (const char* p = haystack; *p; p++) {
        size_t i = 0;
        while (i < need && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == need)
            return true;
    }
    return false;
}

static bool package_matches_search(const HbPackage* package) {
    if (!g_search[0])
        return true;
    /* Every space-separated word must match somewhere, in any order. */
    char words[sizeof(g_search)];
    memcpy(words, g_search, sizeof(words));
    words[sizeof(words) - 1] = '\0';
    int tokens = 0;
    char* save = NULL;
    for (char* token = strtok_r(words, " \t\r\n", &save); token;
         token = strtok_r(NULL, " \t\r\n", &save)) {
        tokens++;
        if (!text_contains_nocase(package->name, token) &&
            !text_contains_nocase(package->title, token) &&
            !text_contains_nocase(package->author, token) &&
            !text_contains_nocase(package->category, token) &&
            !text_contains_nocase(package->description, token) &&
            !text_contains_nocase(package->alias, token) &&
            !text_contains_nocase(package->install_as, token))
            return false;
    }
    return tokens > 0;
}

static int category_count(int category) {
    int total = 0;
    for (int i = 0; i < g_manifest.count; i++) {
        const HbPackage* package = &g_manifest.items[i];
        if ((category == CAT_ALL || package_category_index(package) == category) &&
            package_matches_status(package) && package_matches_search(package))
            total++;
    }
    return total;
}

static void cycle_category(int delta) {
    g_category += delta;
    if (g_category < CAT_ALL)
        g_category = CAT_COUNT - 1;
    if (g_category >= CAT_COUNT)
        g_category = CAT_ALL;
    invalidate_visible();
    g_selected = 0;
    g_scroll_page = 0;
    clamp_selection();
    set_status("Category: %s", kCategoryNames[g_category]);
}

static int ensure_visible_capacity(int needed) {
    if (needed <= g_visible_capacity)
        return 0;
    HbPackage** items = realloc(g_visible, sizeof(*items) * (size_t)needed);
    if (!items)
        return -1;
    g_visible = items;
    g_visible_capacity = needed;
    return 0;
}

static int ensure_installed_capacity(int needed) {
    if (needed <= g_installed_capacity)
        return 0;
    InstalledState* items = realloc(g_installed, sizeof(*items) * (size_t)needed);
    if (!items)
        return -1;
    memset(items + g_installed_capacity, 0,
           sizeof(*items) * (size_t)(needed - g_installed_capacity));
    g_installed = items;
    g_installed_capacity = needed;
    return 0;
}

static int ensure_marked_capacity(int needed) {
    if (needed <= g_marked_capacity)
        return 0;
    char (*items)[64] = realloc(g_marked, sizeof(*items) * (size_t)needed);
    if (!items)
        return -1;
    g_marked = items;
    g_marked_capacity = needed;
    return 0;
}

static void rebuild_visible(void) {
    if (!g_visible_dirty)
        return;
    g_visible_count = 0;
    if (ensure_visible_capacity(g_manifest.count) != 0) {
        g_visible_dirty = false;
        return;
    }
    for (int i = 0; i < g_manifest.count; i++) {
        HbPackage* package = &g_manifest.items[i];
        const bool in_category = g_category == CAT_ALL ||
                                 package_category_index(package) == g_category;
        if (in_category && package_matches_status(package) &&
            package_matches_search(package))
            g_visible[g_visible_count++] = package;
    }
    qsort(g_visible, (size_t)g_visible_count, sizeof(g_visible[0]), compare_packages);
    g_visible_dirty = false;
}

static const char* filter_name(void) {
    switch (g_filter) {
        case FILTER_UPDATES: return "Updates";
        case FILTER_INSTALLED: return "Installed";
        case FILTER_NOT_INSTALLED: return "Not installed";
        case FILTER_FAVORITES: return "Favorites";
        case FILTER_DISCOVER: return "Discover";
        default: return "All";
    }
}

static bool is_marked(const HbPackage* package) {
    for (int i = 0; i < g_marked_count; i++) {
        if (strcmp(g_marked[i], package->name) == 0)
            return true;
    }
    return false;
}

static bool queue_mirror(void) {
    if(ensure_marked_capacity((int)g_queue_saved.count+1)!=0)return false;
    memcpy(g_marked,g_queue_saved.names,(size_t)g_queue_saved.count*sizeof *g_marked);
    g_marked_count=(int)g_queue_saved.count;return true;
}
static bool queue_toggle_name(const char* name) {
    if(!g_queue_ready||ensure_marked_capacity(FAVORITES_MAX+1)!=0||
       !favorites_toggle(&g_queue_saved,QUEUE_PATH,name)) {
        set_status("Queue not saved. Check SD storage or queue capacity.");return false;
    }
    return queue_mirror();
}
static void toggle_mark(const HbPackage* package) {
    if(!package)return;
    if((package->local_only||package->protected_entry)&&!is_marked(package)) {
        set_status("Protected or local app cannot be queued.");return;
    }
    queue_toggle_name(package->name);
}
static bool clear_marks(void) {
    Favorites* empty=calloc(1,sizeof *empty);
    if(!empty)return false;
    bool ok=g_queue_ready&&favorites_save(empty,QUEUE_PATH);
    if(ok){g_queue_saved=*empty;queue_mirror();}
    else set_status("Queue not saved; previous selection retained.");
    free(empty);return ok;
}

static int visible_count(void) {
    rebuild_visible();
    return g_visible_count;
}

static unsigned long long package_timestamp(const HbPackage* package, bool installed) {
    if (!installed) {
        const unsigned long long published = package_published_timestamp(package);
        if (published)
            return published;
    }
    const InstalledState* state = package_state(package);
    if (state && state->times_known)
        return installed ? state->installed_at : state->updated_at;
    if (state) {
        /* Resolve state times once and cache them: the comparator calls this
         * O(n log n) times, so a state-file probe per comparison makes the
         * Updated sort crawl when a package has no store state file. */
        const int index = (int)(package - g_manifest.items);
        if (index >= 0 && index < g_manifest.count) {
            char version2[64];
            char hash2[65];
            char file2[512];
            unsigned long long installed_at2 = 0;
            unsigned long long updated_at2 = 0;
            InstalledState* mut = &g_installed[index];
            if (read_state(package, version2, sizeof(version2), hash2, sizeof(hash2),
                           file2, sizeof(file2), &installed_at2, &updated_at2)) {
                mut->installed_at = installed_at2;
                mut->updated_at = updated_at2;
            }
            mut->times_known = true;
            return installed ? mut->installed_at : mut->updated_at;
        }
    }
    char version[64];
    char hash[65];
    char file[512];
    unsigned long long installed_at = 0;
    unsigned long long updated_at = 0;
    if (!read_state(package, version, sizeof(version), hash, sizeof(hash),
                    file, sizeof(file), &installed_at, &updated_at))
        return 0;
    return installed ? installed_at : updated_at;
}

static int compare_packages(const void* left, const void* right) {
    const HbPackage* a = *(const HbPackage* const*)left;
    const HbPackage* b = *(const HbPackage* const*)right;
    int result = 0;
    if (g_sort == SORT_NAME) {
        result = strcasecmp(a->title, b->title);
    } else if (g_sort == SORT_AUTHOR) {
        result = strcasecmp(a->author, b->author);
    } else if (g_sort == SORT_CATEGORY) {
        const int a_category = package_category_index(a);
        const int b_category = package_category_index(b);
        if (a_category != b_category)
            result = a_category < b_category ? -1 : 1;
    } else if (g_sort == SORT_DOWNLOADS) {
        if (a->downloads != b->downloads)
            result = a->downloads > b->downloads ? -1 : 1;
    } else {
        const unsigned long long a_time = package_timestamp(a, false);
        const unsigned long long b_time = package_timestamp(b, false);
        if (a_time != b_time)
            result = a_time > b_time ? 1 : -1;
    }
    if (result == 0)
        result = strcasecmp(a->title, b->title);
    return g_sort_reverse ? -result : result;
}

static HbPackage* visible_package(int index) {
    rebuild_visible();
    return index >= 0 && index < g_visible_count ? g_visible[index] : NULL;
}

static const char* sort_name(void) {
    if (g_sort == SORT_NAME)
        return g_sort_reverse ? "Name Z-A" : "Name A-Z";
    if (g_sort == SORT_AUTHOR)
        return g_sort_reverse ? "Author Z-A" : "Author A-Z";
    if (g_sort == SORT_CATEGORY)
        return g_sort_reverse ? "Category Z-A" : "Category A-Z";
    if (g_sort == SORT_DOWNLOADS)
        return g_sort_reverse ? "Downloads low-high" : "Downloads high-low";
    return g_sort_reverse ? "Updated newest" : "Updated oldest";
}

static int sort_option_index(void) {
    return g_sort * 2 + (g_sort_reverse ? 1 : 0);
}

static const char* sort_option_label(int index) {
    static const char* labels[] = {
        "Name A-Z", "Name Z-A", "Author A-Z", "Author Z-A",
        "Updated oldest", "Updated newest", "Category A-Z", "Category Z-A",
        "Downloads high-low", "Downloads low-high"
    };
    return index >= 0 && index < 10 ? labels[index] : labels[0];
}

static void clamp_selection(void) {
    const int count = visible_count();
    if (g_selected >= count)
        g_selected = count ? count - 1 : 0;
    if (g_selected < 0)
        g_selected = 0;
    g_scroll_page = count ? g_selected / view_page_size() : 0;
    g_scroll_pixels = 0.0f;
    g_scroll_velocity = 0.0f;
    g_scroll_settling = false;
    g_touch_scroll_accum = 0;
}

static void sync_selection_to_scroll(void) {
    const int page_size = view_page_size();
    const int count = visible_count();
    if (!count) {
        g_selected = 0;
        return;
    }
    int slots = (int)floorf(-g_scroll_pixels / (float)scroll_row_height() + 0.5f);
    if (slots < 0)
        slots = 0;
    if (slots >= page_size)
        slots = page_size - 1;
    int index = g_scroll_page * page_size + slots;
    if (index < 0)
        index = 0;
    if (index >= count)
        index = count - 1;
    g_selected = index;
}

static void commit_scroll_page(int direction) {
    const int max_page = max_scroll_page();
    if ((direction > 0 && g_scroll_page >= max_page) ||
        (direction < 0 && g_scroll_page <= 0)) {
        g_scroll_pixels = 0.0f;
        g_scroll_velocity = 0.0f;
        return;
    }
    int page = g_scroll_page + direction;
    if (page < 0)
        page = 0;
    if (page > max_page)
        page = max_page;
    g_scroll_page = page;
    const float height = (float)scroll_page_height();
    if (direction > 0)
        g_scroll_pixels += height;
    else if (direction < 0)
        g_scroll_pixels -= height;
    if (g_scroll_pixels > height)
        g_scroll_pixels = height;
    if (g_scroll_pixels < -height)
        g_scroll_pixels = -height;
}

static void apply_scroll_motion(void) {
    if (visible_count() <= view_page_size()) {
        g_scroll_pixels = 0.0f;
        g_scroll_velocity = 0.0f;
        g_scroll_settling = false;
        return;
    }
    const float height = (float)scroll_page_height();
    int guard = 0;
    while (g_scroll_pixels <= -height && guard++ < 64)
        commit_scroll_page(1);
    guard = 0;
    while (g_scroll_pixels >= height && guard++ < 64)
        commit_scroll_page(-1);
    if (g_scroll_page < 0)
        g_scroll_page = 0;
    if (g_scroll_page > max_scroll_page())
        g_scroll_page = max_scroll_page();
    sync_selection_to_scroll();
}

static void scroll_by_touch(int dy) {
    if (!g_ui || visible_count() <= view_page_size())
        return;
    /* Finger movement is applied pixel-for-pixel; page boundaries are crossed
     * continuously instead of waiting for a fixed gesture threshold. */
    g_scroll_pixels += (float)dy;
    g_touch_scrolled = true;
    apply_scroll_motion();
}

static bool tick_scroll_inertia(float dt_ms, bool* changed) {
    if (!g_scroll_settling || g_touch_down ||
        visible_count() <= view_page_size())
        return false;
    if (dt_ms > 50.0f)
        dt_ms = 50.0f;
    if (fabsf(g_scroll_velocity) > 0.006f) {
        g_scroll_pixels += g_scroll_velocity * dt_ms;
        g_scroll_velocity *= expf(-0.0038f * dt_ms);
        if (fabsf(g_scroll_velocity) < 0.006f)
            g_scroll_velocity = 0.0f;
        apply_scroll_motion();
        if (changed)
            *changed = true;
        return true;
    }
    const float height = (float)scroll_page_height();
    if (fabsf(g_scroll_pixels) > height * 0.5f)
        commit_scroll_page(g_scroll_pixels < 0.0f ? 1 : -1);
    if (fabsf(g_scroll_pixels) < 1.0f) {
        g_scroll_pixels = 0.0f;
        g_scroll_settling = false;
        return false;
    }
    g_scroll_pixels *= expf(-0.022f * dt_ms);
    if (fabsf(g_scroll_pixels) < 1.0f) {
        g_scroll_pixels = 0.0f;
        g_scroll_settling = false;
    }
    sync_selection_to_scroll();
    if (changed)
        *changed = true;
    return true;
}

static void free_icons(void) {
    mutexLock(&g_icon_lock);
    for (int i = 0; i < g_icon_count; i++)
        free(g_icons[i].pixels);
    g_icon_count = 0;
    mutexUnlock(&g_icon_lock);
}

static u32* scale_icon(const u32* pixels, int width, int height) {
    if (!pixels || width <= 0 || height <= 0)
        return NULL;
    u32* scaled = calloc((size_t)CARD_ICON_SIZE * CARD_ICON_SIZE, sizeof(u32));
    if (!scaled)
        return NULL;
    int draw_width;
    int draw_height;
    if (width >= height) {
        draw_width = CARD_ICON_SIZE;
        draw_height = height * CARD_ICON_SIZE / width;
    } else {
        draw_height = CARD_ICON_SIZE;
        draw_width = width * CARD_ICON_SIZE / height;
    }
    if (draw_width < 1)
        draw_width = 1;
    if (draw_height < 1)
        draw_height = 1;
    const int offset_x = (CARD_ICON_SIZE - draw_width) / 2;
    const int offset_y = (CARD_ICON_SIZE - draw_height) / 2;
    for (int row = 0; row < draw_height; row++) {
        const int source_y = row * height / draw_height;
        for (int column = 0; column < draw_width; column++) {
            const int source_x = column * width / draw_width;
            scaled[(offset_y + row) * CARD_ICON_SIZE + offset_x + column] =
                pixels[source_y * width + source_x];
        }
    }
    return scaled;
}

static void icon_cache_put(const HbPackage* package, u32* pixels,
                           int width, int height) {
    if (!package) {
        free(pixels);
        return;
    }
    /* Scale outside the lock so the draw thread never waits on resize work. */
    u32* scaled = scale_icon(pixels, width, height);
    if (scaled) {
        free(pixels);
        pixels = scaled;
        width = CARD_ICON_SIZE;
        height = CARD_ICON_SIZE;
    }
    mutexLock(&g_icon_lock);
    for (int i = 0; i < g_icon_count; i++) {
        if (strcmp(g_icons[i].name, package->name) == 0) {
            mutexUnlock(&g_icon_lock);
            free(pixels);
            return;
        }
    }
    if (g_icon_count >= ICON_MAX_CACHE) {
        mutexUnlock(&g_icon_lock);
        free(pixels);
        return;
    }
    CachedIcon* slot = &g_icons[g_icon_count++];
    snprintf(slot->name, sizeof(slot->name), "%s", package->name);
    slot->pixels = pixels;
    slot->width = width;
    slot->height = height;
    mutexUnlock(&g_icon_lock);
}

static bool icon_cached(const char* name) {
    if (!name)
        return false;
    mutexLock(&g_icon_lock);
    for (int i = 0; i < g_icon_count; i++) {
        if (strcmp(g_icons[i].name, name) == 0) {
            mutexUnlock(&g_icon_lock);
            return true;
        }
    }
    mutexUnlock(&g_icon_lock);
    return false;
}

/* The draw thread publishes the visible page plus one page ahead. The worker
 * reads this snapshot so view/category/scroll changes never need to stop or
 * wait for an in-flight download. */
static void icon_publish_targets(int first, int page_size, int visible) {
    mutexLock(&g_icon_snapshot_lock);
    g_icon_target_count = 0;
    for (int slot = 0; slot < page_size * 2 && g_icon_target_count < ICON_SNAPSHOT_MAX; slot++) {
        const int index = first + slot;
        if (index >= visible)
            break;
        const HbPackage* package = visible_package(index);
        if (package)
            snprintf(g_icon_targets[g_icon_target_count++],
                     sizeof(g_icon_targets[0]), "%s", package->name);
    }
    mutexUnlock(&g_icon_snapshot_lock);
}

typedef struct {
    Thread thread;
    bool running;
    volatile bool stop;
    volatile bool redraw_requested;
    volatile bool complete;
    volatile bool full;
    volatile int total;
    volatile int done;
} IconPrefetch;

static IconPrefetch g_icon_prefetch;

static bool icon_prefetch_cancelled(void* user) {
    (void)user;
    return g_icon_prefetch.stop;
}

static HbPackage* package_by_name(const char* name) {
    if (!name)
        return NULL;
    for (int i = 0; i < g_manifest.count; i++) {
        if (strcmp(g_manifest.items[i].name, name) == 0)
            return &g_manifest.items[i];
    }
    return NULL;
}

/* Downloading and decoding both happen here. The draw path only reads ready
 * pixels, so neither network timeouts nor PNG decoding can freeze a frame. */
static void package_icon_url(const HbPackage* package, char* out, size_t out_size) {
    if (!out || !out_size)
        return;
    out[0] = 0;
    if (!package)
        return;
    if (package->icon[0]) {
        snprintf(out, out_size, "%s", package->icon);
        return;
    }
    /* Fallback: GitHub owner avatar (real image) when package has no icon. */
    char owner[128];
    char repo[128];
    if (github_repo_parts(package->url, owner, sizeof(owner), repo, sizeof(repo)) == 0 && owner[0]) {
        snprintf(out, out_size, "https://github.com/%s.png?size=128", owner);
    }
}

static bool package_has_icon_source(const HbPackage* package) {
    char url[256];
    package_icon_url(package, url, sizeof(url));
    return url[0] != 0;
}


static void icon_prepare_package(const HbPackage* package) {
    if (!package || icon_cached(package->name))
        return;
    char icon_url[1024];
    package_icon_url(package, icon_url, sizeof(icon_url));
    if (!icon_url[0]) {
        icon_cache_put(package, NULL, 0, 0);
        return;
    }
    char path[512];
    snprintf(path, sizeof(path), ICON_DIR "/%s.img", package->name);
    if (access(path, F_OK) != 0) {
        /* Download to a temp file first: an interrupted transfer must never
         * leave a truncated .img that then fails to decode on every visit. */
        char tmppath[512];
        char hash[65];
        char error[128];
        snprintf(tmppath, sizeof(tmppath), "%s.tmp", path);
        if (http_download_cancel(icon_url, tmppath, hash, error, sizeof(error),
                                 NULL, NULL, icon_prefetch_cancelled, NULL) != 0) {
            remove(tmppath);
            icon_cache_put(package, NULL, 0, 0);
            return;
        }
        remove(path);
        if (rename(tmppath, path) != 0) {
            remove(tmppath);
            icon_cache_put(package, NULL, 0, 0);
            return;
        }
    }
    u32* pixels = NULL;
    int width = 0;
    int height = 0;
    if (ui_load_image(path, &pixels, &width, &height) != 0) {
        /* Drop a corrupt cached image so the next attempt re-downloads it. */
        remove(path);
        icon_cache_put(package, NULL, 0, 0);
        return;
    }
    icon_cache_put(package, pixels, width, height);
    g_icon_prefetch.redraw_requested = true;
}

static void icon_prefetch_worker(void* user) {
    (void)user;
    while (!g_icon_prefetch.stop) {
        const bool full = g_icon_prefetch.full;
        char names[ICON_SNAPSHOT_MAX][64];
        int name_count = 0;
        int total = 0;
        int done = 0;

        if (full) {
            for (int i = 0; i < g_manifest.count; i++) {
                const HbPackage* package = &g_manifest.items[i];
                if (package_has_icon_source(package) && !icon_cached(package->name))
                    total++;
            }
        } else {
            mutexLock(&g_icon_snapshot_lock);
            name_count = g_icon_target_count;
            for (int i = 0; i < name_count; i++)
                snprintf(names[i], sizeof(names[i]), "%s", g_icon_targets[i]);
            mutexUnlock(&g_icon_snapshot_lock);
            for (int i = 0; i < name_count; i++) {
                const HbPackage* package = package_by_name(names[i]);
                if (package && package_has_icon_source(package) && !icon_cached(names[i]))
                    total++;
            }
        }

        g_icon_prefetch.done = 0;
        g_icon_prefetch.total = total;
        g_icon_prefetch.complete = total == 0;

        if (full) {
            for (int i = 0; i < g_manifest.count && !g_icon_prefetch.stop; i++) {
                HbPackage* package = &g_manifest.items[i];
                if (!package_has_icon_source(package) || icon_cached(package->name))
                    continue;
                icon_prepare_package(package);
                g_icon_prefetch.done = ++done;
            }
        } else {
            for (int i = 0; i < name_count && !g_icon_prefetch.stop; i++) {
                HbPackage* package = package_by_name(names[i]);
                if (!package || !package_has_icon_source(package) || icon_cached(names[i]))
                    continue;
                icon_prepare_package(package);
                g_icon_prefetch.done = ++done;
            }
        }

        g_icon_prefetch.complete = true;
        /* Re-read the published page snapshot; view/category/scroll changes
         * never stop or wait for this worker. */
        svcSleepThread(100 * 1000 * 1000);
    }
    g_icon_prefetch.running = false;
}

static void icon_prefetch_set_lazy(void) {
    g_icon_prefetch.full = false;
    g_icon_prefetch.complete = true;
}

/* Only used when the manifest is about to be freed or the app is exiting.
 * Never called from view/category/scroll handlers. */
static void icon_prefetch_shutdown(void) {
    if (!g_icon_prefetch.running)
        return;
    g_icon_prefetch.stop = true;
    threadWaitForExit(&g_icon_prefetch.thread);
    threadClose(&g_icon_prefetch.thread);
    g_icon_prefetch.running = false;
    g_icon_prefetch.stop = false;
}

static void icon_prefetch_start(bool full) {
    if (!g_network_ready || !g_manifest.count)
        return;
    g_icon_prefetch.full = full;
    g_icon_prefetch.complete = false;
    if (g_icon_prefetch.running)
        return;
    g_icon_prefetch.stop = false;
    if (R_FAILED(threadCreate(&g_icon_prefetch.thread, icon_prefetch_worker, NULL,
                              NULL, 0x40000, 0x2C, -2)))
        return;
    if (R_FAILED(threadStart(&g_icon_prefetch.thread))) {
        threadClose(&g_icon_prefetch.thread);
        return;
    }
    g_icon_prefetch.running = true;
}

static void icon_prefetch_ensure(void) {
    if (g_icon_prefetch.running)
        return;
    icon_prefetch_start(g_manifest.count <= ICON_LAZY_THRESHOLD);
}

static bool icon_prefetch_take_redraw(void) {
    if (!g_icon_prefetch.redraw_requested)
        return false;
    g_icon_prefetch.redraw_requested = false;
    return true;
}

static const CachedIcon* icon_for(const HbPackage* package) {
    if (!package)
        return NULL;
    /* Draw-only lookup: the background worker already downloaded and decoded
     * the image. No file access, no PNG decode, no HTTP can happen here. */
    mutexLock(&g_icon_lock);
    for (int i = 0; i < g_icon_count; i++) {
        if (strcmp(g_icons[i].name, package->name) == 0) {
            const CachedIcon* found = g_icons[i].pixels ? &g_icons[i] : NULL;
            mutexUnlock(&g_icon_lock);
            return found;
        }
    }
    mutexUnlock(&g_icon_lock);
    return NULL;
}

static const char* display_version(const HbPackage* package) {
    if (strcmp(package->version, "latest") == 0 ||
        strcmp(package->version, "test") == 0 ||
        strcmp(package->version, "unknown") == 0)
        return "Latest release";
    return package->version;
}

static void format_compact_count(unsigned long long value, char* out, size_t out_size) {
    if (!out || !out_size)
        return;
    if (value >= 1000000ULL)
        snprintf(out, out_size, "%.1fM", (double)value / 1000000.0);
    else if (value >= 1000ULL)
        snprintf(out, out_size, "%.1fk", (double)value / 1000.0);
    else
        snprintf(out, out_size, "%llu", value);
    /* Trim trailing ".0" for cleaner badges (1.0k -> 1k). */
    char* dot = strchr(out, '.');
    if (dot && dot[1] == '0' && (dot[2] == 'k' || dot[2] == 'M' || dot[2] == '\0')) {
        memmove(dot, dot + 2, strlen(dot + 2) + 1);
    }
}

static void draw_small_star(Ui* ui, int x, int y, u32 color) {
    /* 9x9 simple star, drawn with small rects so it renders without emoji font support. */
    ui_rect(ui, x + 3, y + 0, 3, 2, color);
    ui_rect(ui, x + 2, y + 2, 5, 2, color);
    ui_rect(ui, x + 0, y + 3, 9, 2, color);
    ui_rect(ui, x + 1, y + 5, 7, 2, color);
    ui_rect(ui, x + 1, y + 7, 2, 2, color);
    ui_rect(ui, x + 6, y + 7, 2, 2, color);
}

static void draw_small_download(Ui* ui, int x, int y, u32 color) {
    /* 9x9 down-arrow. */
    ui_rect(ui, x + 3, y + 0, 3, 5, color);
    ui_rect(ui, x + 1, y + 4, 7, 2, color);
    ui_rect(ui, x + 3, y + 6, 3, 2, color);
    ui_rect(ui, x + 0, y + 8, 9, 1, color);
}

static void ensure_app_icon_loaded(void) {
    if (g_app_icon_loaded)
        return;
    char path[256];
    snprintf(path, sizeof(path), CACHE_DIR "/app_icon.jpg");
    path_mkdirs(CACHE_DIR);
    FILE* f = fopen(path, "wb");
    if (f) {
        fwrite(app_icon_jpg, 1, (size_t)app_icon_jpg_size, f);
        fclose(f);
    }
    if (ui_load_image(path, &g_app_icon_pixels, &g_app_icon_w, &g_app_icon_h) == 0) {
        g_app_icon_loaded = true;
    } else {
        g_app_icon_pixels = NULL;
        g_app_icon_w = g_app_icon_h = 0;
        /* Keep retrying on next frame until dirs are ready. */
    }
}



static void draw_pill(Ui* ui, int x, int y, int width, int height, u32 top, u32 bottom, const char* label, int font, u32 text_color);
static void draw_pill_outline(Ui* ui, int x, int y, int width, int height, const char* label, int font, u32 outline, u32 text_color);
static u32 lighten_color(u32 color, int amount);
/// Flat panel surface used by the transfer views: solid fill + hairline rim,
/// aligned with the shop cards. No blur, no drop shadows, no sheen.
static void draw_panel_surface(Ui* ui, int x, int y, int width, int height,
                               int radius, u32 tint);

static void draw_loading(Ui* ui, const char* message, int percent) {
    if (!ui)
        return;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, RGBA8(18, 20, 42, 255), RGBA8(44, 24, 72, 255));
    /* Decorative soft blocks */
    ui_fill_gradient(ui, 760, -40, 420, 420, 180, RGBA8(112, 140, 255, 48), RGBA8(178, 124, 255, 10));
    ui_fill_gradient(ui, -80, 420, 420, 420, 180, RGBA8(255, 122, 184, 28), RGBA8(18, 20, 42, 0));

    const int card_w = 620;
    const int card_h = 280;
    const int card_x = (UI_WIDTH - card_w) / 2;
    const int card_y = 210;
    ui_rect_rounded(ui, card_x + 6, card_y + 10, card_w, card_h, 34, RGBA8(0, 0, 0, 70));
    ui_fill_gradient(ui, card_x, card_y, card_w, card_h, 34, RGBA8(30, 36, 62, 240), RGBA8(18, 22, 40, 240));
    ui_rect_rounded_outline(ui, card_x, card_y, card_w, card_h, 34, 1, RGBA8(120, 140, 255, 90));

    if (g_app_icon_pixels && g_app_icon_w > 0 && g_app_icon_h > 0) {
        ui_image_rounded(ui, card_x + 48, card_y + 56, 96, 96, 28,
                         g_app_icon_pixels, g_app_icon_w, g_app_icon_h);
        ui_rect_rounded_outline(ui, card_x + 45, card_y + 53, 102, 102, 30, 2, RGBA8(140, 160, 255, 120));
    } else {
        ui_fill_gradient(ui, card_x + 48, card_y + 56, 96, 96, 28, COLOR_ACCENT, COLOR_ACCENT_ALT);
        ui_text(ui, card_x + 78, card_y + 84, "N", 40, RGBA8(12, 14, 24, 255));
    }
    ui_text(ui, card_x + 168, card_y + 68, APP_BRAND_TOP, 34, COLOR_TEXT);
    ui_text(ui, card_x + 168, card_y + 112, APP_BRAND_BOTTOM, 26, COLOR_ACCENT);
    ui_text(ui, card_x + 168, card_y + 156, "Fast homebrew browser for Switch 2", 14, COLOR_MUTED);

    /* Progress bar */
    const int bar_x = card_x + 48;
    const int bar_y = card_y + 214;
    const int bar_w = card_w - 96;
    ui_rect_rounded(ui, bar_x, bar_y, bar_w, 10, 5, RGBA8(255, 255, 255, 18));
    const int fill = bar_w * percent / 100;
    if (fill > 0)
        ui_fill_gradient(ui, bar_x, bar_y, fill, 10, 5, COLOR_ACCENT, COLOR_ACCENT_ALT);
    char pct[16];
    snprintf(pct, sizeof(pct), "%d%%", percent);
    const int pct_w = ui_text_width(ui, pct, 12);
    ui_text(ui, bar_x + bar_w - pct_w, bar_y - 18, pct, 12, COLOR_ACCENT);
    ui_text_truncated(ui, bar_x, bar_y + 22, message ? message : "Loading...", 13, COLOR_MUTED, bar_w - pct_w - 10);
    ui_end(ui);
}

static void draw_icon_loading(Ui* ui, int done, int total, const char* message) {
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, COLOR_BACKGROUND, COLOR_BACKGROUND_ALT);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, 140, 0, RGBA8(28, 34, 72, 255), COLOR_BACKGROUND);
    ui_fill_gradient(ui, 28, 28, 56, 56, 16, COLOR_ACCENT, COLOR_ACCENT_ALT);
    ui_text(ui, 47, 44, "N", 24, RGBA8(12, 14, 24, 255));
    ui_text(ui, 98, 34, APP_BRAND, 18, COLOR_TEXT);
    ui_text(ui, 98, 58, "Loading icons", 12, COLOR_MUTED);

    const int card_x = 72;
    const int card_y = 190;
    const int card_w = UI_WIDTH - 144;
    const int card_h = 260;
    ui_rect_rounded(ui, card_x + 4, card_y + 8, card_w, card_h, 28, RGBA8(0, 0, 0, 70));
    ui_fill_gradient(ui, card_x, card_y, card_w, card_h, 28, RGBA8(30, 36, 62, 255), RGBA8(18, 22, 38, 255));
    ui_rect_rounded_outline(ui, card_x, card_y, card_w, card_h, 28, 1, COLOR_OUTLINE);
    ui_text_truncated(ui, card_x + 36, card_y + 40, message ? message : "Loading icons...", 22, COLOR_TEXT, card_w - 72);
    char progress[64];
    snprintf(progress, sizeof(progress), "%d / %d", done, total);
    ui_text(ui, card_x + 36, card_y + 86, progress, 30, COLOR_ACCENT);

    const int bar_x = card_x + 36;
    const int bar_y = card_y + 150;
    const int bar_width = card_w - 72;
    ui_rect_rounded(ui, bar_x, bar_y, bar_width, 16, 8, RGBA8(255, 255, 255, 14));
    if (total > 0) {
        int filled = bar_width * done / total;
        if (filled < 0) filled = 0;
        if (filled > bar_width) filled = bar_width;
        ui_fill_gradient(ui, bar_x, bar_y, filled, 16, 8, COLOR_ACCENT, COLOR_ACCENT_ALT);
    }
    draw_pill_outline(ui, card_x + 36, card_y + 196, 180, 38, "B  Skip", 13, COLOR_OUTLINE, COLOR_TEXT);
    ui_text(ui, card_x + 236, card_y + 206, "Icons continue loading in background.", 12, COLOR_MUTED);
    ui_end(ui);
}

static void draw_panel_surface(Ui* ui, int x, int y, int width, int height,
                               int radius, u32 tint) {
    if (!ui || width <= 0 || height <= 0)
        return;
    ui_rect_rounded(ui, x, y, width, height, radius,
                    (tint & 0x00ffffffu) | 0xff000000u);
    ui_rect_rounded_outline(ui, x, y, width, height, radius, 1, COLOR_OUTLINE);
}

/* -------------------------------------------------------------------------
 * V3 widgets. Everything below is built from the rounded/gradient primitives
 * added in M0, so the shop no longer looks like the V2 teal grid.
 * ---------------------------------------------------------------------- */

/// Picks black or white text for the brightest end of a gradient.
static u32 pill_text_color(u32 top, u32 bottom) {
    unsigned brightest = 0;
    const u32 samples[2] = {top, bottom};
    for (int i = 0; i < 2; i++) {
        const u32 c = samples[i];
        const unsigned r = c & 0xff, g = (c >> 8) & 0xff, b = (c >> 16) & 0xff;
        const unsigned luma = 299 * r + 587 * g + 114 * b;
        if (luma > brightest)
            brightest = luma;
    }
    return brightest > 170000 ? RGBA8(12, 14, 20, 255)
                              : RGBA8(255, 255, 255, 255);
}

/// Filled gradient pill with a centred label.
static void draw_pill(Ui* ui, int x, int y, int width, int height, u32 top,
                      u32 bottom, const char* label, int font, u32 text_color) {
    const int radius = height / 2;
    ui_fill_gradient(ui, x, y, width, height, radius, top, bottom);
    if (!label || !label[0])
        return;
    const int text_width = ui_text_width(ui, label, font);
    ui_text(ui, x + (width - text_width) / 2, y + (height - font) / 2, label, font,
            text_color);
}

/// Outlined pill used for secondary actions.
static void draw_pill_outline(Ui* ui, int x, int y, int width, int height,
                              const char* label, int font, u32 outline,
                              u32 text_color) {
    const int radius = height / 2;
    ui_rect_rounded(ui, x, y, width, height, radius, RGBA8(0, 0, 0, 46));
    ui_rect_rounded_outline(ui, x, y, width, height, radius, 1, outline);
    if (!label || !label[0])
        return;
    const int text_width = ui_text_width(ui, label, font);
    ui_text(ui, x + (width - text_width) / 2, y + (height - font) / 2, label, font,
            text_color);
}

static bool g_sidebar_focus;
static int g_sidebar_selected;

enum {
    SIDEBAR_NAV_ALL = 0,
    SIDEBAR_NAV_UPDATES,
    SIDEBAR_NAV_INSTALLED,
    SIDEBAR_NAV_AVAILABLE,
    SIDEBAR_NAV_FAVORITES,
    SIDEBAR_NAV_DISCOVER,
    SIDEBAR_NAV_CATEGORY_FIRST,
    SIDEBAR_NAV_CATEGORY_LAST = SIDEBAR_NAV_CATEGORY_FIRST + (CAT_COUNT - CAT_SYSTEM) - 1,
    SIDEBAR_NAV_SYNC,
    SIDEBAR_NAV_SEARCH,
    SIDEBAR_NAV_VIEW,
    SIDEBAR_NAV_SETTINGS,
    SIDEBAR_NAV_WORKSPACE,
    SIDEBAR_NAV_COUNT
};

/// Counts packages for one sidebar entry, independent of the active filter so
/// the rail does not shuffle every time a filter is toggled.
static int sidebar_count(int category, int filter) {
    int total = 0;
    for (int i = 0; i < g_manifest.count; i++) {
        const HbPackage* package = &g_manifest.items[i];
        if (category != CAT_ALL && package_category_index(package) != category)
            continue;
        const InstalledState* state = package_state(package);
        const bool installed = state && state->installed;
        if (filter == FILTER_UPDATES && !(installed && state->update))
            continue;
        if (filter == FILTER_INSTALLED && !installed)
            continue;
        if (filter == FILTER_NOT_INSTALLED && installed)
            continue;
        if (filter == FILTER_FAVORITES && !favorites_has(&g_favorites, package->name))
            continue;
        if (filter == FILTER_DISCOVER && !package_is_new(package))
            continue;
        total++;
    }
    return total;
}

/// A package counts as "new" for two weeks after its release timestamp.
static bool package_is_new(const HbPackage* package) {
    const unsigned long long published = package_published_timestamp(package);
    if (!published)
        return false;
    const unsigned long long now = (unsigned long long)time(NULL);
    return now > published && now - published < 14ULL * 86400ULL;
}

static bool package_touch_installable(const HbPackage* package) {
    return package && !package->local_only && !package->protected_entry;
}

static bool package_has_update(const HbPackage* package) {
    const InstalledState* state = package_state(package);
    return state && state->installed && state->update;
}

static bool package_is_installed(const HbPackage* package) {
    const InstalledState* state = package_state(package);
    return state && state->installed;
}

static const char* package_action_label(const HbPackage* package) {
    if (!package_touch_installable(package))
        return "Local";
    const InstalledState* state = package_state(package);
    if (!state || !state->installed)
        return "Install";
    return state->update ? "Update" : "Reinstall";
}

/// One navigation row in the left rail.
static void draw_sidebar_item(Ui* ui, int y, const char* label, int count,
                              bool active, u32 accent, TouchKind kind,
                              int index, int nav_index) {
    const int x = 10;
    const int width = SIDEBAR_WIDTH - 20;
    const int height = 31;
    const bool focused = g_sidebar_focus && g_sidebar_selected == nav_index;
    if (active || focused) {
        const u32 top = focused ? RGBA8(62, 76, 150, 255) : RGBA8(46, 58, 122, 255);
        const u32 bot = focused ? RGBA8(78, 56, 138, 255) : RGBA8(58, 42, 108, 255);
        ui_fill_gradient(ui, x, y, width, height, 12, top, bot);
        ui_rect_rounded_outline(ui, x, y, width, height, 12, 1,
                                focused ? COLOR_ACCENT : RGBA8(126, 152, 255, 150));
        ui_rect_rounded(ui, x + 1, y + 9, 3, height - 18, 2, accent);
    }
    ui_circle(ui, x + 19, y + height / 2, 3,
              active ? accent : RGBA8(74, 86, 118, 255));
    ui_text(ui, x + 30, y + (height - 13) / 2, label, 13,
            (active || focused) ? COLOR_TEXT : COLOR_MUTED);
    if (count >= 0) {
        char buffer[16];
        snprintf(buffer, sizeof(buffer), "%d", count);
        const int count_width = ui_text_width(ui, buffer, 11);
        ui_text(ui, x + width - 10 - count_width, y + (height - 11) / 2, buffer, 11,
                active ? accent : RGBA8(104, 116, 146, 255));
    }
    touch_add(x, y, width, height, kind, index);
}

static void draw_sidebar_action(Ui* ui, int x, int y, int width, int height,
                               const char* label, bool primary, int nav_index,
                               TouchKind kind, int index) {
    const bool focused = g_sidebar_focus && g_sidebar_selected == nav_index;
    if (primary) {
        draw_pill(ui, x, y, width, height,
                  focused ? lighten_color(COLOR_ACCENT, 20) : COLOR_ACCENT,
                  focused ? lighten_color(COLOR_ACCENT_ALT, 20) : COLOR_ACCENT_ALT,
                  label, 13, RGBA8(255, 255, 255, 255));
        if (focused)
            ui_rect_rounded_outline(ui, x, y, width, height, height / 2, 2, COLOR_TEXT);
    } else {
        draw_pill_outline(ui, x, y, width, height, label, 11,
                          focused ? COLOR_ACCENT : COLOR_OUTLINE,
                          focused ? COLOR_TEXT : COLOR_TEXT);
        if (focused)
            ui_rect_rounded_outline(ui, x - 1, y - 1, width + 2, height + 2,
                                    height / 2 + 1, 1, COLOR_ACCENT);
    }
    touch_add(x, y, width, height, kind, index);
}

/// Persistent left navigation rail: brand, filters, categories, quick actions.
static void draw_sidebar(Ui* ui) {
    ui_rect(ui, 0, 0, SIDEBAR_WIDTH, UI_HEIGHT, COLOR_PANEL);
    ui_fill_gradient(ui, SIDEBAR_WIDTH - 1, 0, 1, UI_HEIGHT, 0,
                     RGBA8(52, 62, 90, 255), RGBA8(30, 36, 56, 255));

    ensure_app_icon_loaded();
    {
        const int icon_x = 14;
        const int icon_y = 16;
        const int icon_s = 44;
        if (g_app_icon_pixels && g_app_icon_w > 0 && g_app_icon_h > 0) {
            ui_image_rounded(ui, icon_x, icon_y, icon_s, icon_s, 13,
                             g_app_icon_pixels, g_app_icon_w, g_app_icon_h);
        } else {
            ui_fill_gradient(ui, icon_x, icon_y, icon_s, icon_s, 13, COLOR_ACCENT, COLOR_ACCENT_ALT);
        }
    }
    ui_text(ui, 68, 20, APP_BRAND_TOP, 15, COLOR_TEXT);
    ui_text(ui, 68, 38, APP_BRAND_BOTTOM, 12, COLOR_ACCENT);

    ui_text(ui, 14, 78, "LIBRARY", 9, RGBA8(104, 116, 146, 255));
    int y = 92;
    draw_sidebar_item(ui, y, "All", sidebar_count(CAT_ALL, FILTER_ALL),
                      g_filter == FILTER_ALL && g_category == CAT_ALL && !g_show_transfer_panel,
                      COLOR_ACCENT, TCH_FILTER, FILTER_ALL, SIDEBAR_NAV_ALL);
    y += 33;
    draw_sidebar_item(ui, y, "Updates", sidebar_count(CAT_ALL, FILTER_UPDATES),
                      g_filter == FILTER_UPDATES && !g_show_transfer_panel,
                      COLOR_UPDATE, TCH_FILTER, FILTER_UPDATES, SIDEBAR_NAV_UPDATES);
    y += 33;
    draw_sidebar_item(ui, y, "Installed", sidebar_count(CAT_ALL, FILTER_INSTALLED),
                      g_filter == FILTER_INSTALLED && !g_show_transfer_panel,
                      COLOR_GREEN, TCH_FILTER, FILTER_INSTALLED, SIDEBAR_NAV_INSTALLED);
    y += 33;
    draw_sidebar_item(ui, y, "Available",
                      sidebar_count(CAT_ALL, FILTER_NOT_INSTALLED),
                      g_filter == FILTER_NOT_INSTALLED && !g_show_transfer_panel,
                      COLOR_REINSTALL, TCH_FILTER, FILTER_NOT_INSTALLED, SIDEBAR_NAV_AVAILABLE);

    y += 33;
    draw_sidebar_item(ui, y, "Favorites", sidebar_count(CAT_ALL, FILTER_FAVORITES),
                      g_filter == FILTER_FAVORITES && !g_show_transfer_panel,
                      COLOR_ACCENT, TCH_FILTER, FILTER_FAVORITES, SIDEBAR_NAV_FAVORITES);
    y += 33;
    draw_sidebar_item(ui, y, "Discover", sidebar_count(CAT_ALL, FILTER_DISCOVER),
                      g_filter == FILTER_DISCOVER && !g_show_transfer_panel,
                      COLOR_GREEN, TCH_FILTER, FILTER_DISCOVER, SIDEBAR_NAV_DISCOVER);
    y += 33;
    ui_text(ui, 14, y + 6, "CATEGORIES", 9, RGBA8(104, 116, 146, 255));
    y += 20;
    for (int i = CAT_SYSTEM; i < CAT_COUNT; i++) {
        draw_sidebar_item(ui, y, kCategoryNames[i], sidebar_count(i, g_filter),
                          g_category == i, kCategoryColors[i], TCH_CATEGORY, i,
                          SIDEBAR_NAV_CATEGORY_FIRST + (i - CAT_SYSTEM));
        y += 33;
    }

    draw_sidebar_action(ui, 10, 520, SIDEBAR_WIDTH - 20, 36, "Transfer port", true,
                        SIDEBAR_NAV_SYNC, TCH_FOOTER_SYNC, 0);
    draw_sidebar_action(ui, 10, 562, SIDEBAR_WIDTH - 20, 34,
                        g_search[0] ? "Search *" : "Search", false,
                        SIDEBAR_NAV_SEARCH, TCH_FOOTER_FIND, 0);
    draw_sidebar_action(ui, 10, 602, 70, 32, g_list_view ? "List" : "Grid", false,
                        SIDEBAR_NAV_VIEW, TCH_FOOTER_VIEW, 0);
    draw_sidebar_action(ui, 88, 602, 70, 32, "Settings", false,
                        SIDEBAR_NAV_SETTINGS, TCH_NAV_SETTINGS, 0);

    char workspace_label[48];
    snprintf(workspace_label,sizeof workspace_label,"Workspace (%d)",g_marked_count);
    draw_sidebar_action(ui,10,642,SIDEBAR_WIDTH-20,32,workspace_label,false,
                        SIDEBAR_NAV_WORKSPACE,TCH_WORKSPACE,0);
    ui_text(ui,14,686,"v" APP_VERSION,10,COLOR_MUTED);
}

static void draw_card(Ui* ui, const HbPackage* package, int x, int y, bool selected,
                      bool marked, int index) {
    const int width = CARD_WIDTH;
    const int height = CARD_HEIGHT;
    const int radius = CARD_RADIUS;

    /* Soft depth: a dark drop rect for every card, an accent halo for the
     * focused one. Both are span-filled, so six cards stay cheap. */
    if (selected) {
        ui_rect_rounded(ui, x - 3, y - 3, width + 6, height + 6, radius + 3,
                        COLOR_ACCENT);
        ui_fill_gradient(ui, x, y, width, height, radius, COLOR_CARD_HOVER,
                         RGBA8(24, 30, 52, 255));
    } else {
        ui_rect_rounded(ui, x + 2, y + 5, width, height, radius,
                        RGBA8(0, 0, 0, 80));
        ui_fill_gradient(ui, x, y, width, height, radius, COLOR_CARD,
                         RGBA8(18, 22, 36, 255));
        ui_rect_rounded_outline(ui, x, y, width, height, radius, 1,
                                COLOR_OUTLINE);
    }

    {
        const int category = package_category_index(package);
        const int badge_width = ui_text_width(ui, kCategoryNames[category], 10) + 16;
        ui_rect_rounded(ui, x + 12, y + 10, badge_width, 18, 9, RGBA8(0, 0, 0, 90));
        ui_text(ui, x + 20, y + 13, kCategoryNames[category], 10,
                kCategoryColors[category]);
    }

    {
        const bool update = package_has_update(package);
        const bool installed = package_is_installed(package);
        const bool fresh = !installed && package_is_new(package);
        const bool has_metrics = package->stars_known || package->downloads_known;
        int badge_right = x + width - 12;

        if (update) {
            const char* label = "UPDATE";
            const int label_width = ui_text_width(ui, label, 9) + 14;
            ui_rect_rounded(ui, badge_right - label_width, y + 10, label_width, 18, 9, COLOR_UPDATE_DIM);
            ui_text(ui, badge_right - label_width + 7, y + 14, label, 9, COLOR_UPDATE);
            badge_right -= label_width + 6;
        }

        if (has_metrics) {
            /* Real catalog metrics replace READY/NEW text: star + downloads. */
            char stars[16] = {0};
            char downloads[16] = {0};
            if (package->stars_known)
                format_compact_count(package->stars, stars, sizeof(stars));
            if (package->downloads_known)
                format_compact_count(package->downloads, downloads, sizeof(downloads));

            int metrics_w = 10;
            if (stars[0]) metrics_w += 12 + ui_text_width(ui, stars, 9);
            if (stars[0] && downloads[0]) metrics_w += 8;
            if (downloads[0]) metrics_w += 12 + ui_text_width(ui, downloads, 9);
            int mx = badge_right - metrics_w;
            if (mx < x + 74) mx = x + 74;
            ui_rect_rounded(ui, mx - 6, y + 10, metrics_w + 2, 18, 9, RGBA8(0, 0, 0, 95));
            int cx = mx;
            if (stars[0]) {
                draw_small_star(ui, cx, y + 14, RGBA8(255, 204, 84, 255));
                cx += 12;
                ui_text(ui, cx, y + 14, stars, 9, RGBA8(255, 228, 150, 255));
                cx += ui_text_width(ui, stars, 9);
            }
            if (stars[0] && downloads[0]) cx += 8;
            if (downloads[0]) {
                draw_small_download(ui, cx, y + 14, RGBA8(140, 200, 255, 255));
                cx += 12;
                ui_text(ui, cx, y + 14, downloads, 9, COLOR_MUTED);
            }
        } else if (!update) {
            const char* label = installed ? "READY" : (fresh ? "NEW" : NULL);
            if (label) {
                const u32 fill = installed ? RGBA8(18, 64, 50, 255) : COLOR_ACCENT_DIM;
                const u32 text = installed ? COLOR_GREEN : COLOR_TEXT;
                const int label_width = ui_text_width(ui, label, 9) + 14;
                ui_rect_rounded(ui, badge_right - label_width, y + 10, label_width, 18, 9, fill);
                ui_text(ui, badge_right - label_width + 7, y + 14, label, 9, text);
            } else if (marked) {
                ui_circle(ui, x + width - 20, y + 19, 5, COLOR_ACCENT);
            }
        } else if (marked) {
            ui_circle(ui, x + 18, y + 19, 4, COLOR_ACCENT);
        }
    }

    const int icon_size = CARD_ICON_SIZE;
    const int icon_x = x + (width - icon_size) / 2;
    const int icon_y = y + 40;
    ui_fill_gradient(ui, icon_x - 4, icon_y - 4, icon_size + 8, icon_size + 8, 22,
                     RGBA8(112, 140, 255, 34), RGBA8(178, 124, 255, 30));
    ui_rect_rounded(ui, icon_x, icon_y, icon_size, icon_size, 20, COLOR_PANEL);
    const CachedIcon* icon = icon_for(package);
    if (icon) {
        ui_image_rounded(ui, icon_x, icon_y, icon_size, icon_size, 20,
                         icon->pixels, icon->width, icon->height);
    } else {
        char initial[2] = { package->title[0] ? package->title[0] : '?', '\0' };
        const int initial_width = ui_text_width(ui, initial, 38);
        ui_text(ui, icon_x + (icon_size - initial_width) / 2, icon_y + 24,
                initial, 38, COLOR_MUTED);
    }
    ui_rect_rounded_outline(ui, icon_x - 4, icon_y - 4, icon_size + 8,
                            icon_size + 8, 22, 1, RGBA8(112, 140, 255, 80));

    ui_text_truncated(ui, x + 14, y + 142, package->title, 16, COLOR_TEXT,
                      width - 28);
    ui_text_truncated(ui, x + 14, y + 162, package->author, 12, COLOR_MUTED,
                      width - 28);

    ui_text_truncated(ui, x + 14, y + 210, display_version(package), 10,
                      COLOR_MUTED, width - 120);

    const bool active = package_touch_installable(package);
    const bool update_action = active && package_has_update(package);
    const bool reinstall_action = active && !update_action && package_is_installed(package);
    const char* label = package_action_label(package);
    const int button_width = 94;
    const int button_height = 32;
    const int button_x = x + width - 12 - button_width;
    const int button_y = y + 198;
    if (update_action) {
        draw_pill(ui, button_x, button_y, button_width, button_height, COLOR_UPDATE,
                  RGBA8(255, 138, 60, 255), label, 12,
                  pill_text_color(COLOR_UPDATE, RGBA8(255, 138, 60, 255)));
    } else if (reinstall_action) {
        draw_pill(ui, button_x, button_y, button_width, button_height,
                  COLOR_REINSTALL, RGBA8(90, 230, 200, 255), label, 12,
                  RGBA8(10, 24, 24, 255));
    } else if (active) {
        draw_pill(ui, button_x, button_y, button_width, button_height, COLOR_ACCENT,
                  COLOR_ACCENT_ALT, label, 12, RGBA8(255, 255, 255, 255));
    } else {
        draw_pill_outline(ui, button_x, button_y, button_width, button_height,
                          label, 12, COLOR_OUTLINE, COLOR_MUTED);
    }

    touch_add(x, y, width, height, TCH_ITEM, index);
    if (active)
        touch_add(button_x, button_y, button_width, button_height,
                  TCH_ITEM_ACTION, index);
}

static void draw_scrollbar(Ui* ui, int first, int visible, int total) {
    if (total <= visible)
        return;
    const int x = 912, y = 112, width = 6, height = 512;
    int thumb_height = height * visible / total;
    if (thumb_height < 28)
        thumb_height = 28;
    int max_first = total - visible;
    if (first > max_first)
        first = max_first;
    if (first < 0)
        first = 0;
    ui_rect_rounded(ui, x, y, width, height, 3, RGBA8(255, 255, 255, 16));
    const int thumb_y = y + (height - thumb_height) * first / max_first;
    ui_fill_gradient(ui, x, thumb_y, width, thumb_height, 3, COLOR_ACCENT,
                     COLOR_ACCENT_ALT);
    touch_add(x - 10, y - 8, width + 20, height + 16, TCH_SCROLLBAR, first);
}

static void draw_list_row(Ui* ui, const HbPackage* package, int x, int y, int width,
                          bool selected, bool marked, int index) {
    const int height = 64;
    const int radius = 14;
    if (selected) {
        ui_rect_rounded(ui, x - 2, y - 2, width + 4, height + 4, radius + 2,
                        COLOR_ACCENT);
        ui_fill_gradient(ui, x, y, width, height, radius, COLOR_CARD_HOVER,
                         RGBA8(24, 30, 52, 255));
    } else {
        ui_fill_gradient(ui, x, y, width, height, radius, COLOR_CARD,
                         RGBA8(18, 22, 36, 255));
        ui_rect_rounded_outline(ui, x, y, width, height, radius, 1,
                                COLOR_OUTLINE);
    }
    ui_rect_rounded(ui, x + 2, y + 12, 3, height - 24, 2,
                    kCategoryColors[package_category_index(package)]);

    const int icon_size = 44;
    const int icon_x = x + 12;
    const int icon_y = y + 10;
    ui_rect_rounded(ui, icon_x, icon_y, icon_size, icon_size, 12, COLOR_PANEL);
    const CachedIcon* icon = icon_for(package);
    if (icon) {
        ui_image_rounded(ui, icon_x, icon_y, icon_size, icon_size, 12,
                         icon->pixels, icon->width, icon->height);
    } else {
        char initial[2] = { package->title[0] ? package->title[0] : '?', '\0' };
        const int initial_width = ui_text_width(ui, initial, 20);
        ui_text(ui, icon_x + (icon_size - initial_width) / 2, icon_y + 12,
                initial, 20, COLOR_MUTED);
    }

    const int button_width = 96;
    const int button_height = 28;
    const int button_x = x + width - 12 - button_width;
    const int button_y = y + 18;
    const int text_x = x + 70;
    const int text_width = width - 82 - button_width - 12;
    ui_text_truncated(ui, text_x, y + 10, package->title, 15, COLOR_TEXT, text_width);
    ui_text_truncated(ui, text_x, y + 29, package->author, 11, COLOR_MUTED,
                      text_width);
    const char* category = package_category_name(package);
    int meta_x = text_x;
    ui_text(ui, meta_x, y + 46, category, 10, COLOR_ACCENT);
    meta_x += ui_text_width(ui, category, 10) + 10;
    if (package->stars_known) {
        char stars[16] = {0};
        format_compact_count(package->stars, stars, sizeof(stars));
        draw_small_star(ui, meta_x, y + 46, RGBA8(255, 204, 84, 255));
        meta_x += 12;
        ui_text(ui, meta_x, y + 46, stars, 10, RGBA8(255, 228, 150, 255));
        meta_x += ui_text_width(ui, stars, 10) + 10;
    }
    if (package->downloads_known) {
        char downloads[16] = {0};
        format_compact_count(package->downloads, downloads, sizeof(downloads));
        draw_small_download(ui, meta_x, y + 46, RGBA8(140, 200, 255, 255));
        meta_x += 12;
        ui_text(ui, meta_x, y + 46, downloads, 10, COLOR_MUTED);
        meta_x += ui_text_width(ui, downloads, 10) + 10;
    }
    const char* version = display_version(package);
    const int version_width = ui_text_width(ui, version, 10);
    ui_text(ui, text_x + text_width - version_width, y + 46, version, 10,
            COLOR_MUTED);

    const bool active = package_touch_installable(package);
    const bool update_action = active && package_has_update(package);
    const bool reinstall_action = active && !update_action && package_is_installed(package);
    const char* label = package_action_label(package);
    if (update_action) {
        draw_pill(ui, button_x, button_y, button_width, button_height, COLOR_UPDATE,
                  RGBA8(255, 138, 60, 255), label, 11,
                  pill_text_color(COLOR_UPDATE, RGBA8(255, 138, 60, 255)));
    } else if (reinstall_action) {
        draw_pill(ui, button_x, button_y, button_width, button_height,
                  COLOR_REINSTALL, RGBA8(90, 230, 200, 255), label, 11,
                  RGBA8(10, 24, 24, 255));
    } else if (active) {
        draw_pill(ui, button_x, button_y, button_width, button_height, COLOR_ACCENT,
                  COLOR_ACCENT_ALT, label, 11, RGBA8(255, 255, 255, 255));
    } else {
        draw_pill_outline(ui, button_x, button_y, button_width, button_height,
                          label, 11, COLOR_OUTLINE, COLOR_MUTED);
    }

    touch_add(x, y, width, height, TCH_ITEM, index);
    if (active)
        touch_add(button_x, button_y, button_width, button_height,
                  TCH_ITEM_ACTION, index);
    if (marked) {
        ui_circle(ui, button_x - 12, y + 14, 4, COLOR_ACCENT);
    }
}

typedef struct {
    const char* name;
    int count;
    u32 colors[6];
} ButtonTheme;

static const ButtonTheme kButtonThemes[BUTTON_THEME_COUNT] = {
    {"Ocean Blue", 2, {RGBA8(74, 144, 255, 255), RGBA8(90, 210, 255, 255)}},
    {"Sunset Glow", 3, {RGBA8(255, 120, 110, 255), RGBA8(255, 170, 90, 255), RGBA8(255, 210, 120, 255)}},
    {"Mint Fresh", 2, {RGBA8(90, 220, 180, 255), RGBA8(120, 240, 210, 255)}},
    {"Violet Dream", 2, {RGBA8(160, 120, 255, 255), RGBA8(220, 140, 255, 255)}},
    {"Rose Gold", 3, {RGBA8(255, 140, 170, 255), RGBA8(255, 190, 160, 255), RGBA8(255, 220, 190, 255)}},
    {"Neon Lime", 2, {RGBA8(170, 235, 90, 255), RGBA8(120, 220, 120, 255)}},
    {"Ice Silver", 2, {RGBA8(200, 215, 235, 255), RGBA8(150, 175, 210, 255)}},
    {"Fire Ember", 3, {RGBA8(255, 90, 80, 255), RGBA8(255, 150, 70, 255), RGBA8(255, 210, 90, 255)}},
    {"Sky Breeze", 2, {RGBA8(100, 190, 255, 255), RGBA8(170, 230, 255, 255)}},
    {"Aurora", 2, {RGBA8(112, 140, 255, 255), RGBA8(178, 124, 255, 255)}},
};

static const char* button_theme_name(int theme) {
    if (theme < 0 || theme >= BUTTON_THEME_COUNT)
        theme = DEFAULT_BUTTON_THEME;
    return kButtonThemes[theme].name;
}

static u32 lighten_color(u32 color, int amount) {
    int r = (int)(color & 0xff);
    int g = (int)((color >> 8) & 0xff);
    int b = (int)((color >> 16) & 0xff);
    r += (255 - r) * amount / 100;
    g += (255 - g) * amount / 100;
    b += (255 - b) * amount / 100;
    return RGBA8(r, g, b, (color >> 24) & 0xff);
}

static void draw_primary_button(Ui* ui, int x, int y, int width, int height,
                               const char* label) {
    int theme = g_settings.button_theme;
    if (theme < 0 || theme >= BUTTON_THEME_COUNT)
        theme = DEFAULT_BUTTON_THEME;
    const ButtonTheme* style = &kButtonThemes[theme];
    const u32 top = style->colors[0];
    const u32 bottom = style->count > 1 ? style->colors[style->count - 1]
                                        : lighten_color(top, 22);
    draw_pill(ui, x, y, width, height, top, bottom, label, 15,
              pill_text_color(top, bottom));
}

static void draw_update_button(Ui* ui, int x, int y, int width, int height,
                               const char* label) {
    draw_pill(ui, x, y, width, height, COLOR_UPDATE, RGBA8(255, 132, 54, 255),
              label, 15, RGBA8(32, 18, 4, 255));
}

static void draw_reinstall_button(Ui* ui, int x, int y, int width, int height,
                                  const char* label) {
    draw_pill(ui, x, y, width, height, COLOR_REINSTALL, RGBA8(96, 230, 200, 255),
              label, 15, RGBA8(8, 24, 24, 255));
}

static void draw_danger_button(Ui* ui, int x, int y, int width, int height,
                               const char* label) {
    draw_pill(ui, x, y, width, height, COLOR_RED, RGBA8(170, 44, 72, 255), label,
              14, RGBA8(255, 240, 244, 255));
}

static bool readme_for(HbPackage* package) {
    if (!package->readme_fallback)
        return package->description[0] != '\0';
    const bool placeholder = strstr(package->description, "added for testing.") != NULL;
    if (package->description[0] && !placeholder)
        return true;
    char cache[512];
    snprintf(cache, sizeof(cache), README_DIR "/%s.txt", package->name);
    struct stat cached_status;
    if (stat(cache, &cached_status) != 0 || cached_status.st_size <= 1)
        return package->description[0] != '\0';
    if (placeholder) {
        remove(cache);
        return false;
    }
    /* readme_description() only reads the cached file when it is present; keep
     * it out of the draw path so a missing README never blocks a frame. */
    char description[sizeof(package->description)];
    char error[128];
    if (readme_description(package->url, package->branch, cache, description,
                           sizeof(description), error, sizeof(error)) == 0) {
        snprintf(package->description, sizeof(package->description), "%s", description);
        return true;
    }
    return package->description[0] != '\0';
}

static void draw_shop_content(Ui* ui);
static bool catalog_sync_active(void);

static void draw_workspace(Ui* ui);
static void draw_shop(Ui* ui) {
    if (g_workspace_view) {draw_workspace(ui);return;}
    if (!ui)
        return;
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, COLOR_BACKGROUND,
                     COLOR_BACKGROUND_ALT);
    /* Soft Aurora glow for a less flat background. */
    ui_fill_gradient(ui, UI_WIDTH - 420, -60, 460, 320, 160,
                     RGBA8(112, 140, 255, 26), RGBA8(18, 20, 42, 0));
    ui_fill_gradient(ui, SIDEBAR_WIDTH + 40, UI_HEIGHT - 260, 520, 280, 160,
                     RGBA8(255, 122, 184, 14), RGBA8(10, 12, 24, 0));
    draw_shop_content(ui);
    ui_end(ui);
    icon_prefetch_ensure();
}

/// Page title shown in the header for the current filter/category.
static const char* browse_title(void) {
    if (g_filter == FILTER_UPDATES)
        return "Updates";
    if (g_filter == FILTER_INSTALLED)
        return "Installed";
    if (g_filter == FILTER_NOT_INSTALLED)
        return "Available";
    if (g_filter == FILTER_FAVORITES) return "Favorites";
    if (g_filter == FILTER_DISCOVER) return "Discover - last 14 days";
    return kCategoryNames[g_category];
}

typedef struct {
    const char* label;
    TouchKind kind;
} FooterChip;

static void draw_footer_chips(Ui* ui) {
    static const FooterChip chips[] = {
        {"A Install", TCH_FOOTER_INSTALL},
        {"ZR Delete", TCH_FOOTER_DELETE},
        {"X Menu", TCH_FOOTER_MENU},
        {"Filter", TCH_FOOTER_STATUS},
        {"Y Mark", TCH_FOOTER_SELECT},
        {"- View", TCH_FOOTER_VIEW},
        {"L3 Find", TCH_FOOTER_FIND},
        {"RS Ver", TCH_FOOTER_VERSIONS},
        {"Cat", TCH_FOOTER_CATEGORY},
        {"Icons", TCH_FOOTER_ICONS},
        {"R Update all", TCH_FOOTER_UPDATE_ALL},
        {"+ Exit", TCH_FOOTER_EXIT},
    };
    const int bar_x = SIDEBAR_WIDTH;
    ui_rect(ui, bar_x, 660, UI_WIDTH - bar_x, 60, COLOR_PANEL);
    ui_fill_gradient(ui, bar_x, 660, UI_WIDTH - bar_x, 1, 0,
                     RGBA8(52, 62, 90, 255), RGBA8(30, 36, 56, 255));
    const int text_x = bar_x + 20;
    const int right_edge = UI_WIDTH - 24;
    char frame[32];
    snprintf(frame, sizeof(frame), "%.1f ms", (double)ui->last_frame_ms);
    const int frame_width = ui_text_width(ui, frame, 11);
    ui_text(ui, right_edge - frame_width, 668, frame, 11,
            RGBA8(104, 116, 146, 255));
    if (g_status[0])
        ui_text_truncated(ui, text_x, 668, g_status, 13, COLOR_TEXT,
                          right_edge - frame_width - 16 - text_x);
    if (!g_icon_prefetch.complete && g_icon_prefetch.total > 0) {
        char icon_progress[48];
        snprintf(icon_progress, sizeof(icon_progress), "Icons %d/%d",
                 g_icon_prefetch.done, g_icon_prefetch.total);
        const int progress_width = ui_text_width(ui, icon_progress, 11);
        ui_text(ui, right_edge - frame_width - 16 - progress_width, 668,
                icon_progress, 11, COLOR_ACCENT);
    }
    int x = text_x;
    const int y = 688;
    const int height = 24;
    for (size_t i = 0; i < sizeof(chips) / sizeof(chips[0]); i++) {
        const int width = ui_text_width(ui, chips[i].label, 11) + 16;
        if (x + width > right_edge)
            break;
        ui_rect_rounded(ui, x, y, width, height, 12,
                        RGBA8(255, 255, 255, 12));
        ui_rect_rounded_outline(ui, x, y, width, height, 12, 1,
                                RGBA8(52, 62, 90, 170));
        ui_text(ui, x + 8, y + 6, chips[i].label, 11, COLOR_MUTED);
        touch_add(x, y, width, height, chips[i].kind, 0);
        x += width + 6;
    }
}

/* ---- USB (MTP) page ---------------------------------------------------- */

static void format_byte_size(unsigned long long bytes, char* out, size_t out_size) {
    if (!out || out_size == 0)
        return;
    if (bytes >= 1024ull * 1024ull * 1024ull)
        snprintf(out, out_size, "%.2f GB", (double)bytes / 1073741824.0);
    else if (bytes >= 1024ull * 1024ull)
        snprintf(out, out_size, "%.1f MB", (double)bytes / 1048576.0);
    else if (bytes >= 1024ull)
        snprintf(out, out_size, "%.0f KB", (double)bytes / 1024.0);
    else
        snprintf(out, out_size, "%llu B", bytes);
}

/// Bytes moved in this USB session, including the file that is in flight.
static unsigned long long usb_session_bytes(const MtpServerStatus* s) {
    unsigned long long bytes = s->bytes_to_pc + s->bytes_to_switch;
    if (s->direction != 0 && s->done != UINT64_MAX)
        bytes += s->done;
    return bytes;
}

static void usb_meter_reset(void) {
    memset(&g_usb_meter, 0, sizeof(g_usb_meter));
}

/// Derives an instantaneous rate from the monotonic MTP byte counters. The
/// sample cadence is bounded so a redraw storm cannot inflate the rate.
static void usb_meter_sample(const MtpServerStatus* s) {
    const uint64_t now = svcGetSystemTick();
    const uint64_t freq = armGetSystemTickFreq();
    const unsigned long long bytes = usb_session_bytes(s);
    if (!g_usb_meter.last_tick || now <= g_usb_meter.last_tick ||
        now - g_usb_meter.last_tick > freq * 3) {
        g_usb_meter.last_tick = now;
        g_usb_meter.last_bytes = bytes;
        return;
    }
    const uint64_t elapsed = now - g_usb_meter.last_tick;
    if (elapsed * 3 < freq) /* at most ~3 samples/s */
        return;
    const unsigned long long delta =
        bytes > g_usb_meter.last_bytes ? bytes - g_usb_meter.last_bytes : 0;
    const double seconds = (double)elapsed / (double)freq;
    float instant = (float)((double)delta / seconds);
    const bool busy = s->running && (s->direction != 0) &&
                      s->state != ST_ERROR && s->state != ST_STARTING;
    if (!busy)
        instant = 0.0f;
    if (!busy)
        g_usb_meter.bps *= 0.30f; /* drops to zero ~2 s after a copy ends */
    else
        g_usb_meter.bps = g_usb_meter.bps * 0.45f + instant * 0.55f;
    if (g_usb_meter.bps < 16384.0f) /* settle to a clean zero when idle */
        g_usb_meter.bps = 0.0f;
    g_usb_meter.history[g_usb_meter.head] = g_usb_meter.bps;
    g_usb_meter.head = (g_usb_meter.head + 1) % USB_HISTORY_SAMPLES;
    if (g_usb_meter.count < USB_HISTORY_SAMPLES)
        g_usb_meter.count++;
    if (g_usb_meter.bps > g_usb_meter.peak)
        g_usb_meter.peak = g_usb_meter.bps;
    g_usb_meter.last_tick = now;
    g_usb_meter.last_bytes = bytes;
}

static void ensure_transfer_server(void) {
    if (!g_transfer_enabled || g_transfer_server || mtp_server_running() || catalog_sync_active())
        return;
    char terr[128] = {0};
    if (transfer_server_start(&g_transfer_server, 7777, terr, sizeof(terr)) == 0)
        set_status("Transfer port ready: 7777");
    else
        set_status("Transfer server: %s", terr);
}

static void toggle_transfer_server(void) {
    if (mtp_server_running()) {
        set_status("Stop TurboLink USB before starting Wi-Fi 7777.");
        return;
    }
    if (!g_network_ready) { set_status("Network unavailable. USB is independent."); return; }
    if (g_transfer_server) {
        transfer_server_stop(g_transfer_server);
        g_transfer_server = NULL;
        g_transfer_enabled = false;
        set_status("Transfer server stopped.");
        log_event("Wi-Fi transfer server stopped by user");
    } else {
        if (catalog_sync_active()) {set_status("Wait for catalog sync before starting Wi-Fi.");return;}
        char terr[128] = {0};
        g_transfer_enabled = true;
        if (transfer_server_start(&g_transfer_server, 7777, terr, sizeof(terr)) == 0) {
            set_status("Transfer server started on port 7777.");
            log_event("Wi-Fi transfer server started on port 7777");
        } else {
            g_transfer_enabled = false;
            set_status("Transfer server failed: %s", terr);
        }
    }
}

static void open_transfer_panel(int tab) {
    g_show_transfer_panel = true;
    g_transfer_tab = tab ? 1 : 0;
    g_transfer_scroll = 0x3fffffff; /* newest transfer stays in view */
    usb_meter_reset();
    if (g_transfer_tab == 0)
        ensure_transfer_server();
    if (g_transfer_tab == 1)
        set_status("USB panel. Y starts device mode. B closes, + exits.");
    else
        set_status("Wi-Fi 7777: enable on a trusted LAN only. B closes.");
}

/// Starts/stops the vendored OunceMTP worker. The panel calls this from the
/// UI thread only; mtp_server_stop() joins the worker before returning.
static void toggle_usb_mode(void) {
    if (mtp_server_running()) {
        usb_meter_reset();
        mtp_server_stop();
        if (g_wifi_paused_for_usb) {
            g_wifi_paused_for_usb = false;
            ensure_transfer_server();
            set_status("USB stopped. Wi-Fi 7777 is available again.");
        } else {
            set_status("USB transfer stopped.");
        }
    } else {
        if (catalog_sync_active()) {set_status("Wait for catalog sync before starting USB.");return;}
        /* The reference USB app runs with no HTTP server at all. Pausing :7777
         * hands the whole CPU and the SD queue to the MTP worker, then it is
         * restored as soon as USB mode stops. */
        if (g_transfer_server && g_transfer_enabled) {
            transfer_server_stop(g_transfer_server);
            g_transfer_server = NULL;
            g_wifi_paused_for_usb = true;
        }
        char usb_error[160] = "";
        if (mtp_server_start("sdmc:/", usb_error, sizeof(usb_error)) != 0) {
            if (g_wifi_paused_for_usb) {
                g_wifi_paused_for_usb = false;
                ensure_transfer_server();
            }
            set_status("%s", usb_error[0] ? usb_error : "USB could not start.");
        } else {
            usb_meter_reset();
            set_status(g_wifi_paused_for_usb
                           ? "USB mode on, Wi-Fi paused. Plug the bottom USB-C port into the PC."
                           : "USB mode on. Connect the bottom USB-C port to your PC.");
        }
    }
    mtp_server_get_status(&g_mtp_status);
}

/// Two tabs shared by both transfer views. 0 = Wi-Fi, 1 = USB.
static void draw_transfer_tabs(Ui* ui, int x, int y, int active) {
    static const struct {
        const char* label;
        int width;
        TouchKind kind;
    } tabs[2] = {
        {"Wi-Fi  7777", 160, TCH_TRANSFER_TAB_NET},
        {"TurboLink USB", 160, TCH_TRANSFER_TAB_USB},
    };
    const int height = 32;
    int tx = x;
    for (int i = 0; i < 2; i++) {
        const bool on = active == i;
        const bool usb = i == 1;
        if (on) {
            if (usb)
                ui_fill_gradient(ui, tx, y, tabs[i].width, height, 10,
                                 RGBA8(52, 176, 196, 255), RGBA8(76, 116, 240, 255));
            else
                ui_fill_gradient(ui, tx, y, tabs[i].width, height, 10,
                                 COLOR_ACCENT, COLOR_ACCENT_ALT);
            ui_rect_rounded_outline(ui, tx, y, tabs[i].width, height, 10, 1,
                                    RGBA8(255, 255, 255, 90));
        } else {
            ui_rect_rounded(ui, tx, y, tabs[i].width, height, 10,
                            RGBA8(255, 255, 255, 12));
            ui_rect_rounded_outline(ui, tx, y, tabs[i].width, height, 10, 1,
                                    RGBA8(132, 162, 226, 60));
        }
        const int label_w = ui_text_width(ui, tabs[i].label, 12);
        ui_text(ui, tx + (tabs[i].width - label_w) / 2, y + 9, tabs[i].label, 12,
                on ? RGBA8(255, 255, 255, 255) : COLOR_MUTED);
        if (usb && mtp_server_running())
            ui_circle(ui, tx + tabs[i].width - 13, y + 16, 3, COLOR_GREEN);
        touch_add(tx, y, tabs[i].width, height, tabs[i].kind, 0);
        tx += tabs[i].width + 8;
    }
}

/// Contextual footer for the transfer panel: the shop's install/delete chips
/// do not apply while the panel owns the input.
static void draw_transfer_footer(Ui* ui) {
    if (!ui)
        return;
    const int bar_x = SIDEBAR_WIDTH;
    ui_rect(ui, bar_x, 660, UI_WIDTH - bar_x, 60, COLOR_PANEL);
    ui_fill_gradient(ui, bar_x, 660, UI_WIDTH - bar_x, 1, 0,
                     RGBA8(52, 62, 90, 255), RGBA8(30, 36, 56, 255));
    const int text_x = bar_x + 20;
    const int right_edge = UI_WIDTH - 24;
    char frame[32];
    snprintf(frame, sizeof(frame), "%.1f ms", (double)ui->last_frame_ms);
    const int frame_width = ui_text_width(ui, frame, 11);
    ui_text(ui, right_edge - frame_width, 668, frame, 11,
            RGBA8(104, 116, 146, 255));
    if (g_status[0])
        ui_text_truncated(ui, text_x, 668, g_status, 13, COLOR_TEXT,
                          right_edge - frame_width - 16 - text_x);
    struct {
        const char* label;
        TouchKind kind;
    } chips[7];
    chips[0].label = "ZL/ZR Tabs";
    chips[0].kind = TCH_NONE;
    chips[1].label = g_transfer_tab == 1 ? "A Start/stop" : "A Refresh";
    chips[1].kind = TCH_NONE;
    chips[2].label = "Y USB on/off";
    chips[2].kind = TCH_USB_TOGGLE;
    chips[3].label = "X Wi-Fi on/off";
    chips[3].kind = TCH_WIFI_TOGGLE;
    chips[4].label = "B Close";
    chips[4].kind = TCH_TRANSFER_CLOSE;
    chips[5].label = "- Lock screen";
    chips[5].kind = TCH_SCREEN_OFF;
    chips[6].label = "+ Exit";
    chips[6].kind = TCH_NONE;
    int x = text_x;
    const int y = 688;
    const int height = 24;
    for (size_t i = 0; i < sizeof(chips) / sizeof(chips[0]); i++) {
        const int width = ui_text_width(ui, chips[i].label, 11) + 16;
        if (x + width > right_edge)
            break;
        ui_rect_rounded(ui, x, y, width, height, 12,
                        RGBA8(255, 255, 255, 12));
        ui_rect_rounded_outline(ui, x, y, width, height, 12, 1,
                                RGBA8(52, 62, 90, 170));
        ui_text(ui, x + 8, y + 6, chips[i].label, 11, COLOR_MUTED);
        if (chips[i].kind != TCH_NONE)
            touch_add(x, y, width, height, chips[i].kind, 0);
        x += width + 6;
    }
}

/// USB tab: link state, session totals, live transfer, throughput and a short
/// how-to. All values come from mtp_server_get_status()); nothing is guessed.
static void draw_usb_tab(Ui* ui, int x, int y, int width) {
    if (!ui)
        return;
    const MtpServerStatus* s = &g_mtp_status;
    const int gap = 12;
    const int left_w = width * 50 / 100;
    const int right_w = width - left_w - gap;

    const char* label;
    const char* hint;
    u32 accent;
    if (!s->running) {
        label = "USB transfer off";
        hint = "Start native MTP; no PC helper required.";
        accent = COLOR_MUTED;
    } else {
        switch (s->state) {
            case ST_STARTING:
                label = "Starting USB device mode";
                hint = "Preparing the USB stack. This takes a second.";
                accent = COLOR_UPDATE;
                break;
            case ST_WAITING_CABLE:
                label = "Waiting for the PC";
                hint = "Connect the bottom USB-C port to your computer.";
                accent = COLOR_UPDATE;
                break;
            case ST_CONNECTED:
                label = "Connected";
                hint = "Your PC can open the SD card now.";
                accent = COLOR_GREEN;
                break;
            case ST_SESSION:
                label = "Connected - idle";
                hint = "Browse All NRO Store from your PC file manager.";
                accent = COLOR_GREEN;
                break;
            case ST_TRANSFER:
                label = "Transferring";
                hint = "Keep the console awake until the copy finishes.";
                accent = COLOR_ACCENT;
                break;
            case ST_ERROR:
                label = "USB unavailable";
                hint = "The console refused device mode.";
                accent = COLOR_RED;
                break;
            default:
                label = "USB on";
                hint = "Waiting for a transfer.";
                accent = COLOR_REINSTALL;
                break;
        }
    }

    /* Link + state card */
    draw_panel_surface(ui, x, y, left_w, 104, 14, RGBA8(30, 38, 68, 255));
    ui_circle(ui, x + 24, y + 30, 9, (accent & 0x00ffffffu) | (64u << 24));
    ui_circle(ui, x + 24, y + 30, 5, accent);
    ui_text(ui, x + 42, y + 16, label, 17, COLOR_TEXT);
    char link[128];
    if (!s->running)
        snprintf(link, sizeof(link), "Native MTP - Windows Explorer");
    else if (s->link_mps >= 1024)
        snprintf(link, sizeof(link), "%s - negotiated class",
                 mtp_server_link_label(s->link_mps));
    else if (s->link_mps >= 512)
        snprintf(link, sizeof(link), "%s link · 480 Mbps",
                 mtp_server_link_label(s->link_mps));
    else
        snprintf(link, sizeof(link), "No USB link yet - check the cable");
    ui_text(ui, x + 16, y + 46, link, 11,
            s->link_mps ? COLOR_REINSTALL : COLOR_MUTED);
    const int btn_w = 138;
    const int btn_h = 34;
    const int btn_x = x + left_w - btn_w - 16;
    const int wifi_btn_x = btn_x - btn_w - 10;
    const int btn_y = y + 58;
    const int hint_w = wifi_btn_x - x - 24;
    ui_text_truncated(ui, x + 16, y + 68, s->error[0] ? s->error : hint, 10,
                      s->error[0] ? COLOR_RED : COLOR_MUTED, hint_w > 40 ? hint_w : 40);
    if (s->running)
        draw_pill(ui, btn_x, btn_y, btn_w, btn_h, RGBA8(120, 42, 58, 255),
                  RGBA8(76, 26, 40, 255), "Y  Stop USB", 12, COLOR_TEXT);
    else
        draw_pill(ui, btn_x, btn_y, btn_w, btn_h, COLOR_ACCENT, COLOR_ACCENT_ALT,
                  "Y  Start USB", 12, RGBA8(255, 255, 255, 255));
    touch_add(btn_x, btn_y, btn_w, btn_h, TCH_USB_TOGGLE, 0);
    /* Wi-Fi toggle remains available; USB and Wi-Fi are mutually exclusive. */
    if (wifi_btn_x >= x + 8) {
        if (g_transfer_server)
            draw_pill(ui, wifi_btn_x, btn_y, btn_w, btn_h, RGBA8(120, 42, 58, 255),
                      RGBA8(76, 26, 40, 255), "Stop Wi-Fi", 12, COLOR_TEXT);
        else
            draw_pill(ui, wifi_btn_x, btn_y, btn_w, btn_h, COLOR_ACCENT, COLOR_ACCENT_ALT,
                      "Start Wi-Fi", 12, RGBA8(255, 255, 255, 255));
        touch_add(wifi_btn_x, btn_y, btn_w, btn_h, TCH_WIFI_TOGGLE, 0);
    }

    /* Session totals */
    const int sx = x + left_w + gap;
    draw_panel_surface(ui, sx, y, right_w, 104, 14, RGBA8(24, 31, 56, 255));
    ui_text(ui, sx + 18, y + 12, "THIS SESSION", 9, RGBA8(124, 138, 172, 255));
    const int half = (right_w - 52) / 2;
    char value[48];
    format_byte_size(s->bytes_to_pc, value, sizeof(value));
    ui_text(ui, sx + 18, y + 30, "To PC", 10, COLOR_MUTED);
    ui_text(ui, sx + 18, y + 46, value, 20, COLOR_TEXT);
    snprintf(value, sizeof(value), "%u file%s", s->files_to_pc,
             s->files_to_pc == 1 ? "" : "s");
    ui_text(ui, sx + 18, y + 78, value, 10, RGBA8(140, 152, 182, 255));
    ui_rect(ui, sx + 18 + half + 10, y + 28, 1, 64, RGBA8(132, 162, 226, 60));
    format_byte_size(s->bytes_to_switch, value, sizeof(value));
    ui_text(ui, sx + 18 + half + 22, y + 30, "To Switch", 10, COLOR_MUTED);
    ui_text(ui, sx + 18 + half + 22, y + 46, value, 20, COLOR_TEXT);
    snprintf(value, sizeof(value), "%u file%s", s->files_to_switch,
             s->files_to_switch == 1 ? "" : "s");
    ui_text(ui, sx + 18 + half + 22, y + 78, value, 10,
            RGBA8(140, 152, 182, 255));

    /* Current transfer */
    const int cy = y + 104 + gap;
    draw_panel_surface(ui, x, cy, width, 100, 14, RGBA8(24, 31, 56, 255));
    ui_text(ui, x + 18, cy + 12, "CURRENT TRANSFER", 9,
            RGBA8(124, 138, 172, 255));
    const float speed = g_usb_meter.bps;
    const bool moving = s->running && s->direction != 0 &&
                        s->state != ST_ERROR && s->state != ST_STARTING;
    if (moving) {
        const char* dir = s->direction == 1 ? "SD -> PC"
                          : s->direction == 2 ? "PC -> SD" : "COPY";
        const u32 dir_color = s->direction == 2 ? COLOR_GREEN : COLOR_REINSTALL;
        const int badge_w = ui_text_width(ui, dir, 10) + 16;
        ui_rect_rounded(ui, x + 18, cy + 28, badge_w, 20, 6,
                        RGBA8(48, 56, 84, 220));
        ui_text(ui, x + 26, cy + 32, dir, 10, dir_color);

        char speed_text[64];
        snprintf(speed_text, sizeof(speed_text), "%.1f MB/s",
                 (double)speed / 1048576.0);
        const int speed_w = ui_text_width(ui, speed_text, 16);
        ui_text(ui, x + width - 18 - speed_w, cy + 8, speed_text, 16,
                speed > 0.0f ? COLOR_GREEN : COLOR_MUTED);

        ui_text_truncated(ui, x + 30 + badge_w, cy + 30,
                          s->name[0] ? s->name : "(file)", 13, COLOR_TEXT,
                          width - 60 - badge_w - 150);

        ui_rect_rounded(ui, x + 18, cy + 56, width - 36, 12, 6,
                        RGBA8(255, 255, 255, 16));
        float frac = 0.0f;
        if (s->total > 0 && s->total != UINT64_MAX)
            frac = (float)((double)s->done / (double)s->total);
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        const int fill = (int)((float)(width - 36) * frac);
        if (fill >= 2)
            ui_fill_gradient(ui, x + 18, cy + 56, fill, 12, 6, dir_color,
                             COLOR_ACCENT_ALT);
        char stats[192];
        if (s->total > 0 && s->total != UINT64_MAX) {
            snprintf(stats, sizeof(stats), "%.1f / %.1f MB  ·  %.0f%%",
                     (double)s->done / 1048576.0,
                     (double)s->total / 1048576.0, (double)frac * 100.0);
        } else {
            snprintf(stats, sizeof(stats), "%.1f MB copied",
                     (double)s->done / 1048576.0);
        }
        ui_text(ui, x + 18, cy + 74, stats, 10, COLOR_MUTED);
        if (speed > 65536.0f && s->total > s->done && s->total != UINT64_MAX) {
            const unsigned long long eta =
                (unsigned long long)((double)(s->total - s->done) /
                                     (double)speed);
            char eta_text[64];
            snprintf(eta_text, sizeof(eta_text), "~%llu:%02llu left",
                     eta / 60, eta % 60);
            const int eta_w = ui_text_width(ui, eta_text, 10);
            ui_text(ui, x + width - 18 - eta_w, cy + 74, eta_text, 10,
                    COLOR_GREEN);
        }
    } else {
        ui_text(ui, x + 18, cy + 32, "No file in progress", 16, COLOR_TEXT);
        ui_text_truncated(ui, x + 18, cy + 58,
                          s->running
                              ? "Copy files in Explorer or Finder; they land on the SD card."
                              : "Start USB mode to mount the SD card on your PC.",
                          11, COLOR_MUTED, width - 36);
        ui_rect_rounded(ui, x + 18, cy + 78, width - 36, 10, 5,
                        RGBA8(255, 255, 255, 12));
    }

    /* Throughput + how-to */
    const int card_y = cy + 100 + gap;
    const int graph_h = 164;
    const int graph_w = width * 57 / 100;
    const int guide_w = width - graph_w - gap;
    draw_panel_surface(ui, x, card_y, graph_w, graph_h, 14,
                       RGBA8(20, 27, 48, 255));
    ui_text(ui, x + 18, card_y + 12, "USB THROUGHPUT", 9,
            RGBA8(124, 138, 172, 255));
    {
        char sp[48];
        snprintf(sp, sizeof(sp), "%.1f MB/s",
                 (double)g_usb_meter.bps / 1048576.0);
        const int spw = ui_text_width(ui, sp, 14);
        ui_text(ui, x + graph_w - 18 - spw, card_y + 8, sp, 14,
                g_usb_meter.bps > 65536.0f ? COLOR_GREEN : COLOR_MUTED);
    }
    {
        const int gx = x + 18;
        const int gy = card_y + 32;
        const int gw = graph_w - 36;
        const int gh = 96;
        ui_rect_rounded(ui, gx, gy, gw, gh, 8, RGBA8(10, 14, 26, 150));
        for (int line = 1; line <= 3; line++)
            ui_rect(ui, gx, gy + gh * line / 4, gw, 1,
                    RGBA8(132, 162, 226, 22));
        const int slot_w = gw / USB_HISTORY_SAMPLES;
        float scale = g_usb_meter.peak;
        if (scale < 1048576.0f)
            scale = 1048576.0f;
        const int start = (g_usb_meter.head + USB_HISTORY_SAMPLES -
                           g_usb_meter.count) % USB_HISTORY_SAMPLES;
        for (int i = 0; i < g_usb_meter.count; i++) {
            const float v =
                g_usb_meter.history[(start + i) % USB_HISTORY_SAMPLES];
            int bh = (int)(v / scale * (float)(gh - 10));
            if (bh < 1 && v > 0.0f)
                bh = 1;
            if (bh <= 0)
                continue;
            int bx = gx + i * slot_w + 1;
            int bw = slot_w - 2;
            if (bw < 1)
                bw = 1;
            ui_fill_gradient(ui, bx, gy + gh - 5 - bh, bw, bh,
                             bw > 2 ? 1 : 0, RGBA8(120, 200, 255, 235),
                             RGBA8(72, 120, 240, 235));
        }
        ui_rect(ui, gx, gy + gh - 4, gw, 1, RGBA8(132, 162, 226, 60));
        char peak_text[64];
        snprintf(peak_text, sizeof(peak_text), "peak %.1f MB/s",
                 (double)g_usb_meter.peak / 1048576.0);
        ui_text(ui, x + 18, card_y + 134, peak_text, 9,
                RGBA8(140, 152, 182, 255));
    }

    const int hx = x + graph_w + gap;
    draw_panel_surface(ui, hx, card_y, guide_w, graph_h, 14,
                       RGBA8(28, 35, 62, 255));
    ui_text(ui, hx + 16, card_y + 12, "HOW TO TRANSFER", 9,
            RGBA8(124, 138, 172, 255));
    {
        static const char* const steps[] = {
            "1  Connect the bottom USB-C port to your PC.",
            "2  Press Y to start USB device mode.",
            "3  Open All NRO Store in Explorer or OpenMTP.",
            "4  Copy files - the SD card is writable.",
        };
        int ly = card_y + 34;
        for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
            ui_text_truncated(ui, hx + 16, ly, steps[i], 11, COLOR_MUTED,
                              guide_w - 32);
            ly += 22;
        }
        ui_text_truncated(ui, hx + 16, card_y + 132,
                          "Windows Explorer · macOS OpenMTP · Linux gvfs", 9,
                          RGBA8(138, 180, 255, 220), guide_w - 32);
    }
    ui_text(ui, x, card_y + graph_h + 14,
            "ZL/ZR or Left/Right switches tab  ·  Y starts or stops USB  ·  - locks the screen  ·  B closes this panel",
            10, RGBA8(120, 134, 168, 255));
}

static void draw_shop_content(Ui* ui) {
    if (!ui)
        return;
    touch_targets_clear();
    const int visible = visible_count();
    HbPackage* selected = visible ? visible_package(g_selected) : NULL;
    /* README is loaded lazily; never block navigation/draw on SD I/O. */
    const int page_size = view_page_size();
    const int first = g_scroll_page * page_size;
    icon_publish_targets(first, page_size, visible);
    if (visible) {
        for (int slot = 0; slot < page_size; slot++) {
            const int index = first + slot;
            HbPackage* package = index < visible ? visible_package(index) : NULL;
            if (package)
                icon_for(package);
        }
    }
    draw_sidebar(ui);
    ui_fill_gradient(ui, SIDEBAR_WIDTH, 0, UI_WIDTH - SIDEBAR_WIDTH, CONTENT_TOP, 0,
                     RGBA8(21, 25, 46, 255), COLOR_BACKGROUND);
    const int header_x = CONTENT_X + 20;
    ui_text(ui, header_x, 22, browse_title(), 30, COLOR_TEXT);
    ui_fill_gradient(ui, header_x, 70, 46, 4, 2, COLOR_ACCENT, COLOR_ACCENT_ALT);

    {
        char subtitle[192];
        snprintf(subtitle, sizeof(subtitle), "%d apps · %s · %s", visible,
                 filter_name(), sort_name());
        ui_text_truncated(ui, header_x, 86, subtitle, 12, COLOR_MUTED, 360);
    }

    if (!g_show_transfer_panel) {
        const int right = CONTENT_X + CONTENT_VIEW_WIDTH;
        const int sync_width = 120;
        const int search_width = 172;
        const int usb_width = 94;
        const int sync_x = right - sync_width;
        const int search_x = sync_x - 10 - search_width;
        const int usb_x = search_x - 10 - usb_width;
        const bool sync_focused = g_sidebar_focus && g_sidebar_selected == SIDEBAR_NAV_SYNC;
        const bool search_focused = g_sidebar_focus && g_sidebar_selected == SIDEBAR_NAV_SEARCH;
        draw_pill(ui, sync_x, 38, sync_width, 40,
                  sync_focused ? lighten_color(COLOR_ACCENT, 20) : COLOR_ACCENT,
                  sync_focused ? lighten_color(COLOR_ACCENT_ALT, 20) : COLOR_ACCENT_ALT,
                  "Transfer", 13, RGBA8(255, 255, 255, 255));
        if (sync_focused)
            ui_rect_rounded_outline(ui, sync_x - 2, 36, sync_width + 4, 44, 22, 2, COLOR_TEXT);
        touch_add(sync_x, 38, sync_width, 40, TCH_TRANSFER_TOGGLE, 0);

        /* USB shortcut: opens the transfer panel on the USB (MTP) tab. */
        {
            const bool usb_on = mtp_server_running();
            draw_pill_outline(ui, usb_x, 38, usb_width, 40, "USB", 13,
                              usb_on ? COLOR_GREEN : COLOR_OUTLINE,
                              usb_on ? COLOR_TEXT : COLOR_MUTED);
            ui_circle(ui, usb_x + usb_width - 15, 50, 3,
                      usb_on ? COLOR_GREEN : RGBA8(96, 108, 140, 255));
            touch_add(usb_x, 38, usb_width, 40, TCH_TRANSFER_TAB_USB, 0);
        }

        char search_label[96];
        if (g_search[0])
            snprintf(search_label, sizeof(search_label), "Search: %.56s", g_search);
        else
            snprintf(search_label, sizeof(search_label), "Search");
        draw_pill_outline(ui, search_x, 38, search_width, 40, search_label, 12,
                          search_focused ? COLOR_ACCENT : COLOR_OUTLINE,
                          (g_search[0] || search_focused) ? COLOR_TEXT : COLOR_MUTED);
        if (search_focused)
            ui_rect_rounded_outline(ui, search_x - 2, 36, search_width + 4, 44, 22, 2, COLOR_ACCENT);
        touch_add(search_x, 38, search_width, 40, TCH_FOOTER_FIND, 0);
    }

    if (g_show_transfer_panel) {
        /* Transfer panel: flat surface with Wi-Fi and USB tabs. */
        const int panel_x = CONTENT_X + 8;
        const int panel_y = CONTENT_TOP - 6;
        const int panel_w = (UI_WIDTH - 18) - panel_x;
        const int panel_h = CONTENT_HEIGHT + 8;
        mtp_server_get_status(&g_mtp_status);
        usb_meter_sample(&g_mtp_status);
        draw_panel_surface(ui, panel_x, panel_y, panel_w, panel_h, 16,
                           RGBA8(24, 28, 46, 255));

        const int px = panel_x + 20;
        const int py = panel_y + 14;
        ui_text(ui, px, py, "Connection Manager", 22, COLOR_TEXT);
        ui_text(ui, px + 230, py + 9,
                "v" APP_VERSION "  ·  ZL/ZR switches tab  ·  B closes  ·  + exits",
                11, COLOR_MUTED);

        const int tab_y = py + 34;
        draw_transfer_tabs(ui, px, tab_y, g_transfer_tab);

        TransferServerStatus st;
        memset(&st, 0, sizeof(st));
        uint32_t ip = 0; char ipbuf[32] = "0.0.0.0";
        if (R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip)
            snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, (ip >> 24) & 0xFF);
        if (g_transfer_server) transfer_server_get_status(g_transfer_server, &st);

        char line[320];
        const int urly = tab_y + 1;
        if (g_transfer_tab == 0) {
            /* URL + status pill, right-aligned on the tab row. */
            snprintf(line, sizeof(line), "http://%s:%u%s%s", ipbuf,
                     g_transfer_server ? (unsigned)st.port : 7777u,
                     g_transfer_server ? "  Code: " : "", st.pair_code);
            int urlw = ui_text_width(ui, line, 13) + 24;
            if (urlw < 220) urlw = 220;
            const int stw = 62;
            int urlx = panel_x + panel_w - 20 - stw - 8 - urlw;
            ui_rect_rounded(ui, urlx, urly, urlw, 30, 9, RGBA8(36, 44, 72, 210));
            ui_rect_rounded_outline(ui, urlx, urly, urlw, 30, 9, 1,
                                    RGBA8(90, 110, 170, 160));
            ui_text(ui, urlx + 12, urly + 7, line, 13,
                    RGBA8(138, 180, 255, 255));
            ui_rect_rounded(ui, urlx + urlw + 8, urly + 1, stw, 28, 14,
                            RGBA8(34, 50, 44, 230));
            ui_text(ui, urlx + urlw + 22, urly + 7,
                    g_transfer_server ? "OPEN" : "OFF", 12,
                    g_transfer_server ? COLOR_GREEN : COLOR_RED);
        } else {
            /* Link badge mirrors the MTP snapshot; no invented capabilities. */
            const bool usb_on = g_mtp_status.running;
            const int badge_w = 210;
            const int badge_x = panel_x + panel_w - 20 - badge_w;
            ui_rect_rounded(ui, badge_x, urly, badge_w, 30, 9,
                            usb_on ? RGBA8(30, 54, 48, 220)
                                   : RGBA8(36, 44, 72, 200));
            ui_rect_rounded_outline(ui, badge_x, urly, badge_w, 30, 9, 1,
                                    usb_on ? RGBA8(86, 222, 168, 140)
                                           : RGBA8(90, 110, 170, 140));
            char badge[96];
            snprintf(badge, sizeof(badge), "%s%s",
                     g_mtp_status.link_mps
                         ? mtp_server_link_label(g_mtp_status.link_mps)
                         : (usb_on ? "Waiting" : "No link"),
                     g_mtp_status.configured ? " · connected" : "");
            ui_text(ui, badge_x + 14, urly + 7, badge, 12,
                    usb_on ? COLOR_GREEN : COLOR_MUTED);
        }

        const int content_y = tab_y + 32 + 12;
        if (g_transfer_tab == 0) {
            /* Speed panel, same design as SW2Transfer: total speed on the left,
             * stacked upload/download bars on the right, peak label over them. */
            const u32 G_UP = RGBA8(0x4f, 0xa3, 0xff, 255);   /* upload: blue */
            const u32 G_DOWN = RGBA8(0x5b, 0xd1, 0x7a, 255); /* download: green */
            const u32 G_BG = RGBA8(0x12, 0x15, 0x1c, 255);
            int graph_x = px;
            int graph_y = content_y;
            int graph_w = panel_w - 40;
            int graph_h = 100;
            draw_panel_surface(ui, graph_x, graph_y, graph_w, graph_h, 14,
                               RGBA8(27, 31, 44, 255));

            /* left column: total, upload, download, connection count. */
            ui_text(ui, graph_x + 24, graph_y + 8, "Total", 10, COLOR_MUTED);
            snprintf(line, sizeof(line), "%.1f MB/s", (double)st.speed_bps / 1048576.0);
            ui_text(ui, graph_x + 24, graph_y + 20, line, 24, COLOR_TEXT);
            unsigned int curd = (st.hist_count > 0) ? st.hist_down[st.hist_count < TS_HIST ? st.hist_count-1 : TS_HIST-1] : 0;
            unsigned int curu = (st.hist_count > 0) ? st.hist_up[st.hist_count < TS_HIST ? st.hist_count-1 : TS_HIST-1] : 0;
            /* hist_* is stored in KB/s by the server. */
            snprintf(line, sizeof(line), "Upload  %.1f MB/s", (double)curu / 1024.0);
            ui_text(ui, graph_x + 24, graph_y + 52, line, 12, G_UP);
            snprintf(line, sizeof(line), "Download  %.1f MB/s", (double)curd / 1024.0);
            ui_text(ui, graph_x + 24, graph_y + 68, line, 12, G_DOWN);
            snprintf(line, sizeof(line), "%d connection%s", st.active_transfers, st.active_transfers == 1 ? "" : "s");
            ui_text(ui, graph_x + 24, graph_y + 84, line, 10, COLOR_MUTED);

        /* bars: download at the bottom, upload stacked on top (1 sample/s) */
        int bars_x = graph_x + 300, bars_y = graph_y + 10;
        int bars_w = graph_w - 300 - 24, bars_h = graph_h - 22;
        ui_rect_rounded(ui, bars_x, bars_y, bars_w, bars_h, 8, G_BG);
        unsigned int peak = 5u * 1024u; /* KB/s: at least 5 MB/s so flat bars stay small */
        for (int i = 0; i < st.hist_count && i < TS_HIST; i++) {
            unsigned int v = st.hist_down[i] + st.hist_up[i];
            if (v > peak) peak = v;
        }
        int slot_w = bars_w / TS_HIST;
        if (slot_w < 3) slot_w = 3;
        int first_slot = TS_HIST - (st.hist_count < TS_HIST ? st.hist_count : TS_HIST);
        bool anybars = false;
        for (int i = 0; i < st.hist_count && i < TS_HIST; i++) {
            int sx = bars_x + (first_slot + i) * slot_w + 1;
            int hd = (int)((unsigned long long)st.hist_down[i] * (unsigned)(bars_h - 8) / peak);
            int hu = (int)((unsigned long long)st.hist_up[i] * (unsigned)(bars_h - 8) / peak);
            if (hd > 1) ui_rect(ui, sx, bars_y + bars_h - 4 - hd, slot_w - 1, hd, G_DOWN);
            if (hu > 1) ui_rect(ui, sx, bars_y + bars_h - 4 - hd - hu, slot_w - 1, hu, G_UP);
            if (hd > 1 || hu > 1) anybars = true;
        }
        /* peak label over the bars, on a dark backing so it stays readable */
        char plabel[96];
        if (anybars)
            snprintf(plabel, sizeof(plabel), "peak %.1f MB/s  (%d s)",
                     (double)peak / 1024.0, TS_HIST);
        else
            snprintf(plabel, sizeof(plabel), "The graph moves while files are transferring");
        int pw = ui_text_width(ui, plabel, 10) + 14;
        ui_rect_rounded(ui, bars_x + 8, bars_y + 6, pw, 20, 5, RGBA8(17, 19, 23, 220));
        ui_text(ui, bars_x + 15, bars_y + 9, plabel, 10, COLOR_MUTED);

        /* Transfers section (acts as live list + history/log) */
        int ly = graph_y + graph_h + 10;
        int title_y = ly;
        ui_text(ui, px, ly, "Transfers / Log", 16, COLOR_TEXT);
        ui_text(ui, px + 150, ly + 3, "(uploads + downloads)", 10, COLOR_MUTED);
        ly += 24;
        ui_rect_rounded(ui, px - 4, ly, panel_w - 28, 24, 6, RGBA8(40,46,70,255));
        ui_text(ui, px + 6, ly + 6, "File", 10, COLOR_MUTED);
        int col_prog = px + (panel_w * 46 / 100);
        int col_speed = px + (panel_w * 72 / 100);
        ui_text(ui, col_prog, ly + 6, "Progress", 10, COLOR_MUTED);
        ui_text(ui, col_speed + 10, ly + 6, "Speed / Time left", 10, COLOR_MUTED);
        ly += 30;

        int row_h = 40;
        int max_rows = (panel_y + panel_h - ly - 10) / row_h;
        if (max_rows < 1) max_rows = 1;
        int tstart = g_transfer_scroll;
        if (tstart > st.job_count - max_rows) tstart = st.job_count - max_rows;
        if (tstart < 0) tstart = 0;
        g_transfer_scroll = tstart; /* keep the view inside the list */

        /* Scroll hint (only when there is something to scroll). */
        if (st.job_count > max_rows) {
            int shown_end = tstart + max_rows;
            if (shown_end > st.job_count) shown_end = st.job_count;
            snprintf(line, sizeof(line), "UP/DOWN or left stick: scroll   %d-%d of %d",
                     tstart + 1, shown_end, st.job_count);
            ui_text(ui, px + panel_w - 420, title_y + 3, line, 10, COLOR_MUTED);
            /* Scrollbar */
            int track_x = px + panel_w - 30;
            int track_y = ly + 2;
            int track_h = max_rows * row_h - 10;
            ui_rect_rounded(ui, track_x, track_y, 6, track_h, 3, RGBA8(40, 46, 70, 255));
            int thumb_h = track_h * max_rows / st.job_count;
            if (thumb_h < 24) thumb_h = 24;
            if (thumb_h > track_h) thumb_h = track_h;
            int thumb_y = track_y;
            if (st.job_count > max_rows)
                thumb_y = track_y + (track_h - thumb_h) * tstart / (st.job_count - max_rows);
            ui_rect_rounded(ui, track_x, thumb_y, 6, thumb_h, 3, RGBA8(120, 160, 255, 230));
        }

        if (st.job_count == 0) {
            ui_rect_rounded(ui, px - 4, ly, panel_w - 28, 80, 10, RGBA8(34, 40, 62, 255));
            ui_rect_rounded_outline(ui, px - 4, ly, panel_w - 28, 80, 10, 1, RGBA8(62, 72, 100, 160));
            ui_text(ui, px + 14, ly + 12, "No transfers yet", 16, COLOR_TEXT);
            if (g_mtp_status.running) {
                snprintf(line, sizeof(line), "USB %s: %s",
                         mtp_server_link_label(g_mtp_status.link_mps),
                         g_mtp_status.configured
                             ? "connected - browse the SD card on your PC"
                             : "plug the bottom USB-C cable into your PC");
                ui_text_truncated(ui, px + 14, ly + 36, line, 11, COLOR_GREEN, panel_w - 60);
            } else {
                ui_text(ui, px + 14, ly + 36, "Open the web page from your computer on the same network.", 11, COLOR_MUTED);
            }
            snprintf(line, sizeof(line), "Files: http://%s:%u/    Remote: http://%s:%u/remote", ipbuf, g_transfer_server ? (unsigned)st.port : 7777u, ipbuf, g_transfer_server ? (unsigned)st.port : 7777u);
            ui_text_truncated(ui, px + 14, ly + 56, line, 11, RGBA8(138, 180, 255, 255), panel_w - 60);
        }

        for (int i = 0; i < max_rows; i++) {
            int idx = tstart + i;
            if (idx >= st.job_count) break;
            TransferJobInfo* j = &st.jobs[idx];
            int ry = ly + i * row_h;
            ui_rect_rounded(ui, px - 4, ry, panel_w - 28, row_h - 4, 8, RGBA8(34, 40, 62, 255));
            ui_rect_rounded_outline(ui, px - 4, ry, panel_w - 28, row_h - 4, 8, 1, RGBA8(58, 68, 96, 150));

            const char* dir = j->direction == 1 ? "UP" : "DN";
            u32 dc = j->direction == 1 ? RGBA8(255, 190, 110, 255) : RGBA8(120, 200, 255, 255);
            ui_rect_rounded(ui, px + 4, ry + 8, 34, 18, 5, RGBA8(48, 56, 84, 255));
            ui_text(ui, px + 8, ry + 11, dir, 9, dc);

            char namebuf[320];
            const char* showp = j->path[0] ? j->path : (j->name[0] ? j->name : "(file)");
            char shortp[240];
            size_t sl = strlen(showp);
            if (sl > 72) {
                /* keep start of path, but always keep file extension/end */
                const char* ext = strrchr(showp, '.');
                size_t tail = 28;
                if (ext && (size_t)(showp + sl - ext) < 24) tail = (size_t)(showp + sl - ext) + 18;
                if (tail > sl - 20) tail = sl - 20;
                snprintf(shortp, sizeof(shortp), "%.30s...%s", showp, showp + sl - tail);
            } else {
                snprintf(shortp, sizeof(shortp), "%s", showp);
            }
            if (j->bytes_total > 0)
                snprintf(namebuf, sizeof(namebuf), "%s  (%.1f/%.1f MB)", shortp, (double)j->bytes_done/1048576.0, (double)j->bytes_total/1048576.0);
            else
                snprintf(namebuf, sizeof(namebuf), "%s  (%.1f MB)", shortp, (double)j->bytes_done/1048576.0);
            ui_text_truncated(ui, px + 46, ry + 10, namebuf, 11, COLOR_TEXT, col_prog - (px + 54));

            float frac = (j->bytes_total > 0) ? (float)j->bytes_done / (float)j->bytes_total : (j->done ? 1.0f : 0.0f);
            if (frac < 0) frac = 0; if (frac > 1) frac = 1;
            int barw = (panel_w * 18 / 100); if (barw < 90) barw = 90;
            int barx = col_prog;
            int bary = ry + 12;
            ui_rect_rounded(ui, barx, bary, barw, 10, 5, RGBA8(50,56,80,255));
            if ((int)(barw * frac) >= 2)
                ui_fill_gradient(ui, barx, bary, (int)(barw * frac), 10, 5,
                                 j->failed ? COLOR_RED : (j->done ? COLOR_GREEN : COLOR_ACCENT),
                                 j->failed ? COLOR_RED : (j->done ? RGBA8(120, 220, 160, 255) : COLOR_ACCENT_ALT));
            char pct[16]; snprintf(pct, sizeof(pct), "%.0f%%", frac*100.0f);
            ui_text(ui, barx + barw + 8, ry + 10, pct, 10, COLOR_TEXT);

            char sp[96];
            double mbpsj = (double)j->bps / (1024.0*1024.0);
            if (j->active && j->bps > 0 && j->bytes_total > j->bytes_done) {
                unsigned long long rem = (j->bytes_total - j->bytes_done);
                unsigned long long eta = rem / (unsigned long long)j->bps;
                snprintf(sp, sizeof(sp), "%.2f MB/s | %llum %02llus", mbpsj, eta/60, eta%60);
            } else if (j->active) {
                snprintf(sp, sizeof(sp), "%.2f MB/s", mbpsj);
            } else if (j->done) snprintf(sp, sizeof(sp), "Completed");
            else if (j->failed) snprintf(sp, sizeof(sp), "Failed");
            else snprintf(sp, sizeof(sp), "Waiting");
            ui_text_truncated(ui, col_speed + 10, ry + 10, sp, 10, j->failed ? COLOR_RED : (j->done ? COLOR_GREEN : COLOR_MUTED), panel_x + panel_w - (col_speed + 26));
        }
        } else {
            draw_usb_tab(ui, px, content_y, panel_w - 40);
        }

        draw_transfer_footer(ui);
        return;
    }

    if (!g_manifest.count) {
        if (catalog_sync_active()) {
            static int spin = 0;
            spin = (spin + 1) % 60;
            const int cx = CONTENT_X + CONTENT_VIEW_WIDTH / 2;
            const int cy = 320;
            for (int i = 0; i < 12; i++) {
                const float a = (float)(i * 30 + spin * 6) * 0.0174533f;
                const int px = cx + (int)(cosf(a) * 26.0f);
                const int py = cy + (int)(sinf(a) * 26.0f);
                const u8 alpha = (u8)(60 + (i * 16));
                ui_rect_rounded(ui, px - 4, py - 4, 8, 8, 4, RGBA8(112, 140, 255, alpha));
            }
            ui_text(ui, cx - 54, cy + 44, "Loading catalog...", 16, COLOR_TEXT);
        } else {
            ui_text(ui, CONTENT_X + 24, 156, "Nothing here yet", 26, COLOR_TEXT);
            ui_text(ui, CONTENT_X + 24, 198,
                    "Press R to update all, or ZR for repo actions.", 16, COLOR_MUTED);
            ui_text(ui, CONTENT_X + 24, 226, REPOS_PATH, 13, COLOR_ACCENT);
            touch_add(CONTENT_X + 24, 144, 700, 110, TCH_FOOTER_SYNC, 0);
        }
    } else if (!selected) {
        ui_text(ui, CONTENT_X + 24, 156, "Nothing matches this filter", 26,
                COLOR_TEXT);
        ui_text(ui, CONTENT_X + 24, 198,
                "Pick another category on the left, or change the filter.", 16,
                COLOR_MUTED);
        touch_add(CONTENT_X + 24, 144, 700, 90, TCH_FOOTER_STATUS, 0);
    } else {
        const int shift = (int)lroundf(g_scroll_pixels);
        int slot_start = 0;
        int slot_end = 0;
        scroll_visible_slots(shift, &slot_start, &slot_end);
        /* Small top/bottom breathing room so selection halo is not clipped. */
        ui_clip_set(ui, CONTENT_X, CONTENT_TOP - 6, CONTENT_VIEW_WIDTH, CONTENT_HEIGHT + 8);
        if (g_list_view) {
            for (int slot = slot_start; slot <= slot_end; slot++) {
                const int index = first + slot;
                if (index < 0)
                    continue;
                if (index >= visible)
                    break;
                HbPackage* package = visible_package(index);
                if (!package)
                    break;
                draw_list_row(ui, package, CONTENT_X + 14,
                              CONTENT_TOP + slot * LIST_ROW_HEIGHT + shift,
                              CONTENT_VIEW_WIDTH - 20, index == g_selected,
                              is_marked(package), index);
            }
        } else {
            for (int slot = slot_start; slot <= slot_end; slot++) {
                const int index = first + slot;
                if (index < 0)
                    continue;
                if (index >= visible)
                    break;
                HbPackage* package = visible_package(index);
                if (!package)
                    break;
                const int row = (int)floorf((float)slot / (float)VISIBLE_COLUMNS);
                const int column = ((slot % VISIBLE_COLUMNS) + VISIBLE_COLUMNS) %
                                   VISIBLE_COLUMNS;
                draw_card(ui, package, GRID_X + column * GRID_PITCH,
                          CONTENT_TOP + row * CARD_ROW_HEIGHT + shift,
                          index == g_selected, is_marked(package), index);
            }
        }
        ui_clip_clear(ui);
        draw_scrollbar(ui, first, page_size, visible);

        ui_fill_gradient(ui, DETAIL_X, 76, DETAIL_WIDTH, 568, 22,
                         RGBA8(26, 31, 50, 255), COLOR_PANEL);
        ui_rect_rounded_outline(ui, DETAIL_X, 76, DETAIL_WIDTH, 568, 22, 1,
                                COLOR_OUTLINE);
        ui_fill_gradient(ui, DETAIL_X + 22, 86, 42, 3, 1, COLOR_ACCENT,
                         COLOR_ACCENT_ALT);
        touch_add(DETAIL_X, 76, DETAIL_WIDTH, 470, TCH_DETAIL_INFO, g_selected);

        ui_text_truncated(ui, 958, 96, selected->title, 24, COLOR_TEXT, 268);
        {
            char byline[240];
            snprintf(byline, sizeof(byline), "%s · %s",
                     package_category_name(selected),
                     selected->author[0] ? selected->author : "Unknown");
            ui_text_truncated(ui, 958, 126, byline, 13, COLOR_ACCENT, 268);
        }
        {
            const InstalledState* selected_state = package_state(selected);
            if (selected_state && selected_state->installed) {
                ui_text(ui, 958, 150, selected_state->update ? "Update available" : "Installed",
                        14, selected_state->update ? COLOR_UPDATE : COLOR_GREEN);
            }
        }
        {
            char trust[192];
            snprintf(trust, sizeof(trust), "%s · SHA-256 verified",
                     selected->source[0] ? selected->source : "Curated");
            ui_text_truncated(ui, 958, 172, trust, 12, COLOR_GREEN, 268);

            char line[192];
            snprintf(line, sizeof(line), "Available  %s", display_version(selected));
            ui_text_truncated(ui, 958, 194, line, 14, COLOR_MUTED, 268);

            if (selected->stars_known || selected->downloads_known) {
                snprintf(line, sizeof(line), "Stars  %llu   Downloads  %llu",
                         selected->stars_known ? selected->stars : 0ULL,
                         selected->downloads_known ? selected->downloads : 0ULL);
                ui_text_truncated(ui, 958, 216, line, 12, COLOR_TEXT, 268);
            } else {
                ui_text(ui, 958, 216, "Stars  --   Downloads  --", 12, COLOR_MUTED);
            }

            if (selected->activity_known) {
                snprintf(line, sizeof(line), "Activity  %u/100 · verified signals",
                         selected->activity_score);
                ui_text_truncated(ui, 958, 236, line, 12, COLOR_ACCENT, 268);
            } else {
                ui_text(ui, 958, 236, "Activity  -- · no metrics yet", 12, COLOR_MUTED);
            }
        }
        {
            const InstalledState* selected_state = package_state(selected);
            const bool installed = selected_state && selected_state->installed;
            char version[64] = "";
            char hash[65];
            char file[512];
            unsigned long long installed_at = 0;
            unsigned long long updated_at = 0;
            const bool have_state = installed &&
                read_state(selected, version, sizeof(version), hash, sizeof(hash),
                           file, sizeof(file), &installed_at, &updated_at);

            char line[192];
            int description_y = 260;
            if (installed) {
                snprintf(line, sizeof(line), "Installed  %s",
                         have_state && version[0] ? version : "(external)");
                ui_text_truncated(ui, 958, 260, line, 14, COLOR_MUTED, 268);

                const unsigned long long when = updated_at ? updated_at : installed_at;
                if (when) {
                    char date[64];
                    format_installed_time(when, date, sizeof(date));
                    snprintf(line, sizeof(line), "Updated    %s", date);
                    ui_text_truncated(ui, 958, 282, line, 12, COLOR_MUTED, 268);
                }
                description_y = 310;
            }

            ui_markdown_wrap(ui, 958, description_y, selected->description, 15, COLOR_TEXT,
                             268, 7, 21);
        }

        ui_text_truncated(ui, 958, 522, selected->target, 12, COLOR_MUTED, 268);
        const int button_y = 556;
        const InstalledState* selected_state = package_state(selected);
        const bool selected_installed = selected_state && selected_state->installed;
        const bool selected_update = selected_state && selected_state->update;
        char primary_label[64];
        if (package_touch_installable(selected)) {
            snprintf(primary_label, sizeof(primary_label), "A  %s",
                     selected_installed ? (selected_update ? "Update" : "Reinstall")
                                        : "Install");
        } else {
            snprintf(primary_label, sizeof(primary_label), "%s", "Local / protected");
        }
        const bool selected_reinstall = package_touch_installable(selected) &&
                                        selected_installed && !selected_update;
        if (selected_update)
            draw_update_button(ui, 958, button_y, 268, 42, primary_label);
        else if (selected_reinstall)
            draw_reinstall_button(ui, 958, button_y, 268, 42, primary_label);
        else
            draw_primary_button(ui, 958, button_y, 268, 42, primary_label);
        if (selected_installed)
            draw_danger_button(ui, 958, button_y + 48, 268, 38, "ZR  Delete");
        if (package_touch_installable(selected))
            touch_add(958, button_y, 268, 42, TCH_DETAIL_INSTALL, g_selected);
        if (selected_installed)
            touch_add(958, button_y + 48, 268, 38, TCH_DETAIL_DELETE, g_selected);
    }

    draw_footer_chips(ui);
    save_nav_state_throttled();
}

static int test_repo_present(void) {
    return access(TEST_REPO_PATH, F_OK) == 0;
}

static int repo_entry_count(void) {
    return g_repos.count + test_repo_present();
}

static void format_file_time(const char* path, char* out, size_t out_size) {
    struct stat status;
    if (stat(path, &status) != 0) {
        snprintf(out, out_size, "Updated never");
        return;
    }
    struct tm parts;
    if (!localtime_r(&status.st_mtime, &parts)) {
        snprintf(out, out_size, "Updated unknown");
        return;
    }
    char date[32];
    strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &parts);
    snprintf(out, out_size, "Updated %s", date);
}

static void draw_repo_manager(Ui* ui) {
    if (!ui)
        return;
    touch_targets_clear();
    touch_add(0, 0, UI_WIDTH, UI_HEIGHT, TCH_REPO_BACK, 0);
    ui_begin(ui);
    ui_clear(ui, COLOR_BACKGROUND);

    ui_rect(ui, 0, 0, UI_WIDTH, 56, COLOR_PANEL);
    ui_text(ui, 24, 14, "Repositories", 24, COLOR_TEXT);

    const int entries = repo_entry_count();
    if (!entries) {
        ui_text(ui, 24, 100, "No repositories.", 20, COLOR_TEXT);
        ui_text(ui, 24, 132, "Press + on this screen to add one.", 15, COLOR_MUTED);
    } else {
        for (int row = 0; row < REPO_VISIBLE_ROWS; row++) {
            const int i = g_repo_scroll + row;
            if (i >= entries)
                break;
            const int y = 80 + row * 52;
            touch_add(24, y - 6, UI_WIDTH - 48, 44, TCH_REPO, i);
            if (i == g_repo_selected)
                ui_rect(ui, 24, y - 6, UI_WIDTH - 48, 44, COLOR_CARD_HOVER);
            if (i < g_repos.count) {
                char cache[640];
                char updated[64];
                repo_cache_path(g_repos.urls[i], cache, sizeof(cache));
                format_file_time(cache, updated, sizeof(updated));
                const int date_width = ui_text_width(ui, updated, 12);
                const int date_x = UI_WIDTH - 40 - date_width;
                int right = date_x - 16;
                if (!g_repos.enabled[i]) {
                    const char* disabled = "(disabled)";
                    const int disabled_width = ui_text_width(ui, disabled, 13);
                    ui_text(ui, right - disabled_width, y, disabled, 13, COLOR_MUTED);
                    right -= disabled_width + 12;
                }
                int url_width = right - 40;
                if (url_width < 40)
                    url_width = 40;
                ui_text_truncated(ui, 40, y, g_repos.urls[i], 16,
                                  g_repos.enabled[i] ? COLOR_TEXT : COLOR_MUTED,
                                  url_width);
                ui_text(ui, date_x, y + 2, updated, 12, COLOR_MUTED);
            } else {
                char updated[64];
                format_file_time(TEST_REPO_PATH, updated, sizeof(updated));
                const int date_width = ui_text_width(ui, updated, 12);
                ui_text(ui, 40, y, "Test repository", 16, COLOR_TEXT);
                ui_text(ui, 250, y + 1, "test-repo.json", 14, COLOR_MUTED);
                ui_text(ui, UI_WIDTH - 40 - date_width, y + 2, updated, 12, COLOR_MUTED);
            }
        }
    }

    ui_rect(ui, 0, 660, UI_WIDTH, 60, COLOR_PANEL);
    if (g_status[0])
        ui_text_truncated(ui, 24, 668, g_status, 13, COLOR_TEXT, UI_WIDTH - 48);
    const char* labels[] = {"A toggle", "R catalog", "L git repo", "Y suggest", "X logs", "B close"};
    const TouchKind kinds[] = {TCH_REPO, TCH_FOOTER_SYNC, TCH_REPO_ADD,
                               TCH_REPO_SUGGEST, TCH_REPO_DELETE_LOG, TCH_REPO_BACK};
    int x = 24;
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
        const int width = ui_text_width(ui, labels[i], 12) + 16;
        ui_rect(ui, x, 688, width, 24, COLOR_CARD);
        ui_text(ui, x + 8, 694, labels[i], 12, COLOR_MUTED);
        touch_add(x, 688, width, 24, kinds[i], g_repo_selected);
        x += width + 8;
    }
    ui_end(ui);
}

static void draw_log_screen(Ui* ui) {
    if (!ui)
        return;
    touch_targets_clear();
    touch_add(0, 0, UI_WIDTH, UI_HEIGHT, TCH_REPO_BACK, 0);
    ui_begin(ui);
    ui_clear(ui, COLOR_BACKGROUND);
    ui_rect(ui, 0, 0, UI_WIDTH, 56, COLOR_PANEL);
    ui_text(ui, 24, 14, "Log", 24, COLOR_TEXT);
    ui_text_truncated(ui, 120, 22, ERROR_LOG_PATH, 12, COLOR_MUTED, UI_WIDTH - 160);

    static char data[48 * 1024];
    size_t length = 0;
    FILE* file = fopen(ERROR_LOG_PATH, "rb");
    if (file) {
        length = fread(data, 1, sizeof(data) - 1, file);
        fclose(file);
    }
    data[length] = '\0';
    char* lines[512];
    int count = 0;
    char* cursor = data;
    while (*cursor && count < 512) {
        lines[count++] = cursor;
        char* newline = strchr(cursor, '\n');
        if (!newline)
            break;
        *newline = '\0';
        size_t line_length = strlen(cursor);
        if (line_length && cursor[line_length - 1] == '\r')
            cursor[line_length - 1] = '\0';
        cursor = newline + 1;
    }

    const int rows = 26;
    int max_scroll = count > rows ? count - rows : 0;
    if (g_log_scroll < 0)
        g_log_scroll = 0;
    if (g_log_scroll > max_scroll)
        g_log_scroll = max_scroll;
    if (!count) {
        ui_text(ui, 24, 96, "No log entries yet.", 17, COLOR_MUTED);
    } else {
        for (int row = 0; row < rows; row++) {
            const int index = g_log_scroll + row;
            if (index >= count)
                break;
            const char* line = lines[index];
            const uint32_t color = strstr(line, "FAIL") ? COLOR_RED :
                                   (strstr(line, "OK") ? COLOR_MUTED : COLOR_TEXT);
            ui_text_truncated(ui, 24, 74 + row * 21, line, 12, color, UI_WIDTH - 48);
        }
    }
    char position[64];
    snprintf(position, sizeof(position), "%d / %d", count ? g_log_scroll + 1 : 0, count);
    const int position_width = ui_text_width(ui, position, 12);
    ui_text(ui, UI_WIDTH - 24 - position_width, 72, position, 12, COLOR_ACCENT);

    ui_rect(ui, 0, 660, UI_WIDTH, 60, COLOR_PANEL);
    ui_text_truncated(ui, 24, 668, g_status, 13, COLOR_TEXT, UI_WIDTH - 48);
    const char* labels[] = {"X clear logs", "Up/Down scroll", "B close"};
    const TouchKind kinds[] = {TCH_REPO_DELETE_LOG, TCH_REPO_BACK, TCH_REPO_BACK};
    int x = 24;
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
        const int width = ui_text_width(ui, labels[i], 12) + 16;
        ui_rect(ui, x, 688, width, 24, COLOR_CARD);
        ui_text(ui, x + 8, 694, labels[i], 12, COLOR_MUTED);
        touch_add(x, 688, width, 24, kinds[i], 0);
        x += width + 8;
    }
    ui_end(ui);
}

static void draw_confirm(Ui* ui) {
    if (!ui)
        return;
    touch_targets_clear();
    touch_add(0, 0, UI_WIDTH, UI_HEIGHT, TCH_CONFIRM_NO, 0);
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, COLOR_BACKGROUND, COLOR_BACKGROUND_ALT);

    const char* message = "Are you sure?";
    const char* subtitle = "";
    switch (g_confirm_action) {
        case CONFIRM_DISABLE_REPO: message = "Disable this repository?"; subtitle = "Repository"; break;
        case CONFIRM_ENABLE_REPO: message = "Enable this repository?"; subtitle = "Repository"; break;
        case CONFIRM_REMOVE_TEST: message = "Remove the test repository?"; subtitle = "Repository"; break;
        case CONFIRM_DELETE_LOG: message = "Delete catalog.log?"; subtitle = "Maintenance"; break;
        case CONFIRM_DELETE_APP: message = "Delete this app from SD?"; subtitle = "Delete"; break;
        case CONFIRM_SELF_UPDATE: message = "A new app version is available."; subtitle = "Update"; break;
        case CONFIRM_UPDATE_ALL:
            message = g_pending_update_count == 1
                          ? "One app update is available."
                          : "App updates are available.";
            subtitle = "Update all";
            break;
        case CONFIRM_RESTART_SELF_UPDATE:
            message = "Download successful. Restart now to apply the update?";
            subtitle = "Restart";
            break;
        default: break;
    }

    const int card_x = 220;
    const int card_y = 150;
    const int card_w = UI_WIDTH - 440;
    const int card_h = 360;
    ui_rect_rounded(ui, card_x + 6, card_y + 10, card_w, card_h, 30, RGBA8(0, 0, 0, 80));
    ui_fill_gradient(ui, card_x, card_y, card_w, card_h, 30, RGBA8(32, 38, 66, 255), RGBA8(18, 22, 38, 255));
    ui_rect_rounded_outline(ui, card_x, card_y, card_w, card_h, 30, 1, COLOR_OUTLINE);
    ui_fill_gradient(ui, card_x + 28, card_y + 28, 52, 52, 16, COLOR_ACCENT, COLOR_ACCENT_ALT);
    ui_text(ui, card_x + 46, card_y + 42, "?", 24, RGBA8(12, 14, 24, 255));
    ui_text(ui, card_x + 94, card_y + 34, subtitle[0] ? subtitle : "Confirm", 13, COLOR_ACCENT);
    ui_text_truncated(ui, card_x + 94, card_y + 56, message, 24, COLOR_TEXT, card_w - 130);

    if (g_confirm_action == CONFIRM_DELETE_APP) {
        ui_text_truncated(ui, card_x + 36, card_y + 126, g_delete_path, 14, COLOR_MUTED, card_w - 72);
        ui_text(ui, card_x + 36, card_y + 156, "This removes installed files. This cannot be undone.", 14, COLOR_RED);
    } else if (g_confirm_action == CONFIRM_DELETE_LOG) {
        ui_text(ui, card_x + 36, card_y + 126, CACHE_DIR "/catalog.log", 14, COLOR_MUTED);
    } else if (g_confirm_action == CONFIRM_SELF_UPDATE) {
        char line[256];
        snprintf(line, sizeof(line), "Installed: %s    Latest: %s", APP_VERSION, g_self_update_version);
        ui_text(ui, card_x + 36, card_y + 126, line, 16, COLOR_MUTED);
        ui_text_truncated(ui, card_x + 36, card_y + 154, g_self_update_asset, 14, COLOR_MUTED, card_w - 72);
        ui_text(ui, card_x + 36, card_y + 182, "The new .nro will overwrite the current app.", 14, COLOR_MUTED);
    } else if (g_confirm_action == CONFIRM_UPDATE_ALL) {
        char line[128];
        snprintf(line, sizeof(line), "%d app%s will be updated from the catalog.",
                 g_pending_update_count, g_pending_update_count == 1 ? "" : "s");
        ui_text(ui, card_x + 36, card_y + 126, line, 16, COLOR_MUTED);
        ui_text(ui, card_x + 36, card_y + 154, "Installed to /switch. Running file is replaced.", 14, COLOR_MUTED);
    } else if (g_confirm_index >= 0 && g_confirm_index < g_repos.count) {
        ui_text_truncated(ui, card_x + 36, card_y + 126, g_repos.urls[g_confirm_index], 14,
                          COLOR_MUTED, card_w - 72);
    }

    const int yes_x = card_x + card_w - 36 - 150 - 12 - 150;
    const int no_x = card_x + card_w - 36 - 150;
    const int btn_y = card_y + card_h - 74;
    if (g_confirm_yes) {
        draw_pill(ui, yes_x, btn_y, 150, 44, COLOR_ACCENT, COLOR_ACCENT_ALT, "Yes", 16, RGBA8(255,255,255,255));
        draw_pill_outline(ui, no_x, btn_y, 150, 44, "No", 16, COLOR_OUTLINE, COLOR_MUTED);
    } else {
        draw_pill_outline(ui, yes_x, btn_y, 150, 44, "Yes", 16, COLOR_OUTLINE, COLOR_MUTED);
        draw_pill(ui, no_x, btn_y, 150, 44, COLOR_ACCENT, COLOR_ACCENT_ALT, "No", 16, RGBA8(255,255,255,255));
    }
    touch_add(yes_x, btn_y, 150, 44, TCH_CONFIRM_YES, 0);
    touch_add(no_x, btn_y, 150, 44, TCH_CONFIRM_NO, 0);
    ui_text(ui, card_x + 36, card_y + card_h - 24, "Left/Right select   A confirm   B cancel", 12, COLOR_MUTED);
    ui_end(ui);
}

static void redraw_after_prompt(void);
static void update_all_apps(PadState* pad);

static void check_self_update(void) {
    if (!g_network_ready || g_self_update_available)
        return;
    /* The catalog carries an "allnrostore"/"sw2store" entry that GitHub Actions refreshes
     * daily. It is the primary source and avoids unauthenticated API limits. */
    for (int i = 0; i < g_manifest.count; i++) {
        const HbPackage* package = &g_manifest.items[i];
        if (strcasecmp(package->name, "allnrostore") != 0 && strcasecmp(package->name, "sw2store") != 0)
            continue;
        if (!package->version[0] || !package->download_url[0] ||
            !version_is_newer(package->version, APP_VERSION) ||
            !update_url_allowed(package->download_url) || !update_sha_valid(package->sha256))
            continue;
        snprintf(g_self_update_url, sizeof(g_self_update_url), "%s", package->download_url);
        snprintf(g_self_update_asset, sizeof(g_self_update_asset), "%s",
                 package->asset[0] ? package->asset : "allnrostore.nro");
        snprintf(g_self_update_version, sizeof(g_self_update_version), "%s", package->version);
        snprintf(g_self_update_sha, sizeof(g_self_update_sha), "%s", package->sha256);
        g_self_update_available = true;
        return;
    }
    ReleaseChoice choices[RELEASE_CHOICES_MAX];
    char err[128] = "";
    const int count = release_list_assets(SELF_UPDATE_REPO, ".nro",
                                          CACHE_DIR "/self-update.json",
                                          choices, RELEASE_CHOICES_MAX,
                                          err, sizeof(err));
    if (count <= 0) {
        log_event("SELF-UPDATE check: %s", err[0] ? err : "no release list");
        return;
    }
    /* Only stable releases with a verified digest and official asset URL. */
    const ReleaseChoice* best = NULL;
    for (int i = 0; i < count; i++) {
        if (!choices[i].prerelease && update_sha_valid(choices[i].sha256) && update_url_allowed(choices[i].url)) { best = &choices[i]; break; }
    }
    if (!best || !best->tag[0] || !best->url[0])
        return;
    if (!version_is_newer(best->tag, APP_VERSION))
        return;
    snprintf(g_self_update_url, sizeof(g_self_update_url), "%s", best->url);
    snprintf(g_self_update_asset, sizeof(g_self_update_asset), "%s", best->asset[0] ? best->asset : "allnrostore.nro");
    snprintf(g_self_update_version, sizeof(g_self_update_version), "%s", best->tag);
    snprintf(g_self_update_sha, sizeof(g_self_update_sha), "%s", best->sha256);
    g_self_update_available = true;
}

static void manual_self_update_check(void) {
    if (!g_network_ready) {
        set_status("No network. Current version: %s", APP_VERSION);
        draw_settings(g_ui);
        return;
    }
    set_status("Checking All NRO Store update... (current %s)", APP_VERSION);
    draw_settings(g_ui);
    g_self_update_available = false;
    g_self_update_version[0] = '\0';
    g_self_update_url[0] = '\0';
    g_self_update_asset[0] = '\0';
    g_self_update_sha[0] = '\0';
    check_self_update();
    if (g_self_update_available) {
        set_status("New version available: %s (installed %s). Press A to install.",
                   g_self_update_version, APP_VERSION);
        draw_settings(g_ui);
        g_confirm_action = CONFIRM_SELF_UPDATE;
        g_confirm_yes = true;
        draw_confirm(g_ui);
        return;
    }
    /* Show the catalog's known version when available. */
    const char* catalog_version = NULL;
    for (int i = 0; i < g_manifest.count; i++) {
        if (strcasecmp(g_manifest.items[i].name, "allnrostore") == 0 || strcasecmp(g_manifest.items[i].name, "sw2store") == 0) {
            catalog_version = g_manifest.items[i].version;
            break;
        }
    }
    if (catalog_version && catalog_version[0])
        set_status("App is up to date. Installed %s / catalog %s.", APP_VERSION, catalog_version);
    else
        set_status("App is up to date. Installed %s.", APP_VERSION);
    log_event("SELF-UPDATE manual check: up to date (installed %s)", APP_VERSION);
    draw_settings(g_ui);
}

static void draw_self_update_progress(const char* state_text) {
    Ui* ui = g_ui;
    if (!ui)
        return;
    const u64 freq = armGetSystemTickFreq();
    const u64 elapsed_ticks = g_su_start_tick ? svcGetSystemTick() - g_su_start_tick : 0;
    const unsigned long long elapsed_ds = freq ? (unsigned long long)(elapsed_ticks * 10 / freq) : 0;
    int percent = 0;
    if (g_su_total > 0) {
        percent = (int)(g_su_received * 100 / g_su_total);
        if (percent > 100)
            percent = 100;
    }
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, COLOR_BACKGROUND, COLOR_BACKGROUND_ALT);
    const int panel_w = 760;
    const int panel_h = 330;
    const int panel_x = (UI_WIDTH - panel_w) / 2;
    const int panel_y = (UI_HEIGHT - panel_h) / 2;
    ui_rect_rounded(ui, panel_x + 6, panel_y + 10, panel_w, panel_h, 24, RGBA8(0, 0, 0, 80));
    ui_fill_gradient(ui, panel_x, panel_y, panel_w, panel_h, 24,
                     RGBA8(32, 38, 66, 255), RGBA8(18, 22, 38, 255));
    ui_rect_rounded_outline(ui, panel_x, panel_y, panel_w, panel_h, 24, 1, COLOR_OUTLINE);
    const char* title = "Updating All NRO Store";
    const int title_w = ui_text_width(ui, title, 24);
    ui_text(ui, panel_x + (panel_w - title_w) / 2, panel_y + 30, title, 24, COLOR_TEXT);
    char line[192];
    snprintf(line, sizeof(line), "Version %s", g_self_update_version);
    const int version_w = ui_text_width(ui, line, 15);
    ui_text(ui, panel_x + (panel_w - version_w) / 2, panel_y + 72, line, 15, COLOR_MUTED);
    const int bar_x = panel_x + 60;
    const int bar_y = panel_y + 118;
    const int bar_w = panel_w - 120;
    const int bar_h = 26;
    ui_rect_rounded(ui, bar_x, bar_y, bar_w, bar_h, 13, RGBA8(10, 12, 24, 255));
    const int fill_w = g_su_total > 0 ? bar_w * percent / 100 : bar_w / 2;
    if (fill_w > 0)
        ui_rect_rounded(ui, bar_x, bar_y, fill_w, bar_h, 13, COLOR_ACCENT);
    if (g_su_total > 0)
        snprintf(line, sizeof(line), "%d%%   %.1f MB / %.1f MB", percent,
                 (double)g_su_received / 1048576.0, (double)g_su_total / 1048576.0);
    else
        snprintf(line, sizeof(line), "%.1f MB downloaded", (double)g_su_received / 1048576.0);
    const int info_w = ui_text_width(ui, line, 16);
    ui_text(ui, panel_x + (panel_w - info_w) / 2, bar_y + 42, line, 16, COLOR_TEXT);
    snprintf(line, sizeof(line), "Elapsed %llu.%llus", elapsed_ds / 10, elapsed_ds % 10);
    const int elapsed_w = ui_text_width(ui, line, 14);
    ui_text(ui, panel_x + (panel_w - elapsed_w) / 2, bar_y + 70, line, 14, COLOR_MUTED);
    const int state_w = ui_text_width(ui, state_text, 17);
    ui_text(ui, panel_x + (panel_w - state_w) / 2, panel_y + panel_h - 48, state_text, 17, COLOR_ACCENT);
    ui_end(ui);
}

static void self_update_progress(unsigned long long received, unsigned long long total, void* user) {
    (void)user;
    g_su_received = received;
    g_su_total = total;
    const u64 now = svcGetSystemTick();
    const u64 freq = armGetSystemTickFreq();
    int percent = total > 0 ? (int)(received * 100 / total) : -1;
    if (percent > 100)
        percent = 100;
    const bool due = freq != 0 && (now - g_su_last_draw_tick) * 10 >= freq;
    if (!due && percent == g_su_last_percent)
        return;
    g_su_last_draw_tick = now;
    g_su_last_percent = percent;
    draw_self_update_progress("Downloading update...");
}

static bool verify_update_file(const char* path, const char* expected) {
    char hash[65];
    return file_sha256(path, hash) && strcasecmp(hash, expected) == 0;
}

static void perform_self_update(void) {
    if(g_transfer_server||mtp_server_running()||catalog_sync_active()) {set_status("Wait for catalog sync; stop USB/Wi-Fi before updating the store.");draw_shop(g_ui);return;}
    if (!g_self_update_available || !update_url_allowed(g_self_update_url) || !update_sha_valid(g_self_update_sha)) {
        set_status("No app update available.");
        draw_shop(g_ui);
        return;
    }
    log_event("SELF-UPDATE start %s -> %s", g_self_update_version, g_self_update_url);
    char cache[512];
    snprintf(cache, sizeof(cache), CACHE_DIR "/allnrostore-update.nro");
    char err[256] = {0};
    char hash[65] = {0};
    g_su_received = 0;
    g_su_total = 0;
    g_su_last_percent = -1;
    g_su_start_tick = svcGetSystemTick();
    g_su_last_draw_tick = 0;
    draw_self_update_progress("Downloading update...");
    if (http_download_progress(g_self_update_url, cache, hash, err, sizeof(err),
                               self_update_progress, NULL) != 0) {
        log_status_failure("self-update download", err);
        set_status("Update download failed: %s", err[0] ? err : "network error");
        draw_shop(g_ui);
        return;
    }
    if (strcasecmp(hash, g_self_update_sha) != 0) {
        remove(cache);
        log_event("FAIL self-update SHA-256: got %s expected %s", hash, g_self_update_sha);
        set_status("Update SHA-256 mismatch. Nothing was written.");
        draw_shop(g_ui);
        return;
    }
    const char* target = g_self_nro_path[0] ? g_self_nro_path : SELF_NRO_PATH;
    /* Create the app folder when the running NRO lives in one. */
    char parent[MAX_NRO_PATH];
    snprintf(parent, sizeof(parent), "%s", target);
    char* slash = strrchr(parent, '/');
    if (slash && slash != parent) {
        *slash = '\0';
        path_mkdirs(parent);
    }
    /* Write to temp then rename for safety. */
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", target);
    if (path_copy_file(cache, tmp) != 0) {
        remove(tmp);
        log_event("FAIL self-update write: %s", tmp);
        set_status("Could not write update to SD.");
        draw_shop(g_ui);
        return;
    }
    char rollback[650];
    int rollback_len = snprintf(rollback, sizeof(rollback), "%s.rollback-%llu", target, (unsigned long long)time(NULL));
    int swap_rc = rollback_len > 0 && (size_t)rollback_len < sizeof(rollback)
        ? update_swap(target, tmp, rollback, hash, verify_update_file) : -1;
    if (swap_rc != 0) {
        remove(tmp);
        log_event("FAIL self-update transaction %d; recovery path %s", swap_rc, rollback);
        set_status("Update failed (%d). See recovery path in log.", swap_rc);
        draw_shop(g_ui);
        return;
    }
    log_event("OK self-update installed %s sha=%s backup=%s", g_self_update_version, hash, rollback);
    g_self_update_available = false;
    if (g_su_total > 0)
        g_su_received = g_su_total;
    draw_self_update_progress("Download successful");
    set_status("Download successful. All NRO Store updated to %s.", g_self_update_version);
    g_confirm_action = CONFIRM_RESTART_SELF_UPDATE;
    g_confirm_yes = true;
    draw_confirm(g_ui);
}

static void add_suggested_repos(void) {
    const char* url = "https://raw.githubusercontent.com/theeteempire/allnrostore-catalog/refs/heads/main/discovery/suggestions.json";
    char path[512];
    char err[256] = {0};
    char hash[65] = {0};
    snprintf(path, sizeof(path), "%s/suggestions.json", CACHE_DIR);
    set_status("Fetching suggested catalogs...");
    redraw_after_prompt();
    if (http_download(url, path, hash, err, sizeof(err)) != 0) {
        set_status("Suggestions failed: %s", err[0] ? err : "download error");
        draw_repo_manager(g_ui);
        return;
    }

    FILE* fp = fopen(path, "r");
    if (!fp) {
        set_status("Suggestions failed: cannot read file");
        draw_repo_manager(g_ui);
        return;
    }
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (size <= 0 || size > 256 * 1024) {
        fclose(fp);
        set_status("Suggestions failed: invalid file");
        draw_repo_manager(g_ui);
        return;
    }
    char* json = malloc((size_t)size + 1);
    if (!json) {
        fclose(fp);
        set_status("Suggestions failed: out of memory");
        draw_repo_manager(g_ui);
        return;
    }
    size_t read = fread(json, 1, (size_t)size, fp);
    fclose(fp);
    json[read] = '\0';

    jsmn_parser parser;
    jsmntok_t tokens[512];
    jsmn_init(&parser);
    int count = jsmn_parse(&parser, json, read, tokens, 512);
    if (count < 0) {
        free(json);
        set_status("Suggestions failed: invalid JSON");
        draw_repo_manager(g_ui);
        return;
    }

    int arr = json_array_get(json, tokens, count, 0, "suggestions");
    if (arr < 0) {
        free(json);
        set_status("Suggestions failed: no suggestions list");
        draw_repo_manager(g_ui);
        return;
    }

    int added = 0;
    int seen = 0;
    int idx = arr + 1;
    for (int i = 0; i < tokens[arr].size && idx < count; i++) {
        if (tokens[idx].type != JSMN_OBJECT) {
            idx = json_token_skip(tokens, idx, count);
            continue;
        }
        char sug_url[512] = {0};
        if (json_object_get(json, tokens, count, idx, "url", sug_url, sizeof(sug_url)) == 0 && sug_url[0]) {
            seen++;
            bool exists = false;
            for (int r = 0; r < g_repos.count; r++) {
                if (strcmp(g_repos.urls[r], sug_url) == 0) { exists = true; break; }
            }
            if (!exists && repos_add(&g_repos, sug_url) == 0)
                added++;
        }
        idx = json_token_skip(tokens, idx, count);
    }
    free(json);

    if (added > 0) {
        repos_save(REPOS_PATH, &g_repos, err, sizeof(err));
        catalog_sync_request();
        set_status("Added %d suggested repo%s; syncing...", added, added == 1 ? "" : "s");
    } else if (seen > 0) {
        set_status("No new suggested repos to add.");
    } else {
        set_status("No suggestions found.");
    }
    draw_repo_manager(g_ui);
}

static void request_repo_action(void) {
    if (g_repo_selected >= repo_entry_count())
        return;
    g_confirm_index = g_repo_selected;
    g_confirm_yes = false;
    if (g_repo_selected >= g_repos.count)
        g_confirm_action = CONFIRM_REMOVE_TEST;
    else
        g_confirm_action = g_repos.enabled[g_repo_selected]
                               ? CONFIRM_DISABLE_REPO : CONFIRM_ENABLE_REPO;
    draw_confirm(g_ui);
}

static void request_delete_package(const HbPackage* package) {
    if (package && (package->local_only || package->protected_entry)) {
        set_status("%s is protected and cannot be deleted.", package->title);
        draw_shop(g_ui);
        return;
    }
    if (!package || !is_installed(package)) {
        set_status("%s is not installed.", package ? package->title : "App");
        draw_shop(g_ui);
        return;
    }
    char target[MAX_NRO_PATH];
    if (!package_delete_target(package, target, sizeof(target)) ||
        is_protected_path(target)) {
        set_status("%s cannot be deleted from the store.", package->title);
        draw_shop(g_ui);
        return;
    }
    g_delete_package = (HbPackage*)package;
    snprintf(g_delete_path, sizeof(g_delete_path), "%s", target);
    g_confirm_index = -1;
    g_confirm_yes = false;
    g_confirm_action = CONFIRM_DELETE_APP;
    draw_confirm(g_ui);
}

static void perform_confirm(void) {
    char error[256] = {0};
    if (g_confirm_action == CONFIRM_DELETE_APP) {
        HbPackage* package = g_delete_package;
        g_delete_package = NULL;
        g_delete_path[0] = '\0';
        g_confirm_action = CONFIRM_NONE;
        if (package)
            remove_package(package);
        return;
    }
    if (g_confirm_action == CONFIRM_SELF_UPDATE) {
        g_confirm_action = CONFIRM_NONE;
        perform_self_update();
        return;
    }
    if (g_confirm_action == CONFIRM_UPDATE_ALL) {
        g_confirm_action = CONFIRM_NONE;
        update_all_apps(g_pad);
        return;
    }
    if (g_confirm_action == CONFIRM_RESTART_SELF_UPDATE) {
        g_confirm_action = CONFIRM_NONE;
        {
            const char* self = g_self_nro_path[0] ? g_self_nro_path : SELF_NRO_PATH;
            char self_args[MAX_NRO_PATH + 8];
            snprintf(self_args, sizeof(self_args), "\"%s\"", self);
            if (access(self, F_OK) == 0)
                envSetNextLoad(self, self_args);
        }
        g_quit = true;
        return;
    }
    if (g_confirm_action == CONFIRM_DELETE_LOG) {
        if (remove(CACHE_DIR "/catalog.log") == 0)
            set_status("Catalog log deleted.");
        else
            set_status("No catalog log to delete.");
    } else if (g_confirm_action == CONFIRM_REMOVE_TEST) {
        if (remove(TEST_REPO_PATH) == 0)
            set_status("Test repository removed.");
        else
            set_status("Could not remove test-repo.json.");
        refresh_catalogs(false);
    } else if (g_confirm_index >= 0 && g_confirm_index < g_repos.count) {
        const bool enable = g_confirm_action == CONFIRM_ENABLE_REPO;
        g_repos.enabled[g_confirm_index] = enable;
        if (repos_save(REPOS_PATH, &g_repos, error, sizeof(error)) != 0) {
            set_status("Could not save repos.json: %s", error);
        } else {
            set_status(enable ? "Repository enabled." : "Repository disabled.");
            refresh_catalogs(false);
        }
    }
    g_confirm_action = CONFIRM_NONE;
    draw_repo_manager(g_ui);
}

static void format_age(unsigned long long published, char* out, size_t out_size) {
    format_age_at(published, (unsigned long long)time(NULL), out, out_size);
}

static int first_stable_version(void) {
    for (int i = 0; i < g_version_count; i++)
        if (!g_version_choices[i].prerelease)
            return i;
    return 0;
}

static void draw_versions(Ui* ui) {
    if (!ui)
        return;
    touch_targets_clear();
    touch_add(0, 0, UI_WIDTH, UI_HEIGHT, TCH_VERSION_BACK, 0);
    ui_begin(ui);
    ui_clear(ui, COLOR_BACKGROUND);
    ui_rect(ui, 0, 0, UI_WIDTH, 56, COLOR_PANEL);
    ui_text(ui, 24, 14, "Versions", 24, COLOR_TEXT);
    if (g_version_package)
        ui_text_truncated(ui, 24, 70, g_version_package->title, 17, COLOR_MUTED,
                          UI_WIDTH - 48);
    for (int slot = 0; slot < VERSION_VISIBLE_ROWS; slot++) {
        const int index = g_version_scroll + slot;
        if (index >= g_version_count)
            break;
        const int y = 104 + slot * 64;
        touch_add(20, y - 4, UI_WIDTH - 40, 60, TCH_VERSION, index);
        const bool selected = index == g_version_selected;
        if (selected)
            ui_rect(ui, 20, y - 4, UI_WIDTH - 40, 60, COLOR_CARD_HOVER);
        if (g_version_choices[index].prerelease)
            ui_text(ui, 34, y, g_version_choices[index].tag, 18, COLOR_ACCENT);
        else
            ui_text_truncated(ui, 34, y, g_version_choices[index].tag, 18, COLOR_TEXT,
                              UI_WIDTH - 240);
        char age[64];
        format_age(g_version_choices[index].published, age, sizeof(age));
        char meta[192];
        if (g_version_choices[index].prerelease)
            snprintf(meta, sizeof(meta), "pre-release   %s", age);
        else
            snprintf(meta, sizeof(meta), "%s", age);
        ui_text_truncated(ui, 34, y + 24, meta, 12, COLOR_MUTED, UI_WIDTH - 240);
        ui_text_truncated(ui, 34, y + 42, g_version_choices[index].asset, 11, COLOR_MUTED,
                          UI_WIDTH - 240);
        if (selected) {
            const int action_width = 200;
            const int action_x = UI_WIDTH - action_width;
            const int install_width = ui_text_width(ui, "A install", 13);
            ui_text(ui, action_x + (action_width - install_width) / 2, y + 20,
                    "A install", 13, COLOR_ACCENT);
            touch_add(action_x, y, action_width, 56, TCH_VERSION_INSTALL, index);
        }
    }
    ui_rect(ui, 0, 660, UI_WIDTH, 60, COLOR_PANEL);
    ui_text(ui, 24, 682, "Up/down select   A install   B back", 13, COLOR_MUTED);
    touch_add(24, 672, UI_WIDTH - 48, 40, TCH_VERSION_BACK, 0);
    ui_end(ui);
}

static void draw_settings(Ui* ui) {
    if (!ui)
        return;
    touch_targets_clear();
    touch_add(0, 0, UI_WIDTH, UI_HEIGHT, TCH_SETTING_BACK, 0);
    if (g_setting_row > 7)
        g_setting_row = 7;

    ui_begin(ui);
    ui_clear(ui, COLOR_BACKGROUND);
    ui_rect(ui, 0, 0, UI_WIDTH, 56, COLOR_PANEL);
    ui_text(ui, 24, 14, "Settings", 24, COLOR_TEXT);

    if (g_setting_row == 0)
        ui_rect(ui, 24, 88, UI_WIDTH - 48, 62, COLOR_CARD_HOVER);
    touch_add(24, 88, UI_WIDTH - 48, 62, TCH_SETTING, 0);
    ui_text(ui, 40, 98, "Default install path", 17, COLOR_TEXT);
    ui_text_truncated(ui, 40, 124, g_settings.default_install_path, 15, COLOR_ACCENT,
                      UI_WIDTH - 80);

    if (g_setting_row == 1)
        ui_rect(ui, 24, 156, UI_WIDTH - 48, 62, COLOR_CARD_HOVER);
    touch_add(24, 156, UI_WIDTH - 48, 62, TCH_SETTING, 1);
    ui_text(ui, 40, 166, "Download proxy", 17, COLOR_TEXT);
    ui_text_truncated(ui, 40, 192,
                      g_settings.download_proxy[0] ? g_settings.download_proxy : "(none)",
                      15, g_settings.download_proxy[0] ? COLOR_ACCENT : COLOR_MUTED,
                      UI_WIDTH - 80);

    if (g_setting_row == 2)
        ui_rect(ui, 24, 224, UI_WIDTH - 48, 62, COLOR_CARD_HOVER);
    touch_add(24, 224, UI_WIDTH - 48, 62, TCH_SETTING, 2);
    ui_text(ui, 40, 234, "Button theme", 17, COLOR_TEXT);
    ui_text(ui, 40, 260, button_theme_name(g_settings.button_theme), 15,
            COLOR_ACCENT);

    if (g_setting_row == 3)
        ui_rect(ui, 24, 292, UI_WIDTH - 48, 62, COLOR_CARD_HOVER);
    touch_add(24, 292, UI_WIDTH - 48, 62, TCH_SETTING, 3);
    ui_text(ui, 40, 302, "Ignore SHA-256 mismatch (dangerous)", 17, COLOR_TEXT);
    ui_text(ui, 40, 328, g_settings.ignore_sha ? "On" : "Off", 15,
            g_settings.ignore_sha ? COLOR_ACCENT : COLOR_MUTED);

    if (g_setting_row == 4)
        ui_rect(ui, 24, 360, UI_WIDTH - 48, 62, COLOR_CARD_HOVER);
    touch_add(24, 360, UI_WIDTH - 48, 62, TCH_SETTING, 4);
    ui_text(ui, 40, 370, "Animations", 17, COLOR_TEXT);
    ui_text(ui, 40, 396, g_settings.animations ? "On" : "Off", 15,
            g_settings.animations ? COLOR_ACCENT : COLOR_MUTED);

    if (g_setting_row == 5)
        ui_rect(ui, 24, 428, UI_WIDTH - 48, 62, COLOR_CARD_HOVER);
    touch_add(24, 428, UI_WIDTH - 48, 62, TCH_SETTING, 5);
    ui_text(ui, 40, 438, "Clear catalog cache", 17, COLOR_TEXT);
    ui_text(ui, 40, 464, "Delete downloaded manifests and refresh", 13, COLOR_MUTED);

    if (g_setting_row == 6)
        ui_rect(ui, 24, 496, UI_WIDTH - 48, 62, COLOR_CARD_HOVER);
    touch_add(24, 496, UI_WIDTH - 48, 62, TCH_SETTING, 6);
    ui_text(ui, 40, 506, "All NRO Store version / check update", 17, COLOR_TEXT);
    {
        char version_line[160];
        if (g_self_update_available)
            snprintf(version_line, sizeof(version_line), "Installed %s  ->  latest %s (press A to install)",
                     APP_VERSION, g_self_update_version[0] ? g_self_update_version : "?");
        else
            snprintf(version_line, sizeof(version_line), "Installed %s  (press A to check for updates)", APP_VERSION);
        ui_text_truncated(ui, 40, 532, version_line, 13,
                          g_self_update_available ? COLOR_ACCENT : COLOR_MUTED, UI_WIDTH - 80);
    }

    if (g_setting_row == 7)
        ui_rect(ui, 24, 564, UI_WIDTH - 48, 72, COLOR_CARD_HOVER);
    touch_add(24, 564, UI_WIDTH - 48, 72, TCH_SETTING, 7);
    ui_text(ui, 40, 574, "LAN Transfer / Web (SW2Transfer-style)", 17, COLOR_TEXT);
    {
        char line[256];
        if (g_transfer_server) {
            TransferServerStatus st; transfer_server_get_status(g_transfer_server, &st);
            uint32_t ip = 0; char ipbuf[32] = "0.0.0.0";
            if (R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip) {
                snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, (ip >> 24) & 0xFF);
            }
            double mbps = (double)st.speed_bps / (1024.0 * 1024.0);
            snprintf(line, sizeof(line), "ON  http://%s:%u  |  %.2f MB/s  |  active:%d  |  Code: %s", ipbuf, (unsigned)st.port, mbps, st.active_transfers, st.pair_code);
            ui_text_truncated(ui, 40, 600, line, 13, COLOR_ACCENT, UI_WIDTH - 80);
        } else {
            snprintf(line, sizeof(line), "OFF  (press A to start on port 7777, LAN only)");
            ui_text_truncated(ui, 40, 600, line, 13, COLOR_MUTED, UI_WIDTH - 80);
        }
    }

    ui_rect(ui, 0, 660, UI_WIDTH, 60, COLOR_PANEL);
    if (g_status[0])
        ui_text_truncated(ui, 24, 668, g_status, 13, COLOR_TEXT, UI_WIDTH - 48);
    const char* labels[] = {"ZR repositories", "A edit/change", "B close"};
    const TouchKind kinds[] = {TCH_SETTING_REPOS, TCH_SETTING, TCH_SETTING_BACK};
    int x = 24;
    for (size_t i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
        const int width = ui_text_width(ui, labels[i], 12) + 16;
        ui_rect(ui, x, 688, width, 24, COLOR_CARD);
        ui_text(ui, x + 8, 694, labels[i], 12, COLOR_MUTED);
        touch_add(x, 688, width, 24, kinds[i], g_setting_row);
        x += width + 8;
    }
    ui_end(ui);
}

static void cycle_button_theme(int delta) {
    const int previous = g_settings.button_theme;
    const int next = (previous + (delta < 0 ? BUTTON_THEME_COUNT - 1 : 1)) %
                     BUTTON_THEME_COUNT;
    g_settings.button_theme = next;
    apply_ui_theme(next % UI_THEME_COUNT);
    kCategoryColors[0] = COLOR_ACCENT;
    char error[128] = {0};
    if (settings_save(SETTINGS_PATH, &g_settings, error, sizeof(error)) != 0) {
        g_settings.button_theme = previous;
        apply_ui_theme(previous % UI_THEME_COUNT);
        set_status("Could not save settings: %s", error);
    } else {
        set_status("Theme: %s", button_theme_name(next));
    }
    draw_settings(g_ui);
}

static void clear_catalog_cache(void) {
    if (catalog_sync_active() || g_transfer_server || mtp_server_running()) {set_status("Wait for sync and stop transfers before clearing caches.");draw_settings(g_ui);return;}
    path_remove_tree(REPO_CACHE_DIR);
    path_mkdirs(REPO_CACHE_DIR);
    refresh_catalogs(false);
    catalog_sync_request();
    set_status("Catalog cache cleared; syncing in background.");
    draw_settings(g_ui);
}

static void toggle_animations(void) {
    const bool previous = g_settings.animations;
    g_settings.animations = !previous;
    char error[128] = {0};
    if (settings_save(SETTINGS_PATH, &g_settings, error, sizeof(error)) != 0) {
        g_settings.animations = previous;
        set_status("Could not save settings: %s", error);
    } else {
        set_status("Animations: %s.", g_settings.animations ? "On" : "Off");
    }
    draw_settings(g_ui);
}

static void toggle_ignore_sha(void) {
    const bool previous = g_settings.ignore_sha;
    g_settings.ignore_sha = !previous;
    char error[128] = {0};
    if (settings_save(SETTINGS_PATH, &g_settings, error, sizeof(error)) != 0) {
        g_settings.ignore_sha = previous;
        set_status("Could not save settings: %s", error);
    } else {
        set_status("Ignore SHA-256 mismatch: %s.", g_settings.ignore_sha ? "On" : "Off");
    }
    draw_settings(g_ui);
}

static void edit_default_path(void) {
    char path[256];
    if (!prompt_text("Default install path", "Folder under sdmc:/switch or sdmc:/allnrostore",
                     g_settings.default_install_path, path, sizeof(path))) {
        set_status("Path edit cancelled.");
        draw_settings(g_ui);
        return;
    }
    size_t path_length = strlen(path);
    while (path_length > 12 && path[path_length - 1] == '/')
        path[--path_length] = '\0';
    if (!settings_valid_path(path)) {
        set_status("Path must be under sdmc:/switch or sdmc:/allnrostore.");
        draw_settings(g_ui);
        return;
    }
    char error[128] = {0};
    snprintf(g_settings.default_install_path, sizeof(g_settings.default_install_path),
             "%s", path);
    if (settings_save(SETTINGS_PATH, &g_settings, error, sizeof(error)) != 0) {
        set_status("Could not save settings: %s", error);
        draw_settings(g_ui);
        return;
    }
    path_mkdirs(g_settings.default_install_path);
    refresh_catalogs(false);
    set_status("Default install path saved.");
    draw_settings(g_ui);
}

static void edit_proxy(void) {
    char proxy[256];
    if (!prompt_text("Download proxy", "URL prefix, or empty to disable",
                     g_settings.download_proxy, proxy, sizeof(proxy))) {
        set_status("Proxy edit cancelled.");
        draw_settings(g_ui);
        return;
    }
    if (!settings_valid_proxy(proxy)) {
        set_status("Proxy must be an https URL or empty.");
        draw_settings(g_ui);
        return;
    }
    char error[128] = {0};
    snprintf(g_settings.download_proxy, sizeof(g_settings.download_proxy), "%s", proxy);
    if (settings_save(SETTINGS_PATH, &g_settings, error, sizeof(error)) != 0) {
        set_status("Could not save settings: %s", error);
        draw_settings(g_ui);
        return;
    }
    http_set_proxy_prefix(g_settings.download_proxy);
    set_status(g_settings.download_proxy[0] ? "Download proxy saved." : "Download proxy disabled.");
    draw_settings(g_ui);
}

typedef struct {
    Thread thread;
    volatile bool running;
    volatile bool cancel;
    volatile int result;
    volatile unsigned long long received;
    volatile unsigned long long total;
    unsigned long long expected_total;
    unsigned long long size_limit;
    volatile bool size_exceeded;
    const char* title;
    char url[1024];
    char cache[512];
    char hash[65];
    char error[256];
} DownloadJob;

static void draw_theme_bar(Ui* ui, int x, int y, int width, int height) {
    if (width <= 0)
        return;
    int theme = g_settings.button_theme;
    if (theme < 0 || theme >= BUTTON_THEME_COUNT)
        theme = DEFAULT_BUTTON_THEME;
    const ButtonTheme* style = &kButtonThemes[theme];
    for (int i = 0; i < style->count; i++) {
        const int top = y + height * i / style->count;
        const int bottom = y + height * (i + 1) / style->count;
        ui_rect(ui, x, top, width, bottom - top, style->colors[i]);
    }
}

static void draw_progress_gif(Ui* ui) {
    if (!ui || !g_settings.animations || !g_progress_gif_loaded ||
        g_progress_gif.frame_count <= 0)
        return;
    const u64 now = svcGetSystemTick();
    if (!g_progress_gif_next_tick)
        g_progress_gif_next_tick = now + armGetSystemTickFreq() / 10;
    if (now >= g_progress_gif_next_tick) {
        g_progress_gif_frame = (g_progress_gif_frame + 1) % g_progress_gif.frame_count;
        int delay = g_progress_gif.delays[g_progress_gif_frame];
        if (delay < 20)
            delay = 100;
        if (delay > 1000)
            delay = 1000;
        g_progress_gif_next_tick =
            now + (u64)delay * armGetSystemTickFreq() / 1000;
    }
    const int width = 480;
    const int height = 270;
    const u32* frame = g_progress_gif.pixels +
                       (size_t)g_progress_gif_frame *
                           (size_t)g_progress_gif.width *
                           (size_t)g_progress_gif.height;
    ui_image(ui, (UI_WIDTH - width) / 2, 400, width, height, frame,
             g_progress_gif.width, g_progress_gif.height);
}

static int load_gif_file(const char* path, UiGif* gif) {
    struct stat status;
    if (stat(path, &status) != 0 || status.st_size <= 0 ||
        status.st_size > 16 * 1024 * 1024)
        return -1;
    FILE* file = fopen(path, "rb");
    if (!file)
        return -1;
    unsigned char* data = malloc((size_t)status.st_size);
    const size_t read = data ? fread(data, 1, (size_t)status.st_size, file) : 0;
    fclose(file);
    const int result = data && read == (size_t)status.st_size
                           ? ui_gif_load_memory(data, read, gif)
                           : -1;
    free(data);
    return result;
}

static void progress_gif_begin(void) {
    ui_gif_free(&g_progress_gif);
    g_progress_gif_loaded = false;
    g_progress_gif_frame = 0;
    g_progress_gif_next_tick = 0;
    if (!g_settings.animations)
        return;
    static bool seeded;
    if (!seeded) {
        srand((unsigned)time(NULL));
        seeded = true;
    }
    const int index = rand() % PROGRESS_ASSET_COUNT;
    const char* name = kProgressAssets[index];
    char cache[512];
    snprintf(cache, sizeof(cache), "%s/%s", ASSET_CACHE_DIR, name);
    if (load_gif_file(cache, &g_progress_gif) == 0) {
        g_progress_gif_loaded = true;
        return;
    }
    remove(cache);
    if (g_network_ready) {
        char url[768];
        char temporary[520];
        char hash[65];
        char error[128];
        snprintf(url, sizeof(url), "%s%s", ASSET_URL_BASE, name);
        snprintf(temporary, sizeof(temporary), "%s.new", cache);
        path_mkdirs(ASSET_CACHE_DIR);
        UiGif downloaded = {0};
        if (http_download(url, temporary, hash, error, sizeof(error)) == 0 &&
            load_gif_file(temporary, &downloaded) == 0) {
            remove(cache);
            if (rename(temporary, cache) == 0) {
                g_progress_gif = downloaded;
                g_progress_gif_loaded = true;
                return;
            }
            ui_gif_free(&downloaded);
        }
        remove(temporary);
    }
    if (ui_gif_load_memory(lisa_imai_gif, lisa_imai_gif_size, &g_progress_gif) == 0)
        g_progress_gif_loaded = true;
}

static void draw_download_progress(Ui* ui, const char* title,
                                   unsigned long long received,
                                   unsigned long long total) {
    if (!ui)
        return;
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, COLOR_BACKGROUND, COLOR_BACKGROUND_ALT);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, 140, 0, RGBA8(28, 34, 72, 255), COLOR_BACKGROUND);

    ui_fill_gradient(ui, 28, 28, 56, 56, 16, COLOR_ACCENT, COLOR_ACCENT_ALT);
    ui_text(ui, 47, 44, "A", 24, RGBA8(12, 14, 24, 255));
    ui_text(ui, 98, 34, APP_BRAND, 18, COLOR_TEXT);
    ui_text(ui, 98, 58, "Downloading package", 12, COLOR_MUTED);

    if (g_batch_active) {
        char batch[64];
        snprintf(batch, sizeof(batch), "Batch %d / %d", g_batch_index, g_batch_total);
        draw_pill_outline(ui, UI_WIDTH - 188, 40, 160, 34, batch, 12, COLOR_OUTLINE, COLOR_ACCENT);
    }

    const int card_x = 72;
    const int card_y = 150;
    const int card_w = UI_WIDTH - 144;
    const int card_h = 360;
    ui_rect_rounded(ui, card_x + 4, card_y + 8, card_w, card_h, 28, RGBA8(0, 0, 0, 70));
    ui_fill_gradient(ui, card_x, card_y, card_w, card_h, 28, RGBA8(30, 36, 62, 255), RGBA8(18, 22, 38, 255));
    ui_rect_rounded_outline(ui, card_x, card_y, card_w, card_h, 28, 1, COLOR_OUTLINE);

    ui_text(ui, card_x + 36, card_y + 34, "TRANSFER", 11, RGBA8(104, 116, 146, 255));
    ui_text_truncated(ui, card_x + 36, card_y + 64, title ? title : "Package", 28, COLOR_TEXT, card_w - 72);
    ui_text(ui, card_x + 36, card_y + 108, "Keep the console on. You can cancel with B.", 14, COLOR_MUTED);

    const int bar_x = card_x + 36;
    const int bar_y = card_y + 190;
    const int bar_width = card_w - 72;
    const int bar_height = 20;
    ui_rect_rounded(ui, bar_x, bar_y, bar_width, bar_height, 10, RGBA8(255, 255, 255, 14));
    if (total) {
        unsigned long long percent = received * 100 / total;
        if (percent > 100) percent = 100;
        const int filled = (int)((unsigned long long)bar_width * percent / 100);
        if (filled > 0)
            ui_fill_gradient(ui, bar_x, bar_y, filled, bar_height, 10, COLOR_ACCENT, COLOR_ACCENT_ALT);
        char line[128];
        snprintf(line, sizeof(line), "%llu%%", percent);
        ui_text(ui, bar_x, bar_y - 34, line, 24, COLOR_TEXT);
        snprintf(line, sizeof(line), "%.1f / %.1f MB", (double)received / (1024.0 * 1024.0), (double)total / (1024.0 * 1024.0));
        ui_text(ui, bar_x + 86, bar_y - 28, line, 14, COLOR_MUTED);
    } else {
        const int filled = bar_width / 4;
        const int travel = bar_width - filled;
        const int offset = (int)((received / 32768) % (unsigned long long)(travel + 1));
        ui_fill_gradient(ui, bar_x + offset, bar_y, filled, bar_height, 10, COLOR_ACCENT, COLOR_ACCENT_ALT);
        char line[96];
        snprintf(line, sizeof(line), "%.1f MB downloaded", (double)received / (1024.0 * 1024.0));
        ui_text(ui, bar_x, bar_y - 30, line, 16, COLOR_TEXT);
    }

    draw_pill_outline(ui, card_x + 36, card_y + 272, 150, 38, "B  Cancel", 13, COLOR_OUTLINE, COLOR_TEXT);
    ui_text(ui, card_x + 210, card_y + 282, "Download continues in foreground for safety.", 12, COLOR_MUTED);
    ui_end(ui);
}

static void download_progress_callback(unsigned long long received,
                                       unsigned long long total, void* user) {
    DownloadJob* job = user;
    job->received = received;
    job->total = total ? total : job->expected_total;
    if (job->size_limit && received > job->size_limit + 65536) {
        job->size_exceeded = true;
        job->cancel = true;
    }
}

static bool has_free_space(unsigned long long bytes) {
    if (!bytes)
        return true;
    struct statvfs fs;
    if (statvfs("sdmc:/", &fs) != 0)
        return true;
    const unsigned long long available =
        (unsigned long long)fs.f_bavail * (unsigned long long)fs.f_frsize;
    const unsigned long long needed = bytes + bytes / 20 + 16 * 1024 * 1024;
    return available >= needed;
}

static bool download_cancel_callback(void* user) {
    return ((DownloadJob*)user)->cancel;
}

static void download_worker(void* user) {
    DownloadJob* job = user;
    job->result = http_download_cancel(job->url, job->cache, job->hash,
                                       job->error, sizeof(job->error),
                                       download_progress_callback, job,
                                       download_cancel_callback, job);
    job->running = false;
}

static int run_download(DownloadJob* job, PadState* pad) {
    job->result = -1;
    job->running = true;
    job->cancel = false;
    job->received = 0;
    job->total = job->expected_total;
    job->hash[0] = '\0';
    job->error[0] = '\0';

    if (R_FAILED(threadCreate(&job->thread, download_worker, job, NULL,
                              0x40000, 0x2C, -2)))
        return -1;
    if (R_FAILED(threadStart(&job->thread))) {
        threadClose(&job->thread);
        return -1;
    }

    const u64 frequency = armGetSystemTickFreq();
    u64 last_draw = 0;
    while (job->running) {
        if (!appletMainLoop()) {
            job->cancel = true;
            break;
        }
        padUpdate(pad);
        const u64 down = padGetButtonsDown(pad);
        HidKeyboardState keyboard;
        memset(&keyboard, 0, sizeof(keyboard));
        hidGetKeyboardStates(&keyboard, 1);
        if ((down & HidNpadButton_B) ||
            hidKeyboardStateGetKey(&keyboard, HidKeyboardKey_Escape)) {
            job->cancel = true;
            if (hidKeyboardStateGetKey(&keyboard, HidKeyboardKey_Escape))
                g_quit = true;
        }
        const u64 now = svcGetSystemTick();
        if (!last_draw || now - last_draw >= frequency / 12) {
            draw_download_progress(g_ui, job->title, job->received, job->total);
            last_draw = now;
        }
        svcSleepThread(16 * 1000 * 1000);
    }

    threadWaitForExit(&job->thread);
    threadClose(&job->thread);
    return job->result;
}

static bool is_plain_github_repo(const char* url) {
    char name[64];
    if (github_repo_name(url, name, sizeof(name)) != 0)
        return false;
    return !strstr(url, "/releases/") && !strstr(url, "/archive/") &&
           !strstr(url, "/download/") && !strstr(url, ".zip") &&
           !strstr(url, ".tar") && !strstr(url, ".tgz") &&
           !strstr(url, ".txz") && !strstr(url, ".nro");
}

static void draw_install_progress(Ui* ui, const char* title, const char* step,
                                  int percent) {
    if (!ui)
        return;
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, COLOR_BACKGROUND, COLOR_BACKGROUND_ALT);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, 140, 0, RGBA8(22, 46, 40, 255), COLOR_BACKGROUND);

    ui_fill_gradient(ui, 28, 28, 56, 56, 16, COLOR_GREEN, COLOR_REINSTALL);
    ui_text(ui, 48, 44, "+", 28, RGBA8(10, 24, 24, 255));
    ui_text(ui, 98, 34, APP_BRAND, 18, COLOR_TEXT);
    ui_text(ui, 98, 58, "Installing / updating", 12, COLOR_MUTED);
    if (g_batch_active) {
        char batch[64];
        snprintf(batch, sizeof(batch), "Batch %d / %d", g_batch_index, g_batch_total);
        draw_pill_outline(ui, UI_WIDTH - 188, 40, 160, 34, batch, 12, COLOR_OUTLINE, COLOR_GREEN);
    }

    const int card_x = 72;
    const int card_y = 150;
    const int card_w = UI_WIDTH - 144;
    const int card_h = 340;
    ui_rect_rounded(ui, card_x + 4, card_y + 8, card_w, card_h, 28, RGBA8(0, 0, 0, 70));
    ui_fill_gradient(ui, card_x, card_y, card_w, card_h, 28, RGBA8(24, 40, 46, 255), RGBA8(16, 24, 30, 255));
    ui_rect_rounded_outline(ui, card_x, card_y, card_w, card_h, 28, 1, RGBA8(60, 120, 110, 120));

    ui_text(ui, card_x + 36, card_y + 34, "INSTALL", 11, RGBA8(104, 146, 136, 255));
    ui_text_truncated(ui, card_x + 36, card_y + 64, title ? title : "Package", 28, COLOR_TEXT, card_w - 72);
    ui_text_truncated(ui, card_x + 36, card_y + 110, step ? step : "Working...", 15, COLOR_MUTED, card_w - 72);

    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    if (g_batch_active && g_batch_total > 0)
        percent = (g_batch_completed * 100 + percent) / g_batch_total;
    if (percent > 100) percent = 100;
    const int bar_x = card_x + 36;
    const int bar_y = card_y + 200;
    const int bar_width = card_w - 72;
    const int bar_height = 20;
    ui_rect_rounded(ui, bar_x, bar_y, bar_width, bar_height, 10, RGBA8(255, 255, 255, 14));
    ui_fill_gradient(ui, bar_x, bar_y, bar_width * percent / 100, bar_height, 10, COLOR_GREEN, COLOR_REINSTALL);
    char line[64];
    snprintf(line, sizeof(line), "%d%%", percent);
    ui_text(ui, bar_x, bar_y - 34, line, 24, COLOR_TEXT);
    ui_end(ui);
}

static void draw_uninstall_progress(Ui* ui, const char* title, int current, int total,
                                    const char* path) {
    if (!ui)
        return;
    ui_begin(ui);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, UI_HEIGHT, 0, COLOR_BACKGROUND, COLOR_BACKGROUND_ALT);
    ui_fill_gradient(ui, 0, 0, UI_WIDTH, 140, 0, RGBA8(62, 28, 36, 255), COLOR_BACKGROUND);

    ui_fill_gradient(ui, 28, 28, 56, 56, 16, COLOR_RED, RGBA8(255, 120, 140, 255));
    ui_text(ui, 48, 42, "X", 24, RGBA8(30, 10, 14, 255));
    ui_text(ui, 98, 34, APP_BRAND, 18, COLOR_TEXT);
    ui_text(ui, 98, 58, "Removing files", 12, COLOR_MUTED);

    const int card_x = 72;
    const int card_y = 150;
    const int card_w = UI_WIDTH - 144;
    const int card_h = 320;
    ui_rect_rounded(ui, card_x + 4, card_y + 8, card_w, card_h, 28, RGBA8(0, 0, 0, 70));
    ui_fill_gradient(ui, card_x, card_y, card_w, card_h, 28, RGBA8(46, 28, 36, 255), RGBA8(26, 20, 28, 255));
    ui_rect_rounded_outline(ui, card_x, card_y, card_w, card_h, 28, 1, RGBA8(120, 70, 80, 120));

    ui_text(ui, card_x + 36, card_y + 34, "DELETE", 11, RGBA8(180, 120, 130, 255));
    ui_text_truncated(ui, card_x + 36, card_y + 64, title ? title : "Package", 28, COLOR_TEXT, card_w - 72);
    char step[320];
    const char* base = path ? strrchr(path, '/') : NULL;
    base = base ? base + 1 : path;
    if (base && base[0])
        snprintf(step, sizeof(step), "%d / %d  %s", current, total, base);
    else
        snprintf(step, sizeof(step), "%d / %d", current, total);
    ui_text_truncated(ui, card_x + 36, card_y + 110, step, 14, COLOR_MUTED, card_w - 72);

    const int bar_x = card_x + 36;
    const int bar_y = card_y + 200;
    const int bar_width = card_w - 72;
    const int bar_height = 20;
    ui_rect_rounded(ui, bar_x, bar_y, bar_width, bar_height, 10, RGBA8(255, 255, 255, 14));
    int percent = total > 0 ? current * 100 / total : 0;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    ui_fill_gradient(ui, bar_x, bar_y, bar_width * percent / 100, bar_height, 10, COLOR_RED, RGBA8(255, 150, 120, 255));
    char line[64];
    snprintf(line, sizeof(line), "%d%%", percent);
    ui_text(ui, bar_x, bar_y - 34, line, 24, COLOR_TEXT);
    ui_end(ui);
}

typedef struct {
    const HbPackage* package;
    char target[512];
    FILE* list;
    char temporary[768];
    char final[768];
} ExtractCapture;

static void capture_begin(ExtractCapture* capture, const HbPackage* package,
                          const char* target) {
    memset(capture, 0, sizeof(*capture));
    capture->package = package;
    snprintf(capture->target, sizeof(capture->target), "%s",
             target && target[0] ? target : package->target);
    snprintf(capture->final, sizeof(capture->final), INSTALLED_DIR "/%s.files",
             package->name);
    snprintf(capture->temporary, sizeof(capture->temporary), "%.762s.tmp", capture->final);
    char old[800];
    snprintf(old, sizeof(old), "%s.old", capture->final);
    remove(old);
    rename(capture->final, old);
    capture->list = fopen(capture->temporary, "wb");
}

static void capture_add(ExtractCapture* capture, const char* relative) {
    if (!capture->list || !relative[0])
        return;
    char full[1024];
    const char* target = capture->target[0] ? capture->target : capture->package->target;
    const size_t length = strlen(target);
    const bool slash = length && target[length - 1] == '/';
    const int written = snprintf(full, sizeof(full), slash ? "%s%s" : "%s/%s",
                                 target, relative);
    if (written > 0 && (size_t)written < sizeof(full))
        fprintf(capture->list, "%s\n", full);
}

static unsigned int path_hash(const char* path) {
    unsigned int hash = 2166136261u;
    while (*path)
        hash = (hash ^ (unsigned char)*path++) * 16777619u;
    return hash;
}

static void remove_stale_files(const char* old_path, const char* new_path) {
    FILE* new_file = fopen(new_path, "rb");
    if (!new_file)
        return;
    if (fseek(new_file, 0, SEEK_END) != 0) {
        fclose(new_file);
        return;
    }
    const long size = ftell(new_file);
    rewind(new_file);
    if (size <= 0) {
        fclose(new_file);
        return;
    }
    char* data = malloc((size_t)size + 1);
    if (!data) {
        fclose(new_file);
        return;
    }
    const size_t length = fread(data, 1, (size_t)size, new_file);
    fclose(new_file);
    data[length] = '\0';

    int lines = 0;
    for (size_t i = 0; i < length; i++) {
        if (data[i] == '\n')
            lines++;
    }
    size_t capacity = 16;
    while (capacity < (size_t)lines * 2 + 1)
        capacity <<= 1;
    int* slots = calloc(capacity, sizeof(int));
    if (!slots) {
        free(data);
        return;
    }

    for (char* line = data; line < data + length; ) {
        char* end = strchr(line, '\n');
        if (end)
            *end = '\0';
        if (line[0]) {
            unsigned int slot = path_hash(line) & (unsigned int)(capacity - 1);
            while (slots[slot])
                slot = (slot + 1) & (unsigned int)(capacity - 1);
            slots[slot] = (int)(line - data) + 1;
        }
        if (!end)
            break;
        line = end + 1;
    }
    FILE* old_file = fopen(old_path, "rb");
    if (!old_file) {
        free(slots);
        free(data);
        return;
    }
    char line[1024];
    while (fgets(line, sizeof(line), old_file)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "sdmc:/", 6) != 0 || strstr(line, "..") ||
            strcmp(line, "sdmc:/") == 0)
            continue;
        unsigned int slot = path_hash(line) & (unsigned int)(capacity - 1);
        bool found = false;
        while (slots[slot]) {
            if (strcmp(data + slots[slot] - 1, line) == 0) {
                found = true;
                break;
            }
            slot = (slot + 1) & (unsigned int)(capacity - 1);
        }
        if (!found) {
            char path[1024];
            snprintf(path, sizeof(path), "%s", line);
            remove(path);
            prune_empty_parents(path);
        }
    }
    fclose(old_file);
    free(slots);
    free(data);
}

static void capture_finish(ExtractCapture* capture) {
    if (!capture->final[0])
        return;
    char old[800];
    snprintf(old, sizeof(old), "%s.old", capture->final);
    if (!capture->list) {
        remove(capture->final);
        rename(old, capture->final);
        return;
    }
    fclose(capture->list);
    capture->list = NULL;
    remove(capture->final);
    if (rename(capture->temporary, capture->final) != 0) {
        remove(capture->temporary);
        rename(old, capture->final);
        return;
    }
    remove_stale_files(old, capture->final);
    remove(old);
}

static void capture_cancel(ExtractCapture* capture) {
    if (!capture->final[0])
        return;
    if (capture->list) {
        fclose(capture->list);
        capture->list = NULL;
    }
    remove(capture->temporary);
    char old[800];
    snprintf(old, sizeof(old), "%s.old", capture->final);
    remove(capture->final);
    rename(old, capture->final);
}

static void capture_single(const HbPackage* package, const char* path) {
    ExtractCapture capture;
    capture_begin(&capture, package, "");
    if (capture.list) {
        fprintf(capture.list, "%s\n", path);
        capture_finish(&capture);
    }
}

static void extraction_progress(int current, int total, const char* name, void* user) {
    ExtractCapture* capture = user;
    const HbPackage* package = capture ? capture->package : NULL;
    const char* title = package ? package->title : "";
    if (capture)
        capture_add(capture, name);
    const char* base = strrchr(name, '/');
    base = base ? base + 1 : name;
    int stride = total / 50;
    if (stride < 1)
        stride = 1;
    if (current != total && current % stride != 0)
        return;
    char step[320];
    snprintf(step, sizeof(step), "%d / %d  %s", current, total, base);
    int percent = total > 0 ? 45 + current * 45 / total : 45;
    if (percent > 89)
        percent = 89;
    draw_install_progress(g_ui, title, step, percent);
}

static bool install_complete(const HbPackage* package, const char* installed_file) {
    if (installed_file && installed_file[0])
        return access(installed_file, F_OK) == 0;
    char expected[MAX_NRO_PATH];
    package_install_path(package, expected, sizeof(expected));
    if (expected[0] && ends_with_ci(expected, ".nro"))
        return access(expected, F_OK) == 0;
    if (package->marker[0])
        return access(package->marker, F_OK) == 0;
    return false;
}

static bool name_contains_ci(const char* text, const char* needle) {
    const size_t length = strlen(needle);
    if (!length)
        return true;
    for (; *text; text++) {
        size_t i = 0;
        while (i < length && text[i] &&
               tolower((unsigned char)text[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == length)
            return true;
    }
    return false;
}

static void find_nro_in(const char* directory, const char* package,
                        char* preferred, size_t preferred_size,
                        char* fallback, size_t fallback_size, int* count, int depth) {
    if (depth > 8)
        return;
    DIR* dir = opendir(directory);
    if (!dir)
        return;
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.')
            continue;
        char path[1024];
        const int written = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(path))
            continue;
        struct stat status;
        if (lstat(path, &status) != 0)
            continue;
        if (S_ISDIR(status.st_mode)) {
            find_nro_in(path, package, preferred, preferred_size,
                        fallback, fallback_size, count, depth + 1);
        } else if (ends_with_ci(path, ".nro")) {
            (*count)++;
            if (!fallback[0])
                snprintf(fallback, fallback_size, "%.*s", (int)fallback_size - 1, path);
            if (!preferred[0]) {
                const char* base = strrchr(path, '/');
                base = base ? base + 1 : path;
                if (name_contains_ci(base, package))
                    snprintf(preferred, preferred_size, "%s", path);
            }
        }
    }
    closedir(dir);
}

static bool shortcut_target(const HbPackage* package, const char* installed_file,
                            char* out, size_t out_size) {
    out[0] = '\0';
    char expected[MAX_NRO_PATH];
    package_install_path(package, expected, sizeof(expected));
    if (expected[0] && ends_with_ci(expected, ".nro") && access(expected, F_OK) == 0) {
        snprintf(out, out_size, "%s", expected);
        return true;
    }
    if (installed_file && installed_file[0] && ends_with_ci(installed_file, ".nro") &&
        access(installed_file, F_OK) == 0) {
        snprintf(out, out_size, "%s", installed_file);
        return true;
    }
    if (package->marker[0] && ends_with_ci(package->marker, ".nro") &&
        access(package->marker, F_OK) == 0) {
        snprintf(out, out_size, "%s", package->marker);
        return true;
    }
    if (strcmp(package->target, "sdmc:/") == 0)
        return false;

    char preferred[512] = "";
    char fallback[512] = "";
    int count = 0;
    find_nro_in(package->target, package->name, preferred, sizeof(preferred),
                fallback, sizeof(fallback), &count, 0);
    if (preferred[0]) {
        snprintf(out, out_size, "%s", preferred);
        return true;
    }
    if (count == 1 && fallback[0]) {
        snprintf(out, out_size, "%s", fallback);
        return true;
    }
    return false;
}

static void hbmenu_star_path(const char* nro, char* out, size_t out_size) {
    const char* slash = strrchr(nro, '/');
    if (!slash || !slash[1]) {
        out[0] = '\0';
        return;
    }
    snprintf(out, out_size, "%.*s.%s.star", (int)(slash - nro + 1), nro, slash + 1);
}

/* hbmenu keeps a .<nro>.star marker beside the NRO. If an update changes the
 * NRO filename (or directory), carry the marker over so the star survives. */
static void preserve_hbmenu_star(const char* old_nro, const char* new_nro) {
    if (!old_nro[0] || !new_nro[0] || strcmp(old_nro, new_nro) == 0)
        return;
    char old_star[1024];
    char new_star[1024];
    hbmenu_star_path(old_nro, old_star, sizeof(old_star));
    hbmenu_star_path(new_nro, new_star, sizeof(new_star));
    if (!old_star[0] || !new_star[0] || access(old_star, F_OK) != 0 ||
        access(new_star, F_OK) == 0)
        return;
    rename(old_star, new_star);
}

static bool update_shortcut(const HbPackage* package, const char* installed_file) {
    char nro[512];
    if (package->shortcut &&
        shortcut_target(package, installed_file, nro, sizeof(nro)))
        return shortcuts_set(SHORTCUTS_PATH, package->name, package->title, nro) == 0;
    return shortcuts_remove(SHORTCUTS_PATH, package->name) == 0;
}

static void install_redraw(void) {
    if (!g_batch_active)
        draw_shop(g_ui);
}

static bool plugin_install_from_cache(const HbPackage* package, const char* cache) {
    const char* target = catalog_plugin_path(package);
    if (!target || !verify_update_file(cache,package->archive_sha256)) {
        set_status("Plugin archive digest mismatch."); return false;
    }
    const char* slash = strrchr(target,'/');
    char parent[256], stage[384], staged[512], rollback[512], flag_dir[384], flag[512], flat[256];
    snprintf(parent,sizeof parent,"%.*s",(int)(slash-target),target);
    snprintf(flat,sizeof flat,"sdmc:/kaihen/plugins/%s",slash+1);
    if (access(flat,F_OK)==0) { set_status("Legacy flat plugin exists. Let kaiHEN migrate it first."); return false; }
    if (path_mkdirs(parent)!=0) {set_status("Cannot create plugin folder.");return false;}
    unsigned long long tick=(unsigned long long)svcGetSystemTick();
    snprintf(stage,sizeof stage,"%s/.allnro-stage-%llu",parent,tick);
    snprintf(staged,sizeof staged,"%s/%s",stage,slash+1);
    snprintf(rollback,sizeof rollback,"%s.rollback-%llu",target,tick);
    if(mkdir(stage,0777)!=0) {set_status("Cannot create exclusive plugin staging folder.");return false;}
    char err[192]=""; bool ok=false;
    if(archive_extract(cache,package->asset,stage,"",package->member,slash+1,err,sizeof err,NULL,NULL)!=0) {
        set_status("Plugin extraction failed: %s",err);goto done;
    }
    if(!verify_update_file(staged,package->sha256)) {set_status("Plugin member digest mismatch.");goto done;}
    FILE* fp=fopen(staged,"rb");char magic[4];
    bool good=fp&&fread(magic,1,4,fp)==4&&!memcmp(magic,"NSO0",4);
    if(fp) fclose(fp);
    if(!good) {set_status("Invalid NSO header.");goto done;}
    if(access(target,F_OK)==0) {
        if(update_swap(target,staged,rollback,package->sha256,verify_update_file)!=0) {
            set_status("Plugin update failed; check rollback in plugin folder.");goto done;
        }
    } else {
        /* New network plugins are installed in manual mode; existing flag/settings are preserved. */
        snprintf(flag_dir,sizeof flag_dir,"%s/flags",parent);
        snprintf(flag,sizeof flag,"%s/manual.flag",flag_dir);
        if(path_mkdirs(flag_dir)!=0) {set_status("Cannot set safe manual start.");goto done;}
        if(access(flag,F_OK)!=0) {
            FILE* f=fopen(flag,"wb");
            if(!f) {set_status("Cannot create manual flag.");goto done;}
            if(fclose(f)!=0) {set_status("Cannot close manual flag.");goto done;}
        }
        if(rename(staged,target)!=0) {set_status("Cannot finalize plugin.");goto done;}
        if(!verify_update_file(target,package->sha256)) {remove(target);set_status("Plugin verify failed.");goto done;}
    }
    capture_single(package,target);
    unsigned long long installed=0,now=(unsigned long long)time(NULL);
    char ver[64],hash[65];
    read_state(package,ver,sizeof ver,hash,sizeof hash,NULL,0,&installed,NULL);
    write_state(package,package->sha256,target,installed?installed:now,now);
    shortcuts_remove(SHORTCUTS_PATH,package->name);
    invalidate_visible();
    set_status("Plugin installed. Boot preference preserved; new installs disabled by default.");
    log_event("OK plugin %s -> %s",package->name,target);
    ok=true;
done:
    remove(staged);rmdir(stage);
    return ok;
}

static void install_curated_plugin(const HbPackage* package, PadState* pad) {
    if(g_transfer_server||mtp_server_running()||catalog_sync_active()) {set_status("Wait for catalog sync; stop Wi-Fi and USB before installing plugins.");install_redraw();return;}
    char cache[512];snprintf(cache,sizeof cache,CACHE_DIR "/plugin-%s.zip",package->name);
    DownloadJob job;memset(&job,0,sizeof job);
    snprintf(job.url,sizeof job.url,"%s",package->download_url);
    snprintf(job.cache,sizeof job.cache,"%s",cache);
    job.expected_total=package->size_known?package->size:0;job.size_limit=job.expected_total;job.title=package->title;
    int rc=run_download(&job,pad);
    if(rc==0&&!job.cancel) plugin_install_from_cache(package,cache);
    else { if(job.cancel) g_ignore_b=true;set_status("Plugin download did not complete."); }
    remove(cache);install_redraw();
}

static void install_package(const HbPackage* package, PadState* pad,
                            const ReleaseChoice* choice) {
    if (g_transfer_server || mtp_server_running() || catalog_sync_active()) {set_status("Wait for catalog sync; stop USB/Wi-Fi transfers before installing.");install_redraw();return;}
    if (package->local_only || package->protected_entry) {
        set_status("%s is shown from the SD card and cannot be installed here.",
                   package->title);
        install_redraw();
        return;
    }
    if (!g_network_ready) {
        set_status("Network is unavailable.");
        install_redraw();
        return;
    }

    if (catalog_plugin_path(package)) {
        if (choice) {set_status("Plugin versions require curated member digests.");install_redraw();return;}
        install_curated_plugin(package,pad);return;
    }
    char url[1024];
    char asset_name[128] = "";
    char error[256] = {0};
    unsigned long long asset_size = 0;
    if (choice) {
        snprintf(url, sizeof(url), "%s", choice->url);
        snprintf(asset_name, sizeof(asset_name), "%s", choice->asset);
    } else if (package->download_url[0]) {
        snprintf(url, sizeof(url), "%s", package->download_url);
        snprintf(asset_name, sizeof(asset_name), "%s", package->asset);
        if (package->size_known)
            asset_size = package->size;
    } else if (package->release[0] || is_plain_github_repo(package->url)) {
        set_status("Finding latest release for %s ...", package->title);
        install_redraw();
        if (release_latest_asset(package->url, package->asset, CACHE_DIR "/release.json",
                                 url, sizeof(url), asset_name, sizeof(asset_name),
                                 &asset_size, NULL, 0, error, sizeof(error)) != 0) {
            set_status("Release failed: %s", error);
            install_redraw();
            return;
        }
    } else if (package->asset[0]) {
        snprintf(url, sizeof(url), "%s", package->url);
        snprintf(asset_name, sizeof(asset_name), "%s", package->asset);
    } else if (http_github_archive_url(package->url, package->branch, url, sizeof(url)) != 0) {
        set_status("Could not resolve the package URL.");
        install_redraw();
        return;
    } else {
        snprintf(asset_name, sizeof(asset_name), "package.zip");
    }

    /* Use the curated install location (alias/install_as/member) before falling
       back to the catalog target. Existing installs are updated in place. */
    char target[512];
    char filename[256];
    package_install_location(package, target, sizeof(target), filename, sizeof(filename));
    if (!filename[0] || !ends_with_ci(filename, ".nro")) {
        snprintf(target, sizeof(target), "%s", package->target);
        filename[0] = '\0';
    }
    char write_asset[128];
    snprintf(write_asset, sizeof(write_asset), "%s",
             filename[0] ? filename : asset_name);
    /* Prefer the canonical location. Only fall back to a known previous install
     * (state/marker) so we never "update" a random NRO found by fuzzy name match. */
    char existing[1024] = "";
    {
        char prev_ver[64], prev_hash[65], prev_file[512];
        if (read_state(package, prev_ver, sizeof(prev_ver), prev_hash, sizeof(prev_hash),
                       prev_file, sizeof(prev_file), NULL, NULL) &&
            prev_file[0] && access(prev_file, F_OK) == 0 && !is_protected_path(prev_file)) {
            snprintf(existing, sizeof(existing), "%s", prev_file);
        } else if (package->marker[0] && access(package->marker, F_OK) == 0 &&
                   !is_protected_path(package->marker)) {
            snprintf(existing, sizeof(existing), "%s", package->marker);
        }
    }
    if (existing[0]) {
        /* Update the file the launcher actually runs. Versioned asset names
         * (e.g. app-v1.2.nro) must not create a second file next to the old one,
         * otherwise hbMenu keeps launching the stale copy. */
        const bool visible = strncmp(existing, "sdmc:/switch/", 13) == 0 ||
                             strncmp(existing, "sdmc:/iz2s/", 11) == 0 ||
                             strncmp(existing, "sdmc:/kaihen/", 13) == 0;
        const char* slash = strrchr(existing, '/');
        if (visible && slash && slash[1] && ends_with_ci(existing, ".nro")) {
            snprintf(target, sizeof(target), "%.*s", (int)(slash - existing), existing);
            snprintf(write_asset, sizeof(write_asset), "%s", slash + 1);
            set_status("Updating %s in place", existing);
        } else {
            set_status("Updating %s", package->title);
        }
    }
    char planned_file[MAX_NRO_PATH];
    snprintf(planned_file, sizeof(planned_file), "%s/%s", target, write_asset);
    if (is_protected_path(planned_file)) {
        log_event("FAIL install %s: protected path %s", package->name, planned_file);
        set_status("%s is protected and was not changed.", package->title);
        install_redraw();
        return;
    }

    if (asset_size && !has_free_space(asset_size)) {
        log_event("FAIL install %s: not enough free space (%llu bytes)", package->name, asset_size);
        set_status("Not enough free SD space for %s.", package->title);
        install_redraw();
        return;
    }

    char cache[512];
    snprintf(cache, sizeof(cache), CACHE_DIR "/%s", asset_name[0] ? "release-asset" : "package.zip");
    set_status("Downloading %s ...", package->title);
    install_redraw();

    DownloadJob job;
    memset(&job, 0, sizeof(job));
    snprintf(job.url, sizeof(job.url), "%s", url);
    snprintf(job.cache, sizeof(job.cache), "%s", cache);
    job.expected_total = asset_size;
    job.size_limit = asset_size;
    job.title = package->title;
    const int download_result = run_download(&job, pad);
    if (download_result == -2 || job.cancel) {
        g_ignore_b = true;
        g_batch_stop = true;
        if (job.size_exceeded)
            set_status("Download exceeded the expected asset size.");
        else
            set_status("Download cancelled.");
        install_redraw();
        return;
    }
    if (download_result != 0) {
        log_status_failure("download", job.error[0] ? job.error : "network error");
        set_status("Download failed: %s", job.error[0] ? job.error : "network error");
        install_redraw();
        return;
    }
    char hash[65];
    snprintf(hash, sizeof(hash), "%s", job.hash);
    const char* expected_sha = choice && !package->member[0] ? choice->sha256
                               : package->archive_sha256[0] ? package->archive_sha256
                               : choice ? choice->sha256 : package->sha256;
    if (!g_settings.ignore_sha && expected_sha[0] &&
        strcasecmp(hash, expected_sha) != 0) {
        remove(cache);
        log_event("FAIL install %s: SHA-256 got %s expected %s", package->name, hash, expected_sha);
        set_status("SHA-256 mismatch.");
        install_redraw();
        return;
    }

    if (strcmp(target, "sdmc:/") == 0 && !asset_name[0]) {
        set_status("The SD card root target needs a release asset.");
        install_redraw();
        return;
    }
    // Allow sdmc:/switch to accept archives (for KaiHEN compatibility)
    // Only show error if no asset name provided
    if (strcmp(target, "sdmc:/switch") == 0 && !asset_name[0]) {
        set_status("The SD card switch target needs a release asset.");
        install_redraw();
        return;
    }

    draw_install_progress(g_ui, package->title, "Preparing install", 10);
    if (strcmp(target, "sdmc:/") != 0 && path_mkdirs(target) != 0) {
        // Distinguish between different error types
        if (errno == EACCES) {
            set_status("Permission denied: cannot create target directory on SD card.");
        } else if (errno == EROFS) {
            set_status("Read-only file system: SD card is locked or protected.");
        } else if (errno == ENOENT) {
            set_status("Target path not found: check the installation path.");
        } else if (errno == ENAMETOOLONG) {
            set_status("Path too long: the target path exceeds limits.");
        } else {
            set_status("Could not prepare the install target (error %d).", errno);
        }
        log_event("FAIL install %s: mkdir %s errno=%d", package->name, target, errno);
        install_redraw();
        return;
    }

    draw_install_progress(g_ui, package->title,
                          asset_name[0] && !archive_is_archive(asset_name)
                              ? "Writing application" : "Extracting files", 45);
    char installed_file[512] = "";
    ExtractCapture capture;
    memset(&capture, 0, sizeof(capture));
    if (asset_name[0]) {
        if (archive_is_archive(asset_name)) {
            capture_begin(&capture, package, target);
            if (archive_extract(cache, asset_name, target, package->strip_prefix,
                        package->member, filename, error, sizeof(error),
                        extraction_progress, &capture) != 0) {
                capture_cancel(&capture);
                log_status_failure("extract", error);
                set_status("Extract failed: %s", error);
                install_redraw();
                return;
            }
        } else {
            snprintf(installed_file, sizeof(installed_file),
                     target[strlen(target) - 1] == '/' ? "%s%s" : "%s/%s",
                     target, write_asset);
            {
                char tmp_file[600];
                snprintf(tmp_file, sizeof(tmp_file), "%s.tmp", installed_file);
                if (path_copy_file(cache, tmp_file) != 0) {
                    remove(tmp_file);
                    log_event("FAIL install %s: write %s", package->name, tmp_file);
                    set_status("Could not write the release asset.");
                    install_redraw();
                    return;
                }
                remove(installed_file);
                if (rename(tmp_file, installed_file) != 0) {
                    if (path_copy_file(cache, installed_file) != 0) {
                        remove(tmp_file);
                        set_status("Could not finalize install to %s.", target);
                        install_redraw();
                        return;
                    }
                    remove(tmp_file);
                }
            }
            capture_single(package, installed_file);
        }
    } else {
        capture_begin(&capture, package, target);
        if (archive_extract(cache, asset_name, target, package->strip_prefix,
                        package->member, filename, error,
                        sizeof(error), extraction_progress, &capture) != 0) {
            capture_cancel(&capture);
            set_status("Extract failed: %s", error);
            install_redraw();
            return;
        }
    }
    char installed_hash[65] = "";
    if (package->member[0] && filename[0]) {
        snprintf(installed_file, sizeof(installed_file), "%s/%s", target, filename);
        if (!file_sha256(installed_file, installed_hash) ||
            (!g_settings.ignore_sha && package->sha256[0] &&
             strcasecmp(installed_hash, package->sha256) != 0)) {
            capture_cancel(&capture);
            set_status("Archive member SHA-256 mismatch.");
            install_redraw();
            return;
        }
    }
    /* Full archive extract (no explicit member): locate the main NRO inside the
       canonical app folder so state/shortcut point to a real hbmenu-visible file. */
    if (!installed_file[0] && archive_is_archive(asset_name[0] ? asset_name : "package.zip")) {
        char preferred[512] = "";
        char fallback[512] = "";
        int count = 0;
        find_nro_in(target, package->name, preferred, sizeof(preferred),
                    fallback, sizeof(fallback), &count, 0);
        if (preferred[0])
            snprintf(installed_file, sizeof(installed_file), "%s", preferred);
        else if (count == 1 && fallback[0])
            snprintf(installed_file, sizeof(installed_file), "%s", fallback);
    }
    /* The destination hash must describe what is now on the SD card, not the
       downloaded archive; otherwise updates look applied while the old file stays. */
    if (installed_file[0] && !file_sha256(installed_file, installed_hash))
        installed_hash[0] = '\0';
    if (!install_complete(package, installed_file)) {
        capture_cancel(&capture);
        set_status("Install incomplete: expected file was not written.");
        install_redraw();
        return;
    }
    capture_finish(&capture);

    draw_install_progress(g_ui, package->title, "Finishing", 90);
    char old_version[64];
    char old_hash[65];
    char old_file[512];
    unsigned long long installed_at = 0;
    unsigned long long updated_at = 0;
    read_state(package, old_version, sizeof(old_version), old_hash, sizeof(old_hash),
               old_file, sizeof(old_file), &installed_at, &updated_at);
    char new_file[512];
    /* Attempt to create shortcut for hbMenu/KaiHEN visibility */
    bool shortcut_created = shortcut_target(package, installed_file, new_file, sizeof(new_file));
    if (!shortcut_created) {
        new_file[0] = '\0';
        set_status("Warning: Could not create hbMenu shortcut.");
    }
    /* Archive installs have no single output path: record the hash of the file the
       launcher will actually run, not the downloaded archive. */
    if (!installed_hash[0] && new_file[0])
        file_sha256(new_file, installed_hash);
    /* If state pointed at a different old location, remove that stale file so
       hbmenu/store don't show/update two copies. */
    if (old_file[0] && installed_file[0] && strcasecmp(old_file, installed_file) != 0 &&
        !is_protected_path(old_file)) {
        remove(old_file);
        prune_empty_parents(old_file);
    }
    preserve_hbmenu_star(old_file, new_file[0] ? new_file : installed_file);
    /* If installed as iz2s/kaihen module, also keep an hbMenu-visible copy in /switch. */
    if (installed_file[0] && ends_with_ci(installed_file, ".nro") &&
        (strncmp(installed_file, "sdmc:/iz2s/", 11) == 0 || strncmp(installed_file, "sdmc:/kaihen/", 13) == 0)) {
        char safe[96];
        sanitize_name_component(package->name[0] ? package->name : "app", safe, sizeof(safe));
        const char* base = strrchr(installed_file, '/'); base = base ? base + 1 : installed_file;
        char hb_dir[256]; char hb_path[MAX_NRO_PATH];
        snprintf(hb_dir, sizeof(hb_dir), "sdmc:/switch/%s", safe);
        path_mkdirs(hb_dir);
        snprintf(hb_path, sizeof(hb_path), "%s/%s", hb_dir, base);
        if (strcasecmp(hb_path, installed_file) != 0) {
            remove(hb_path);
            if (path_copy_file(installed_file, hb_path) == 0)
                capture_single(package, hb_path);
        }
    }
    const unsigned long long now = (unsigned long long)time(NULL);
    if (!installed_at)
        installed_at = now;
    updated_at = now;
    /* Always persist the actual installed file path; this is what update/delete use. */
    const char* state_file = installed_file[0] ? installed_file : (new_file[0] ? new_file : "");
    write_state(package, installed_hash[0] ? installed_hash : hash,
                state_file, installed_at, updated_at);
    invalidate_visible();
    /* Update shortcut and verify success */
    if (!update_shortcut(package, state_file)) {
        set_status("Warning: Update shortcut failed - app may not appear in menu.");
    }
    /* Show final status; the install itself succeeded even if the menu shortcut did not. */
    if (strcmp(package->version, "latest") == 0 ||
        strcmp(package->version, "test") == 0 ||
        strcmp(package->version, "unknown") == 0)
        set_status("Installed %s", package->title);
    else
        set_status("Installed %s %s", package->title, package->version);
    log_event("OK install %s v%s -> %s sha=%s", package->name, package->version,
              state_file[0] ? state_file : "(no file)",
              installed_hash[0] ? installed_hash : hash);
    remove(cache); /* Do not leave the downloaded asset on the SD card. */
    install_redraw();
}

static void prune_empty_parents(char* path) {
    char* slash = strrchr(path, '/');
    while (slash) {
        *slash = '\0';
        if (strcmp(path, "sdmc:") == 0 || strcmp(path, "sdmc:/") == 0 ||
            strcmp(path, "sdmc:/switch") == 0 || strcmp(path, "sdmc:/allnrostore") == 0 || strcmp(path, "sdmc:/sw2store") == 0)
            break;
        if (rmdir(path) != 0)
            break;
        slash = strrchr(path, '/');
    }
}

static bool is_safe_app_dir(const char* path) {
    if (!path || strncmp(path, "sdmc:/switch/", 13) != 0)
        return false;
    if (strstr(path, ".."))
        return false;
    /* must be a direct child folder: sdmc:/switch/<name> */
    const char* rest = path + 13;
    if (!*rest)
        return false;
    if (strchr(rest, '/'))
        return false;
    if (strcasecmp(path, "sdmc:/switch") == 0)
        return false;
    return true;
}

static int remove_tree_recursive(const char* path) {
    DIR* dir = opendir(path);
    if (!dir) {
        return remove(path);
    }
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        char child[1024];
        const int written = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
        if (written <= 0 || (size_t)written >= sizeof(child))
            continue;
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            remove_tree_recursive(child);
        } else {
            if (!is_protected_path(child))
                remove(child);
        }
    }
    closedir(dir);
    return rmdir(path);
}

static int remove_file_list(const HbPackage* package) {
    char list_path[512];
    snprintf(list_path, sizeof(list_path), INSTALLED_DIR "/%s.files", package->name);
    FILE* list = fopen(list_path, "rb");
    if (!list)
        return 0;

    char line[1024];
    int total = 0;
    while (fgets(line, sizeof(line), list)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "sdmc:/", 6) == 0 && !strstr(line, "..") &&
            strcmp(line, "sdmc:/") != 0 && !is_protected_path(line))
            total++;
    }
    rewind(list);
    draw_uninstall_progress(g_ui, package->title, 0, total, NULL);
    int done = 0;
    int stride = total / 50;
    if (stride < 1)
        stride = 1;
    while (fgets(line, sizeof(line), list)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "sdmc:/", 6) != 0 || strstr(line, "..") ||
            strcmp(line, "sdmc:/") == 0 || is_protected_path(line))
            continue;
        char path[1024];
        snprintf(path, sizeof(path), "%s", line);
        if (remove(path) != 0 && errno != ENOENT) {
            fclose(list);
            return -1;
        }
        prune_empty_parents(path);
        done++;
        if (done == total || done % stride == 0)
            draw_uninstall_progress(g_ui, package->title, done, total, line);
    }
    fclose(list);
    remove(list_path);
    return 1;
}

static void remove_package(const HbPackage* package) {
    if(g_transfer_server||mtp_server_running()||catalog_sync_active()) {set_status("Wait for catalog sync; stop USB/Wi-Fi before removing applications.");draw_shop(g_ui);return;}
    if (package->local_only || package->protected_entry) {
        set_status("%s is protected and was kept.", package->title);
        draw_shop(g_ui);
        return;
    }
    char installed_version[64];
    char installed_hash[65];
    char installed_file[512];
    const bool has_state = read_state(package, installed_version, sizeof(installed_version),
                                      installed_hash, sizeof(installed_hash),
                                      installed_file, sizeof(installed_file),
                                      NULL, NULL);
    const char* plugin = catalog_plugin_path(package);
    if (plugin) {
        if (g_transfer_server || mtp_server_running() || catalog_sync_active()) {set_status("Wait for catalog sync; stop transfer services before removing plugins.");draw_shop(g_ui);return;}
        if (remove(plugin)!=0 && errno!=ENOENT) {set_status("Could not remove plugin.");draw_shop(g_ui);return;}
        char state[512];if(state_path(package,state,sizeof state)==0) remove(state);
        invalidate_visible();set_status("Plugin NSO removed; settings retained. Restart kaiHEN to unload.");draw_shop(g_ui);return;
    }
    const int list_result = remove_file_list(package);
    if (list_result < 0) {
        set_status("Could not remove %s; close it and retry.", package->title);
        draw_shop(g_ui);
        return;
    }
    bool removed_any = (list_result > 0);
    if (list_result == 0) {
        /* No file list: show progress and remove known file / canonical app dir. */
        draw_uninstall_progress(g_ui, package->title, 0, 1, NULL);
        char target[MAX_NRO_PATH] = "";
        if (has_state && installed_file[0] && access(installed_file, F_OK) == 0) {
            snprintf(target, sizeof(target), "%s", installed_file);
        } else {
            char canonical[MAX_NRO_PATH] = "";
            package_canonical_nro(package, canonical, sizeof(canonical));
            if (canonical[0] && access(canonical, F_OK) == 0) {
                snprintf(target, sizeof(target), "%s", canonical);
            } else {
                char found[MAX_NRO_PATH];
                if (find_installed_nro(package, found, sizeof(found))) {
                    snprintf(target, sizeof(target), "%s", found);
                } else if (package->marker[0] && access(package->marker, F_OK) == 0) {
                    snprintf(target, sizeof(target), "%s", package->marker);
                }
            }
        }
        if (target[0]) {
            if (is_protected_path(target)) {
                set_status("%s is protected and was kept.", package->title);
                draw_shop(g_ui);
                return;
            }
            if (remove(target) != 0 && errno != ENOENT) {
                set_status("Could not remove %s.", package->title);
                draw_shop(g_ui);
                return;
            }
            removed_any = true;
            prune_empty_parents(target);
        }
        /* Bounded fallback: remove the canonical per-app dir only when we have no
           file list (legacy/broken installs). This avoids a slow full-tree walk
           after a normal file-list uninstall. */
        char canonical[MAX_NRO_PATH] = "";
        package_canonical_nro(package, canonical, sizeof(canonical));
        if (canonical[0]) {
            char app_dir[512];
            snprintf(app_dir, sizeof(app_dir), "%s", canonical);
            char* slash = strrchr(app_dir, '/');
            if (slash) {
                *slash = '\0';
                if (is_safe_app_dir(app_dir)) {
                    draw_uninstall_progress(g_ui, package->title, 0, 1, app_dir);
                    remove_tree_recursive(app_dir);
                    removed_any = true;
                }
            }
        }
        draw_uninstall_progress(g_ui, package->title, 1, 1, package->title);
    }
    /* Remove hbMenu mirror for iz2s/kaihen module installs. */
    {
        char canonical[MAX_NRO_PATH] = "";
        package_canonical_nro(package, canonical, sizeof(canonical));
        const char* module_file = canonical[0] ? canonical : (installed_file[0] ? installed_file : NULL);
        if (module_file && ends_with_ci(module_file, ".nro") &&
            (strncmp(module_file, "sdmc:/iz2s/", 11) == 0 || strncmp(module_file, "sdmc:/kaihen/", 13) == 0)) {
            char safe[96]; sanitize_name_component(package->name[0] ? package->name : "app", safe, sizeof(safe));
            const char* base = strrchr(module_file, '/'); base = base ? base + 1 : module_file;
            char hb_path[MAX_NRO_PATH]; snprintf(hb_path, sizeof(hb_path), "sdmc:/switch/%s/%s", safe, base);
            if (!is_protected_path(hb_path)) { remove(hb_path); char tmp[512]; snprintf(tmp,sizeof(tmp),"%s",hb_path); prune_empty_parents(tmp); }
        }
    }
    char path[512];
    if (state_path(package, path, sizeof(path)) == 0)
        remove(path);
    invalidate_visible();
    shortcuts_remove(SHORTCUTS_PATH, package->name);
    clamp_selection();
    if (removed_any)
        set_status("Removed %s.", package->title);
    else
        set_status("No file to remove for %s.", package->title);
    log_event("%s delete %s", removed_any ? "OK" : "FAIL", package->name);
    draw_shop(g_ui);
}

typedef struct {
    HbPackage* package;
    char cache[512];
    char hash[65];
    char asset_name[128];
    char target[512];
    char write_asset[128];
    char output_name[256];
    char installed_hash[65];
    char error[128];
    bool ok;
} PreparedPackage;

static bool batch_prepare(PreparedPackage* prepared, HbPackage* package, int index) {
    memset(prepared, 0, sizeof(*prepared));
    prepared->package = package;
    if (package->local_only || package->protected_entry) {
        snprintf(prepared->error, sizeof(prepared->error), "local/protected");
        return false;
    }
    char url[1024] = "";
    char error[128] = {0};
    unsigned long long asset_size = 0;
    if (package->download_url[0]) {
        snprintf(url, sizeof(url), "%s", package->download_url);
        snprintf(prepared->asset_name, sizeof(prepared->asset_name), "%s", package->asset);
        if (package->size_known)
            asset_size = package->size;
    } else if (package->release[0] || is_plain_github_repo(package->url)) {
        if (release_latest_asset(package->url, package->asset, CACHE_DIR "/release.json",
                                 url, sizeof(url), prepared->asset_name,
                                 sizeof(prepared->asset_name), &asset_size,
                                 NULL, 0, error, sizeof(error)) != 0) {
            snprintf(prepared->error, sizeof(prepared->error), "%s", error);
            return false;
        }
    } else if (package->asset[0]) {
        snprintf(url, sizeof(url), "%s", package->url);
        snprintf(prepared->asset_name, sizeof(prepared->asset_name), "%s", package->asset);
    } else if (http_github_archive_url(package->url, package->branch, url, sizeof(url)) != 0) {
        snprintf(prepared->error, sizeof(prepared->error), "cannot resolve URL");
        return false;
    } else {
        snprintf(prepared->asset_name, sizeof(prepared->asset_name), "package.zip");
    }

    char filename[256];
    package_install_location(package, prepared->target, sizeof(prepared->target),
                             filename, sizeof(filename));
    if (!filename[0] || !ends_with_ci(filename, ".nro")) {
        snprintf(prepared->target, sizeof(prepared->target), "%s", package->target);
        filename[0] = '\0';
    }
    snprintf(prepared->output_name, sizeof(prepared->output_name), "%s",
             package->member[0] ? filename : "");
    snprintf(prepared->write_asset, sizeof(prepared->write_asset), "%s",
             filename[0] ? filename : prepared->asset_name);
    /* Update the exact file the launcher runs, even when the release asset is
     * versioned (app-v1.2.nro). Otherwise a second file appears and the old one
     * keeps being launched. */
    char prev_ver[64], prev_hash[65], prev_file[512];
    if (read_state(package, prev_ver, sizeof(prev_ver), prev_hash, sizeof(prev_hash),
                   prev_file, sizeof(prev_file), NULL, NULL) &&
        prev_file[0] && access(prev_file, F_OK) == 0 && !is_protected_path(prev_file) &&
        (strncmp(prev_file, "sdmc:/switch/", 13) == 0 ||
         strncmp(prev_file, "sdmc:/iz2s/", 11) == 0 ||
         strncmp(prev_file, "sdmc:/kaihen/", 13) == 0) &&
        ends_with_ci(prev_file, ".nro")) {
        const char* slash = strrchr(prev_file, '/');
        if (slash && slash[1]) {
            snprintf(prepared->target, sizeof(prepared->target), "%.*s",
                     (int)(slash - prev_file), prev_file);
            snprintf(prepared->write_asset, sizeof(prepared->write_asset), "%s", slash + 1);
        }
    }
    /* Keep canonical destination; do not redirect to a fuzzy-matched NRO. */
    char planned_file[MAX_NRO_PATH];
    snprintf(planned_file, sizeof(planned_file), "%s/%s", prepared->target,
             prepared->write_asset);
    if (is_protected_path(planned_file)) {
        snprintf(prepared->error, sizeof(prepared->error), "protected path");
        return false;
    }

    snprintf(prepared->cache, sizeof(prepared->cache), CACHE_DIR "/batch-%d", index);
    DownloadJob job;
    memset(&job, 0, sizeof(job));
    snprintf(job.url, sizeof(job.url), "%s", url);
    snprintf(job.cache, sizeof(job.cache), "%s", prepared->cache);
    job.expected_total = asset_size;
    job.size_limit = asset_size;
    job.title = package->title;
    const int result = run_download(&job, g_pad);
    if (result == -2 || job.cancel) {
        g_batch_stop = true;
        g_ignore_b = true;
        snprintf(prepared->error, sizeof(prepared->error), "cancelled");
        return false;
    }
    if (result != 0) {
        snprintf(prepared->error, sizeof(prepared->error), "%.127s",
                 job.error[0] ? job.error : "download failed");
        return false;
    }
    snprintf(prepared->hash, sizeof(prepared->hash), "%s", job.hash);
    const char* expected_sha = package->archive_sha256[0] ? package->archive_sha256
                                                          : package->sha256;
    if ((!g_settings.ignore_sha || catalog_plugin_path(package)) && expected_sha[0] &&
        strcasecmp(prepared->hash, expected_sha) != 0) {
        snprintf(prepared->error, sizeof(prepared->error), "SHA-256 mismatch");
        remove(prepared->cache);
        return false;
    }
    prepared->ok = true;
    return true;
}

static bool batch_install(const PreparedPackage* prepared) {
    HbPackage* package = prepared->package;
    if (catalog_plugin_path(package)) return plugin_install_from_cache(package,prepared->cache);
    if (strcmp(prepared->target, "sdmc:/") == 0 && !prepared->asset_name[0]) {
        set_status("The SD card root target needs a release asset.");
        return false;
    }
    if (strcmp(prepared->target, "sdmc:/switch") == 0 && !prepared->asset_name[0]) {
        set_status("The SD card switch target needs a release asset.");
        return false;
    }
    draw_install_progress(g_ui, package->title, "Preparing install", 10);
    if (strcmp(prepared->target, "sdmc:/") != 0 && path_mkdirs(prepared->target) != 0) {
        set_status("Could not prepare %s.", package->title);
        return false;
    }
    draw_install_progress(g_ui, package->title,
                          prepared->asset_name[0] &&
                                  !archive_is_archive(prepared->asset_name)
                              ? "Writing application" : "Extracting files", 45);
    char installed_file[512] = "";
    char error[256] = {0};
    ExtractCapture capture;
    memset(&capture, 0, sizeof(capture));
    if (prepared->asset_name[0]) {
        if (archive_is_archive(prepared->asset_name)) {
            capture_begin(&capture, package, prepared->target);
            if (archive_extract(prepared->cache, prepared->asset_name, prepared->target,
                        package->strip_prefix, package->member, prepared->output_name,
                        error, sizeof(error), extraction_progress, &capture) != 0) {
                capture_cancel(&capture);
                set_status("Extract failed: %s", error);
                return false;
            }
        } else {
            snprintf(installed_file, sizeof(installed_file),
                     prepared->target[strlen(prepared->target) - 1] == '/' ? "%.255s%.127s"
                                                                        : "%.255s/%.127s",
                     prepared->target, prepared->write_asset);
            {
                char tmp_file[600];
                snprintf(tmp_file, sizeof(tmp_file), "%s.tmp", installed_file);
                if (path_copy_file(prepared->cache, tmp_file) != 0) {
                    remove(tmp_file);
                    set_status("Could not write %s.", package->title);
                    return false;
                }
                remove(installed_file);
                if (rename(tmp_file, installed_file) != 0) {
                    if (path_copy_file(prepared->cache, installed_file) != 0) {
                        remove(tmp_file);
                        set_status("Could not finalize install of %s.", package->title);
                        return false;
                    }
                    remove(tmp_file);
                }
            }
            capture_single(package, installed_file);
        }
    } else {
        capture_begin(&capture, package, prepared->target);
        if (archive_extract(prepared->cache, prepared->asset_name, prepared->target,
                        package->strip_prefix, package->member, prepared->output_name,
                        error, sizeof(error), extraction_progress, &capture) != 0) {
            capture_cancel(&capture);
            set_status("Extract failed: %s", error);
            return false;
        }
    }
    char installed_hash[65] = "";
    if (package->member[0] && prepared->output_name[0]) {
        snprintf(installed_file, sizeof(installed_file), "%s/%s", prepared->target,
                 prepared->output_name);
        if (!file_sha256(installed_file, installed_hash) ||
            (!g_settings.ignore_sha && package->sha256[0] &&
             strcasecmp(installed_hash, package->sha256) != 0)) {
            capture_cancel(&capture);
            set_status("Archive member SHA-256 mismatch.");
            return false;
        }
    }
    if (!installed_file[0] && archive_is_archive(prepared->asset_name[0] ? prepared->asset_name : "package.zip")) {
        char preferred[512] = "";
        char fallback[512] = "";
        int count = 0;
        find_nro_in(prepared->target, package->name, preferred, sizeof(preferred),
                    fallback, sizeof(fallback), &count, 0);
        if (preferred[0])
            snprintf(installed_file, sizeof(installed_file), "%s", preferred);
        else if (count == 1 && fallback[0])
            snprintf(installed_file, sizeof(installed_file), "%s", fallback);
    }
    /* Same post-write verification as the single-package path. */
    if (installed_file[0] && !file_sha256(installed_file, installed_hash))
        installed_hash[0] = '\0';
    if (!install_complete(package, installed_file)) {
        capture_cancel(&capture);
        set_status("Install incomplete: expected file was not written.");
        return false;
    }
    capture_finish(&capture);
    draw_install_progress(g_ui, package->title, "Finishing", 90);
    char old_version[64];
    char old_hash[65];
    char old_file[512];
    unsigned long long installed_at = 0;
    unsigned long long updated_at = 0;
    read_state(package, old_version, sizeof(old_version), old_hash, sizeof(old_hash),
               old_file, sizeof(old_file), &installed_at, &updated_at);
    char new_file[512];
    if (!shortcut_target(package, installed_file, new_file, sizeof(new_file)))
        new_file[0] = '\0';
    /* Same rule as the single-package path: the state hash must describe the file
       on the SD card, not the archive that carried it. */
    if (!installed_hash[0] && new_file[0])
        file_sha256(new_file, installed_hash);
    if (old_file[0] && installed_file[0] && strcasecmp(old_file, installed_file) != 0 &&
        !is_protected_path(old_file)) {
        remove(old_file);
        prune_empty_parents(old_file);
    }
    preserve_hbmenu_star(old_file, new_file[0] ? new_file : installed_file);
    if (installed_file[0] && ends_with_ci(installed_file, ".nro") &&
        (strncmp(installed_file, "sdmc:/iz2s/", 11) == 0 || strncmp(installed_file, "sdmc:/kaihen/", 13) == 0)) {
        char safe[96];
        sanitize_name_component(package->name[0] ? package->name : "app", safe, sizeof(safe));
        const char* base = strrchr(installed_file, '/'); base = base ? base + 1 : installed_file;
        char hb_dir[256]; char hb_path[MAX_NRO_PATH];
        snprintf(hb_dir, sizeof(hb_dir), "sdmc:/switch/%s", safe);
        path_mkdirs(hb_dir);
        snprintf(hb_path, sizeof(hb_path), "%s/%s", hb_dir, base);
        if (strcasecmp(hb_path, installed_file) != 0) {
            remove(hb_path);
            if (path_copy_file(installed_file, hb_path) == 0)
                capture_single(package, hb_path);
        }
    }
    const unsigned long long now = (unsigned long long)time(NULL);
    if (!installed_at)
        installed_at = now;
    const char* state_file = installed_file[0] ? installed_file : (new_file[0] ? new_file : "");
    write_state(package, installed_hash[0] ? installed_hash : prepared->hash,
                state_file, installed_at, now);
    invalidate_visible();
    update_shortcut(package, state_file);
    log_event("OK batch-install %s v%s -> %s", package->name, package->version,
              state_file[0] ? state_file : "(no file)");
    return true;
}


static int mark_all_updates(void) {
    if(g_marked_count||!g_queue_ready)return -1;
    Favorites* list=calloc(1,sizeof *list);
    if(!list)return -1;
    for(int i=0;i<g_manifest.count;i++) {
        HbPackage* package=&g_manifest.items[i];
        if(package->local_only||package->protected_entry||!package_has_update(package))continue;
        if(list->count==FAVORITES_MAX) {free(list);return -1;}
        snprintf(list->names[list->count++],FAVORITES_NAME,"%s",package->name);
    }
    if(ensure_marked_capacity(FAVORITES_MAX+1)!=0||!favorites_save(list,QUEUE_PATH)){free(list);return -1;}
    g_queue_saved=*list;free(list);queue_mirror();return g_marked_count;
}

static int available_update_count(void) {
    int count = 0;
    for (int i = 0; i < g_manifest.count; i++) {
        const HbPackage* package = &g_manifest.items[i];
        if (package->local_only || package->protected_entry)
            continue;
        if (package_has_update(package))
            count++;
    }
    return count;
}
static HbPackage* queue_package(const char* name) {
    for(int i=0;i<g_manifest.count;i++) if(!strcmp(g_manifest.items[i].name,name)) return &g_manifest.items[i];
    return NULL;
}
static void install_selected_or_current(HbPackage* current, PadState* pad) {
    (void)pad;
    if(g_transfer_server||mtp_server_running()||catalog_sync_active()) {set_status("Wait for catalog sync; stop USB/Wi-Fi transfers before installing.");draw_shop(g_ui);return;}
    if (!g_marked_count) {
        if(current) install_package(current,g_pad,NULL);
        return;
    }
    const int total=g_marked_count;
    PreparedPackage* prepared=calloc((size_t)total,sizeof *prepared);
    if(!prepared){set_status("Out of memory preparing queue.");return;}
    g_batch_active=true;g_batch_stop=false;g_batch_total=total;g_batch_completed=0;
    for(int i=0;i<total&&!g_batch_stop;i++) {
        HbPackage* p=queue_package(g_marked[i]);
        g_batch_index=i+1;
        if(!p) continue;
        if(!batch_prepare(&prepared[i],p,i+1)) {
            prepared[i].ok=false;
            log_event("FAIL queue-prepare %s: %s",p->name,prepared[i].error);
        }
    }
    int success=0,failed=0;
    for(int i=0;i<total&&!g_batch_stop;i++) {
        g_batch_index=i+1;g_batch_completed=i;
        if(prepared[i].ok&&batch_install(&prepared[i])) {
            success++;
            if(is_marked(prepared[i].package)) toggle_mark(prepared[i].package);
        } else {
            failed++;
            if(prepared[i].package)log_event("FAIL queue-install %s",prepared[i].package->name);
        }
        g_batch_completed=i+1;
    }
    for(int i=0;i<total;i++)if(prepared[i].cache[0])remove(prepared[i].cache);
    bool stopped=g_batch_stop;
    g_batch_active=false;g_batch_stop=false;g_batch_index=0;g_batch_total=0;g_batch_completed=0;
    free(prepared);invalidate_visible();clamp_selection();
    set_status("Queue: %d installed, %d failed, %d retained%s.",success,failed,g_marked_count,stopped?" (cancelled)":"");
    draw_shop(g_ui);
}

static void update_all_apps(PadState* pad) {
    const int count = mark_all_updates();
    if (count < 0) {set_status("Existing queue or unavailable storage; run or clear the queue first.");draw_shop(g_ui);return;}
    if (count == 0) {
        set_status("No updates available.");
        draw_shop(g_ui);
        return;
    }
    log_event("UPDATE-ALL start packages=%d", count);
    set_status("Updating %d app%s...", count, count == 1 ? "" : "s");
    draw_shop(g_ui);
    HbPackage* current = visible_package(g_selected);
    install_selected_or_current(current ? current : &g_manifest.items[0], pad);
}

static void plugin_toggle_boot(const HbPackage* package) {
    const char* target=catalog_plugin_path(package);
    if(!target||access(target,F_OK)!=0) {set_status("Install a curated plugin first.");return;}
    if(g_transfer_server||mtp_server_running()||catalog_sync_active()) {set_status("Wait for catalog sync; stop transfer services first.");return;}
    char dir[384],flag[512];const char* slash=strrchr(target,'/');
    snprintf(dir,sizeof dir,"%.*s/flags",(int)(slash-target),target);
    snprintf(flag,sizeof flag,"%s/manual.flag",dir);
    if(access(flag,F_OK)==0) {
        char answer[32]="";
        if(!prompt_text("Enable network plugin at boot?","Type ENABLE. Use only a trusted LAN.","",answer,sizeof answer)||strcmp(answer,"ENABLE")) {set_status("Boot setting unchanged.");return;}
        if(remove(flag)!=0) {set_status("Cannot remove manual flag.");return;}
        set_status("Plugin enabled for next kaiHEN start. No service started here.");
    } else {
        if(path_mkdirs(dir)!=0) {set_status("Cannot create flags folder.");return;}
        FILE* f=fopen(flag,"wb");if(!f) {set_status("Cannot create manual flag.");return;}
        if(fclose(f)!=0) {set_status("Cannot close manual flag.");return;}
        set_status("Plugin disabled for next kaiHEN start; restart to unload.");
    }
}

static void draw_context(Ui* ui) {
    if (!ui)
        return;
    if (g_sort_picker) {
        ui_begin(ui);
        ui_clear(ui, COLOR_BACKGROUND);
        draw_shop_content(ui);
        ui_rect(ui, 0, 0, UI_WIDTH, UI_HEIGHT, RGBA8(0, 0, 0, 170));
        touch_add(0, 0, UI_WIDTH, UI_HEIGHT, TCH_CONTEXT_CLOSE, 0);
        const int panel_w = 480;
        const int panel_h = 540;
        const int panel_x = (UI_WIDTH - panel_w) / 2;
        const int panel_y = (UI_HEIGHT - panel_h) / 2;
        ui_rect(ui, panel_x, panel_y, panel_w, panel_h, COLOR_PANEL);
        ui_rect(ui, panel_x, panel_y, panel_w, 3, COLOR_ACCENT);
        const int title_width = ui_text_width(ui, "Sort order", 22);
        ui_text(ui, panel_x + (panel_w - title_width) / 2, panel_y + 22,
                "Sort order", 22, COLOR_TEXT);
        const int applied = sort_option_index();
        for (int i = 0; i < 10; i++) {
            const int y = panel_y + 72 + i * 40;
            if (i == g_sort_picker_selected)
                ui_rect(ui, panel_x + 12, y - 6, panel_w - 24, 34, COLOR_CARD_HOVER);
            const char* label = sort_option_label(i);
            const int option_width = ui_text_width(ui, label, 17);
            const int color = i == g_sort_picker_selected ? COLOR_TEXT
                            : i == applied ? COLOR_ACCENT : COLOR_MUTED;
            ui_text(ui, panel_x + (panel_w - option_width) / 2, y + 2, label, 17, color);
            touch_add(panel_x + 12, y - 6, panel_w - 24, 34, TCH_CONTEXT, i);
        }
        const char* footer = "A select   B back";
        const int footer_width = ui_text_width(ui, footer, 12);
        ui_text(ui, panel_x + (panel_w - footer_width) / 2, panel_y + panel_h - 24,
                footer, 12, COLOR_MUTED);
        touch_add(panel_x + 12, panel_y + panel_h - 32, panel_w - 24, 28,
                  TCH_CONTEXT_CLOSE, 0);
        ui_end(ui);
        return;
    }
    char sort_option[64];
    char category_option[64];
    snprintf(sort_option, sizeof(sort_option), "Sort order: %s", sort_name());
    snprintf(category_option, sizeof(category_option), "Category: %s",
             kCategoryNames[g_category]);
    const char* options[] = {
        "Install / Update", "Remove", "Sync GitHub catalog", sort_option,
        category_option,
        visible_package(g_selected) && favorites_has(&g_favorites, visible_package(g_selected)->name) ? "Remove from favorites" : "Add to favorites",
        "Plugin boot setting"
    };
    ui_begin(ui);
    ui_clear(ui, COLOR_BACKGROUND);
    draw_shop_content(ui);
    ui_rect(ui, 0, 0, UI_WIDTH, UI_HEIGHT, RGBA8(0, 0, 0, 170));
    touch_add(0, 0, UI_WIDTH, UI_HEIGHT, TCH_CONTEXT_CLOSE, 0);

    const int panel_w = 480;
    const int panel_h = 468;
    const int panel_x = (UI_WIDTH - panel_w) / 2;
    const int panel_y = (UI_HEIGHT - panel_h) / 2;
    ui_rect(ui, panel_x, panel_y, panel_w, panel_h, COLOR_PANEL);
    ui_rect(ui, panel_x, panel_y, panel_w, 3, COLOR_ACCENT);
    const int title_width = ui_text_width(ui, "Actions", 22);
    ui_text(ui, panel_x + (panel_w - title_width) / 2, panel_y + 22,
            "Actions", 22, COLOR_TEXT);
    for (int i = 0; i < (catalog_plugin_path(visible_package(g_selected)) ? 7 : 6); i++) {
        const int y = panel_y + 72 + i * 48;
        if (i == g_context_selected)
            ui_rect(ui, panel_x + 12, y - 8, panel_w - 24, 40, COLOR_CARD_HOVER);
        const int option_width = ui_text_width(ui, options[i], 17);
        ui_text(ui, panel_x + (panel_w - option_width) / 2, y + 4, options[i], 17,
                i == g_context_selected ? COLOR_TEXT : COLOR_MUTED);
        touch_add(panel_x + 12, y - 8, panel_w - 24, 40, TCH_CONTEXT, i);
    }
    const char* footer = "A select   B close";
    const int footer_width = ui_text_width(ui, footer, 12);
    ui_text(ui, panel_x + (panel_w - footer_width) / 2, panel_y + panel_h - 24,
            footer, 12, COLOR_MUTED);
    touch_add(panel_x + 12, panel_y + panel_h - 32, panel_w - 24, 28,
              TCH_CONTEXT_CLOSE, 0);
    ui_end(ui);
}

static void context_action(void) {
    HbPackage* package = visible_package(g_selected);
    if (!package)
        return;
    switch (g_context_selected) {
        case 0:
            g_context_menu = false;
            install_selected_or_current(package, g_pad);
            return;
        case 1:
            g_context_menu = false;
            request_delete_package(package);
            return;
        case 2:
            g_context_menu = false;
            catalog_sync_request();
            set_status("Background catalog sync started.");
            draw_shop(g_ui);
            return;
        case 3:
            g_sort_picker = true;
            g_sort_picker_selected = sort_option_index();
            draw_context(g_ui);
            return;
        case 4:
            g_context_menu = false;
            cycle_category(1);
            set_status("Category: %s", kCategoryNames[g_category]);
            draw_shop(g_ui);
            return;
        case 5:
            g_context_menu = false;
            if (g_favorites_ready && favorites_toggle(&g_favorites, FAVORITES_PATH, package->name)) {
                set_status(favorites_has(&g_favorites, package->name) ? "Added to favorites." : "Removed from favorites.");
                invalidate_visible();
                clamp_selection();
            } else set_status("Favorites not saved. Check SD storage.");
            draw_shop(g_ui);
            return;
        case 6:
            g_context_menu=false;plugin_toggle_boot(package);draw_shop(g_ui);return;
        default:
            return;
    }
}

static void sort_picker_apply(void) {
    int index = g_sort_picker_selected;
    if (index < 0)
        index = 0;
    if (index > 9)
        index = 9;
    g_sort = index / 2;
    g_sort_reverse = (index % 2) != 0;
    g_sort_picker = false;
    g_context_menu = false;
    invalidate_visible();
    g_selected = 0;
    g_scroll_page = 0;
    clamp_selection();
    save_nav_state_now();
    set_status("Sort order: %s", sort_name());
    draw_shop(g_ui);
}

static bool append_package(HbPackage package) {
    if (g_manifest.count >= HB_PACKAGES_SANITY_MAX) {
        snprintf(g_manifest_error, sizeof(g_manifest_error),
                 "catalogue exceeds %d packages", HB_PACKAGES_SANITY_MAX);
        return false;
    }
    for (int existing = 0; existing < g_manifest.count; existing++) {
        if (packages_are_duplicates(&g_manifest.items[existing], &package))
            return true;
    }
    if (!package.target_explicit) {
        const size_t path_length = strlen(g_settings.default_install_path);
        const size_t name_length = strlen(package.name);
        if (path_length + 1 + name_length + 1 <= sizeof(package.target)) {
            memcpy(package.target, g_settings.default_install_path, path_length);
            package.target[path_length] = '/';
            memcpy(package.target + path_length + 1, package.name,
                   name_length + 1);
        } else {
            snprintf(package.target, sizeof(package.target),
                     "sdmc:/switch/%.63s", package.name);
        }
    }
    if (strcmp(package.author, "Unknown") == 0) {
        char owner[128];
        char repo[128];
        if (github_repo_parts(package.url, owner, sizeof(owner),
                              repo, sizeof(repo)) == 0)
            snprintf(package.author, sizeof(package.author), "%.63s", owner);
    }
    if (hb_list_push(&g_manifest, &package) != 0) {
        snprintf(g_manifest_error, sizeof(g_manifest_error),
                 "out of memory adding %s", package.name);
        return false;
    }
    return true;
}

static void append_catalog(const HbManifest* source) {
    for (int i = 0; i < source->count; i++)
        append_package(source->items[i]);
}


static void repo_cache_path(const char* url, char* out, size_t out_size) {
    u32 hash = 2166136261u;
    for (const unsigned char* p = (const unsigned char*)url; *p; p++) {
        hash ^= *p;
        hash *= 16777619u;
    }
    snprintf(out, out_size, REPO_CACHE_DIR "/%08x.json", hash);
}

static int validate_cache_file(const char* path, char* err, size_t err_size) {
    HbPackageList list = {0};
    CatalogStats stats;
    const int catalog_result = catalog_load(path, &list, &stats, err, err_size);
    hb_list_free(&list);
    if (catalog_result == 0)
        return 0;
    if (catalog_result == -1)
        return -1;

    HbManifest* manifest = malloc(sizeof(*manifest));
    if (!manifest)
        return -1;
    const int result = manifest_load(path, manifest, err, err_size);
    free(manifest);
    return result == 0 ? 0 : -1;
}

static int fill_cache(const char* url, const char* cache, bool fetch,
                      char* err, size_t err_size, bool* corrupt) {
    char validation_error[256] = "";
    char rollback[720];
    snprintf(rollback, sizeof rollback, "%s.previous", cache);
    if (access(cache, F_OK) != 0 && access(rollback, F_OK) == 0 &&
        validate_cache_file(rollback, validation_error, sizeof(validation_error)) == 0)
        (void)rename(rollback, cache);
    const bool cache_exists = access(cache, F_OK) == 0;
    const bool have_old = cache_exists &&
                          validate_cache_file(cache, validation_error,
                                              sizeof(validation_error)) == 0;
    if (cache_exists && !have_old) {
        remove(cache);
        if (corrupt)
            *corrupt = true;
        if (!fetch)
            snprintf(err, err_size, "catalog cache was corrupt");
    }
    if (!fetch && have_old)
        return 0;
    if (!g_network_ready)
        return have_old ? 0 : -1;

    char temporary[700];
    if (snprintf(temporary, sizeof(temporary), "%s.new", cache) >= 640) {
        snprintf(err, err_size, "catalog cache path too long");
        return have_old ? 0 : -1;
    }
    char hash[65];
    int downloaded = -1;
    for (int attempt = 0; attempt < (fetch ? 3 : 1); ++attempt) {
        downloaded = http_download(url, temporary, hash, err, err_size);
        if (downloaded == 0) break;
        remove(temporary);
        int status = 0;
        if (sscanf(err, "HTTP status %d", &status) == 1 &&
            status != 429 && (status < 500 || status > 599)) break;
        if (fetch && attempt < 2) svcSleepThread(1000000000LL << attempt);
    }
    if (downloaded != 0 || validate_cache_file(temporary, err, err_size) != 0) {
        remove(temporary);
        return have_old ? 0 : -1;
    }
    /* A direct rename is atomic on filesystems supporting replacement.
     * Otherwise preserve the old cache instead of deleting it before rename. */
    if (rename(temporary, cache) != 0) {
        if (!have_old || update_swap(cache, temporary, rollback, hash, verify_update_file) != 0) {
            remove(temporary);
            if (have_old && access(cache, F_OK) == 0) return 0;
            return -1;
        }
        remove(rollback);
    }
    return 0;
}

static int resolve_include(const char* base, const char* include,
                           char* out, size_t out_size) {
    if (strncmp(include, "https://", 8) == 0 || strncmp(include, "sdmc:", 5) == 0) {
        if (strlen(include) >= out_size)
            return -1;
        strcpy(out, include);
        return 0;
    }
    const char* slash = strrchr(base, '/');
    if (!slash)
        return -1;
    const int written = snprintf(out, out_size, "%.*s%s",
                                 (int)(slash - base + 1), base, include);
    return written > 0 && (size_t)written < out_size ? 0 : -1;
}

static bool load_catalog_file(const char* path, const char* base, bool fetch,
                              int depth, int* failures, char* err, size_t err_size) {
    if (depth > 8) {
        snprintf(err, err_size, "include depth exceeded");
        return false;
    }
    HbPackageList catalog_list = {0};
    CatalogStats catalog_stats;
    const int catalog_result = catalog_load(path, &catalog_list, &catalog_stats,
                                            err, err_size);
    if (catalog_result == 0) {
        for (int i = 0; i < catalog_list.count; i++)
            append_package(catalog_list.items[i]);
        if (g_catalog_log)
            fprintf(g_catalog_log, "OK %s catalogue packages=%d skipped=%d\n",
                    path, catalog_stats.packages, catalog_stats.skipped);
        hb_list_free(&catalog_list);
        return true;
    }
    hb_list_free(&catalog_list);
    if (catalog_result == -1) {
        if (g_catalog_log)
            fprintf(g_catalog_log, "FAIL %s: %s\n", path, err);
        (*failures)++;
        return false;
    }
    /* HbManifest is large; keep it off the stack so the include recursion
     * does not overflow it as the catalog grows. */
    HbManifest* manifest = malloc(sizeof(*manifest));
    if (!manifest) {
        (*failures)++;
        return false;
    }
    if (manifest_load(path, manifest, err, err_size) != 0) {
        if (g_catalog_log)
            fprintf(g_catalog_log, "FAIL %s: %s\n", path, err);
        (*failures)++;
        free(manifest);
        return false;
    }
    if (g_catalog_log)
        fprintf(g_catalog_log, "OK %s packages=%d includes=%d\n",
                path, manifest->count, manifest->include_count);
    append_catalog(manifest);

    for (int i = 0; i < manifest->include_count; i++) {
        char included[640];
        if (resolve_include(base, manifest->includes[i], included, sizeof(included)) != 0) {
            if (g_catalog_log)
                fprintf(g_catalog_log, "FAIL resolve %s\n", manifest->includes[i]);
            (*failures)++;
            continue;
        }
        if (strncmp(included, "https://", 8) == 0) {
            char cache[640];
            repo_cache_path(included, cache, sizeof(cache));
            if (fill_cache(included, cache, fetch, err, err_size, &g_cache_corrupt) != 0) {
                if (g_catalog_log)
                    fprintf(g_catalog_log, "FAIL download %s: %s\n",
                            included, err);
                (*failures)++;
                continue;
            }
            load_catalog_file(cache, included, fetch, depth + 1, failures,
                              err, err_size);
        } else {
            if (access(included, F_OK) != 0) {
                (*failures)++;
                continue;
            }
            load_catalog_file(included, included, fetch, depth + 1, failures,
                              err, err_size);
        }
    }
    free(manifest);
    return true;
}

static void refresh_catalogs(bool fetch) {
    if (catalog_sync_active()) return; /* worker owns repository cache files */
    /* g_manifest.items may be reallocated only during this refresh. No UI/state
     * pointer may survive across it; g_visible and package_state use indices
     * or are rebuilt after loading. */
    icon_prefetch_shutdown();
    char error[256] = {0};
    int failures = 0;
    hb_list_free(&g_manifest);
    g_manifest_error[0] = '\0';
    g_cache_corrupt = false;
    invalidate_visible();
    path_mkdirs(REPO_CACHE_DIR);
    g_catalog_log = fopen(CACHE_DIR "/catalog.log", "w");

    if (access(TEST_REPO_PATH, F_OK) == 0) {
        HbManifest* test = malloc(sizeof(*test));
        if (test && manifest_load(TEST_REPO_PATH, test, error, sizeof(error)) == 0) {
            for (int i = 0; i < test->count; i++) {
                test->items[i].target_explicit = false;
                test->items[i].readme_fallback = true;
                if (strcmp(test->items[i].version, "test") == 0)
                    snprintf(test->items[i].version, sizeof(test->items[i].version), "latest");
                if (strcmp(test->items[i].author, "Git") == 0 ||
                    strcmp(test->items[i].author, "Miella Selene / Xayah") == 0) {
                    char owner[128];
                    char repo[128];
                    if (github_repo_parts(test->items[i].url, owner, sizeof(owner),
                                          repo, sizeof(repo)) == 0)
                        snprintf(test->items[i].author, sizeof(test->items[i].author),
                                 "%.63s", owner);
                }
            }
            append_catalog(test);
        } else {
            failures++;
        }
        free(test);
    }

    for (int i = 0; i < g_repos.count; i++) {
        if (!g_repos.enabled[i])
            continue;
        char cache[640];
        repo_cache_path(g_repos.urls[i], cache, sizeof(cache));
        if (fill_cache(g_repos.urls[i], cache, fetch, error, sizeof(error),
                       &g_cache_corrupt) != 0) {
            if (g_catalog_log)
                fprintf(g_catalog_log, "FAIL repo %s: %s\n",
                        g_repos.urls[i], error);
            failures++;
            continue;
        }
        load_catalog_file(cache, g_repos.urls[i], fetch, 0, &failures,
                          error, sizeof(error));
    }

    /* SW2 Store: the GitHub catalog is authoritative. append_package() keeps
     * the first entry for a name, so remote entries are loaded before the
     * local fallback. This lets new/updated apps arrive without an NRO update. */
    if (access(MANIFEST_PATH, F_OK) == 0 &&
        !load_catalog_file(MANIFEST_PATH, MANIFEST_PATH, false, 0, &failures,
                           error, sizeof(error)))
        snprintf(g_manifest_error, sizeof(g_manifest_error), "%s", error);

    if (g_catalog_log) {
        fprintf(g_catalog_log, "TOTAL packages=%d failures=%d\n",
                g_manifest.count, failures);
        fclose(g_catalog_log);
        g_catalog_log = NULL;
    }

    if (ensure_installed_capacity(g_manifest.count) != 0)
        snprintf(g_manifest_error, sizeof(g_manifest_error), "out of memory for installed state");
    else
        ensure_visible_capacity(g_manifest.count);
    clamp_selection();

    if (!g_manifest.count) {
        if (g_cache_corrupt)
            set_status("No packages: catalog cache was corrupt; reconnect to refresh.");
        else if (g_manifest_error[0])
            set_status("No packages: %s", g_manifest_error);
        else if (!g_repos.count)
            set_status("No repositories. Press R to add one.");
        else
            set_status("No packages loaded. Press R to add a catalog.");
    } else {
        if (g_cache_corrupt)
            set_status("Loaded %d package%s; catalog cache was corrupt.",
                       g_manifest.count, g_manifest.count == 1 ? "" : "s");
        else
            set_status("Loaded %d package%s%s", g_manifest.count,
                       g_manifest.count == 1 ? "" : "s",
                       failures ? " (some catalogs unavailable)" : "");
    }
}

static u64 g_nav_last_save_tick;

static void write_nav_state(void) {
    HbPackage* package = visible_package(g_selected);
    if (package)
        snprintf(g_settings.last_package, sizeof(g_settings.last_package),
                 "%s", package->name);
    else
        g_settings.last_package[0] = '\0';
    g_settings.last_category = g_category;
    g_settings.last_filter = g_filter;
    g_settings.last_sort = g_sort;
    g_settings.last_sort_reverse = g_sort_reverse;
    g_settings.last_selection = g_selected < 0 ? 0 : g_selected;
    g_settings.last_scroll_page = g_scroll_page < 0 ? 0 : g_scroll_page;
    char error[128];
    settings_save(SETTINGS_PATH, &g_settings, error, sizeof(error));
}

static void save_nav_state_throttled(void) {
    const u64 now = svcGetSystemTick();
    const u64 interval = (u64)armGetSystemTickFreq() * 2u;
    if (g_nav_last_save_tick && now - g_nav_last_save_tick < interval)
        return;
    g_nav_last_save_tick = now;
    write_nav_state();
}

static void save_nav_state_now(void) {
    write_nav_state();
}

static void restore_nav_state(void) {
    if (g_settings.last_category >= CAT_ALL && g_settings.last_category < CAT_COUNT)
        g_category = g_settings.last_category;
    if (g_settings.last_filter >= FILTER_ALL && g_settings.last_filter < FILTER_COUNT)
        g_filter = g_settings.last_filter;
    if (g_settings.last_sort >= SORT_NAME && g_settings.last_sort <= SORT_DOWNLOADS)
        g_sort = g_settings.last_sort;
    g_sort_reverse = g_settings.last_sort_reverse;
    invalidate_visible();
    rebuild_visible();

    int target = -1;
    if (g_settings.last_package[0]) {
        for (int i = 0; i < g_visible_count; i++) {
            if (strcmp(g_visible[i]->name, g_settings.last_package) == 0) {
                target = i;
                break;
            }
        }
    }
    if (target < 0 && g_settings.last_selection >= 0 &&
        g_settings.last_selection < g_visible_count)
        target = g_settings.last_selection;
    g_selected = target >= 0 ? target : 0;
    g_scroll_page = g_visible_count ? g_selected / view_page_size() : 0;
    if (target >= 0 && g_settings.last_scroll_page >= 0 &&
        g_settings.last_scroll_page <= max_scroll_page()) {
        const int page_size = view_page_size();
        const int saved_page = g_settings.last_scroll_page;
        if (g_selected >= saved_page * page_size &&
            g_selected < (saved_page + 1) * page_size)
            g_scroll_page = saved_page;
    }
    clamp_selection();
}

static void refresh_catalogs_preserving_nav(void) {
    char key[64] = "";
    HbPackage* package = visible_package(g_selected);
    if (package)
        snprintf(key, sizeof(key), "%s", package->name);
    const int category = g_category;
    const int filter = g_filter;
    const int sort = g_sort;
    const bool reverse = g_sort_reverse;

    refresh_catalogs(false);

    g_category = category;
    g_filter = filter;
    g_sort = sort;
    g_sort_reverse = reverse;
    invalidate_visible();
    rebuild_visible();
    int target = -1;
    if (key[0]) {
        for (int i = 0; i < g_visible_count; i++) {
            if (strcmp(g_visible[i]->name, key) == 0) {
                target = i;
                break;
            }
        }
    }
    g_selected = target >= 0 ? target : (g_visible_count ? g_selected : 0);
    g_scroll_page = g_visible_count ? g_selected / view_page_size() : 0;
    clamp_selection();
}

/* Background catalog fetch. The worker only writes cache files and its own
 * result flags; g_manifest, g_visible, settings and every draw call stay on
 * the UI thread. The main loop applies the result with refresh_catalogs(false). */
typedef struct {
    Thread thread;
    bool running; /* UI thread only; stays true until worker is joined. */
    _Atomic bool done;
    int result;
    int count;
    char urls[HBPKG_MAX_REPOS][512];
    char caches[HBPKG_MAX_REPOS][640];
    bool enabled[HBPKG_MAX_REPOS];
    char error[256];
} CatalogSync;

static CatalogSync g_catalog_sync;

static bool catalog_sync_active(void) { return g_catalog_sync.running; }

static void catalog_sync_worker(void* user) {
    CatalogSync* sync = user;
    int result = 0;
    for (int i = 0; i < sync->count; i++) {
        if (!sync->enabled[i])
            continue;
        bool corrupt = false;
        if (fill_cache(sync->urls[i], sync->caches[i], true,
                       sync->error, sizeof(sync->error), &corrupt) != 0) {
            result = -1;
            break;
        }
    }
    sync->result = result;
    atomic_store(&sync->done, true);
}

static bool catalog_sync_start(void) {
    if (g_catalog_sync.running || g_transfer_server || mtp_server_running())
        return false;
    memset(&g_catalog_sync, 0, sizeof(g_catalog_sync));
    atomic_init(&g_catalog_sync.done, false);
    int count = 0;
    for (int i = 0; i < g_repos.count && count < HBPKG_MAX_REPOS; i++) {
        if (!g_repos.enabled[i])
            continue;
        snprintf(g_catalog_sync.urls[count], sizeof(g_catalog_sync.urls[count]),
                 "%s", g_repos.urls[i]);
        repo_cache_path(g_catalog_sync.urls[count], g_catalog_sync.caches[count],
                        sizeof(g_catalog_sync.caches[count]));
        g_catalog_sync.enabled[count] = true;
        count++;
    }
    g_catalog_sync.count = count;
    g_catalog_sync.result = -1;
    g_catalog_sync.error[0] = '\0';
    if (!count || !g_network_ready) {
        g_catalog_sync.done = true;
        return false;
    }
    g_catalog_sync.done = false;
    g_catalog_sync.running = true;
    if (R_FAILED(threadCreate(&g_catalog_sync.thread, catalog_sync_worker,
                              &g_catalog_sync, NULL, 0x40000, 0x2C, -2))) {
        g_catalog_sync.running = false;
        g_catalog_sync.done = true;
        return false;
    }
    if (R_FAILED(threadStart(&g_catalog_sync.thread))) {
        threadClose(&g_catalog_sync.thread);
        g_catalog_sync.running = false;
        g_catalog_sync.done = true;
        return false;
    }
    g_auto_sync_elapsed_ms = 0.0f;
    return true;
}

static void catalog_sync_request(void) {
    if (!catalog_sync_start()) set_status("Catalog sync deferred: busy or offline.");
}

static bool catalog_sync_finish(int* result, char* error, size_t error_size) {
    if (!g_catalog_sync.running || !atomic_load(&g_catalog_sync.done))
        return false;
    threadWaitForExit(&g_catalog_sync.thread);
    threadClose(&g_catalog_sync.thread);
    g_catalog_sync.running = false;
    if (result)
        *result = g_catalog_sync.result;
    if (error && error_size)
        snprintf(error, error_size, "%s", g_catalog_sync.error);
    return true;
}

static void catalog_sync_shutdown(void) {
    if (!g_catalog_sync.running)
        return;
    threadWaitForExit(&g_catalog_sync.thread);
    threadClose(&g_catalog_sync.thread);
    g_catalog_sync.running = false;
}

static bool prompt_text(const char* header, const char* guide, const char* initial,
                        char* out, size_t out_size) {
    SwkbdConfig config;
    if (R_FAILED(swkbdCreate(&config, 0)))
        return false;
    swkbdConfigMakePresetDefault(&config);
    swkbdConfigSetHeaderText(&config, header);
    swkbdConfigSetGuideText(&config, guide);
    swkbdConfigSetInitialText(&config, initial);
    swkbdConfigSetStringLenMax(&config, 511);

    char text[512] = {0};
    const Result rc = swkbdShow(&config, text, sizeof(text));
    swkbdClose(&config);
    if (R_FAILED(rc)) {
        log_event("SWKBD failed rc=0x%08x", rc);
        return false;
    }
    text[sizeof(text) - 1] = '\0';
    log_event("SWKBD ok len=%u", (unsigned)strlen(text));

    HidKeyboardState keyboard;
    memset(&keyboard, 0, sizeof(keyboard));
    hidGetKeyboardStates(&keyboard, 1);
    memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));

    char* start = text;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
        start++;
    char* end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
                          end[-1] == '\r' || end[-1] == '\n'))
        end--;
    *end = '\0';
    if (strlen(start) >= out_size)
        return false;
    strcpy(out, start);
    return true;
}

static void edit_search(void) {
    char query[sizeof(g_search)];
    if (!prompt_text("Search apps", "App name in English (Latin letters); empty clears",
                     g_search, query, sizeof(query))) {
        set_status("Search cancelled.");
        log_event("SEARCH cancelled (keyboard returned no text)");
        draw_shop(g_ui);
        return;
    }
    snprintf(g_search, sizeof(g_search), "%s", query);
    /* A fresh query always looks in every category: a stale category pill used
     * to hide perfectly valid matches, which looked like "search is broken". */
    g_category = CAT_ALL;
    g_selected = 0;
    g_scroll_page = 0;
    invalidate_visible();
    bool relaxed_filter = false;
    if (g_search[0] && visible_count() == 0 && g_filter != FILTER_ALL) {
        g_filter = FILTER_ALL;
        relaxed_filter = true;
        invalidate_visible();
    }
    clamp_selection();
    const int matches = g_search[0] ? visible_count() : 0;
    bool non_ascii = false;
    for (const unsigned char* p = (const unsigned char*)g_search; *p; p++) {
        if (*p >= 0x80) {
            non_ascii = true;
            break;
        }
    }
    log_event("SEARCH query=\"%s\" matches=%d filter=%d relaxed=%d", g_search,
              matches, (int)g_filter, relaxed_filter ? 1 : 0);
    if (!g_search[0])
        set_status("Search cleared.");
    else if (matches == 0 && non_ascii)
        set_status("No match. App names are English; search with Latin letters.");
    else if (matches == 0)
        set_status("No app matches \"%s\".", g_search);
    else if (relaxed_filter)
        set_status("Search: %s - %d app%s (status filter reset to All)", g_search,
                   matches, matches == 1 ? "" : "s");
    else
        set_status("Search: %s - %d app%s", g_search, matches,
                   matches == 1 ? "" : "s");
    draw_shop(g_ui);
}

static bool prompt_repository(char* out, size_t out_size) {
    return prompt_text("Add repository", "URL of a packages.json catalog",
                       "https://", out, out_size);
}

static bool prompt_git_repo(char* out, size_t out_size) {
    return prompt_text("Test a git repository", "GitHub repo or direct archive URL",
                       "https://github.com/", out, out_size);
}

static bool write_test_package(const char* url, char* err, size_t err_size) {
    if (strchr(url, '"') || strchr(url, '\\') || strchr(url, '\n') || strchr(url, '\r')) {
        snprintf(err, err_size, "URL contains unsupported characters");
        return false;
    }
    if (strncmp(url, "https://", 8) != 0) {
        snprintf(err, err_size, "URL must use https");
        return false;
    }

    const bool direct = strstr(url, "/releases/download/") ||
                        strstr(url, "/archive/") ||
                        strstr(url, "/download/") ||
                        strstr(url, ".zip") ||
                        strstr(url, ".tar") ||
                        strstr(url, ".tgz") ||
                        strstr(url, ".txz") ||
                        strstr(url, ".nro");
    char name[64];
    char asset[128] = "";
    if (direct) {
        if (!url_asset_name(url, asset, sizeof(asset))) {
            snprintf(err, err_size, "cannot derive an asset name from the URL");
            return false;
        }
        snprintf(name, sizeof(name), "%.*s",
                 (int)(strcspn(asset, ".") ? strcspn(asset, ".") : strlen(asset)), asset);
        if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            snprintf(name, sizeof(name), "test-package");
    } else if (github_repo_name(url, name, sizeof(name)) != 0) {
        snprintf(err, err_size, "not a GitHub repository or direct asset URL");
        return false;
    }

    char author[64] = "Unknown";
    char owner[128];
    char repo[128];
    if (github_repo_parts(url, owner, sizeof(owner), repo, sizeof(repo)) == 0)
        snprintf(author, sizeof(author), "%.63s", owner);

    const char* release = direct ? "" : "latest";
    char temporary[640];
    snprintf(temporary, sizeof(temporary), TEST_REPO_PATH ".tmp");
    FILE* file = fopen(temporary, "wb");
    if (!file) {
        snprintf(err, err_size, "cannot create test-repo.json");
        return false;
    }
    fprintf(file,
            "{\n"
            "  \"packages\": [\n"
            "    {\n"
            "      \"name\": \"%s\",\n"
            "      \"title\": \"%s\",\n"
            "      \"author\": \"%s\",\n"
            "      \"description\": \"\",\n"
            "      \"version\": \"latest\",\n"
            "      \"url\": \"%s\",\n"
            "      \"release\": \"%s\",\n"
            "      \"asset\": \"%s\",\n"
            "      \"branch\": \"main\",\n"
            "      \"sha256\": \"\"\n"
            "    }\n"
            "  ]\n"
            "}\n",
            name, name, author, url, release, asset);
    if (fclose(file) != 0) {
        remove(temporary);
        snprintf(err, err_size, "cannot write test-repo.json");
        return false;
    }
    char readme_cache[512];
    snprintf(readme_cache, sizeof(readme_cache), README_DIR "/%s.txt", name);
    remove(readme_cache);
    remove(TEST_REPO_PATH);
    if (rename(temporary, TEST_REPO_PATH) != 0) {
        remove(temporary);
        snprintf(err, err_size, "cannot replace test-repo.json");
        return false;
    }
    return true;
}

static void redraw_after_prompt(void) {
    if (g_return_to_repos)
        draw_repo_manager(g_ui);
    else
        draw_shop(g_ui);
}

static void add_test_repo(void) {
    char url[512];
    if (!prompt_git_repo(url, sizeof(url))) {
        set_status("Git repository URL was cancelled or invalid.");
        redraw_after_prompt();
        return;
    }
    char error[256] = {0};
    if (!write_test_package(url, error, sizeof(error))) {
        set_status("Test repository failed: %s", error);
        redraw_after_prompt();
        return;
    }
    g_filter = FILTER_ALL;
    refresh_catalogs(false);
    for (int i = 0; i < visible_count(); i++) {
        HbPackage* package = visible_package(i);
        if (package && strcmp(package->url, url) == 0) {
            g_selected = i;
            g_scroll_page = i / view_page_size();
            break;
        }
    }
    set_status("Added test repository. Press A to install.");
    redraw_after_prompt();
}

static void add_repository(void) {
    char url[512];
    if (!prompt_repository(url, sizeof(url))) {
        set_status("Repository URL was cancelled or invalid.");
        redraw_after_prompt();
        return;
    }
    const int added = repos_add(&g_repos, url);
    if (added < 0) {
        set_status("Repository URL is invalid or the list is full.");
        redraw_after_prompt();
        return;
    }
    if (added == 1) {
        set_status("Repository is already in the list.");
        redraw_after_prompt();
        return;
    }
    char error[256] = {0};
    if (repos_save(REPOS_PATH, &g_repos, error, sizeof(error)) != 0) {
        set_status("Could not save repos.json: %s", error);
        redraw_after_prompt();
        return;
    }
    set_status("Added repository; syncing catalog in background ...");
    redraw_after_prompt();
    catalog_sync_request();
    redraw_after_prompt();
}

static bool keyboard_edge(const HidKeyboardState* state, HidKeyboardKey key) {
    const bool now = hidKeyboardStateGetKey(state, key);
    const bool before = (g_previous_keys[key / 64] & (1ull << (key & 63))) != 0;
    return now && !before;
}

static void move_selection(int delta) {
    const int count = visible_count();
    if (!count)
        return;
    int next = g_selected + delta;
    if (next < 0)
        next = 0;
    if (next >= count)
        next = count - 1;
    g_selected = next;
    g_scroll_page = g_selected / view_page_size();
}

static void replace_file_prefix(const char* path, const char* old_prefix,
                               const char* new_prefix) {
    FILE* input = fopen(path, "rb");
    if (!input)
        return;
    char temporary[768];
    snprintf(temporary, sizeof(temporary), "%.760s.tmp", path);
    FILE* output = fopen(temporary, "wb");
    if (!output) {
        fclose(input);
        return;
    }
    char line[2048];
    while (fgets(line, sizeof(line), input)) {
        char* hit = strstr(line, old_prefix);
        if (hit) {
            const size_t before = (size_t)(hit - line);
            fwrite(line, 1, before, output);
            fputs(new_prefix, output);
            fputs(hit + strlen(old_prefix), output);
        } else {
            fputs(line, output);
        }
    }
    fclose(input);
    if (fclose(output) != 0) {
        remove(temporary);
        return;
    }
    remove(path);
    if (rename(temporary, path) != 0)
        remove(temporary);
}

/* Older builds installed into /brewstore/apps, which hbMenu never scans. Any
 * state file or .files list still pointing there would keep updating a file the
 * user cannot launch. Move the real file into /switch and repoint the record. */
static bool legacy_install_relocation(const char* path, char* out, size_t out_size) {
    static const char* const prefixes[] = {
        "sdmc:/switch/brewstore/apps/",
        "sdmc:/brewstore/apps/",
    };
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        const size_t length = strlen(prefixes[i]);
        if (strncmp(path, prefixes[i], length) == 0 && path[length]) {
            snprintf(out, out_size, "sdmc:/switch/%s", path + length);
            return true;
        }
    }
    return false;
}

static void migrate_legacy_install_file(const char* old_path) {
    char new_path[512];
    if (!legacy_install_relocation(old_path, new_path, sizeof(new_path)) || !new_path[0])
        return;
    if (access(old_path, F_OK) != 0 || access(new_path, F_OK) == 0)
        return; /* Nothing to move, or the visible copy already exists. */
    char parent[512];
    snprintf(parent, sizeof(parent), "%s", new_path);
    char* slash = strrchr(parent, '/');
    if (slash) {
        *slash = '\0';
        path_mkdirs(parent);
    }
    /* Prefer a rename; copy without deleting if the FS refuses the move. */
    if (rename(old_path, new_path) != 0) {
        if (path_copy_file(old_path, new_path) != 0)
            remove(new_path);
    }
}

static void rewrite_legacy_prefixes(const char* record_path) {
    replace_file_prefix(record_path, "sdmc:/switch/brewstore/apps/", "sdmc:/switch/");
    replace_file_prefix(record_path, "sdmc:/brewstore/apps/", "sdmc:/switch/");
}

static void rewrite_state_install_paths(const char* state_file) {
    FILE* file = fopen(state_file, "rb");
    if (!file)
        return;
    char recorded[512] = "";
    char line[1024];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "file=", 5) == 0)
            snprintf(recorded, sizeof(recorded), "%s", line + 5);
    }
    fclose(file);
    if (!recorded[0])
        return;
    migrate_legacy_install_file(recorded);
    rewrite_legacy_prefixes(state_file);
}

static void rewrite_file_list_install_paths(const char* list_file) {
    FILE* file = fopen(list_file, "rb");
    if (!file)
        return;
    char line[1024];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "sdmc:/", 6) == 0)
            migrate_legacy_install_file(line);
    }
    fclose(file);
    rewrite_legacy_prefixes(list_file);
}

static void rewrite_installed_paths(void) {
    DIR* dir = opendir(INSTALLED_DIR);
    if (!dir)
        return;
    struct dirent* entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.')
            continue;
        char path[1024];
        snprintf(path, sizeof(path), INSTALLED_DIR "/%s", entry->d_name);
        const size_t length = strlen(entry->d_name);
        if (length > 6 && strcmp(entry->d_name + length - 6, ".files") == 0)
            rewrite_file_list_install_paths(path);
        else
            rewrite_state_install_paths(path);
    }
    closedir(dir);
}

static bool move_legacy_entry_from(const char* legacy_root, const char* name) {
    char old_path[512];
    char new_path[512];
    snprintf(old_path, sizeof(old_path), "%s/%s", legacy_root, name);
    snprintf(new_path, sizeof(new_path), "%s/%s", BREWSTORE_ROOT, name);
    if (access(new_path, F_OK) == 0 || access(old_path, F_OK) != 0)
        return false;
    return rename(old_path, new_path) == 0;
}

static void migrate_one_root(const char* legacy_root) {
    if (access(legacy_root, F_OK) != 0)
        return;

    if (access(BREWSTORE_ROOT, F_OK) != 0) {
        rename(legacy_root, BREWSTORE_ROOT);
        return;
    }
    const char* entries[] = {
        "packages.json", "test-repo.json", "repos.json", "settings.json",
        "cache", "installed", "apps"
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++)
        move_legacy_entry_from(legacy_root, entries[i]);

    /* If cache dir existed already, merge important subfolders. */
    const char* cache_entries[] = { "icons", "repos", "readme", "assets" };
    for (size_t i = 0; i < sizeof(cache_entries) / sizeof(cache_entries[0]); i++) {
        char legacy[768];
        char dest[768];
        snprintf(legacy, sizeof(legacy), "%s/cache/%s", legacy_root, cache_entries[i]);
        snprintf(dest, sizeof(dest), "%s/cache/%s", BREWSTORE_ROOT, cache_entries[i]);
        if (access(legacy, F_OK) == 0 && access(dest, F_OK) != 0) {
            path_mkdirs(CACHE_DIR);
            rename(legacy, dest);
        }
    }
    /* Also migrate legacy log filename. */
    char old_log[768];
    char new_log[768];
    snprintf(old_log, sizeof(old_log), "%s/sw2store.log", legacy_root);
    snprintf(new_log, sizeof(new_log), "%s/allnrostore.log", BREWSTORE_ROOT);
    if (access(old_log, F_OK) == 0 && access(new_log, F_OK) != 0)
        rename(old_log, new_log);
}

static void migrate_brewstore_root(void) {
    /* Migrate old data roots into the new allnrostore root. */
    migrate_one_root(LEGACY_SW2STORE_ROOT);
    migrate_one_root(LEGACY_BREWSTORE_ROOT);
    migrate_one_root(LEGACY_BREWSTORE_ROOT_2);

    /* Migrate the old sw2store NRO into the current canonical folder. */
    const char* old_nro = LEGACY_SELF_NRO_PATH_2;
    if (access(SELF_NRO_PATH, F_OK) != 0 && access(old_nro, F_OK) == 0) {
        path_mkdirs("sdmc:/switch/allnrostore");
        rename(old_nro, SELF_NRO_PATH);
    }
}

static bool is_legacy_default_repository(const char* url) {
    if (!url)
        return false;
    const char* host = url;
    if (strncmp(host, "https://", 8) == 0)
        host += 8;
    if (strncasecmp(host, "www.", 4) == 0)
        host += 4;
    size_t length = strlen(host);
    while (length && host[length - 1] == '/')
        length--;
    static const char* const forms[] = {
        "raw.githubusercontent.com/HerXayah/brewstore-repo/main/packages.json",
        "raw.githubusercontent.com/HerXayah/brewstore-repo/master/packages.json",
        "raw.githubusercontent.com/HerXayah/brewstore-repo/refs/heads/main/packages.json",
        "github.com/HerXayah/brewstore-repo/raw/main/packages.json",
        "github.com/HerXayah/brewstore-repo/raw/master/packages.json",
        "raw.githubusercontent.com/theeteempire/sw2store-catalog/main/catalog.json",
        "raw.githubusercontent.com/theeteempire/sw2store-catalog/master/catalog.json",
    };
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
        if (strlen(forms[i]) == length && strncasecmp(host, forms[i], length) == 0)
            return true;
    }
    return false;
}

static void migrate_default_repository(void) {
    int new_index = -1;
    for (int i = 0; i < g_repos.count; i++)
        if (strcmp(g_repos.urls[i], DEFAULT_REPO_URL) == 0) {
            new_index = i;
            break;
        }
    bool changed = false;
    for (int i = 0; i < g_repos.count; ) {
        if (!is_legacy_default_repository(g_repos.urls[i])) {
            i++;
            continue;
        }
        if (new_index >= 0 && new_index != i) {
            g_repos.enabled[new_index] = g_repos.enabled[new_index] || g_repos.enabled[i];
            repos_remove(&g_repos, i);
            if (i < new_index)
                new_index--;
        } else {
            snprintf(g_repos.urls[i], sizeof(g_repos.urls[i]), "%s", DEFAULT_REPO_URL);
            new_index = i;
        }
        changed = true;
        i++;
    }
    if (changed) {
        char error[128] = {0};
        if (repos_save(REPOS_PATH, &g_repos, error, sizeof(error)) != 0)
            snprintf(g_status, sizeof(g_status), "repos.json migration failed: %s", error);
    }
}

static void open_versions_for(HbPackage* package) {
    if (!package)
        return;
    char version_error[256] = {0};
    g_version_count = release_list_assets(package->url, package->asset,
                                          CACHE_DIR "/release.json",
                                          g_version_choices, RELEASE_CHOICES_MAX,
                                          version_error, sizeof(version_error));
    if (g_version_count > 0) {
        g_version_package = package;
        g_version_selected = first_stable_version();
        g_version_scroll = 0;
        g_versions_screen = true;
        draw_versions(g_ui);
    } else {
        set_status("Versions failed: %s", version_error);
        draw_shop(g_ui);
    }
}

static void install_version_choice(void) {
    if (!g_version_package || g_version_selected < 0 ||
        g_version_selected >= g_version_count)
        return;
    ReleaseChoice choice = g_version_choices[g_version_selected];
    HbPackage chosen = *g_version_package;
    snprintf(chosen.version, sizeof(chosen.version), "%.31s", choice.tag);
    g_versions_screen = false;
    install_package(&chosen, g_pad, &choice);
}

static void sidebar_set_focus(int index) {
    if (index < 0)
        index = 0;
    if (index >= SIDEBAR_NAV_COUNT)
        index = SIDEBAR_NAV_COUNT - 1;
    g_sidebar_focus = true;
    g_sidebar_selected = index;
}

static void workspace_open(int view) {
    g_workspace_view=view;g_workspace_selected=0;g_show_transfer_panel=false;
    if(view==2) {
        if(!g_transfer_server&&!mtp_server_running()) path_mkdirs(BREWSTORE_ROOT "/files");
        if(fb_scan(&g_files,"sdmc:/")!=0)set_status("Unable to read SD directory.");
    }
    draw_shop(g_ui);
}
static void workspace_button(Ui* ui,int x,int y,int w,const char* label,int action) {
    draw_pill_outline(ui,x,y,w,42,label,14,COLOR_OUTLINE,COLOR_TEXT);
    touch_add(x,y,w,42,TCH_WORKSPACE_ACTION,action);
}
static void draw_workspace(Ui* ui) {
    if(!ui)return;
    ui_begin(ui);touch_targets_clear();
    ui_fill_gradient(ui,0,0,UI_WIDTH,UI_HEIGHT,0,COLOR_BACKGROUND,COLOR_BACKGROUND_ALT);
    ui_text(ui,32,24,"AllNROStore Workspace",30,COLOR_TEXT);
    const char* tabs[]={"Install queue","SD file manager","Diagnostics"};
    for(int i=0;i<3;i++) {
        int x=32+i*270;
        if(g_workspace_view==i+1)draw_pill(ui,x,76,250,42,COLOR_ACCENT,COLOR_ACCENT_ALT,tabs[i],15,COLOR_TEXT);
        else draw_pill_outline(ui,x,76,250,42,tabs[i],15,COLOR_OUTLINE,COLOR_MUTED);
        touch_add(x,76,250,42,TCH_WORKSPACE_TAB,i+1);
    }
    workspace_button(ui,1062,76,186,"B  Store",0);
    char line[512];int count=g_workspace_view==1?g_marked_count:g_workspace_view==2?(int)g_files.count:0;
    if(g_workspace_selected>=count)g_workspace_selected=count?count-1:0;
    if(g_workspace_selected<0)g_workspace_selected=0;
    if(g_workspace_view==1||g_workspace_view==2) {
        if(g_workspace_view==1)snprintf(line,sizeof line,"%d queued packages - install in selection order",count);
        else snprintf(line,sizeof line,"SD:/%s  |  %d entries%s",g_files.relative,count,g_files.truncated?" (first 1024)":"");
        ui_text_truncated(ui,36,140,line,16,COLOR_TEXT,1200);
        int start=(g_workspace_selected/8)*8;
        for(int i=start;i<count&&i<start+8;i++) {
            int y=176+(i-start)*48;
            ui_rect_rounded(ui,32,y,1216,43,9,i==g_workspace_selected?COLOR_CARD_HOVER:COLOR_PANEL);
            if(g_workspace_view==1) {
                HbPackage* p=queue_package(g_marked[i]);
                snprintf(line,sizeof line,"%02d   %s",i+1,p?p->title:g_marked[i]);
                ui_text_truncated(ui,48,y+13,line,16,COLOR_TEXT,890);
                ui_text(ui,1010,y+14,p?"Queued":"Unavailable",13,p?COLOR_MUTED:COLOR_RED);
            } else {
                FbEntry* e=&g_files.entries[i];
                snprintf(line,sizeof line,"%s   %s",e->dir?"DIR":"FILE",e->name);
                ui_text_truncated(ui,48,y+13,line,16,e->dir?COLOR_ACCENT:COLOR_TEXT,890);
                if(!e->dir) {format_byte_size(e->size,line,sizeof line);ui_text(ui,1010,y+14,line,13,COLOR_MUTED);}
            }
            touch_add(32,y,1216,43,TCH_WORKSPACE_ROW,i);
        }
        if(!count)ui_text(ui,42,235,g_workspace_view==1?"Mark apps with Y in the store to add them.":"This folder is empty.",18,COLOR_MUTED);
        if(g_workspace_view==1) {
            workspace_button(ui,32,580,230,"A  Run queue",1);
            workspace_button(ui,278,580,240,"X  Remove item",2);
            workspace_button(ui,534,580,230,"Y  Clear queue",3);
            ui_text(ui,32,638,"Failed or cancelled items stay queued. Queue is saved on SD.",14,COLOR_MUTED);
        } else {
            workspace_button(ui,32,580,184,"A  Open",1);
            workspace_button(ui,226,580,184,"ZL  Parent",4);
            workspace_button(ui,420,580,184,"X  Rename",2);
            workspace_button(ui,614,580,184,"Y  Folder",3);
            workspace_button(ui,808,580,184,"ZR  Copy",5);
            workspace_button(ui,1002,580,246,"-  Trash (rename)",6);
            ui_text(ui,32,638,"Browse all SD. Writes: switch (except protected folders), allnrostore/files. Copy max 64 MiB.",13,COLOR_MUTED);
        }
    } else {
        MtpServerStatus m;memset(&m,0,sizeof m);mtp_server_get_status(&m);
        TransferServerStatus net;memset(&net,0,sizeof net);if(g_transfer_server)transfer_server_get_status(g_transfer_server,&net);
        struct statvfs sd;char free_text[64]="unavailable";
        if(statvfs("sdmc:/",&sd)==0)format_byte_size((unsigned long long)sd.f_bavail*sd.f_frsize,free_text,sizeof free_text);
        const char* names[]={"USB link","USB session","USB counters","Wi-Fi 7777","Wi-Fi traffic","SD free","Catalog / build"};
        char vals[7][256];
        snprintf(vals[0],sizeof vals[0],"%s (packet %lu bytes; not a measured link rate)",mtp_server_link_label(m.link_mps),(unsigned long)m.link_mps);
        snprintf(vals[1],sizeof vals[1],"%s / %s%s%s",m.running?"Running":"Stopped",m.configured?"Configured":"Not configured",m.error[0]?" / ":"",m.error);
        snprintf(vals[2],sizeof vals[2],"PC %llu bytes / SD %llu bytes  |  %llu B/s",m.bytes_to_pc,m.bytes_to_switch,m.speed_bps);
        snprintf(vals[3],sizeof vals[3],"%s / %d active connections",g_transfer_server?"Paired LAN service":"Stopped",net.active_transfers);
        snprintf(vals[4],sizeof vals[4],"Sent %llu / received %llu bytes",(unsigned long long)net.bytes_sent,(unsigned long long)net.bytes_recv);
        snprintf(vals[5],sizeof vals[5],"%s",free_text);
        snprintf(vals[6],sizeof vals[6],"%d entries / v%s / %s",g_manifest.count,APP_VERSION,catalog_sync_active()?"syncing":"idle");
        for(int i=0;i<7;i++){int y=146+i*57;ui_rect_rounded(ui,32,y,1216,48,9,COLOR_PANEL);ui_text(ui,48,y+14,names[i],15,COLOR_MUTED);ui_text_truncated(ui,300,y+14,vals[i],15,COLOR_TEXT,930);}
        workspace_button(ui,32,580,220,"A  Refresh",1);
        workspace_button(ui,270,580,220,"X  App log",2);
        ui_text(ui,32,638,"USB counters are observed; sustained throughput requires real hardware testing.",13,COLOR_MUTED);
    }
    ui_text_truncated(ui,32,680,g_status,13,COLOR_TEXT,1200);
    ui_end(ui);
}
static void workspace_action(int action) {
    if(!action) {g_workspace_view=0;g_ignore_b=true;draw_shop(g_ui);return;}
    if(g_workspace_view==1) {
        if(action==1&&g_marked_count)install_selected_or_current(NULL,g_pad);
        else if(action==2&&g_workspace_selected<g_marked_count) {
            char name[64];snprintf(name,sizeof name,"%s",g_marked[g_workspace_selected]);
            if(queue_toggle_name(name))set_status("Removed from queue.");
        } else if(action==3) {if(clear_marks())set_status("Queue cleared; installed files unchanged.");}
    } else if(g_workspace_view==2) {
        int selected=g_workspace_selected;
        if(action==1) {
            if(selected<(int)g_files.count&&g_files.entries[selected].dir) {
                if(fb_enter(&g_files,"sdmc:/",(size_t)selected)==0)g_workspace_selected=0;
                else set_status("Cannot open folder.");
            } else set_status("Select a folder. To transfer files, use Connection Manager.");
        } else if(action==4) {
            if(fb_parent(&g_files,"sdmc:/")==0)g_workspace_selected=0;
        } else if(g_transfer_server||mtp_server_running()||catalog_sync_active())set_status("Stop transfer services and catalog sync before writing SD.");
        else {
            char name[256]="";int rc=-1;bool attempted=false;
            if(action==3) {
                if(prompt_text("Create folder","Single folder name","",name,sizeof name)){attempted=true;rc=fb_mkdir(&g_files,"sdmc:/",name);}
            } else if(selected<(int)g_files.count) {
                FbEntry* e=&g_files.entries[selected];
                if(action==2&&prompt_text("Rename","New name (no overwrite)",e->name,name,sizeof name)){attempted=true;rc=fb_rename(&g_files,"sdmc:/",(size_t)selected,name);}
                else if(action==5&&prompt_text("Copy file","New name in same folder, max 64 MiB","",name,sizeof name)){attempted=true;rc=fb_copy(&g_files,"sdmc:/",(size_t)selected,name);}
                else if(action==6) {
                    char answer[16]="";
                    if(prompt_text("Trash safely (rename)","Type TRASH. Rename back to restore.","",answer,sizeof answer)&&!strcmp(answer,"TRASH")) {
                        int n=snprintf(name,sizeof name,"%s.trash-%llu",e->name,(unsigned long long)time(NULL));attempted=true;
                        if(n>0&&n<(int)sizeof name)rc=fb_rename(&g_files,"sdmc:/",(size_t)selected,name);
                    }
                }
            }
            if(attempted) {set_status(rc==0?"File operation succeeded.":"Operation refused or failed (protected path, existing target, or SD error).");if(rc==0){fb_scan(&g_files,"sdmc:/");invalidate_visible();}}
        }
    } else if(action==2) {g_workspace_view=0;g_log_screen=true;g_log_scroll=100000;draw_log_screen(g_ui);return;}
    draw_shop(g_ui);
}
static void workspace_input(const TouchRegion* region,u64 down,u64 nav,bool key_up,bool key_down,bool key_accept,bool key_exit) {
    if(region) {
        if(region->kind==TCH_WORKSPACE_TAB){workspace_open(region->index);return;}
        if(region->kind==TCH_WORKSPACE_ACTION){workspace_action(region->index);return;}
        if(region->kind==TCH_WORKSPACE_ROW){g_workspace_selected=region->index;draw_shop(g_ui);return;}
    }
    if((down&HidNpadButton_B)||key_exit){workspace_action(0);return;}
    if(down&HidNpadButton_L){workspace_open(g_workspace_view==1?3:g_workspace_view-1);return;}
    if(down&HidNpadButton_R){workspace_open(g_workspace_view==3?1:g_workspace_view+1);return;}
    if((down&HidNpadButton_A)||key_accept){workspace_action(1);return;}
    if(down&HidNpadButton_X){workspace_action(2);return;}
    if(down&HidNpadButton_Y){workspace_action(3);return;}
    if(down&HidNpadButton_ZL){workspace_action(4);return;}
    if(down&HidNpadButton_ZR){workspace_action(5);return;}
    if(down&HidNpadButton_Minus){workspace_action(6);return;}
    if((nav&HidNpadButton_Up)||key_up){g_workspace_selected--;draw_shop(g_ui);}
    else if((nav&HidNpadButton_Down)||key_down){g_workspace_selected++;draw_shop(g_ui);}
}

static void activate_sidebar_index(int index) {
    if (index < 0 || index >= SIDEBAR_NAV_COUNT)
        return;
    g_sidebar_focus = true;
    g_sidebar_selected = index;
    if (index == SIDEBAR_NAV_ALL) {
        g_filter = FILTER_ALL;
        g_category = CAT_ALL;
        invalidate_visible();
        g_selected = 0;
        g_scroll_page = 0;
        clamp_selection();
        draw_shop(g_ui);
        return;
    }
    if (index >= SIDEBAR_NAV_UPDATES && index <= SIDEBAR_NAV_DISCOVER) {
        g_filter = index;
        g_category = CAT_ALL;
        invalidate_visible();
        g_selected = 0;
        g_scroll_page = 0;
        clamp_selection();
        draw_shop(g_ui);
        return;
    }
    if (index >= SIDEBAR_NAV_CATEGORY_FIRST && index <= SIDEBAR_NAV_CATEGORY_LAST) {
        g_category = CAT_SYSTEM + (index - SIDEBAR_NAV_CATEGORY_FIRST);
        g_filter = FILTER_ALL;
        invalidate_visible();
        g_selected = 0;
        g_scroll_page = 0;
        clamp_selection();
        draw_shop(g_ui);
        return;
    }
    if (index == SIDEBAR_NAV_SYNC) {
        open_transfer_panel(0);
        draw_shop(g_ui);
        return;
    }
    if (index == SIDEBAR_NAV_SEARCH) {
        edit_search();
        return;
    }
    if (index == SIDEBAR_NAV_VIEW) {
        g_list_view = !g_list_view;
        g_settings.list_view = g_list_view ? 1 : 0;
        g_scroll_page = visible_count() ? g_selected / view_page_size() : 0;
        char view_error[128] = {0};
        if (settings_save(SETTINGS_PATH, &g_settings, view_error, sizeof(view_error)) != 0)
            set_status("Could not save view: %s", view_error);
        draw_shop(g_ui);
        return;
    }
    if (index == SIDEBAR_NAV_WORKSPACE) {workspace_open(1);return;}
    if (index == SIDEBAR_NAV_SETTINGS) {
        g_settings_screen = true;
        g_setting_row = 0;
        draw_settings(g_ui);
        return;
    }
}

static bool handle_shop_touch(const TouchRegion* region, int x, int y) {
    if (!region)
        return false;
    const int page_size = view_page_size();
    const int visible = visible_count();
    switch (region->kind) {
        case TCH_WORKSPACE: workspace_open(1);return true;
        case TCH_CATEGORY:
            g_show_transfer_panel = false;
            sidebar_set_focus(SIDEBAR_NAV_CATEGORY_FIRST + (region->index - CAT_SYSTEM));
            g_category = region->index;
            g_filter = FILTER_ALL;
            invalidate_visible();
            g_selected = 0;
            g_scroll_page = 0;
            clamp_selection();
            set_status("Category: %s", kCategoryNames[g_category]);
            draw_shop(g_ui);
            return true;
        case TCH_FILTER:
            if (region->index < FILTER_ALL || region->index >= FILTER_COUNT)
                return true;
            g_show_transfer_panel = false;
            sidebar_set_focus(region->index); /* FILTER_* aligns with SIDEBAR_NAV_* */
            g_filter = region->index;
            g_category = CAT_ALL;
            invalidate_visible();
            g_selected = 0;
            g_scroll_page = 0;
            clamp_selection();
            set_status("Filter: %s", filter_name());
            draw_shop(g_ui);
            return true;
        case TCH_NAV_SETTINGS:
            sidebar_set_focus(SIDEBAR_NAV_SETTINGS);
            g_settings_screen = true;
            g_setting_row = 0;
            draw_settings(g_ui);
            return true;
        case TCH_ITEM:
            g_sidebar_focus = false;
            g_selected = region->index;
            if (g_selected < 0)
                g_selected = 0;
            g_scroll_page = g_selected / page_size;
            g_context_menu = true;
            g_context_selected = 0;
            draw_context(g_ui);
            return true;
        case TCH_ITEM_ACTION: {
            HbPackage* package = visible ? visible_package(region->index) : NULL;
            if (package) {
                g_sidebar_focus = false;
                g_selected = region->index;
                install_package(package, g_pad, NULL);
            }
            return true;
        }
        case TCH_SCROLLBAR: {
            int pages = visible > 0 ? (visible - 1) / page_size : 0;
            if (pages > 0) {
                int page = (y - 112) * (pages + 1) / 512;
                if (page < 0)
                    page = 0;
                if (page > pages)
                    page = pages;
                g_scroll_page = page;
                g_selected = page * page_size;
                clamp_selection();
                draw_shop(g_ui);
            }
            return true;
        }
        case TCH_DETAIL_INFO:
            if (visible) {
                g_context_menu = true;
                g_context_selected = 0;
                draw_context(g_ui);
            }
            return true;
        case TCH_DETAIL_INSTALL: {
            HbPackage* package = visible ? visible_package(g_selected) : NULL;
            if (package)
                install_package(package, g_pad, NULL);
            return true;
        }
        case TCH_DETAIL_DELETE: {
            HbPackage* package = visible ? visible_package(region->index) : NULL;
            if (package)
                request_delete_package(package);
            return true;
        }
        case TCH_FOOTER_INSTALL: {
            HbPackage* package = visible ? visible_package(g_selected) : NULL;
            if (package)
                install_selected_or_current(package, g_pad);
            return true;
        }
        case TCH_FOOTER_DELETE: {
            HbPackage* package = visible ? visible_package(g_selected) : NULL;
            if (package)
                request_delete_package(package);
            return true;
        }
        case TCH_TRANSFER_TOGGLE:
            open_transfer_panel(0);
            draw_shop(g_ui);
            return true;
        case TCH_TRANSFER_TAB_NET:
            if (!g_show_transfer_panel)
                open_transfer_panel(0);
            g_transfer_tab = 0;
            ensure_transfer_server();
            draw_shop(g_ui);
            return true;
        case TCH_TRANSFER_TAB_USB:
            if (!g_show_transfer_panel)
                open_transfer_panel(1);
            g_transfer_tab = 1;
            draw_shop(g_ui);
            return true;
        case TCH_TRANSFER_CLOSE:
            g_show_transfer_panel = false;
            g_filter = FILTER_ALL;
            g_category = CAT_ALL;
            invalidate_visible();
            clamp_selection();
            draw_shop(g_ui);
            return true;
        case TCH_USB_TOGGLE:
            toggle_usb_mode();
            draw_shop(g_ui);
            return true;
        case TCH_WIFI_TOGGLE:
            toggle_transfer_server();
            draw_shop(g_ui);
            return true;
        case TCH_SCREEN_OFF:
            /* Handled on the next UI frame so the tap itself does not wake
             * the panel again. Transfers keep running with the LCD dark. */
            g_screen_off_requested = true;
            return true;
        case TCH_FOOTER_SYNC:
            /* Repurposed: Transfer port (keeps same button place). */
            open_transfer_panel(0);
            draw_shop(g_ui);
            return true;
        case TCH_FOOTER_MENU:
            if (visible) {
                g_context_menu = true;
                g_context_selected = 0;
                draw_context(g_ui);
            }
            return true;
        case TCH_FOOTER_STATUS:
            g_filter = (g_filter + 1) % FILTER_COUNT;
            invalidate_visible();
            g_selected = 0;
            g_scroll_page = 0;
            clamp_selection();
            draw_shop(g_ui);
            return true;
        case TCH_FOOTER_SELECT: {
            HbPackage* package = visible ? visible_package(g_selected) : NULL;
            if (package) {
                toggle_mark(package);
                draw_shop(g_ui);
            }
            return true;
        }
        case TCH_FOOTER_VIEW:
            sidebar_set_focus(SIDEBAR_NAV_VIEW);
            g_list_view = !g_list_view;
            g_settings.list_view = g_list_view ? 1 : 0;
            g_scroll_page = visible ? g_selected / view_page_size() : 0;
            {
                char view_error[128] = {0};
                if (settings_save(SETTINGS_PATH, &g_settings, view_error,
                                  sizeof(view_error)) != 0)
                    set_status("Could not save view: %s", view_error);
            }
            draw_shop(g_ui);
            return true;
        case TCH_FOOTER_FIND:
            sidebar_set_focus(SIDEBAR_NAV_SEARCH);
            edit_search();
            return true;
        case TCH_FOOTER_VERSIONS:
            open_versions_for(visible ? visible_package(g_selected) : NULL);
            return true;
        case TCH_FOOTER_CATEGORY:
            cycle_category(1);
            draw_shop(g_ui);
            return true;
        case TCH_FOOTER_ICONS:
            if (g_manifest.count > ICON_LAZY_THRESHOLD && g_network_ready) {
                g_icon_load_all_screen = true;
                icon_prefetch_start(true);
                draw_icon_loading(g_ui, g_icon_prefetch.done,
                                  g_icon_prefetch.total,
                                  "Loading remaining icons...");
            } else {
                set_status("Icons are already loading in the background.");
                draw_shop(g_ui);
            }
            return true;
        case TCH_FOOTER_UPDATE_ALL:
            update_all_apps(g_pad);
            return true;
        case TCH_FOOTER_EXIT:
            g_quit = true;
            return true;
        default:
            return true;
    }
}

static bool handle_confirm_touch(const TouchRegion* region) {
    if (!region)
        return false;
    if (region->kind == TCH_CONFIRM_YES) {
        g_confirm_yes = true;
        perform_confirm();
    } else if (region->kind == TCH_CONFIRM_NO) {
        g_confirm_yes = false;
        const int action = g_confirm_action;
        g_confirm_action = CONFIRM_NONE;
        if ((action == CONFIRM_SELF_UPDATE || action == CONFIRM_UPDATE_ALL || action == CONFIRM_DELETE_APP || action == CONFIRM_DELETE_LOG || action == CONFIRM_RESTART_SELF_UPDATE))
            draw_shop(g_ui);
        else
            draw_repo_manager(g_ui);
    } else {
        g_confirm_yes = false;
        draw_confirm(g_ui);
    }
    return true;
}

static bool handle_context_touch(const TouchRegion* region) {
    if (!region)
        return false;
    if (g_sort_picker) {
        if (region->kind == TCH_CONTEXT) {
            g_sort_picker_selected = region->index;
            sort_picker_apply();
        } else {
            g_ignore_b = true;
            g_sort_picker = false;
            draw_context(g_ui);
        }
        return true;
    }
    if (region->kind == TCH_CONTEXT) {
        g_context_selected = region->index;
        context_action();
    } else if (region->kind == TCH_CONTEXT_CLOSE) {
        g_ignore_b = true;
        g_context_menu = false;
        draw_shop(g_ui);
    } else {
        g_ignore_b = true;
        g_context_menu = false;
        draw_shop(g_ui);
    }
    return true;
}

static bool handle_versions_touch(const TouchRegion* region) {
    if (!region)
        return false;
    if (region->kind == TCH_VERSION) {
        g_version_selected = region->index;
        if (g_version_selected < g_version_scroll)
            g_version_scroll = g_version_selected;
        if (g_version_selected >= g_version_scroll + VERSION_VISIBLE_ROWS)
            g_version_scroll = g_version_selected - VERSION_VISIBLE_ROWS + 1;
        draw_versions(g_ui);
    } else if (region->kind == TCH_VERSION_INSTALL) {
        g_version_selected = region->index;
        install_version_choice();
    } else {
        g_ignore_b = true;
        g_versions_screen = false;
        draw_shop(g_ui);
    }
    return true;
}

static bool handle_settings_touch(const TouchRegion* region) {
    if (!region)
        return false;
    if (region->kind == TCH_SETTING) {
        g_setting_row = region->index;
        if (g_setting_row < 0)
            g_setting_row = 0;
        if (g_setting_row > 6)
            g_setting_row = 6;
        switch (g_setting_row) {
            case 0: edit_default_path(); break;
            case 1: edit_proxy(); break;
            case 2: cycle_button_theme(1); break;
            case 3: toggle_ignore_sha(); break;
            case 4: toggle_animations(); break;
            case 5: clear_catalog_cache(); break;
            case 6: manual_self_update_check(); break;
            case 7:
                toggle_transfer_server();
                draw_settings(g_ui);
                break;
            default: break;
        }
    } else if (region->kind == TCH_SETTING_REPOS) {
        g_settings_screen = false;
        g_repo_manager = true;
        g_repo_selected = 0;
        g_repo_scroll = 0;
        draw_repo_manager(g_ui);
    } else {
        g_ignore_b = true;
        g_settings_screen = false;
        draw_shop(g_ui);
    }
    return true;
}

static bool handle_log_touch(const TouchRegion* region) {
    if (!region)
        return false;
    if (region->kind == TCH_REPO_DELETE_LOG) {
        clear_logs();
        g_log_scroll = 100000;
        draw_log_screen(g_ui);
    } else {
        g_ignore_b = true;
        g_log_screen = false;
        g_repo_manager = true;
        draw_repo_manager(g_ui);
    }
    return true;
}

static bool handle_repo_touch(const TouchRegion* region) {
    if (!region)
        return false;
    if (region->kind == TCH_REPO) {
        g_repo_selected = region->index;
        if (g_repo_selected < 0)
            g_repo_selected = 0;
        request_repo_action();
    } else if (region->kind == TCH_REPO_ADD) {
        g_return_to_repos = true;
        add_repository();
        g_return_to_repos = false;
    } else if (region->kind == TCH_REPO_TEST) {
        g_return_to_repos = true;
        add_test_repo();
        g_return_to_repos = false;
    } else if (region->kind == TCH_REPO_SUGGEST) {
        g_return_to_repos = true;
        add_suggested_repos();
        g_return_to_repos = false;
    } else if (region->kind == TCH_REPO_DELETE_LOG) {
        g_log_screen = true;
        g_log_scroll = 100000; /* draw_log_screen clamps to the last page. */
        draw_log_screen(g_ui);
    } else if (region->kind == TCH_FOOTER_SYNC) {
        catalog_sync_request();
        set_status("Background catalog sync started.");
        draw_repo_manager(g_ui);
    } else {
        g_ignore_b = true;
        g_repo_manager = false;
        refresh_catalogs(false);
        g_settings_screen = true;
        g_setting_row = 0;
        draw_settings(g_ui);
    }
    return true;
}


#if defined(ALLNRO_HAVE_EGL) && __has_include(<EGL/egl.h>)
#define ALLNRO_EGL_PROBE 1
#include <EGL/egl.h>
/* NS2xUSBDirect initializes its EGL dashboard before USB bring-up. Mirror
 * that order: initialize EGL (and keep the context) before tp_init. */
static bool egl_try_open(NWindow *window, EGLDisplay *out_dpy,
                         EGLSurface *out_surf, EGLContext *out_ctx) {
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY)
        return false;
    static const EGLint cfg_attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                                       EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                       EGL_BLUE_SIZE, 8, EGL_NONE};
    static const EGLint ctx_attrs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
    EGLConfig cfg;
    EGLint num = 0;
    EGLSurface surf = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    bool ok = eglInitialize(dpy, NULL, NULL) &&
              eglBindAPI(EGL_OPENGL_ES_API) &&
              eglChooseConfig(dpy, cfg_attrs, &cfg, 1, &num) && num > 0;
    if (ok) {
        surf = eglCreateWindowSurface(dpy, cfg, window, NULL);
        ok = surf != EGL_NO_SURFACE;
    }
    if (ok) {
        ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
        ok = ctx != EGL_NO_CONTEXT;
    }
    if (ok)
        ok = eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE;
    if (!ok) {
        if (ctx != EGL_NO_CONTEXT)
            eglDestroyContext(dpy, ctx);
        if (surf != EGL_NO_SURFACE)
            eglDestroySurface(dpy, surf);
        eglTerminate(dpy);
        return false;
    }
    *out_dpy = dpy;
    *out_surf = surf;
    *out_ctx = ctx;
    return true;
}

static EGLDisplay g_egl_dpy = EGL_NO_DISPLAY;
static EGLSurface g_egl_surf = EGL_NO_SURFACE;
static EGLContext g_egl_ctx = EGL_NO_CONTEXT;
static NWindow *g_egl_window;
static uint32_t g_egl_prev_w, g_egl_prev_h;
static bool g_egl_changed;

static bool egl_probe_init(void) {
    /* NS2xUSBDirect dashboard_open(): try mode dimensions first, fall back
     * to plain open on failure. EGL stays alive through tp_init;
     * egl_probe_shutdown() runs right after mtp_server_start in main. */
    NWindow *window = nwindowGetDefault();
    if (!window)
        return false;
    g_egl_window = window;
    g_egl_changed = false;
    if (R_SUCCEEDED(nwindowGetDimensions(window, &g_egl_prev_w, &g_egl_prev_h)) &&
        g_egl_prev_w && g_egl_prev_h &&
        R_SUCCEEDED(nwindowSetModeDimensions(window, 0, 0, 0, 0)))
        g_egl_changed = true;

    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLSurface surf = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    bool ok = egl_try_open(window, &dpy, &surf, &ctx);
    if (!ok && g_egl_changed) {
        (void)nwindowSetDimensions(window, g_egl_prev_w, g_egl_prev_h);
        g_egl_changed = false;
        ok = egl_try_open(window, &dpy, &surf, &ctx);
    }
    if (!ok)
        return false;
    g_egl_dpy = dpy;
    g_egl_surf = surf;
    g_egl_ctx = ctx;
    log_event("EGL init OK before USB (NS2x dashboard sequence, kept alive through tp_init)");
    return true;
}

static void egl_probe_shutdown(void) {
    if (g_egl_dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(g_egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g_egl_ctx != EGL_NO_CONTEXT)
            eglDestroyContext(g_egl_dpy, g_egl_ctx);
        if (g_egl_surf != EGL_NO_SURFACE)
            eglDestroySurface(g_egl_dpy, g_egl_surf);
        eglTerminate(g_egl_dpy);
        g_egl_dpy = EGL_NO_DISPLAY;
        g_egl_surf = EGL_NO_SURFACE;
        g_egl_ctx = EGL_NO_CONTEXT;
    }
    if (g_egl_changed && g_egl_window) {
        (void)nwindowSetDimensions(g_egl_window, g_egl_prev_w, g_egl_prev_h);
        g_egl_changed = false;
    }
    log_event("EGL terminated after tp_init, window restored");
}
#else
static bool egl_probe_init(void) { return false; }
static void egl_probe_shutdown(void) {}
#endif

int main(int argc, char** argv) {
    Ui ui;
    char error[256] = {0};

    /* USB is started manually from the USB tab (Y / panel). No auto-start:
     * keeps USB independent and avoids tearing down the window before the
     * legacy framebuffer UI is initialized. */
    g_keep_awake = R_SUCCEEDED(appletSetMediaPlaybackState(true));

    if (ui_init(&ui, error, sizeof(error)) != 0)
        return 1;
    g_ui = &ui;
    mutexInit(&g_icon_lock);
    mutexInit(&g_icon_snapshot_lock);
    draw_loading(&ui, "Starting...", 10);

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();
    g_pad = &pad;

    self_nro_detect(argc, argv);
    migrate_brewstore_root();
    path_mkdirs(BREWSTORE_ROOT);
    g_favorites_ready = favorites_load(&g_favorites, FAVORITES_PATH);
    g_queue_ready = favorites_load(&g_queue_saved, QUEUE_PATH) && queue_mirror();
    path_mkdirs(CACHE_DIR);
    path_mkdirs(ICON_DIR);
    path_mkdirs(INSTALLED_DIR);
    rewrite_installed_paths();
    clean_stale_cache();
    path_mkdirs(REPO_CACHE_DIR);
    path_mkdirs(README_DIR);
    log_event("START SW2 Store %s", APP_VERSION);
    ensure_app_icon_loaded();

    if (settings_load(SETTINGS_PATH, &g_settings, error, sizeof(error)) != 0)
        snprintf(g_status, sizeof(g_status), "settings.json: %s", error);
    g_list_view = g_settings.list_view != 0;
    apply_ui_theme(g_settings.button_theme % UI_THEME_COUNT);
    kCategoryColors[0] = COLOR_ACCENT;
    path_mkdirs(g_settings.default_install_path);

    if (repos_load(REPOS_PATH, &g_repos, error, sizeof(error)) != 0) {
        snprintf(g_status, sizeof(g_status), "repos.json: %s", error);
    } else {
        migrate_default_repository();
        if (g_repos.count == 0) {
            repos_add(&g_repos, DEFAULT_REPO_URL);
            if (repos_save(REPOS_PATH, &g_repos, error, sizeof(error)) != 0)
                snprintf(g_status, sizeof(g_status), "repos.json: %s", error);
        }
    }

    g_network_ready = http_global_init(error, sizeof(error)) == 0;
    if (!g_network_ready)
        snprintf(g_status, sizeof(g_status), "Network init failed: %s", error);
    nifmInitialize(NifmServiceType_User);
    http_set_proxy_prefix(g_settings.download_proxy);

    /* USB and Wi-Fi are opt-in and mutually exclusive. */

    hidInitializeKeyboard();
    draw_loading(&ui, "Starting...", 40);
    refresh_catalogs(false);
    restore_nav_state();
    g_sidebar_focus = false;
    g_sidebar_selected = SIDEBAR_NAV_ALL;
    /* Show store immediately; do heavy work in background. */
    draw_loading(&ui, "Ready", 100);
    if (g_network_ready && g_manifest.count > 0)
        icon_prefetch_start(false);
    /* Safe startup: transfer services are started explicitly from the panel. */
    if (catalog_sync_start())
        set_status("Syncing catalog in background...");
    else if (g_network_ready)
        set_status("Ready.");
    else
        set_status("Ready. No network.");
    draw_shop(&ui);
    /* Package-state cache belongs to the UI thread. */

    /* Defer self-update check: run after the UI is already interactive. */
    bool self_update_checked = false;
    u64 self_update_check_at = armGetSystemTick() + armNsToTicks(1500000000ULL);

    while (!g_quit && appletMainLoop()) {
        /* Remote View is on-demand only (saves CPU/transfer speed). */
        static u64 last_frame_pub;
        if (g_transfer_server) {
            u64 nowp = armGetSystemTick();
            if (transfer_server_remote_wanted(g_transfer_server) &&
                (!last_frame_pub || (nowp - last_frame_pub) > armNsToTicks(1000000000ULL))) {
                transfer_server_capture_frame(g_transfer_server, ui.pixels, ui.stride / 4);
                last_frame_pub = nowp;
            }
            /* remote button input (from web page) */
            uint64_t rbtn = 0; int rtx=0,rty=0; bool rtap=false;
            while (transfer_server_poll_input(g_transfer_server, &rbtn, &rtx, &rty, &rtap)) {
                if (rbtn) {
                    g_remote_buttons_down |= rbtn;
                }
                if (rtap) {
                    g_remote_touch_pending = true;
                    g_remote_touch_x = rtx;
                    g_remote_touch_y = rty;
                }
            }
        }
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);
        if (g_remote_buttons_down) { down |= g_remote_buttons_down; g_remote_buttons_down = 0; }
        const u64 now_tick = armGetSystemTick();
        /* Capture USB state transitions into usb.log every 500 ms while USB
         * runs, even with the transfer panel closed, so enumeration
         * problems remain traceable from the PC. */
        static u64 last_mtp_poll_tick;
        if (mtp_server_running() &&
            (now_tick - last_mtp_poll_tick) > armNsToTicks(500000000ULL)) {
            last_mtp_poll_tick = now_tick;
            mtp_server_get_status(&g_mtp_status);
            if (!mtp_server_running() && g_wifi_paused_for_usb) {
                g_wifi_paused_for_usb = false;
                ensure_transfer_server();
            }
        }
        static u64 nav_held;
        static u64 nav_next_tick;
        static u64 last_frame_tick;
        float frame_dt_ms = 16.0f;
        if (last_frame_tick && now_tick > last_frame_tick) {
            frame_dt_ms = (float)(now_tick - last_frame_tick) * 1000.0f /
                          (float)armGetSystemTickFreq();
            if (frame_dt_ms > 50.0f)
                frame_dt_ms = 50.0f;
        }
        last_frame_tick = now_tick;
        const u64 nav_mask = HidNpadButton_Up | HidNpadButton_Down |
                             HidNpadButton_Left | HidNpadButton_Right;
        const u64 held_nav = padGetButtons(&pad) & nav_mask;
        u64 repeat_nav = 0;
        if (held_nav != nav_held) {
            nav_held = held_nav;
            if (held_nav)
                nav_next_tick = now_tick + armNsToTicks(400000000ULL);
        } else if (held_nav && now_tick >= nav_next_tick) {
            repeat_nav = held_nav;
            nav_next_tick = now_tick + armNsToTicks(200000000ULL);
        }
        const u64 nav = down | repeat_nav;

        HidKeyboardState keyboard;
        memset(&keyboard, 0, sizeof(keyboard));
        hidGetKeyboardStates(&keyboard, 1);
        const bool key_left = keyboard_edge(&keyboard, HidKeyboardKey_LeftArrow);
        const bool key_right = keyboard_edge(&keyboard, HidKeyboardKey_RightArrow);
        const bool key_up = keyboard_edge(&keyboard, HidKeyboardKey_UpArrow);
        const bool key_down = keyboard_edge(&keyboard, HidKeyboardKey_DownArrow);
        const bool key_accept = keyboard_edge(&keyboard, HidKeyboardKey_Return) ||
                                keyboard_edge(&keyboard, HidKeyboardKey_NumPadEnter);
        const bool key_delete = keyboard_edge(&keyboard, HidKeyboardKey_Delete);
        const bool key_refresh = keyboard_edge(&keyboard, HidKeyboardKey_X);
        const bool key_context = keyboard_edge(&keyboard, HidKeyboardKey_X);
        const bool key_view = keyboard_edge(&keyboard, HidKeyboardKey_V);
        const bool key_add = keyboard_edge(&keyboard, HidKeyboardKey_R);
        const bool key_test = keyboard_edge(&keyboard, HidKeyboardKey_L);
        const bool key_manager = keyboard_edge(&keyboard, HidKeyboardKey_M);
        const bool key_settings = keyboard_edge(&keyboard, HidKeyboardKey_S);
        const bool key_exit = keyboard_edge(&keyboard, HidKeyboardKey_Escape);
        const bool key_category_next = keyboard_edge(&keyboard, HidKeyboardKey_C);
        const bool key_category_prev = keyboard_edge(&keyboard, HidKeyboardKey_Z);

        int touch_x = -1;
        int touch_y = -1;
        const bool touch_tap = touch_poll(&touch_x, &touch_y);
        const TouchRegion* touch_region = touch_tap ? touch_hit(touch_x, touch_y) : NULL;
        if (touch_tap)
            touch_mark_handled();

        /* Screen lock. The LCD backlight goes off, but the applet, the HTTP
         * server and the MTP worker keep running, so a transfer continues
         * while the console looks asleep. Any button, tap or key wakes it.
         * The wake input is swallowed so it cannot also close a panel. */
        if (g_screen_off) {
            const bool any_key = (keyboard.keys[0] | keyboard.keys[1] |
                                  keyboard.keys[2] | keyboard.keys[3]) != 0;
            if (down == 0 && !touch_tap && !any_key) {
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                svcSleepThread(16000000ULL);
                continue;
            }
            appletSetLcdBacklightOffEnabled(false);
            g_screen_off = false;
            draw_shop(&ui);
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        }
        if (g_screen_off_requested) {
            g_screen_off_requested = false;
            if (R_SUCCEEDED(appletSetLcdBacklightOffEnabled(true))) {
                g_screen_off = true;
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            set_status("This applet cannot switch the screen off.");
        }

        if (g_icon_load_all_screen) {
            if ((down & HidNpadButton_B) || key_exit ||
                (touch_region && touch_region->kind == TCH_FOOTER_EXIT)) {
                icon_prefetch_set_lazy();
                g_icon_load_all_screen = false;
                draw_shop(&ui);
            } else if (g_icon_prefetch.complete) {
                g_icon_load_all_screen = false;
                set_status("All icons loaded.");
                draw_shop(&ui);
            } else {
                draw_icon_loading(&ui, g_icon_prefetch.done, g_icon_prefetch.total,
                                  "Loading remaining icons...");
            }
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        }

        /* Icon targets are published from draw_shop_content(); the worker
         * follows them continuously, so no page-change restart is needed. */

        {
            int sync_result = 0;
            char sync_error[256] = "";
            if (!g_confirm_action && !g_context_menu && !g_versions_screen && !g_batch_active &&
                !g_settings_screen && !g_repo_manager && !g_log_screen && !g_workspace_view &&
                catalog_sync_finish(&sync_result, sync_error, sizeof(sync_error))) {
                if (sync_result == 0) {
                    refresh_catalogs_preserving_nav();
                    set_status("Catalog refresh finished.");
                    self_update_checked = !g_show_transfer_panel;
                    /* After the catalog is fresh, offer the app update and any
                     * package updates that appeared since the last launch. */
                    if (self_update_checked) check_self_update();
                    if (!g_show_transfer_panel && g_self_update_available && !self_update_prompt_seen_for(g_self_update_version)) {
                        g_confirm_action = CONFIRM_SELF_UPDATE;
                        g_confirm_yes = true;
                        g_update_prompt_shown = true;
                        mark_self_update_prompt_seen(g_self_update_version);
                        draw_confirm(&ui);
                    } else if (!g_show_transfer_panel && !g_update_prompt_shown) {
                        g_update_prompt_shown = true;
                        g_pending_update_count = available_update_count();
                        if (g_pending_update_count > 0) {
                            g_confirm_action = CONFIRM_UPDATE_ALL;
                            g_confirm_yes = false;
                            draw_confirm(&ui);
                        }
                    }
                } else {
                    log_status_failure("catalog sync", sync_error);
                    set_status("Background sync failed: %s", sync_error);
                }
                if (g_confirm_action) draw_confirm(&ui); else draw_shop(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
        }

        if (!self_update_checked && g_network_ready && now_tick >= self_update_check_at &&
            !g_catalog_sync.running && !g_transfer_server && !mtp_server_running() && !g_workspace_view && !g_show_transfer_panel &&
            !g_settings_screen && !g_repo_manager && !g_log_screen && !g_versions_screen &&
            !g_context_menu && !g_confirm_action && !g_batch_active && !g_icon_load_all_screen) {
            self_update_checked = true;
            check_self_update();
            if (g_self_update_available && !self_update_prompt_seen_for(g_self_update_version)) {
                g_confirm_action = CONFIRM_SELF_UPDATE;
                g_confirm_yes = true;
                mark_self_update_prompt_seen(g_self_update_version);
                draw_confirm(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
        }

        g_auto_sync_elapsed_ms += frame_dt_ms;
        if (g_auto_sync_elapsed_ms >= (float)AUTO_SYNC_INTERVAL_MS &&
            g_network_ready && !g_catalog_sync.running && !g_batch_active &&
            g_confirm_action == CONFIRM_NONE && !g_context_menu &&
            !g_versions_screen && !g_settings_screen && !g_repo_manager) {
            if (catalog_sync_start())
                set_status("Auto-syncing catalog...");
        }

        {
            const int swipe = touch_take_category_swipe();
            if (swipe && !g_confirm_action && !g_context_menu &&
                !g_versions_screen && !g_settings_screen && !g_repo_manager) {
                cycle_category(swipe);
                draw_shop(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
        }

        bool frame_changed = false;
        if (icon_prefetch_take_redraw() && !g_touch_down)
            draw_shop(&ui);
        if (tick_scroll_inertia(frame_dt_ms, &frame_changed))
            draw_shop(&ui);
        (void)frame_changed;

        /* capture frame for remote view only when /remote is active */
        static u64 last_remote_cap = 0;
        if (g_transfer_server && transfer_server_remote_wanted(g_transfer_server) &&
            (now_tick - last_remote_cap > armNsToTicks(1000000000ULL))) {
            last_remote_cap = now_tick;
            transfer_server_capture_frame(g_transfer_server, ui.pixels, ui.stride / 4);
        }

        if (g_confirm_action != CONFIRM_NONE) {
            if (touch_region && handle_confirm_touch(touch_region)) {
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            bool changed = false;
            if ((down & HidNpadButton_Left) || key_left) {
                g_confirm_yes = true;
                changed = true;
            } else if ((down & HidNpadButton_Right) || key_right) {
                g_confirm_yes = false;
                changed = true;
            } else if ((down & HidNpadButton_A) || key_accept) {
                if (g_confirm_yes) {
                    perform_confirm();
                } else {
                    const int action = g_confirm_action;
                    g_confirm_action = CONFIRM_NONE;
                    if ((action == CONFIRM_SELF_UPDATE || action == CONFIRM_UPDATE_ALL || action == CONFIRM_DELETE_APP || action == CONFIRM_DELETE_LOG || action == CONFIRM_RESTART_SELF_UPDATE))
                        draw_shop(&ui);
                    else
                        draw_repo_manager(&ui);
                    memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                    continue;
                }
            } else if ((down & HidNpadButton_B) || key_exit) {
                g_ignore_b = true;
                const int action = g_confirm_action;
                g_confirm_action = CONFIRM_NONE;
                if ((action == CONFIRM_SELF_UPDATE || action == CONFIRM_UPDATE_ALL || action == CONFIRM_DELETE_APP || action == CONFIRM_DELETE_LOG || action == CONFIRM_RESTART_SELF_UPDATE))
                    draw_shop(&ui);
                else
                    draw_repo_manager(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            if (g_confirm_action == CONFIRM_NONE) {
                /* action handled (e.g. self-update/delete) */
            } else if (changed)
                draw_confirm(&ui);
            continue;
        }

        if (g_context_menu) {
            if (g_sort_picker) {
                if (touch_region && handle_context_touch(touch_region)) {
                    memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                    continue;
                }
                bool picker_changed = false;
                if ((down & HidNpadButton_Up) || key_up) {
                    if (g_sort_picker_selected > 0)
                        g_sort_picker_selected--;
                    picker_changed = true;
                } else if ((down & HidNpadButton_Down) || key_down) {
                    if (g_sort_picker_selected < 9)
                        g_sort_picker_selected++;
                    picker_changed = true;
                } else if ((down & HidNpadButton_A) || key_accept) {
                    sort_picker_apply();
                } else if ((down & HidNpadButton_B) || key_exit) {
                    g_ignore_b = true;
                    g_sort_picker = false;
                    draw_context(&ui);
                }
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                if (picker_changed)
                    draw_context(&ui);
                continue;
            }
            if (touch_region && handle_context_touch(touch_region)) {
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            bool changed = false;
            if ((down & HidNpadButton_Up) || key_up) {
                if (g_context_selected > 0)
                    g_context_selected--;
                changed = true;
            } else if ((down & HidNpadButton_Down) || key_down) {
                if (g_context_selected < (catalog_plugin_path(visible_package(g_selected)) ? 6 : 5))
                    g_context_selected++;
                changed = true;
            } else if ((down & HidNpadButton_A) || key_accept) {
                context_action();
            } else if ((down & HidNpadButton_B) || key_exit) {
                g_ignore_b = true;
                g_context_menu = false;
                draw_shop(&ui);
            }
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            if (changed)
                draw_context(&ui);
            continue;
        }

        if (g_versions_screen) {
            if (touch_region && handle_versions_touch(touch_region)) {
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            const int drag_dy = touch_take_drag_dy();
            if (drag_dy && (touch_gesture_kind() == TCH_VERSION ||
                            touch_gesture_kind() == TCH_VERSION_INSTALL)) {
                const int step = drag_dy < -36 ? 1 : (drag_dy > 36 ? -1 : 0);
                if (step) {
                    g_version_scroll += step;
                    const int max_scroll = g_version_count > VERSION_VISIBLE_ROWS
                                               ? g_version_count - VERSION_VISIBLE_ROWS : 0;
                    if (g_version_scroll < 0) g_version_scroll = 0;
                    if (g_version_scroll > max_scroll) g_version_scroll = max_scroll;
                }
                touch_mark_handled();
                draw_versions(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            bool changed = false;
            if ((down & HidNpadButton_B) || key_exit) {
                g_ignore_b = true;
                g_versions_screen = false;
                draw_shop(&ui);
            } else if (((nav & HidNpadButton_Up) || key_up) && g_version_selected > 0) {
                g_version_selected--;
                if (g_version_selected < g_version_scroll)
                    g_version_scroll = g_version_selected;
                changed = true;
            } else if (((nav & HidNpadButton_Down) || key_down) &&
                       g_version_selected + 1 < g_version_count) {
                g_version_selected++;
                if (g_version_selected >= g_version_scroll + VERSION_VISIBLE_ROWS)
                    g_version_scroll = g_version_selected - VERSION_VISIBLE_ROWS + 1;
                changed = true;
            } else if ((down & HidNpadButton_A) || key_accept) {
                install_version_choice();
            }
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            if (changed)
                draw_versions(&ui);
            continue;
        }

        if (g_settings_screen) {
            if (touch_region && handle_settings_touch(touch_region)) {
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            bool changed = false;
            if ((down & (HidNpadButton_B | HidNpadButton_ZL)) || key_exit) {
                g_ignore_b = true;
                g_settings_screen = false;
                draw_shop(&ui);
            } else if ((down & HidNpadButton_ZR) || key_manager) {
                g_settings_screen = false;
                g_repo_manager = true;
                g_repo_selected = 0;
                g_repo_scroll = 0;
                draw_repo_manager(&ui);
            } else if (((down & HidNpadButton_Up) || key_up) && g_setting_row > 0) {
                g_setting_row--;
                changed = true;
            } else if (((down & HidNpadButton_Down) || key_down) &&
                       g_setting_row < 7) {
                g_setting_row++;
                changed = true;
            } else if (g_setting_row == 2 &&
                       ((down & (HidNpadButton_Left | HidNpadButton_Right)) ||
                        key_left || key_right)) {
                cycle_button_theme((down & HidNpadButton_Left) || key_left ? -1 : 1);
            } else if (g_setting_row == 3 &&
                       ((down & (HidNpadButton_Left | HidNpadButton_Right)) ||
                        key_left || key_right)) {
                toggle_ignore_sha();
            } else if (g_setting_row == 4 &&
                       ((down & (HidNpadButton_Left | HidNpadButton_Right)) ||
                        key_left || key_right)) {
                toggle_animations();
            } else if (g_setting_row == 5 &&
                       ((down & HidNpadButton_A) || key_accept)) {
                clear_catalog_cache();
            } else if (g_setting_row == 6 &&
                       ((down & HidNpadButton_A) || key_accept)) {
                manual_self_update_check();
            } else if (g_setting_row == 7 &&
                       ((down & HidNpadButton_A) || key_accept)) {
                toggle_transfer_server();
                changed = true;
            } else if ((down & HidNpadButton_A) || key_accept) {
                if (g_setting_row == 0)
                    edit_default_path();
                else if (g_setting_row == 1)
                    edit_proxy();
                else if (g_setting_row == 2)
                    cycle_button_theme(1);
                else if (g_setting_row == 3)
                    toggle_ignore_sha();
                else
                    toggle_animations();
            }
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            if (changed)
                draw_settings(&ui);
            continue;
        }

        if (g_log_screen) {
            if (touch_region && handle_log_touch(touch_region)) {
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            bool changed = false;
            if ((down & HidNpadButton_B) || key_exit) {
                g_ignore_b = true;
                g_log_screen = false;
                g_repo_manager = true;
                draw_repo_manager(&ui);
            } else if ((down & HidNpadButton_X) || key_context) {
                clear_logs();
                g_log_scroll = 100000;
                draw_log_screen(&ui);
            } else if (((down & HidNpadButton_Up) || key_up) && g_log_scroll > 0) {
                g_log_scroll--;
                changed = true;
            } else if ((down & HidNpadButton_Down) || key_down) {
                g_log_scroll++;
                changed = true;
            }
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            if (changed)
                draw_log_screen(&ui);
            continue;
        }

        if (g_repo_manager) {
            if (touch_region && handle_repo_touch(touch_region)) {
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            const int drag_dy = touch_take_drag_dy();
            if (drag_dy && touch_gesture_kind() == TCH_REPO) {
                const int step = drag_dy < -40 ? 1 : (drag_dy > 40 ? -1 : 0);
                if (step) {
                    g_repo_scroll += step;
                    const int max_scroll = repo_entry_count() > REPO_VISIBLE_ROWS
                                               ? repo_entry_count() - REPO_VISIBLE_ROWS : 0;
                    if (g_repo_scroll < 0) g_repo_scroll = 0;
                    if (g_repo_scroll > max_scroll) g_repo_scroll = max_scroll;
                }
                touch_mark_handled();
                draw_repo_manager(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            bool changed = false;
            if ((down & (HidNpadButton_B | HidNpadButton_ZR)) || key_exit || key_manager) {
                g_ignore_b = true;
                g_repo_manager = false;
                refresh_catalogs(false);
                g_settings_screen = true;
                g_setting_row = 0;
                draw_settings(&ui);
            } else if (((down & HidNpadButton_Up) || key_up) && g_repo_selected > 0) {
                g_repo_selected--;
                if (g_repo_selected < g_repo_scroll)
                    g_repo_scroll = g_repo_selected;
                changed = true;
            } else if (((down & HidNpadButton_Down) || key_down) &&
                       g_repo_selected + 1 < repo_entry_count()) {
                g_repo_selected++;
                if (g_repo_selected >= g_repo_scroll + REPO_VISIBLE_ROWS)
                    g_repo_scroll = g_repo_selected - REPO_VISIBLE_ROWS + 1;
                changed = true;
            } else if ((down & HidNpadButton_A) || key_accept) {
                request_repo_action();
            } else if ((down & HidNpadButton_X) || key_refresh) {
                g_log_screen = true;
                g_log_scroll = 100000;
                draw_log_screen(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            } else if (key_test) {
                g_return_to_repos = true;
                add_test_repo();
                g_return_to_repos = false;
            } else if ((down & HidNpadButton_Plus) || key_add) {
                g_return_to_repos = true;
                add_repository();
                g_return_to_repos = false;
            } else if (down & HidNpadButton_Y) {
                g_return_to_repos = true;
                add_suggested_repos();
                g_return_to_repos = false;
            }
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            if (changed)
                draw_repo_manager(&ui);
            continue;
        }

        if (g_workspace_view) {
            workspace_input(touch_region,down,nav,key_up,key_down,key_accept,key_exit);
            memcpy(g_previous_keys,keyboard.keys,sizeof(g_previous_keys));
            svcSleepThread(16000000ULL);continue;
        }
        {
            const int drag_dy = touch_take_drag_dy();
            const TouchKind drag_kind = touch_gesture_kind();
            if (!g_show_transfer_panel && drag_dy && (touch_started_in_list() ||
                            drag_kind == TCH_ITEM || drag_kind == TCH_ITEM_ACTION ||
                            drag_kind == TCH_SCROLLBAR || drag_kind == TCH_DETAIL_INFO)) {
                scroll_by_touch(drag_dy);
                draw_shop(&ui);
                touch_mark_handled();
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
        }

        if (touch_region && handle_shop_touch(touch_region, touch_x, touch_y)) {
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        }

        const u64 held_buttons = padGetButtons(&pad);
        const bool b_down = (down & HidNpadButton_B) != 0;
        const bool b_held = (held_buttons & HidNpadButton_B) != 0;
        bool swallow_b = false;
        if (g_ignore_b) {
            if (b_down) {
                swallow_b = true;
                g_ignore_b = false;
            } else if (!b_held) {
                g_ignore_b = false;
            }
        }
        if (g_show_transfer_panel) {
            bool tchanged = false;
            if (down & HidNpadButton_Plus) {
                break; /* close program */
            }
            if (down & HidNpadButton_Y) {
                toggle_usb_mode();
                tchanged = true;
            }
            if (down & (HidNpadButton_ZL | HidNpadButton_ZR)) {
                g_transfer_tab = g_transfer_tab ? 0 : 1;
                g_transfer_scroll = 0x3fffffff;
                tchanged = true;
            }
            if (down & (HidNpadButton_Left | HidNpadButton_Right)) {
                g_transfer_tab = g_transfer_tab ? 0 : 1;
                g_transfer_scroll = 0x3fffffff;
                tchanged = true;
            }
            if ((b_down && !swallow_b) || key_exit || (down & HidNpadButton_L)) {
                g_show_transfer_panel = false;
                g_ignore_b = (b_down && !swallow_b);
                /* return to All */
                g_filter = FILTER_ALL;
                g_category = CAT_ALL;
                invalidate_visible();
                clamp_selection();
                draw_shop(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            /* A starts/stops USB on the USB tab, refreshes elsewhere. X always
             * just redraws. B is the only "back" key. */
            if ((down & HidNpadButton_A) || key_accept) {
                if (g_transfer_tab == 1)
                    toggle_usb_mode();
                tchanged = true;
            }
            if ((down & HidNpadButton_X) || key_refresh) {
                if (g_transfer_tab == 1)
                    toggle_transfer_server();
                tchanged = true;
            }
            /* Minus turns the picture off (transfers keep running); any button
             * or tap brings it back. */
            if (down & HidNpadButton_Minus) {
                g_screen_off_requested = true;
                memset(g_previous_keys, 0, sizeof(g_previous_keys));
                continue;
            }
            /* Left stick also scrolls the transfer list (edge + hold repeat). */
            static u64 tls_next_tick = 0;
            static int tls_prev_dy = 0;
            int tls_dy = 0;
            {
                const HidAnalogStickState ls = padGetStickPos(&pad, 0);
                if (ls.y > 26000) tls_dy = -1;
                else if (ls.y < -26000) tls_dy = 1;
            }
            bool tls_fire = false;
            if (tls_dy != tls_prev_dy) {
                tls_prev_dy = tls_dy;
                if (tls_dy) { tls_fire = true; tls_next_tick = now_tick + armNsToTicks(300000000ULL); }
            } else if (tls_dy != 0 && now_tick >= tls_next_tick) {
                tls_fire = true;
                tls_next_tick = now_tick + armNsToTicks(110000000ULL);
            }
            if ((nav & HidNpadButton_Up) || key_up || (tls_fire && tls_dy < 0)) { if (g_transfer_scroll > 0) { g_transfer_scroll--; tchanged = true; } }
            if ((nav & HidNpadButton_Down) || key_down || (tls_fire && tls_dy > 0)) { g_transfer_scroll++; tchanged = true; }
            /* Touch drag scrolls the list as well: the list follows the finger,
             * one 40 px row at a time. */
            {
                static int touch_accum = 0;
                if (g_touch_down) {
                    touch_accum += touch_take_drag_dy();
                    while (touch_accum >= 40) {
                        if (g_transfer_scroll > 0) g_transfer_scroll--;
                        touch_accum -= 40;
                        tchanged = true;
                    }
                    while (touch_accum <= -40) {
                        g_transfer_scroll++;
                        touch_accum += 40;
                        tchanged = true;
                    }
                } else {
                    touch_accum = 0;
                }
            }
            if (tchanged) {
                draw_shop(&ui);
                if (g_transfer_server && transfer_server_remote_wanted(g_transfer_server))
                    transfer_server_capture_frame(g_transfer_server, ui.pixels, ui.stride / 4);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                consoleUpdate(NULL);
                svcSleepThread(16000000ULL);
                continue;
            }
            /* periodic refresh so speed/progress updates without user input */
            static u64 last_panel_redraw = 0;
            static u64 last_cap = 0;
            if (now_tick - last_panel_redraw > armNsToTicks(500000000ULL)) {
                last_panel_redraw = now_tick;
                draw_shop(&ui);
            }
            if (g_transfer_server && transfer_server_remote_wanted(g_transfer_server) &&
                (now_tick - last_cap > armNsToTicks(1000000000ULL))) {
                last_cap = now_tick;
                transfer_server_capture_frame(g_transfer_server, ui.pixels, ui.stride / 4);
            }
            consoleUpdate(NULL);
            svcSleepThread(16000000ULL);
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        }

        if ((b_down && !swallow_b) || key_exit)
            break;

        const bool category_left = key_category_prev ||
            ((nav & HidNpadButton_Left) && (held_buttons & HidNpadButton_ZL));
        const bool category_right = key_category_next ||
            ((nav & HidNpadButton_Right) && (held_buttons & HidNpadButton_ZL));
        if (category_left || category_right) {
            cycle_category(category_right ? 1 : -1);
            draw_shop(&ui);
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        }

        if (down & HidNpadButton_Plus) {
            break; /* close program */
        }

        if ((down & HidNpadButton_ZL) || key_settings) {
            g_settings_screen = true;
            draw_settings(&ui);
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        }

        if (down & HidNpadButton_StickL) {
            edit_search();
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        }

        bool changed = false;
        const int selection_step = g_list_view ? 1 : VISIBLE_COLUMNS;

        /* Right analog navigates the left rail (library/categories/actions).
         * This keeps D-pad/left stick for the content grid while making every
         * sidebar item reachable without touch. */
        {
            static u64 rs_next_tick;
            static int rs_prev_dx;
            static int rs_prev_dy;
            const HidAnalogStickState rs = padGetStickPos(&pad, 1);
            int rs_dx = 0;
            int rs_dy = 0;
            /* Ignore right-stick while touching (avoids accidental focus jumps),
             * and use a firm deadzone so drift cannot move the sidebar. */
            if (!g_touch_down) {
                if (rs.x > 26000) rs_dx = 1;
                else if (rs.x < -26000) rs_dx = -1;
                if (rs.y > 26000) rs_dy = -1; /* up */
                else if (rs.y < -26000) rs_dy = 1; /* down */
            }
            const int rs_dir_x = rs_dx;
            const int rs_dir_y = rs_dy;
            bool rs_fire_x = false;
            bool rs_fire_y = false;
            if (rs_dir_x != rs_prev_dx) {
                rs_prev_dx = rs_dir_x;
                rs_fire_x = rs_dir_x != 0;
                rs_next_tick = now_tick + armNsToTicks(300000000ULL);
            } else if (rs_dir_x != 0 && now_tick >= rs_next_tick) {
                rs_fire_x = true;
                rs_next_tick = now_tick + armNsToTicks(180000000ULL);
            }
            if (rs_dir_y != rs_prev_dy) {
                rs_prev_dy = rs_dir_y;
                rs_fire_y = rs_dir_y != 0;
                if (!rs_fire_x)
                    rs_next_tick = now_tick + armNsToTicks(300000000ULL);
            } else if (rs_dir_y != 0 && !rs_fire_x && now_tick >= rs_next_tick) {
                rs_fire_y = true;
                rs_next_tick = now_tick + armNsToTicks(180000000ULL);
            }
            if (rs_fire_x || rs_fire_y) {
                if (!g_sidebar_focus) {
                    g_sidebar_focus = true;
                    /* Start from the currently active filter/category. */
                    if (g_filter == FILTER_UPDATES) g_sidebar_selected = SIDEBAR_NAV_UPDATES;
                    else if (g_filter == FILTER_INSTALLED) g_sidebar_selected = SIDEBAR_NAV_INSTALLED;
                    else if (g_filter == FILTER_NOT_INSTALLED) g_sidebar_selected = SIDEBAR_NAV_AVAILABLE;
                    else if (g_filter == FILTER_FAVORITES) g_sidebar_selected = SIDEBAR_NAV_FAVORITES;
                    else if (g_filter == FILTER_DISCOVER) g_sidebar_selected = SIDEBAR_NAV_DISCOVER;
                    else if (g_category >= CAT_SYSTEM) g_sidebar_selected = SIDEBAR_NAV_CATEGORY_FIRST + (g_category - CAT_SYSTEM);
                    else g_sidebar_selected = SIDEBAR_NAV_ALL;
                    changed = true;
                } else {
                    if (rs_fire_y) {
                        g_sidebar_selected += rs_dir_y;
                        if (g_sidebar_selected < 0) g_sidebar_selected = 0;
                        if (g_sidebar_selected >= SIDEBAR_NAV_COUNT) g_sidebar_selected = SIDEBAR_NAV_COUNT - 1;
                        changed = true;
                    }
                    if (rs_fire_x) {
                        if (rs_dir_x > 0) {
                            g_sidebar_focus = false; /* move to content */
                            changed = true;
                        } else {
                            /* already in sidebar; keep focus */
                            changed = true;
                        }
                    }
                }
            }
        }

        if (down & HidNpadButton_StickR) {
            HbPackage* package = visible_package(g_selected);
            if (package) {
                char version_error[256] = {0};
                g_version_count = release_list_assets(package->url, package->asset,
                                                      CACHE_DIR "/release.json",
                                                      g_version_choices, RELEASE_CHOICES_MAX,
                                                      version_error, sizeof(version_error));
                if (g_version_count > 0) {
                    g_version_package = package;
                    g_version_selected = first_stable_version();
                    g_version_scroll = 0;
                    g_versions_screen = true;
                    draw_versions(&ui);
                } else {
                    set_status("Versions failed: %s", version_error);
                    draw_shop(&ui);
                }
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
        } else if ((nav & HidNpadButton_Left) || key_left) {
            if (g_sidebar_focus) {
                /* already at sidebar; keep focus */
                changed = true;
            } else {
                /* Move focus to sidebar when at left edge of grid, else move in grid. */
                const int col = g_list_view ? 0 : (g_selected % VISIBLE_COLUMNS);
                if (!g_list_view && col == 0) {
                    g_sidebar_focus = true;
                    if (g_filter == FILTER_UPDATES) g_sidebar_selected = SIDEBAR_NAV_UPDATES;
                    else if (g_filter == FILTER_INSTALLED) g_sidebar_selected = SIDEBAR_NAV_INSTALLED;
                    else if (g_filter == FILTER_NOT_INSTALLED) g_sidebar_selected = SIDEBAR_NAV_AVAILABLE;
                    else if (g_filter == FILTER_FAVORITES) g_sidebar_selected = SIDEBAR_NAV_FAVORITES;
                    else if (g_filter == FILTER_DISCOVER) g_sidebar_selected = SIDEBAR_NAV_DISCOVER;
                    else if (g_category >= CAT_SYSTEM) g_sidebar_selected = SIDEBAR_NAV_CATEGORY_FIRST + (g_category - CAT_SYSTEM);
                    else g_sidebar_selected = SIDEBAR_NAV_ALL;
                    changed = true;
                } else {
                    move_selection(-1);
                    changed = true;
                }
            }
        } else if ((nav & HidNpadButton_Right) || key_right) {
            if (g_sidebar_focus) {
                g_sidebar_focus = false;
                changed = true;
            } else {
                move_selection(1);
                changed = true;
            }
        } else if ((nav & HidNpadButton_Up) || key_up) {
            if (g_sidebar_focus) {
                g_sidebar_selected--;
                if (g_sidebar_selected < 0) g_sidebar_selected = 0;
                changed = true;
            } else {
                move_selection(-selection_step);
                changed = true;
            }
        } else if ((nav & HidNpadButton_Down) || key_down) {
            if (g_sidebar_focus) {
                g_sidebar_selected++;
                if (g_sidebar_selected >= SIDEBAR_NAV_COUNT) g_sidebar_selected = SIDEBAR_NAV_COUNT - 1;
                changed = true;
            } else {
                move_selection(selection_step);
                changed = true;
            }
        } else if ((down & HidNpadButton_X) || key_context) {
            if (visible_count()) {
                g_context_menu = true;
                g_context_selected = 0;
                draw_context(&ui);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
        } else if ((down & HidNpadButton_ZR) || key_delete) {
            HbPackage* package = visible_package(g_selected);
            if (package) {
                request_delete_package(package);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
        } else if ((down & HidNpadButton_Minus) || key_view) {
            g_list_view = !g_list_view;
            g_settings.list_view = g_list_view ? 1 : 0;
            g_scroll_page = visible_count() ? g_selected / view_page_size() : 0;
            char view_error[128] = {0};
            if (settings_save(SETTINGS_PATH, &g_settings, view_error, sizeof(view_error)) != 0)
                set_status("Could not save view: %s", view_error);
            changed = true;
        } else if (down & HidNpadButton_Y) {
            HbPackage* package = visible_package(g_selected);
            if (package) {
                toggle_mark(package);
                changed = true;
            }
        } else if ((down & HidNpadButton_L) || key_test) {
            /* L toggles the transfer panel; press again returns to All */
            if (g_show_transfer_panel) {
                g_show_transfer_panel = false;
                g_filter = FILTER_ALL;
                g_category = CAT_ALL;
                invalidate_visible();
                clamp_selection();
            } else {
                open_transfer_panel(g_transfer_tab);
            }
            changed = true;
        } else if (down & HidNpadButton_R) {
            update_all_apps(&pad);
            memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
            continue;
        } else if ((down & HidNpadButton_A) || key_accept) {
            if (g_sidebar_focus) {
                activate_sidebar_index(g_sidebar_selected);
                memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
                continue;
            }
            if (visible_count()) {
                HbPackage* package = visible_package(g_selected);
                if (package) {
                    install_selected_or_current(package, &pad);
                    changed = true;
                }
            }
        }

        memcpy(g_previous_keys, keyboard.keys, sizeof(g_previous_keys));
        if (changed)
            draw_shop(&ui);
    }

    save_nav_state_now();
    catalog_sync_shutdown();
    icon_prefetch_shutdown();
    free_icons();
    if (g_screen_off)
        appletSetLcdBacklightOffEnabled(false);
    if (g_keep_awake)
        appletSetMediaPlaybackState(false);
    if (g_transfer_server) { transfer_server_stop(g_transfer_server); g_transfer_server = NULL; }
    mtp_server_stop();
    if (g_network_ready)
        nifmExit();
    http_global_exit();
    log_event("STOP SW2 Store %s", APP_VERSION);
    log_close();
    ui_exit(&ui);
    return 0;
}




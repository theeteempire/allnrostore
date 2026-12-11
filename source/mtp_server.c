// SPDX-License-Identifier: MIT
// All NRO Store — USB (MTP) transfer backend implementation.
//
// Thread model: one worker owns the USB device-mode session and the MTP
// responder. tp_init() is blocking (it probes the console's undocumented
// usb:ds shapes), so it runs on the worker, never on the render thread.
#include "mtp_server.h"

#include <stdio.h>
#include <string.h>

#include <switch.h>

#include "usbmtp/mtp.h"
#include "usbmtp/status.h"
#include "usbmtp/transport.h"

static volatile int g_stop;
static Thread g_worker;
static bool g_thread_live;
static bool g_running;
static bool g_status_ready;
static char g_root[64] = "sdmc:/";
static char g_error[192];
static mtp_config_t g_cfg;

static void copy_string(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0)
        return;
    if (!src)
        src = "";
    const size_t length = strlen(src);
    const size_t take = length < cap - 1 ? length : cap - 1;
    memcpy(dst, src, take);
    dst[take] = '\0';
}

static void set_error(const char* text) {
    copy_string(g_error, sizeof(g_error), text);
}

static void worker_main(void* arg) {
    (void)arg;
    status_init();
    g_status_ready = true;

    if (!mtp_init(&g_cfg)) {
        set_error("USB: not enough memory for the transfer buffers.");
        status_set_error("%s", g_error);
        g_running = false;
        return;
    }

    const uint32_t result = tp_init();
    if (result != (uint32_t)TP_OK) {
        const char* step = tp_last_step();
        char message[192];
        snprintf(message, sizeof(message),
                 "USB unavailable (step: %s, result 0x%08x).",
                 (step && step[0]) ? step : "init", tp_last_result());
        set_error(message);
        status_set_error("%s", message);
        mtp_exit();
        g_running = false;
        return;
    }

    status_log("USB device ready, waiting for the PC");
    mtp_run();

    tp_exit();
    mtp_exit();
    g_running = false;
}

int mtp_server_start(const char* root_path, char* err, size_t err_size) {
    if (g_running || g_thread_live)
        return 0;

    memset(&g_cfg, 0, sizeof(g_cfg));
    if (root_path && root_path[0])
        copy_string(g_root, sizeof(g_root), root_path);
    g_stop = 0;
    g_error[0] = '\0';

    g_cfg.root_path = g_root;
    g_cfg.storage_desc = "SD Card";
    g_cfg.manufacturer = "theeteempire";
    g_cfg.model = "All NRO Store";
    g_cfg.friendly_name = "All NRO Store";
#ifdef APP_VERSION
    g_cfg.version = APP_VERSION;
#else
    g_cfg.version = "4.2.1";
#endif
    g_cfg.serial = "ALLNROSTORE01";
    g_cfg.stop = &g_stop;

    tp_set_serial(g_cfg.serial);
    tp_set_stop_flag(&g_stop);

    if (R_FAILED(threadCreate(&g_worker, worker_main, NULL, NULL, 0x20000, 0x2B, -2))) {
        copy_string(err, err_size, "USB: could not create the transfer thread.");
        return -1;
    }
    if (R_FAILED(threadStart(&g_worker))) {
        threadClose(&g_worker);
        copy_string(err, err_size, "USB: could not start the transfer thread.");
        return -1;
    }

    g_thread_live = true;
    g_running = true;
    return 0;
}

void mtp_server_stop(void) {
    if (!g_thread_live)
        return;
    g_stop = 1;
    threadWaitForExit(&g_worker);
    threadClose(&g_worker);
    g_thread_live = false;
    g_running = false;
    g_status_ready = false;
}

bool mtp_server_running(void) {
    return g_running || g_thread_live;
}

void mtp_server_get_status(MtpServerStatus* out) {
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->running = g_running || g_thread_live;
    out->total = UINT64_MAX;
    out->link_mps = 0;

    if (!g_status_ready) {
        out->state = ST_STARTING;
        if (g_error[0])
            copy_string(out->error, sizeof(out->error), g_error);
        return;
    }

    app_status_t status;
    status_snapshot(&status);

    out->state = (int)status.state;
    copy_string(out->error, sizeof(out->error), status.error);
    if (!out->error[0] && g_error[0])
        copy_string(out->error, sizeof(out->error), g_error);
    out->link_mps = status.usb_speed_mps;
    out->configured = status.state >= ST_CONNECTED;
    out->direction = (int)status.dir;
    copy_string(out->name, sizeof(out->name), status.name);
    out->done = status.done;
    out->total = status.total;
    out->bytes_to_pc = status.bytes_to_pc;
    out->bytes_to_switch = status.bytes_to_switch;
    out->files_to_pc = status.files_to_pc;
    out->files_to_switch = status.files_to_switch;

    const uint64_t now = status_now_ms();
    if (status.start_ms && now > status.start_ms)
        out->elapsed_ms = now - status.start_ms;
    if (out->elapsed_ms > 0 && out->done > 0 && out->done != UINT64_MAX)
        out->speed_bps = out->done * 1000ull / out->elapsed_ms;
}

const char* mtp_server_link_label(uint32_t mps) {
    if (mps >= 1024)
        return "SuperSpeed";
    if (mps >= 512)
        return "High-Speed";
    if (mps > 0)
        return "Full-Speed";
    return "No link";
}

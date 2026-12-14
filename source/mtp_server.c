// SPDX-License-Identifier: MIT
// All NRO Store — USB (MTP) transfer backend implementation.
//
// Thread model, matching NS2xUSBDirect (the app that is known to enumerate on
// Switch 2 hardware):
//   UI thread - status_init(), mtp_init(), tp_init() (usb:ds session + device
//               descriptors + usbDsEnable), and tp_exit()/mtp_exit() after the
//               worker has joined.
//   worker    - mtp_run() only: the blocking MTP responder.
//
// The previous version ran tp_init() on the worker thread. Windows then saw a
// half-configured device ("USB device not recognized" / a WPD entry keyed by
// port path instead of a serial number), which is why device mode never
// enumerated. Opening usb:ds on the UI thread before the worker exists is the
// sequence NS2x uses.
#include "mtp_server.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <switch.h>

#include "usbmtp/mtp.h"
#include "usbmtp/vendor_srv.h"
#include "usbmtp/transport.h"
#include "usbmtp/status.h"
#include "usbmtp/transport.h"

#define USB_LOG_PATH "sdmc:/allnrostore/usb.log"
#define USB_LOG_LIMIT (192 * 1024)

static volatile int g_stop;
static Thread g_vendor_thread;
static bool g_vendor_live;
static Thread g_worker;
static bool g_thread_live;
static bool g_initialized;   // mtp_init + tp_init succeeded
static bool g_running;       // worker is alive
static volatile bool g_worker_done;
static bool g_status_ready;
static char g_root[64] = "sdmc:/";
static char g_error[192];
static char g_serial[32] = "ALLNROSTORE001";
static mtp_config_t g_cfg;
static int g_logged_state = -1;
static uint32_t g_logged_log_head = 0;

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

/* Append one line to sdmc:/allnrostore/usb.log. The log survives a crash and
 * can be fetched from a PC at http://<switch>:7777/api/usb.log, so a device
 * that does not enumerate leaves evidence instead of a generic Windows error. */
static void usb_logv(const char* format, va_list args) {
    FILE* file = fopen(USB_LOG_PATH, "a");
    if (!file)
        return;
    const unsigned long long ms = status_now_ms();
    fprintf(file, "[%llu.%03llu] ", ms / 1000ull, ms % 1000ull);
    vfprintf(file, format, args);
    fputc('\n', file);
    fclose(file);
}

static void usb_log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    usb_logv(format, args);
    va_end(args);
}

void mtp_server_log(const char* format, ...) {
    va_list args;
    va_start(args, format);
    usb_logv(format, args);
    va_end(args);
}

static void usb_log_trim(void) {
    FILE* file = fopen(USB_LOG_PATH, "rb");
    if (!file)
        return;
    if (fseek(file, 0, SEEK_END) == 0 && ftell(file) > USB_LOG_LIMIT)
        remove(USB_LOG_PATH);
    fclose(file);
}

static void read_serial(char* out, size_t size) {
    /* Fixed ASCII serial, matching the working NS2xUSBDirect binary
     * (NS2USBDIRECT001) pattern instead of the console serial. */
    copy_string(out, size, "ALLNROSTORE001");
}

static void vendor_main(void* arg) {
    (void)arg;
    vendor_srv_run(&g_stop);
}

static void worker_main(void* arg) {
    (void)arg;
    usb_log("worker: mtp_run starting");
    mtp_run();
    usb_log("worker: mtp_run exited");
    g_worker_done = true;
}

int mtp_server_start(const char* root_path, char* err, size_t err_size) {
    if (g_initialized || g_thread_live)
        return 0;

    memset(&g_cfg, 0, sizeof(g_cfg));
    if (root_path && root_path[0])
        copy_string(g_root, sizeof(g_root), root_path);
    g_stop = 0;
    g_worker_done = false;
    g_error[0] = '\0';
    g_logged_state = -1;
    g_logged_log_head = 0;

    read_serial(g_serial, sizeof(g_serial));

    g_cfg.root_path = g_root;
    g_cfg.storage_desc = "SD Card";
    g_cfg.manufacturer = "Nintendo";
    g_cfg.model = "Switch 2";
    g_cfg.friendly_name = "Nintendo Switch 2";
#ifdef APP_VERSION
    g_cfg.version = APP_VERSION;
#else
    g_cfg.version = "4.4.22";
#endif
    g_cfg.serial = g_serial;
    g_cfg.stop = &g_stop;

    tp_set_serial(g_cfg.serial);
    tp_set_stop_flag(&g_stop);

    /* No SD log I/O before tp_init (matches NS2x clean bring-up); the start
     * line is written after tp_init succeeds below. */
    status_init();
    g_status_ready = true;

    if (!mtp_init(&g_cfg)) {
        set_error("USB: not enough memory for the transfer buffers.");
        status_set_error("%s", g_error);
        usb_log("mtp_init failed");
        g_status_ready = false;
        copy_string(err, err_size, g_error);
        return -1;
    }

    const uint64_t init_started = status_now_ms();
    const uint32_t result = tp_init();
    if (result != (uint32_t)TP_OK) {
        const char* step = tp_last_step();
        const uint32_t code = tp_last_result();
        char message[192];
        snprintf(message, sizeof(message),
                 "USB setup failed at \"%s\" (error %04u-%04u, 0x%08x).",
                 (step && step[0]) ? step : "init",
                 2000u + (unsigned)R_MODULE(code),
                 (unsigned)R_DESCRIPTION(code), code);
        set_error(message);
        status_set_error("%s", message);
        usb_log("tp_init FAILED: step=%s result=0x%08x (%s)", step ? step : "?",
                code, message);
        /* tp_exit() is not safe when usbDsInitialize itself failed, so only
         * the MTP buffers are released here (NS2xUSBDirect does the same). */
        mtp_exit();
        g_status_ready = false;
        copy_string(err, err_size, message);
        return -1;
    }

    usb_log_trim();
    usb_log("=== USB device mode start (All NRO Store %s) serial=%s ===",
            g_cfg.version, g_cfg.serial);
    usb_log("tp_init OK (%llu ms): usb:ds enabled, descriptors registered",
            (unsigned long long)(status_now_ms() - init_started));
    {
        char setup_info[256];
        tp_setup_info(setup_info, sizeof(setup_info));
        usb_log("setup: %s", setup_info);
    }
    status_log("USB device ready, waiting for the PC");

    if (R_FAILED(threadCreate(&g_worker, worker_main, NULL, NULL, 0x20000, 0x2B, -2))) {
        tp_exit();
        mtp_exit();
        set_error("USB: could not create the transfer thread.");
        status_set_error("%s", g_error);
        usb_log("threadCreate failed");
        g_status_ready = false;
        copy_string(err, err_size, g_error);
        return -1;
    }
    if (R_FAILED(threadStart(&g_worker))) {
        threadClose(&g_worker);
        tp_exit();
        mtp_exit();
        set_error("USB: could not start the transfer thread.");
        status_set_error("%s", g_error);
        usb_log("threadStart failed");
        g_status_ready = false;
        copy_string(err, err_size, g_error);
        return -1;
    }

    if (tp_vendor_ready()) {
        if (R_SUCCEEDED(threadCreate(&g_vendor_thread, vendor_main, NULL, NULL, 0x20000, 0x2B, -2)) &&
            R_SUCCEEDED(threadStart(&g_vendor_thread))) {
            g_vendor_live = true;
            usb_log("vendor interface: responder thread started");
        } else {
            usb_log("vendor interface: responder thread failed");
        }
    } else {
        usb_log("vendor interface: not present, MTP only");
    }
    g_thread_live = true;
    g_initialized = true;
    g_running = true;
    return 0;
}

void mtp_server_stop(void) {
    if (!g_initialized && !g_thread_live) {
        g_running = false;
        return;
    }
    g_stop = 1;
    if (g_vendor_live) {
        threadWaitForExit(&g_vendor_thread);
        threadClose(&g_vendor_thread);
        g_vendor_live = false;
    }
    if (g_thread_live) {
        usb_log("stopping worker");
        threadWaitForExit(&g_worker);
        threadClose(&g_worker);
        g_thread_live = false;
    }
    if (g_initialized) {
        tp_exit();
        mtp_exit();
        g_initialized = false;
    }
    g_running = false;
    g_worker_done = false;
    g_status_ready = false;
    usb_log("=== USB device mode stopped ===");
}

bool mtp_server_running(void) {
    if (g_worker_done && !g_thread_live)
        return false;
    return g_running || g_thread_live;
}

void mtp_server_get_status(MtpServerStatus* out) {
    if (!out)
        return;
    if (g_thread_live && g_worker_done)
        mtp_server_stop();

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

    if (g_logged_state != (int)status.state) {
        g_logged_state = (int)status.state;
        usb_log("state=%d mps=%u err=%s", (int)status.state,
                (unsigned)status.usb_speed_mps,
                status.error[0] ? status.error : "-");
    }

    /* Mirror the vendored MTP/status probe log into usb.log so we can see
     * descriptor/endpoint negotiation details over HTTP. */
    if (status.log_head != g_logged_log_head) {
        uint32_t start = g_logged_log_head;
        if (status.log_head - start > STATUS_LOG_LINES)
            start = status.log_head - STATUS_LOG_LINES;
        for (uint32_t i = start; i < status.log_head; i++) {
            const char* line = status.log[i % STATUS_LOG_LINES];
            if (line && line[0])
                usb_log("mtp: %s", line);
        }
        g_logged_log_head = status.log_head;
    }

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

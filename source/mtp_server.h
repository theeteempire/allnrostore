// SPDX-License-Identifier: MIT
// All NRO Store — USB (MTP) transfer backend.
//
// Bridges the vendored OunceMTP responder (ISC license, see
// source/usbmtp/NOTICE-OunceMTP-ISC.txt) into the app. It is deliberately
// independent from the HTTP server on port 7777: the Wi-Fi path keeps its own
// state, threads and statistics, so enabling USB cannot regress it.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool running;              // worker thread alive
    bool configured;           // the PC picked the device up at least once
    int state;                 // mirrors app_state_t (0 starting .. 5 error)
    char error[192];
    uint32_t link_mps;         // 1024 = SuperSpeed, 512 = High-Speed, 0 = detached
    int direction;             // 0 none, 1 to PC, 2 to Switch, 3 copy
    char name[96];
    unsigned long long done;
    unsigned long long total;  // UINT64_MAX when unknown
    unsigned long long bytes_to_pc;
    unsigned long long bytes_to_switch;
    uint32_t files_to_pc;
    uint32_t files_to_switch;
    unsigned long long speed_bps;   // computed from the current/last transfer
    unsigned long long elapsed_ms;
} MtpServerStatus;

// Starts USB device mode. The usb:ds session is opened here, on the caller's
// (UI) thread, exactly like NS2xUSBDirect: libnx/libounce device mode is much
// happier when usbDsInitialize/usbDsEnable run before the responder thread
// exists. The worker only serves MTP. Returns 0 when device mode is up, -1
// otherwise with a message in err.
int mtp_server_start(const char* root_path, char* err, size_t err_size);
void mtp_server_stop(void);
bool mtp_server_running(void);
/* Append a diagnostic line to usb.log (same file mtp_server itself uses). */
void mtp_server_log(const char* format, ...);

// Snapshot for the render thread; never blocks on a transfer.
void mtp_server_get_status(MtpServerStatus* out);

// "SuperSpeed" / "High-Speed" / "Full-Speed" / "No link".
const char* mtp_server_link_label(uint32_t mps);

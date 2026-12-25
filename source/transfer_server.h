// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ui.h"

#define TS_MAX_JOBS 24

typedef struct {
    char name[128];
    char path[512];
    unsigned long long bytes_done;
    unsigned long long bytes_total;
    unsigned long long bps;
    int direction; /* 0=download(from switch), 1=upload(to switch) */
    int active;
    int done;
    int failed;
} TransferJobInfo;

#define TS_HIST 60  /* 60 seconds, like SW2Transfer */

typedef struct {
    bool running;
    bool listening;
    uint16_t port;
    char bind_ip[64];
    char pair_code[17];
    char last_error[128];

    /* transfer stats (updated by server thread) */
    volatile uint64_t bytes_sent;
    volatile uint64_t bytes_recv;
    volatile uint64_t speed_bps;
    volatile int active_transfers;

    int job_count;
    TransferJobInfo jobs[TS_MAX_JOBS];

    /* speed history (bytes/sec), oldest..newest */
    unsigned int hist_down[TS_HIST];
    unsigned int hist_up[TS_HIST];
    int hist_count;
} TransferServerStatus;

typedef struct TransferServer TransferServer;

int transfer_server_start(TransferServer** out, uint16_t port, char* err, size_t err_size);
void transfer_server_stop(TransferServer* server);
void transfer_server_get_status(TransferServer* server, TransferServerStatus* out);
void transfer_server_capture_frame(TransferServer* server, const unsigned int* pixels, unsigned int stride_pixels);
bool transfer_server_remote_wanted(TransferServer* server);

/* Provide the latest frame for /api/screen.bmp. The server copies it. */
void transfer_server_publish_frame(TransferServer* server, const Ui* ui);

/* Queue a remote input event (consumed by main loop). Returns false if full. */
bool transfer_server_poll_input(TransferServer* server, uint64_t* buttons_down,
                                int* touch_x, int* touch_y, bool* touch_tap);
void transfer_server_push_button(TransferServer* server, uint64_t buttons);
void transfer_server_push_touch_tap(TransferServer* server, int x, int y);

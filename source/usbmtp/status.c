/*
 * OunceMTP - shared status between the MTP worker thread and the UI.
 * SPDX-License-Identifier: ISC
 *
 * The worker writes, the UI thread snapshots once per frame. A single mutex
 * is plenty: progress updates happen once per 1 MiB chunk, not per byte.
 */
#include "status.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef __SWITCH__
#include <switch.h>
static Mutex g_lock;
#define LOCK()   mutexLock(&g_lock)
#define UNLOCK() mutexUnlock(&g_lock)
uint64_t status_now_ms(void) { return armTicksToNs(armGetSystemTick()) / 1000000ull; }
#else
#include <pthread.h>
#include <time.h>
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&g_lock)
#define UNLOCK() pthread_mutex_unlock(&g_lock)
uint64_t status_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}
#endif

static app_status_t g_st;
static uint64_t     g_turbo_last_ms;

void status_init(void)
{
#ifdef __SWITCH__
    mutexInit(&g_lock);
#endif
    memset(&g_st, 0, sizeof(g_st));
    g_turbo_last_ms = 0;
}

void status_set_state(app_state_t s)
{
    LOCK();
    /* A transfer in progress is a sub-state of an open session. */
    g_st.state = s;
    UNLOCK();
}

void status_set_error(const char *fmt, ...)
{
    va_list ap;
    LOCK();
    va_start(ap, fmt);
    vsnprintf(g_st.error, sizeof(g_st.error), fmt, ap);
    va_end(ap);
    g_st.state = ST_ERROR;
    UNLOCK();
}

void status_set_speed(uint32_t mps)
{
    LOCK();
    g_st.usb_speed_mps = mps;
    UNLOCK();
}

void status_set_mode(xfer_mode_t mode)
{
    LOCK();
    g_st.mode = mode;
    UNLOCK();
}

xfer_mode_t status_get_mode(void)
{
    LOCK();
    xfer_mode_t m = g_st.mode;
    UNLOCK();
    return m;
}

void status_set_lang(ui_lang_t lang)
{
    LOCK();
    g_st.lang = lang;
    UNLOCK();
}

ui_lang_t status_get_lang(void)
{
    LOCK();
    ui_lang_t l = g_st.lang;
    UNLOCK();
    return l;
}

void status_set_net(const char *url, bool active)
{
    LOCK();
    g_st.net_active = active;
    if (url) snprintf(g_st.net_url, sizeof(g_st.net_url), "%s", url);
    else     g_st.net_url[0] = 0;
    UNLOCK();
}

void status_set_tcp_profile(const char *profile)
{
    LOCK();
    if (profile) snprintf(g_st.tcp_profile, sizeof(g_st.tcp_profile), "%s", profile);
    else         g_st.tcp_profile[0] = 0;
    UNLOCK();
}

void status_log(const char *fmt, ...)
{
    va_list ap;
    LOCK();
    char *line = g_st.log[g_st.log_head % STATUS_LOG_LINES];
    va_start(ap, fmt);
    vsnprintf(line, STATUS_LINE_LEN, fmt, ap);
    va_end(ap);
    g_st.log_head++;
    UNLOCK();
}

void status_xfer_begin(xfer_dir_t dir, const char *name, uint64_t total)
{
    LOCK();
    g_st.state = ST_TRANSFER;
    g_st.dir = dir;
    snprintf(g_st.name, sizeof(g_st.name), "%s", name);
    g_st.done = 0;
    g_st.done_usb = 0;
    g_st.done_net = 0;
    g_st.total = total;
    g_st.start_ms = status_now_ms();
    UNLOCK();
}

void status_xfer_progress(uint64_t done)
{
    LOCK();
    g_st.done = done;
    g_st.done_usb = done;
    UNLOCK();
}

void status_xfer_add(uint64_t delta)
{
    LOCK();
    g_st.done += delta;
    UNLOCK();
}

void status_xfer_end(bool ok)
{
    LOCK();
    if (ok) {
        if (g_st.dir == DIR_TO_PC)      { g_st.bytes_to_pc += g_st.done;     g_st.files_to_pc++; }
        if (g_st.dir == DIR_TO_SWITCH)  { g_st.bytes_to_switch += g_st.done; g_st.files_to_switch++; }
    }
    if (g_st.net_clients == 0) {
        g_st.dir = DIR_NONE;
        if (g_st.state == ST_TRANSFER) g_st.state = ST_SESSION;
    }
    UNLOCK();
}

void status_net_begin(xfer_dir_t dir, const char *name, uint64_t total)
{
    const char *nm = (name && name[0]) ? name : "Transfer";
    LOCK();
    bool same_turbo = g_st.turbo_active && g_st.dir == dir && strcmp(g_st.name, nm) == 0;
    if (g_st.net_clients == 0 && !same_turbo) {
        g_st.dir = dir;
        snprintf(g_st.name, sizeof(g_st.name), "%s", nm);
        g_st.done = 0;
        g_st.done_usb = 0;
        g_st.done_net = 0;
        g_st.total = total;
        g_st.start_ms = status_now_ms();
    } else if (total != UINT64_MAX && g_st.total == UINT64_MAX) {
        g_st.total = total;
    } else if (total != UINT64_MAX && g_st.total != UINT64_MAX && strcmp(g_st.name, nm) != 0) {
        g_st.total += total;
    }
    g_st.turbo_active = true;
    g_turbo_last_ms = status_now_ms();
    g_st.net_clients++;
    UNLOCK();
}

void status_net_add_bytes(xfer_dir_t dir, uint64_t delta)
{
    LOCK();
    g_st.done += delta;
    g_st.done_net += delta;
    g_turbo_last_ms = status_now_ms();
    if (dir == DIR_TO_PC)     g_st.bytes_to_pc += delta;
    if (dir == DIR_TO_SWITCH) g_st.bytes_to_switch += delta;
    UNLOCK();
}

void status_usb_add_bytes(xfer_dir_t dir, uint64_t delta)
{
    LOCK();
    g_st.done += delta;
    g_st.done_usb += delta;
    g_turbo_last_ms = status_now_ms();
    if (dir == DIR_TO_PC)     g_st.bytes_to_pc += delta;
    if (dir == DIR_TO_SWITCH) g_st.bytes_to_switch += delta;
    UNLOCK();
}

void status_net_end(xfer_dir_t dir, bool ok, bool count_file)
{
    LOCK();
    if (ok && count_file) {
        if (dir == DIR_TO_PC)     g_st.files_to_pc++;
        if (dir == DIR_TO_SWITCH) g_st.files_to_switch++;
    }
    if (g_st.net_clients > 0) g_st.net_clients--;
    if (count_file || !ok) g_st.turbo_active = false;
    g_turbo_last_ms = status_now_ms();
    if (g_st.net_clients == 0 && !g_st.turbo_active && g_st.state != ST_TRANSFER) {
        g_st.dir = DIR_NONE;
    }
    UNLOCK();
}

void status_turbo_clear(void)
{
    LOCK();
    g_st.turbo_active = false;
    if (g_st.net_clients == 0 && g_st.state != ST_TRANSFER) {
        g_st.dir = DIR_NONE;
    }
    UNLOCK();
}

void status_snapshot(app_status_t *out)
{
    LOCK();
    /* Auto-clear sticky multi-chunk state if idle > 4s (e.g. crashed client). */
    if (g_st.turbo_active && g_st.net_clients == 0 &&
        status_now_ms() - g_turbo_last_ms > 4000) {
        g_st.turbo_active = false;
        if (g_st.state != ST_TRANSFER) g_st.dir = DIR_NONE;
    }
    *out = g_st;
    UNLOCK();
}

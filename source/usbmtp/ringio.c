/*
 * OunceMTP - Asynchronous ring buffer for high-speed streaming SD I/O.
 * SPDX-License-Identifier: ISC
 */
#include "ringio.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- portable sync wrappers --------------------------------------------- */

#ifdef __SWITCH__
static void sync_init(ringio_t *r)
{
    mutexInit(&r->lock);
    condvarInit(&r->not_full);
    condvarInit(&r->not_empty);
}
static void sync_destroy(ringio_t *r) { (void)r; }
static void sync_lock(ringio_t *r)    { mutexLock(&r->lock); }
static void sync_unlock(ringio_t *r)  { mutexUnlock(&r->lock); }
static void sync_wait_not_full(ringio_t *r)  { condvarWait(&r->not_full, &r->lock); }
static void sync_wait_not_empty(ringio_t *r) { condvarWait(&r->not_empty, &r->lock); }
static void sync_wake_not_full(ringio_t *r)  { condvarWakeAll(&r->not_full); }
static void sync_wake_not_empty(ringio_t *r) { condvarWakeAll(&r->not_empty); }
#else
static void sync_init(ringio_t *r)
{
    pthread_mutex_init(&r->lock, NULL);
    pthread_cond_init(&r->not_full, NULL);
    pthread_cond_init(&r->not_empty, NULL);
}
static void sync_destroy(ringio_t *r)
{
    pthread_mutex_destroy(&r->lock);
    pthread_cond_destroy(&r->not_full);
    pthread_cond_destroy(&r->not_empty);
}
static void sync_lock(ringio_t *r)    { pthread_mutex_lock(&r->lock); }
static void sync_unlock(ringio_t *r)  { pthread_mutex_unlock(&r->lock); }
static void sync_wait_not_full(ringio_t *r)  { pthread_cond_wait(&r->not_full, &r->lock); }
static void sync_wait_not_empty(ringio_t *r) { pthread_cond_wait(&r->not_empty, &r->lock); }
static void sync_wake_not_full(ringio_t *r)  { pthread_cond_broadcast(&r->not_full); }
static void sync_wake_not_empty(ringio_t *r) { pthread_cond_broadcast(&r->not_empty); }
#endif

static bool alloc_buffers(ringio_t *r, bool need_align)
{
    for (uint32_t i = 0; i < RING_SLOTS; i++) {
        r->slots[i] = aligned_alloc(0x1000, RING_SLOT_SZ);
        if (!r->slots[i]) return false;
    }
    if (need_align) {
        r->align_buf = aligned_alloc(0x1000, RING_ALIGN_BLK);
        if (!r->align_buf) return false;
    }
    return true;
}

static void free_buffers(ringio_t *r)
{
    for (uint32_t i = 0; i < RING_SLOTS; i++) {
        free(r->slots[i]);
        r->slots[i] = NULL;
    }
    free(r->align_buf);
    r->align_buf = NULL;
}

/* ---- aligned write helpers ---------------------------------------------- */

static int write_exact(int fd, const uint8_t *p, uint32_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) return (w < 0 && errno) ? errno : ENOSPC;
        p += w;
        n -= (uint32_t)w;
    }
    return 0;
}

static int aligned_write(ringio_t *r, const uint8_t *data, uint32_t n)
{
    if (r->align_len) {
        uint32_t fill = RING_ALIGN_BLK - r->align_len;
        if (n < fill) {
            memcpy(r->align_buf + r->align_len, data, n);
            r->align_len += n;
            return 0;
        }
        memcpy(r->align_buf + r->align_len, data, fill);
        int e = write_exact(r->fd, r->align_buf, RING_ALIGN_BLK);
        if (e) return e;
        r->align_len = 0;
        data += fill;
        n -= fill;
    }
    uint32_t whole = n & ~(RING_ALIGN_BLK - 1u);
    if (whole) {
        int e = write_exact(r->fd, data, whole);
        if (e) return e;
        data += whole;
        n -= whole;
    }
    if (n) {
        memcpy(r->align_buf, data, n);
        r->align_len = n;
    }
    return 0;
}

/* ---- writer thread ------------------------------------------------------ */

static void writer_loop(ringio_t *r)
{
    for (;;) {
        sync_lock(r);
        while (r->count == 0 && !r->eof && !r->abort_flag)
            sync_wait_not_empty(r);

        if (r->abort_flag) {
            sync_unlock(r);
            return;
        }
        if (r->count == 0 && r->eof) {
            sync_unlock(r);
            break;
        }

        uint32_t idx = r->tail;
        uint32_t len = r->lens[idx];
        sync_unlock(r);

        int e = aligned_write(r, r->slots[idx], len);

        sync_lock(r);
        r->tail = (r->tail + 1) % RING_SLOTS;
        r->count--;
        if (e) {
            r->err = e;
            r->abort_flag = true;
            sync_wake_not_full(r);
            sync_unlock(r);
            return;
        }
        r->total_done += len;
        sync_wake_not_full(r);
        sync_unlock(r);
    }

    if (r->align_len) {
        int e = write_exact(r->fd, r->align_buf, r->align_len);
        r->align_len = 0;
        if (e) {
            sync_lock(r);
            r->err = e;
            sync_unlock(r);
        }
    }
}

#ifdef __SWITCH__
static void writer_entry(void *arg) { writer_loop((ringio_t *)arg); }
#else
static void *writer_entry(void *arg) { writer_loop((ringio_t *)arg); return NULL; }
#endif

bool ring_writer_start(ringio_t *r, int fd)
{
    memset(r, 0, sizeof(*r));
    r->fd = fd;
    if (!alloc_buffers(r, true)) {
        free_buffers(r);
        return false;
    }
    sync_init(r);
#ifdef __SWITCH__
    if (R_FAILED(threadCreate(&r->thread, writer_entry, r, NULL, 0x10000, 0x2B, -2)) ||
        R_FAILED(threadStart(&r->thread))) {
        sync_destroy(r);
        free_buffers(r);
        return false;
    }
#else
    if (pthread_create(&r->thread, NULL, writer_entry, r) != 0) {
        sync_destroy(r);
        free_buffers(r);
        return false;
    }
#endif
    r->thread_started = true;
    return true;
}

uint8_t *ring_writer_acquire(ringio_t *r)
{
    sync_lock(r);
    while (r->count == RING_SLOTS && !r->abort_flag && !r->err)
        sync_wait_not_full(r);
    if (r->abort_flag || r->err) {
        sync_unlock(r);
        return NULL;
    }
    uint8_t *p = r->slots[r->head];
    sync_unlock(r);
    return p;
}

void ring_writer_commit(ringio_t *r, uint32_t len)
{
    if (!len) return;
    sync_lock(r);
    r->lens[r->head] = len;
    r->head = (r->head + 1) % RING_SLOTS;
    r->count++;
    sync_wake_not_empty(r);
    sync_unlock(r);
}

int ring_writer_finish(ringio_t *r, bool abort_now)
{
    if (r->thread_started) {
        sync_lock(r);
        if (abort_now) r->abort_flag = true;
        else           r->eof = true;
        sync_wake_not_empty(r);
        sync_wake_not_full(r);
        sync_unlock(r);
#ifdef __SWITCH__
        threadWaitForExit(&r->thread);
        threadClose(&r->thread);
#else
        pthread_join(r->thread, NULL);
#endif
        r->thread_started = false;
    }
    int err = r->err;
    sync_destroy(r);
    free_buffers(r);
    return err;
}

/* ---- reader thread ------------------------------------------------------ */

static void reader_loop(ringio_t *r)
{
    while (r->read_rem > 0) {
        sync_lock(r);
        while (r->count == RING_SLOTS && !r->abort_flag)
            sync_wait_not_full(r);
        if (r->abort_flag) {
            sync_unlock(r);
            return;
        }
        uint32_t idx = r->head;
        sync_unlock(r);

        uint32_t want = r->read_rem < RING_SLOT_SZ ? (uint32_t)r->read_rem : RING_SLOT_SZ;
        uint32_t got = 0;
        int e = 0;
        while (got < want) {
            ssize_t n = read(r->fd, r->slots[idx] + got, want - got);
            if (n < 0) { e = errno ? errno : EIO; break; }
            if (n == 0) break;
            got += (uint32_t)n;
        }

        sync_lock(r);
        if (e) {
            r->err = e;
            r->eof = true;
            sync_wake_not_empty(r);
            sync_unlock(r);
            return;
        }
        if (got == 0) {
            r->eof = true;
            sync_wake_not_empty(r);
            sync_unlock(r);
            return;
        }
        r->lens[idx] = got;
        r->head = (r->head + 1) % RING_SLOTS;
        r->count++;
        r->read_rem -= got;
        if (got < want) r->eof = true;
        sync_wake_not_empty(r);
        sync_unlock(r);
    }

    sync_lock(r);
    r->eof = true;
    sync_wake_not_empty(r);
    sync_unlock(r);
}

#ifdef __SWITCH__
static void reader_entry(void *arg) { reader_loop((ringio_t *)arg); }
#else
static void *reader_entry(void *arg) { reader_loop((ringio_t *)arg); return NULL; }
#endif

bool ring_reader_start(ringio_t *r, int fd, uint64_t length)
{
    memset(r, 0, sizeof(*r));
    r->fd = fd;
    r->read_rem = length;
    if (!alloc_buffers(r, false)) {
        free_buffers(r);
        return false;
    }
    sync_init(r);
#ifdef __SWITCH__
    if (R_FAILED(threadCreate(&r->thread, reader_entry, r, NULL, 0x10000, 0x2B, -2)) ||
        R_FAILED(threadStart(&r->thread))) {
        sync_destroy(r);
        free_buffers(r);
        return false;
    }
#else
    if (pthread_create(&r->thread, NULL, reader_entry, r) != 0) {
        sync_destroy(r);
        free_buffers(r);
        return false;
    }
#endif
    r->thread_started = true;
    return true;
}

const uint8_t *ring_reader_acquire(ringio_t *r, uint32_t *out_len)
{
    *out_len = 0;
    sync_lock(r);
    while (r->count == 0 && !r->eof && !r->abort_flag)
        sync_wait_not_empty(r);
    if (r->count == 0) {
        sync_unlock(r);
        return NULL;
    }
    uint32_t idx = r->tail;
    *out_len = r->lens[idx];
    sync_unlock(r);
    return r->slots[idx];
}

void ring_reader_release(ringio_t *r)
{
    sync_lock(r);
    r->tail = (r->tail + 1) % RING_SLOTS;
    r->count--;
    sync_wake_not_full(r);
    sync_unlock(r);
}

int ring_reader_finish(ringio_t *r)
{
    if (r->thread_started) {
        sync_lock(r);
        r->abort_flag = true;
        sync_wake_not_full(r);
        sync_wake_not_empty(r);
        sync_unlock(r);
#ifdef __SWITCH__
        threadWaitForExit(&r->thread);
        threadClose(&r->thread);
#else
        pthread_join(r->thread, NULL);
#endif
        r->thread_started = false;
    }
    int err = r->err;
    sync_destroy(r);
    free_buffers(r);
    return err;
}

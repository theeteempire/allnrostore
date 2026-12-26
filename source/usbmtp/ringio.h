/*
 * OunceMTP - Asynchronous ring buffer for high-speed streaming SD I/O.
 * SPDX-License-Identifier: ISC
 *
 * Decouples network/USB I/O from SD card I/O using an 8 MiB page-aligned ring
 * buffer (8 x 1 MiB slots) and a dedicated background SD thread, keeping TCP
 * windows and USB pipes saturated even when the SD card pauses for flash GC.
 */
#ifndef OUNCEMTP_RINGIO_H
#define OUNCEMTP_RINGIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __SWITCH__
#include <switch.h>
#else
#include <pthread.h>
#endif

#define RING_SLOTS      8u
#define RING_SLOT_SZ    (1u << 20)   /* 1 MiB per slot -> 8 MiB ring */
#define RING_ALIGN_BLK  (64u << 10)  /* 64 KiB SD write/read alignment */

typedef struct {
    int       fd;
    uint8_t  *slots[RING_SLOTS];
    uint32_t  lens[RING_SLOTS];
    uint32_t  head;       /* producer index */
    uint32_t  tail;       /* consumer index */
    uint32_t  count;      /* filled slots   */
    bool      eof;
    bool      abort_flag;
    int       err;        /* errno from SD thread (0 = ok) */
    uint64_t  total_done;

    /* For reader mode */
    uint64_t  read_rem;

    /* Staging buffer for 64 KiB aligned SD writes */
    uint8_t  *align_buf;
    uint32_t  align_len;

#ifdef __SWITCH__
    Mutex     lock;
    CondVar   not_full;
    CondVar   not_empty;
    Thread    thread;
#else
    pthread_mutex_t lock;
    pthread_cond_t  not_full;
    pthread_cond_t  not_empty;
    pthread_t       thread;
#endif
    bool      thread_started;
} ringio_t;

/* ---- Writer: producer fills slots from network/USB, thread writes to fd ---- */
bool ring_writer_start(ringio_t *r, int fd);
/* Acquires a 1 MiB slot to fill directly (zero copy). Returns NULL on error/abort. */
uint8_t *ring_writer_acquire(ringio_t *r);
/* Commits `len` bytes written into the acquired slot (0 < len <= RING_SLOT_SZ). */
void ring_writer_commit(ringio_t *r, uint32_t len);
/* Signals EOF (or abort if `abort_now`), waits for SD thread to flush, frees buffers.
 * Returns 0 on success or an errno value on failure. */
int  ring_writer_finish(ringio_t *r, bool abort_now);

/* ---- Reader: thread pre-fetches from fd, consumer sends slots to network ---- */
bool ring_reader_start(ringio_t *r, int fd, uint64_t length);
/* Acquires the next filled slot. Returns NULL at EOF or error (`*out_len = 0`). */
const uint8_t *ring_reader_acquire(ringio_t *r, uint32_t *out_len);
/* Releases the acquired slot back to the SD pre-fetch thread. */
void ring_reader_release(ringio_t *r);
/* Stops the SD thread, frees buffers. Returns 0 on success or errno on failure. */
int  ring_reader_finish(ringio_t *r);

#endif

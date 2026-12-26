/*
 * OunceMTP - Shared open-file pool for concurrent USB MTP + Wi-Fi/LAN transfers.
 * SPDX-License-Identifier: ISC
 *
 * Horizon OS enforces exclusive write locks per file path on sdmc:/, so multiple
 * TCP streams and the USB MTP worker cannot each open() the same file for write.
 * This pool keeps one open fd per active file (indexed by slot_id 0..3) guarded
 * by a per-slot I/O mutex, allowing 4 TCP streams + 1 USB bulk stream to write
 * or read chunks of the exact same file in parallel.
 */
#ifndef OUNCEMTP_SHARED_FILE_H
#define OUNCEMTP_SHARED_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SF_MAX_SLOTS 4
#define SF_PATH_MAX  1024

void        sf_init(void);
void        sf_close_all(void);
void        sf_abort_all(void);
int         sf_open_stage(const char *path, uint64_t total);

/* Opens (or reuses an already-open slot for) `path`. Returns slot_id 0..3 or -1.
 * If `read_only` is true, fills `*out_size` with file size when non-NULL. */
int         sf_open(const char *path, uint64_t expected_total, bool read_only, uint64_t *out_size);

/* Writes `len` bytes at `offset` in `slot`. Returns 0 on success or errno. */
int         sf_write_at(int slot, uint64_t offset, const uint8_t *data, uint32_t len);

/* Reads up to `len` bytes at `offset` in `slot`. Returns 0 on success or errno. */
int         sf_read_at(int slot, uint64_t offset, uint8_t *dst, uint32_t len, uint32_t *out_got);

/* Returns true if `slot` is valid and open; optionally copies its display name. */
bool        sf_info(int slot, bool *is_read_only, uint64_t *file_size, char *name_out, size_t name_sz);

/* Closes and releases a slot by slot_id or by path. */
bool        sf_commit_slot(int slot, uint64_t *out_bytes, char *name_out, size_t name_sz);
bool        sf_commit_path(const char *path, uint64_t *out_bytes, char *name_out, size_t name_sz);

/* Aborts a slot: closes it and deletes the incomplete file if opened for write. */
bool        sf_abort_slot(int slot);

#endif

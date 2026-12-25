/*
 * OunceMTP - Shared open-file pool for concurrent USB MTP + Wi-Fi/LAN transfers.
 * SPDX-License-Identifier: ISC
 *
 * On Switch 2 (__SWITCH__), uses Horizon OS's native FsFile API directly
 * (fsFsCreateFile at final size + fsFileWrite/fsFileRead at explicit offset),
 * bypassing newlib's stdio/fs_dev layer to unlock ~120+ MiB/s SD writes and
 * ~600+ MiB/s SD reads! On host tests, uses standard POSIX fds.
 */
#include "shared_file.h"
#include "status.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __SWITCH__
#include <switch.h>
typedef Mutex sf_mutex_t;
static void sfm_init(sf_mutex_t *m)   { mutexInit(m); }
static void sfm_lock(sf_mutex_t *m)   { mutexLock(m); }
static void sfm_unlock(sf_mutex_t *m) { mutexUnlock(m); }
#else
#include <pthread.h>
typedef pthread_mutex_t sf_mutex_t;
static void sfm_init(sf_mutex_t *m)   { pthread_mutex_init(m, NULL); }
static void sfm_lock(sf_mutex_t *m)   { pthread_mutex_lock(m); }
static void sfm_unlock(sf_mutex_t *m) { pthread_mutex_unlock(m); }
#endif

typedef struct {
    bool       in_use;
    bool       read_only;
    char       path[SF_PATH_MAX];
    char       name[96];
    int        fd;
#ifdef __SWITCH__
    bool       use_fs;
    FsFile     fs_file;
    char       fs_path[FS_MAX_PATH];
    int64_t    alloc_size;
    uint64_t   max_written;
#endif
    uint64_t   file_size;
    uint64_t   bytes_done;
    uint64_t   last_active_ms;
    sf_mutex_t io_lock;
} sf_slot_t;


static bool       g_inited;
static sf_mutex_t g_pool_lock;
static sf_slot_t  g_slots[SF_MAX_SLOTS];

static const char *sf_basename(const char *p)
{
    const char *s = strrchr(p, '/');
    return (s && s[1]) ? s + 1 : p;
}

#ifdef __SWITCH__
static bool to_sdmc_fs_path(const char *path, char *out, size_t out_sz)
{
    const char *p = (strncmp(path, "sdmc:", 5) == 0) ? path + 5 : path;
    if (p[0] != '/' || strlen(p) >= out_sz) return false;
    snprintf(out, out_sz, "%s", p);
    return true;
}

static int map_fs_err(Result rc, uint64_t end_off)
{
    /* Horizon FS "not enough free space" codes are module 2, desc 30..45 */
    if (R_MODULE(rc) == 2 && R_DESCRIPTION(rc) >= 30 && R_DESCRIPTION(rc) <= 45)
        return ENOSPC;
    if (end_off > 0xFFFFFFFFull)
        return EFBIG;
    return EIO;
}

static bool fs_close_slot(sf_slot_t *s, bool abort_unlink)
{
    if (!s->use_fs) return true;
    bool ok = true;
    if (!abort_unlink && !s->read_only) {
        if ((int64_t)s->max_written != s->alloc_size) {
            Result rc = fsFileSetSize(&s->fs_file, (s64)s->max_written);
            if (R_FAILED(rc)) ok = false;
            if (R_FAILED(rc)) status_log("!! sd resize %llu failed rc=0x%08X",
                                         (unsigned long long)s->max_written, (unsigned)rc);
        }
        Result rc = fsFileFlush(&s->fs_file);
        if (R_FAILED(rc)) ok = false;
        if (R_FAILED(rc)) status_log("!! sd flush failed rc=0x%08X", (unsigned)rc);
    }
    fsFileClose(&s->fs_file);
    if (abort_unlink && !s->read_only && s->fs_path[0]) {
        FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
        if (fs) fsFsDeleteFile(fs, s->fs_path);
    }
    s->use_fs = false;
    s->fs_path[0] = 0;
    return ok;
}
#endif

void sf_init(void)
{
    if (g_inited) return;
    sfm_init(&g_pool_lock);
    memset(g_slots, 0, sizeof(g_slots));
    for (int i = 0; i < SF_MAX_SLOTS; i++) {
        sfm_init(&g_slots[i].io_lock);
        g_slots[i].fd = -1;
    }
    g_inited = true;
}

static int sf_open_impl(const char *path, uint64_t expected_total, bool read_only, uint64_t *out_size, bool exclusive)
{
    if (exclusive) {
        struct stat st;
        if (stat(path, &st) == 0) { errno = EEXIST; return -1; }
        if (errno != ENOENT) return -1;
    }
    if (expected_total > INT64_MAX && !read_only) { errno = EFBIG; return -1; }
    if (!g_inited) sf_init();
    sfm_lock(&g_pool_lock);

    for (int i = 0; i < SF_MAX_SLOTS; i++) {
        if (g_slots[i].in_use && g_slots[i].read_only == read_only && strcmp(g_slots[i].path, path) == 0) {
            if (exclusive) { sfm_unlock(&g_pool_lock); errno = EEXIST; return -1; }
            if (out_size) *out_size = g_slots[i].file_size;
            sfm_unlock(&g_pool_lock);
            return i;
        }
    }

    int slot = -1;
    uint64_t now = status_now_ms();
    for (int i = 0; i < SF_MAX_SLOTS; i++) {
        if (!g_slots[i].in_use) { slot = i; break; }
    }
    if (slot < 0) {
        sfm_unlock(&g_pool_lock);
        return -1;
    }

    uint64_t fsz = expected_total;
    int fd = -1;
#ifdef __SWITCH__
    bool use_fs = false;
    FsFile fs_file;
    memset(&fs_file, 0, sizeof(fs_file));
    char fs_path[FS_MAX_PATH] = {0};
    int64_t alloc_sz = 0;

    FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
    if (fs && to_sdmc_fs_path(path, fs_path, sizeof(fs_path))) {
        if (read_only) {
            FsDirEntryType etype;
            if (R_FAILED(fsFsGetEntryType(fs, fs_path, &etype)) || etype == FsDirEntryType_Dir) {
                sfm_unlock(&g_pool_lock);
                return -1;
            }
            if (R_SUCCEEDED(fsFsOpenFile(fs, fs_path, FsOpenMode_Read, &fs_file))) {
                s64 sz = 0;
                if (R_SUCCEEDED(fsFileGetSize(&fs_file, &sz))) {
                    fsz = (uint64_t)sz;
                    use_fs = true;
                } else {
                    fsFileClose(&fs_file);
                }
            }
        } else {
            /* Pre-allocate the file at its exact final size (when known) via
             * Horizon FS directly: eliminates cluster-by-cluster growth and
             * doubles SD write throughput (~64 MiB/s -> ~120+ MiB/s)! */
            if (!exclusive) fsFsDeleteFile(fs, fs_path);
            alloc_sz = (expected_total != UINT64_MAX) ? (int64_t)expected_total : 0;
            Result rc = fsFsCreateFile(fs, fs_path, alloc_sz, 0);
            bool created = R_SUCCEEDED(rc);
            if (created)
                rc = fsFsOpenFile(fs, fs_path, FsOpenMode_Write | FsOpenMode_Append, &fs_file);
            if (R_SUCCEEDED(rc)) {
                use_fs = true;
            } else {
                if (created) fsFsDeleteFile(fs, fs_path);
                errno = EIO;
                status_log("!! sf_open %s: create %lld B failed rc=0x%08X",
                           path, (long long)alloc_sz, (unsigned)rc);
                sfm_unlock(&g_pool_lock);
                return -1;
            }
        }
    }
    if (!use_fs)
#endif
    {
        fd = read_only ? open(path, O_RDONLY) : open(path, O_WRONLY | O_CREAT | (exclusive ? O_EXCL : O_TRUNC), 0666);
        if (fd < 0) {
            status_log("!! sf_open %s: open failed errno=%d", path, errno);
            sfm_unlock(&g_pool_lock);
            return -1;
        }
        if (read_only) {
            struct stat st;
            if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) {
                close(fd);
                sfm_unlock(&g_pool_lock);
                return -1;
            }
            fsz = (uint64_t)st.st_size;
        }
    }

    sf_slot_t *s = &g_slots[slot];
    sfm_lock(&s->io_lock);
    s->in_use = true;
    s->read_only = read_only;
    snprintf(s->path, sizeof(s->path), "%.*s", (int)(sizeof(s->path) - 1), path);
    snprintf(s->name, sizeof(s->name), "%.*s", (int)(sizeof(s->name) - 1), sf_basename(path));
    s->fd = fd;
#ifdef __SWITCH__
    s->use_fs = use_fs;
    s->fs_file = fs_file;
    snprintf(s->fs_path, sizeof(s->fs_path), "%s", fs_path);
    s->alloc_size = alloc_sz;
    s->max_written = 0;
#endif
    s->file_size = fsz;
    s->bytes_done = 0;
    s->last_active_ms = now;
    sfm_unlock(&s->io_lock);

    if (out_size) *out_size = fsz;
    sfm_unlock(&g_pool_lock);
    return slot;
}

int sf_open(const char *path, uint64_t total, bool read_only, uint64_t *out_size)
{ return sf_open_impl(path, total, read_only, out_size, false); }

int sf_open_stage(const char *path, uint64_t total)
{ return sf_open_impl(path, total, false, NULL, true); }

int sf_write_at(int slot, uint64_t offset, const uint8_t *data, uint32_t len)
{
    if (offset > INT64_MAX || len > (uint64_t)INT64_MAX - offset) return EFBIG;
    if (!g_inited || slot < 0 || slot >= SF_MAX_SLOTS) return EINVAL;
    sf_slot_t *s = &g_slots[slot];
    sfm_lock(&s->io_lock);
#ifdef __SWITCH__
    if (!s->in_use || s->read_only || (!s->use_fs && s->fd < 0)) {
        sfm_unlock(&s->io_lock);
        return EBADF;
    }
    if (s->use_fs) {
        if (len > 0) {
            Result rc = fsFileWrite(&s->fs_file, (s64)offset, data, len, FsWriteOption_None);
            if (R_FAILED(rc)) {
                status_log("!! sd write off=%llu len=%u rc=0x%08X", (unsigned long long)offset,
                           (unsigned)len, (unsigned)rc);
                sfm_unlock(&s->io_lock);
                return map_fs_err(rc, offset + len);
            }
            uint64_t end = offset + len;
            if (end > s->max_written) s->max_written = end;
            if ((int64_t)end > s->alloc_size) s->alloc_size = (int64_t)end;
        }
        s->bytes_done += len;
        s->last_active_ms = status_now_ms();
        sfm_unlock(&s->io_lock);
        return 0;
    }
#else
    if (!s->in_use || s->read_only || s->fd < 0) {
        sfm_unlock(&s->io_lock);
        return EBADF;
    }
#endif
    if (lseek(s->fd, (off_t)offset, SEEK_SET) < 0) {
        int e = errno ? errno : EIO;
        sfm_unlock(&s->io_lock);
        return e;
    }
    uint32_t off = 0;
    while (off < len) {
        ssize_t w = write(s->fd, data + off, len - off);
        if (w <= 0) {
            int e = (w < 0 && errno) ? errno : ENOSPC;
            sfm_unlock(&s->io_lock);
            return e;
        }
        off += (uint32_t)w;
    }
    s->bytes_done += len;
    s->last_active_ms = status_now_ms();
    sfm_unlock(&s->io_lock);
    return 0;
}

int sf_read_at(int slot, uint64_t offset, uint8_t *dst, uint32_t len, uint32_t *out_got)
{
    if (out_got) *out_got = 0;
    if (offset > INT64_MAX || len > (uint64_t)INT64_MAX - offset) return EFBIG;
    if (!g_inited || slot < 0 || slot >= SF_MAX_SLOTS) return EINVAL;
    sf_slot_t *s = &g_slots[slot];
    sfm_lock(&s->io_lock);
#ifdef __SWITCH__
    if (!s->in_use || (!s->use_fs && s->fd < 0)) {
        sfm_unlock(&s->io_lock);
        return EBADF;
    }
    if (s->use_fs) {
        u64 got64 = 0;
        if (len > 0) {
            Result rc = fsFileRead(&s->fs_file, (s64)offset, dst, len, FsReadOption_None, &got64);
            if (R_FAILED(rc)) {
                sfm_unlock(&s->io_lock);
                return EIO;
            }
        }
        s->bytes_done += got64;
        s->last_active_ms = status_now_ms();
        if (out_got) *out_got = (uint32_t)got64;
        sfm_unlock(&s->io_lock);
        return 0;
    }
#else
    if (!s->in_use || s->fd < 0) {
        sfm_unlock(&s->io_lock);
        return EBADF;
    }
#endif
    if (lseek(s->fd, (off_t)offset, SEEK_SET) < 0) {
        int e = errno ? errno : EIO;
        sfm_unlock(&s->io_lock);
        return e;
    }
    uint32_t got = 0;
    while (got < len) {
        ssize_t r = read(s->fd, dst + got, len - got);
        if (r < 0) {
            int e = errno ? errno : EIO;
            sfm_unlock(&s->io_lock);
            return e;
        }
        if (r == 0) break;
        got += (uint32_t)r;
    }
    s->bytes_done += got;
    s->last_active_ms = status_now_ms();
    if (out_got) *out_got = got;
    sfm_unlock(&s->io_lock);
    return 0;
}

bool sf_info(int slot, bool *is_read_only, uint64_t *file_size, char *name_out, size_t name_sz)
{
    if (!g_inited || slot < 0 || slot >= SF_MAX_SLOTS) return false;
    sf_slot_t *s = &g_slots[slot];
    sfm_lock(&s->io_lock);
    if (!s->in_use) {
        sfm_unlock(&s->io_lock);
        return false;
    }
    if (is_read_only) *is_read_only = s->read_only;
    if (file_size)    *file_size = s->file_size;
    if (name_out && name_sz) snprintf(name_out, name_sz, "%.*s", (int)(name_sz - 1), s->name);
    sfm_unlock(&s->io_lock);
    return true;
}

static bool close_slot_locked(sf_slot_t *s, uint64_t *out_bytes, char *name_out, size_t name_sz)
{
    sfm_lock(&s->io_lock);
    int rc = 0;
#ifdef __SWITCH__
    if (s->use_fs) {
        if (!fs_close_slot(s, false)) rc = -1;
    } else
#endif
    {
        if (s->fd >= 0) {
            if (!s->read_only && fsync(s->fd) != 0) rc = -1;
            if (close(s->fd) != 0) rc = -1;
        }
        s->fd = -1;
    }
    if (out_bytes) *out_bytes = s->bytes_done;
    if (name_out && name_sz) snprintf(name_out, name_sz, "%.*s", (int)(name_sz - 1), s->name);
    s->in_use = false;
    sfm_unlock(&s->io_lock);
    return rc == 0;
}

bool sf_commit_slot(int slot, uint64_t *out_bytes, char *name_out, size_t name_sz)
{
    if (!g_inited || slot < 0 || slot >= SF_MAX_SLOTS) return false;
    sfm_lock(&g_pool_lock);
    if (!g_slots[slot].in_use) {
        sfm_unlock(&g_pool_lock);
        return false;
    }
    bool ok = close_slot_locked(&g_slots[slot], out_bytes, name_out, name_sz);
    sfm_unlock(&g_pool_lock);
    return ok;
}

bool sf_commit_path(const char *path, uint64_t *out_bytes, char *name_out, size_t name_sz)
{
    if (!g_inited || !path) return false;
    sfm_lock(&g_pool_lock);
    for (int i = 0; i < SF_MAX_SLOTS; i++) {
        if (g_slots[i].in_use && strcmp(g_slots[i].path, path) == 0) {
            bool ok = close_slot_locked(&g_slots[i], out_bytes, name_out, name_sz);
            sfm_unlock(&g_pool_lock);
            return ok;
        }
    }
    sfm_unlock(&g_pool_lock);
    return false;
}

bool sf_abort_slot(int slot)
{
    if (!g_inited || slot < 0 || slot >= SF_MAX_SLOTS) return false;
    sfm_lock(&g_pool_lock);
    sf_slot_t *s = &g_slots[slot];
    if (!s->in_use) {
        sfm_unlock(&g_pool_lock);
        return false;
    }
    sfm_lock(&s->io_lock);
#ifdef __SWITCH__
    if (s->use_fs) {
        fs_close_slot(s, true);
    } else
#endif
    {
        if (s->fd >= 0) close(s->fd);
        s->fd = -1;
        if (!s->read_only && s->path[0]) unlink(s->path);
    }
    s->in_use = false;
    sfm_unlock(&s->io_lock);
    sfm_unlock(&g_pool_lock);
    status_turbo_clear();
    return true;
}

void sf_close_all(void)
{
    if (!g_inited) return;
    sfm_lock(&g_pool_lock);
    for (int i = 0; i < SF_MAX_SLOTS; i++) {
        if (g_slots[i].in_use) close_slot_locked(&g_slots[i], NULL, NULL, 0);
    }
    sfm_unlock(&g_pool_lock);
    status_turbo_clear();
}

void sf_abort_all(void)
{
    if (!g_inited) return;
    for (int i = 0; i < SF_MAX_SLOTS; ++i) sf_abort_slot(i);
}

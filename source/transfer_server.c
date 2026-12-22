// SPDX-License-Identifier: MIT
#include "transfer_server.h"

#include <switch.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <netinet/tcp.h>
#include <sys/statvfs.h>
#include <switch/crypto/sha256.h>

#define TS_MAX_CLIENTS 4
#define TS_MAX_CONN 24
#define TS_MAX_UPLOADS 8
#define TS_RECV_BUF 524288  /* 512KB: fewer syscalls, better SD/WiFi throughput */
#define TS_MAX_PATH 768
#define TS_MAX_HDR 8192

typedef struct {
    uint64_t buttons;
    int touch_x;
    int touch_y;
    bool touch_tap;
    bool valid;
} InputEvent;

typedef struct {
    char name[128];
    char path[512];
    char session[48]; /* client transfer id (x=...); a new id = new transfer */
    uint64_t bytes_done;
    uint64_t bytes_total;
    uint64_t bps;
    uint64_t window_bytes;
    u64 window_tick;
    int direction; /* 0=download, 1=upload */
    int active;
    int done;
    int failed;
    int inflight; /* concurrent HTTP requests currently serving this job */
    u64 completed_tick;
} Job;

/* One open file shared by every chunk request of the same upload.
 * sdmc/FAT does not grow a file when a chunk is written past its end
 * (fseek+fwrite silently stays at the old position), so the file must be
 * sized once up front and all chunks written inside that size. Sharing the
 * handle also avoids concurrent fopen() of the same path, which failed on
 * the device, and keeps the many chunk requests of one upload cheap. */
typedef struct {
    int used;
    char path[TS_MAX_PATH];
    FILE* f;
    int refs;
    uint64_t total;
    uint64_t pos;   /* current stream position (skip needless seeks) */
    Mutex lock;     /* serialises fseek+fwrite on this file */
} UlFile;

struct TransferServer {
    volatile bool running;
    volatile bool listening;
    uint16_t port;
    int listen_fd;
    Thread thread;
    bool thread_started;
    Mutex lock;

    char bind_ip[64];
    char last_error[128];

    volatile uint64_t bytes_sent;
    volatile uint64_t bytes_recv;
    volatile uint64_t speed_bps;
    volatile int active_transfers;
    uint64_t speed_window_bytes;
    u64 speed_window_tick;

    /* speed history (MB/s * 100 for precision not needed; store bytes/sec) */
    unsigned int hist_down[TS_HIST];
    unsigned int hist_up[TS_HIST];
    int hist_count;
    uint64_t down_window_bytes;
    uint64_t up_window_bytes;
    u64 hist_last_tick;
    uint64_t down_bps;
    uint64_t up_bps;
    volatile u64 remote_wanted_until;

    /* latest frame (BMP-ready RGBA copy) */
    Mutex frame_lock;
    u32* frame;
    u32 frame_stride;
    bool frame_valid;

    /* remote input queue */
    Mutex input_lock;
    InputEvent input[32];
    int input_head;
    int input_tail;

    Mutex jobs_lock;
    Job jobs[TS_MAX_JOBS];
    int job_count;

    /* one worker thread per client connection so parallel chunked transfers
     * (and several files at once) really run in parallel */
    Thread conn_threads[TS_MAX_CONN];
    int conn_fd[TS_MAX_CONN];
    int conn_started[TS_MAX_CONN];
    volatile int conn_busy[TS_MAX_CONN];

    /* shared upload file handles (see UlFile) */
    Mutex ul_lock;
    UlFile uls[TS_MAX_UPLOADS];
};

static void set_err(char* err, size_t err_size, const char* fmt, ...) {
    if (!err || !err_size) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

static void ts_log(const char* fmt, ...) {
    (void)fmt;
}

static void status_set_error(TransferServer* s, const char* fmt, ...) {
    if (!s) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->last_error, sizeof(s->last_error), fmt, ap);
    va_end(ap);
}

static volatile uint64_t g_ts_bytes_total = 0;
static volatile uint64_t g_ts_bytes_window = 0;
static volatile uint64_t g_ts_bps = 0;
static volatile uint64_t g_ts_last_tick = 0;
static volatile uint64_t g_ts_down_window = 0;
static volatile uint64_t g_ts_up_window = 0;
static volatile uint64_t g_ts_down_bps = 0;
static volatile uint64_t g_ts_up_bps = 0;

/* Connections are handled by several threads now, so the counters need a lock. */
static Mutex g_ts_lock;
static bool g_ts_lock_ready = false;

static void ts_lock_init(void) {
    if (!g_ts_lock_ready) { mutexInit(&g_ts_lock); g_ts_lock_ready = true; }
}

/* dir: 0 = both/other, 1 = upload (client -> Switch), 2 = download (Switch -> client) */
static void ts_bump(size_t n, int dir) {
    mutexLock(&g_ts_lock);
    g_ts_bytes_total += (uint64_t)n;
    g_ts_bytes_window += (uint64_t)n;
    if (dir == 1) g_ts_up_window += (uint64_t)n;
    else if (dir == 2) g_ts_down_window += (uint64_t)n;
    else { g_ts_down_window += (uint64_t)n; g_ts_up_window += (uint64_t)n; }
    u64 now = armGetSystemTick();
    u64 freq = armGetSystemTickFreq();
    if (!g_ts_last_tick) {
        g_ts_last_tick = now;
    } else {
        u64 dt = now - g_ts_last_tick;
        if (dt >= freq) {
            g_ts_bps = (g_ts_bytes_window * freq) / dt;
            g_ts_down_bps = (g_ts_down_window * freq) / dt;
            g_ts_up_bps = (g_ts_up_window * freq) / dt;
            g_ts_bytes_window = 0;
            g_ts_down_window = 0;
            g_ts_up_window = 0;
            g_ts_last_tick = now;
        }
    }
    mutexUnlock(&g_ts_lock);
}

static void ts_account_up(size_t n) { ts_bump(n, 1); }
static void ts_account_down(size_t n) { ts_bump(n, 2); }

static void job_update(Job* j, size_t n) {
    j->bytes_done += (uint64_t)n;
    j->window_bytes += (uint64_t)n;
    u64 now = armGetSystemTick();
    u64 freq = armGetSystemTickFreq();
    if (!j->window_tick) { j->window_tick = now; return; }
    u64 dt = now - j->window_tick;
    if (dt >= freq) {
        j->bps = (j->window_bytes * freq) / dt;
        j->window_bytes = 0;
        j->window_tick = now;
    }
}

static void job_reset(Job* j) {
    j->bytes_done = 0;
    j->bytes_total = 0;
    j->bps = 0;
    j->window_bytes = 0;
    j->window_tick = 0;
    j->done = 0;
    j->failed = 0;
    j->inflight = 0;
    j->completed_tick = 0;
}

/* Starts (or joins) a transfer job. A job is identified by path+direction and
 * belongs to one client transfer "session" (the x= id the web page sends).
 * A different session means a genuinely new transfer, so progress restarts.
 * Parallel chunks of the same transfer share the session and are summed.
 * Without a session id we still join an in-flight job (same transfer), but a
 * stale job with no in-flight requests starts fresh so progress never resumes
 * from an old interrupted run. */
static void job_begin(TransferServer* s, const char* path, int direction, const char* session) {
    int have_session = (session && session[0] != 0);
    mutexLock(&s->jobs_lock);
    /* reuse existing job for same path+direction (chunked transfers create many requests) */
    for (int i = 0; i < s->job_count; i++) {
        if (strcmp(s->jobs[i].path, path) == 0 && s->jobs[i].direction == direction) {
            Job* j = &s->jobs[i];
            int new_run = 0;
            if (have_session) {
                if (strcmp(j->session, session) != 0) new_run = 1;
            } else if (j->done || j->failed || j->inflight <= 0) {
                /* no session id: only continue a job that is still actively serving */
                new_run = 1;
            }
            if (new_run) {
                job_reset(j);
                snprintf(j->session, sizeof(j->session), "%s", have_session ? session : "");
            }
            j->active = 1;
            j->failed = 0; /* a request for this job means it is alive again */
            j->inflight++;
            mutexUnlock(&s->jobs_lock);
            return;
        }
    }
    /* reuse slot: remove oldest done if full */
    if (s->job_count >= TS_MAX_JOBS) {
        int idx = -1;
        for (int i = 0; i < s->job_count; i++) { if (!s->jobs[i].active && s->jobs[i].inflight <= 0) { idx = i; break; } }
        if (idx < 0) idx = 0;
        memmove(&s->jobs[idx], &s->jobs[idx+1], (size_t)(s->job_count - idx - 1) * sizeof(Job));
        s->job_count--;
    }
    Job* j = &s->jobs[s->job_count++];
    memset(j, 0, sizeof(*j));
    const char* name = strrchr(path, '/'); name = name ? name + 1 : path;
    snprintf(j->name, sizeof(j->name), "%s", name);
    snprintf(j->path, sizeof(j->path), "%s", path);
    snprintf(j->session, sizeof(j->session), "%s", have_session ? session : "");
    j->direction = direction;
    j->active = 1;
    j->inflight = 1;
    mutexUnlock(&s->jobs_lock);
}

/* Sets/raises the total size of a job (file size or growing chunk end). */
static void job_set_total(TransferServer* s, const char* path, int direction, uint64_t total) {
    if (total == 0) return;
    mutexLock(&s->jobs_lock);
    for (int i = s->job_count - 1; i >= 0; i--) {
        if (strcmp(s->jobs[i].path, path) == 0 && s->jobs[i].direction == direction) {
            if (total > s->jobs[i].bytes_total) s->jobs[i].bytes_total = total;
            break;
        }
    }
    mutexUnlock(&s->jobs_lock);
}

static void job_finish(TransferServer* s, const char* path, int direction, int failed) {
    mutexLock(&s->jobs_lock);
    for (int i = s->job_count - 1; i >= 0; i--) {
        if (s->jobs[i].direction == direction && strcmp(s->jobs[i].path, path) == 0) {
            Job* j = &s->jobs[i];
            if (j->inflight > 0) j->inflight--;
            if (failed) {
                /* one chunk failed; keep the job alive while other chunks still run.
                 * mark failed only when this was the last in-flight request, so a
                 * parallel transfer isn't declared failed/dead prematurely. */
                if (j->inflight <= 0) {
                    j->failed = 1;
                    j->done = 0;
                    j->active = 0;
                } else {
                    j->failed = 0;
                    j->active = 1;
                }
            } else if (j->bytes_total > 0 && j->bytes_done >= j->bytes_total) {
                /* all bytes of the file arrived */
                j->active = 0;
                j->done = 1;
                j->failed = 0;
                j->inflight = 0;
                j->completed_tick = armGetSystemTick();
            } else if (j->inflight <= 0) {
                /* no more requests and bytes are incomplete => interrupted */
                j->active = 0;
                j->done = 0;
                j->failed = 1;
            } else {
                /* a chunk finished, more requests for this transfer are coming */
                j->active = 1;
            }
            if (j->bps == 0 && j->bytes_done > 0) j->bps = g_ts_bps;
            break;
        }
    }
    mutexUnlock(&s->jobs_lock);
}

static void job_add_bytes(TransferServer* s, const char* path, size_t n, int direction) {
    mutexLock(&s->jobs_lock);
    for (int i = s->job_count - 1; i >= 0; i--) {
        if (strcmp(s->jobs[i].path, path) == 0 && s->jobs[i].direction == direction) {
            uint64_t add = (uint64_t)n;
            if (s->jobs[i].bytes_total > 0 && s->jobs[i].bytes_done + add > s->jobs[i].bytes_total)
                add = s->jobs[i].bytes_total - s->jobs[i].bytes_done;
            job_update(&s->jobs[i], (size_t)add);
            /* keep bps moving even when capped (retry) */
            if (add == 0 && n > 0) { s->jobs[i].window_bytes += (uint64_t)n; }
            break;
        }
    }
    mutexUnlock(&s->jobs_lock);
}

/* ---- shared upload file handles -------------------------------------- */

static uint64_t ul_file_size(FILE* f) {
    struct stat st;
    if (fstat(fileno(f), &st) == 0) return (uint64_t)st.st_size;
    return 0;
}

static void ul_close(UlFile* e) {
    if (!e->used) return;
    mutexLock(&e->lock);
    if (e->f) fclose(e->f);
    e->f = NULL;
    e->pos = 0;
    e->total = 0;
    e->path[0] = 0;
    e->used = 0;
    e->refs = 0;
    mutexUnlock(&e->lock);
}

/* Size the file to the final length. Returns 0 when the size is right. */
static int ul_size_to(UlFile* e, uint64_t total) {
    if (!e || total == 0) return -1;
    int rc = 0;
    mutexLock(&e->lock);
    if (!e->used || !e->f) rc = -1;
    else if (ul_file_size(e->f) != total) {
        fflush(e->f);
        if (ftruncate(fileno(e->f), (off_t)total) != 0) rc = -1;
        else e->pos = (uint64_t)-1; /* stream position is undefined after truncate */
    }
    if (rc == 0) e->total = total;
    mutexUnlock(&e->lock);
    return rc;
}

/* Returns a handle for this path (refs incremented) or NULL if none is free. */
static UlFile* ul_acquire(TransferServer* s, const char* fs, uint64_t total) {
    UlFile* e = NULL;
    mutexLock(&s->ul_lock);
    for (int i = 0; i < TS_MAX_UPLOADS; i++) {
        if (s->uls[i].used && strcmp(s->uls[i].path, fs) == 0) { e = &s->uls[i]; break; }
    }
    if (!e) {
        for (int i = 0; i < TS_MAX_UPLOADS; i++) {
            if (!s->uls[i].used) { e = &s->uls[i]; break; }
        }
        if (!e) {
            for (int i = 0; i < TS_MAX_UPLOADS; i++) {
                if (s->uls[i].refs == 0) { ul_close(&s->uls[i]); e = &s->uls[i]; break; }
            }
        }
        if (!e) { mutexUnlock(&s->ul_lock); return NULL; }
        memset(e, 0, sizeof(*e));
        mutexInit(&e->lock);
        FILE* f = fopen(fs, "r+b");
        if (!f) {
            struct stat st;
            if (stat(fs, &st) != 0) f = fopen(fs, "wb");
        }
        if (!f) { e->used = 0; mutexUnlock(&s->ul_lock); return NULL; }
        e->used = 1;
        e->f = f;
        snprintf(e->path, sizeof(e->path), "%s", fs);
        e->pos = (uint64_t)-1;
        e->total = total;
        if (total > 0) {
            /* a chunk request that arrives without /api/create still size it */
            ul_size_to(e, total);
        }
    } else if (total > e->total) {
        ul_size_to(e, total);
    }
    e->refs++;
    mutexUnlock(&s->ul_lock);
    return e;
}

/* Writes len bytes at an absolute offset. Returns 0 on success. Never writes
 * at a wrong position: if the seek does not land exactly there it fails. */
static int ul_write(UlFile* e, uint64_t off, const void* buf, size_t len) {
    if (!e || len == 0) return len == 0 ? 0 : -1;
    int rc = 0;
    mutexLock(&e->lock);
    if (!e->used || !e->f) rc = -1;
    else if (e->total > 0 && off + len > e->total) rc = -1;
    if (rc == 0 && e->pos != off) {
        if (fseek(e->f, (long)off, SEEK_SET) != 0) rc = -1;
        else if ((uint64_t)ftell(e->f) != off) rc = -1;
        e->pos = rc == 0 ? off : (uint64_t)-1;
    }
    if (rc == 0) {
        size_t n = fwrite(buf, 1, len, e->f);
        e->pos = off + n;
        if (n != len) rc = -1;
    }
    mutexUnlock(&e->lock);
    return rc;
}

static void ul_release(TransferServer* s, UlFile* e) {
    if (!e) return;
    mutexLock(&s->ul_lock);
    if (e->used && e->refs > 0) {
        e->refs--;
        /* keep it open while other chunks are in flight, then let go so a
         * finished upload does not keep a file handle on the SD card */
        if (e->refs == 0) ul_close(e);
    }
    mutexUnlock(&s->ul_lock);
}

/* Drops a cached handle (used before truncating the file). In-flight chunk
 * requests then fail cleanly instead of writing into the recreated file. */
static void ul_forget(TransferServer* s, const char* fs) {
    mutexLock(&s->ul_lock);
    for (int i = 0; i < TS_MAX_UPLOADS; i++) {
        if (s->uls[i].used && strcmp(s->uls[i].path, fs) == 0)
            ul_close(&s->uls[i]);
    }
    mutexUnlock(&s->ul_lock);
}

static void ul_close_all(TransferServer* s) {
    mutexLock(&s->ul_lock);
    for (int i = 0; i < TS_MAX_UPLOADS; i++) {
        if (s->uls[i].used) ul_close(&s->uls[i]);
    }
    mutexUnlock(&s->ul_lock);
}

static int send_all(int fd, const void* buf, size_t len) {
    const unsigned char* p = (const unsigned char*)buf;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += (size_t)n;
        len -= (size_t)n;
        /* Speed/bytes are accounted by the transfer handlers themselves
         * (headers, thumbnails and the remote view must not inflate them). */
    }
    return 0;
}

static int send_fmt(int fd, const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if ((size_t)n >= sizeof(buf)) n = (int)sizeof(buf) - 1;
    return send_all(fd, buf, (size_t)n);
}

static const char* guess_type(const char* path) {
    const char* ext = strrchr(path, '.');
    if (!ext) return "application/octet-stream";
    if (strcasecmp(ext, ".html") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(ext, ".js") == 0) return "application/javascript";
    if (strcasecmp(ext, ".css") == 0) return "text/css";
    if (strcasecmp(ext, ".json") == 0) return "application/json";
    if (strcasecmp(ext, ".png") == 0) return "image/png";
    if (strcasecmp(ext, ".jpg") == 0 || strcasecmp(ext, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(ext, ".bmp") == 0) return "image/bmp";
    if (strcasecmp(ext, ".txt") == 0) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

static void url_decode(const char* in, char* out, size_t out_size) {
    size_t oi = 0;
    for (size_t i = 0; in[i] && oi + 1 < out_size; i++) {
        if (in[i] == '%' && in[i + 1] && in[i + 2]) {
            char hex[3] = {in[i + 1], in[i + 2], 0};
            out[oi++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else if (in[i] == '+') {
            out[oi++] = ' ';
        } else {
            out[oi++] = in[i];
        }
    }
    out[oi] = '\0';
}

static const char* query_get(const char* query, const char* key, char* out, size_t out_size) {
    if (!query || !key) { if (out_size) out[0] = 0; return NULL; }
    size_t klen = strlen(key);
    const char* p = query;
    while (*p) {
        const char* eq = strchr(p, '=');
        const char* amp = strchr(p, '&');
        size_t nlen = eq ? (size_t)(eq - p) : strlen(p);
        if (nlen == klen && strncmp(p, key, klen) == 0) {
            const char* v = eq ? eq + 1 : "";
            size_t vlen = amp ? (size_t)(amp - v) : strlen(v);
            char tmp[1024];
            if (vlen >= sizeof(tmp)) vlen = sizeof(tmp) - 1;
            memcpy(tmp, v, vlen);
            tmp[vlen] = 0;
            url_decode(tmp, out, out_size);
            return out;
        }
        if (!amp) break;
        p = amp + 1;
    }
    if (out_size) out[0] = 0;
    return NULL;
}

static void send_simple(int fd, int code, const char* status, const char* type, const char* body) {
    size_t len = body ? strlen(body) : 0;
    send_fmt(fd, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
             code, status, type, len);
    if (len) send_all(fd, body, len);
}

static void send_json_error(int fd, int code, const char* msg) {
    char body[512];
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", msg ? msg : "error");
    send_simple(fd, code, code == 404 ? "Not Found" : "Error", "application/json", body);
}

static bool safe_path(const char* in, char* out, size_t out_size) {
    if (!in || !in[0]) in = "/";
    if (strstr(in, "..")) return false;
    if (strncmp(in, "sdmc:/", 6) == 0) {
        snprintf(out, out_size, "%s", in);
    } else if (in[0] == '/') {
        snprintf(out, out_size, "sdmc:%s", in);
    } else {
        snprintf(out, out_size, "sdmc:/%s", in);
    }
    size_t n = strlen(out);
    while (n > 6 && out[n - 1] == '/') { out[n - 1] = 0; n--; }
    return true;
}

static void json_escape(const char* in, char* out, size_t out_size) {
    size_t o = 0;
    for (size_t i = 0; in && in[i] && o + 6 < out_size; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (c == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
        else if (c < 32) { o += (size_t)snprintf(out + o, out_size - o, "\\u%04x", c); }
        else out[o++] = (char)c;
    }
    if (out_size) out[o < out_size ? o : out_size - 1] = 0;
}

static void handle_api_list(int fd, const char* query) {
    char req_path[TS_MAX_PATH] = {0};
    char fs_path[TS_MAX_PATH] = {0};
    query_get(query, "path", req_path, sizeof(req_path));
    if (!req_path[0]) strcpy(req_path, "/");
    if (!safe_path(req_path, fs_path, sizeof(fs_path))) { send_json_error(fd, 400, "bad path"); return; }
    DIR* dir = opendir(fs_path);
    if (!dir) { send_json_error(fd, 404, "not found"); return; }

    char* body = (char*)malloc(256 * 1024);
    if (!body) { closedir(dir); send_json_error(fd, 500, "oom"); return; }
    size_t cap = 256 * 1024;
    size_t off = 0;
    off += (size_t)snprintf(body + off, cap - off, "{\"ok\":true,\"path\":\"");
    {
        char esc[TS_MAX_PATH * 2];
        json_escape(req_path, esc, sizeof(esc));
        off += (size_t)snprintf(body + off, cap - off, "%s\",\"entries\":[", esc);
    }
    bool first = true;
    struct dirent* ent;
    while ((ent = readdir(dir)) != NULL && off + 1024 < cap) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char child[TS_MAX_PATH];
        snprintf(child, sizeof(child), "%s/%s", fs_path, ent->d_name);
        struct stat st;
        if (stat(child, &st) != 0) continue;
        char name_esc[512];
        json_escape(ent->d_name, name_esc, sizeof(name_esc));
        off += (size_t)snprintf(body + off, cap - off,
            "%s{\"name\":\"%s\",\"dir\":%s,\"size\":%llu,\"created\":%llu,\"modified\":%llu}",
            first ? "" : ",", name_esc, S_ISDIR(st.st_mode) ? "true" : "false",
            (unsigned long long)(S_ISDIR(st.st_mode) ? 0 : st.st_size),
            (unsigned long long)st.st_ctime, (unsigned long long)st.st_mtime);
        first = false;
    }
    closedir(dir);
    off += (size_t)snprintf(body + off, cap - off, "]}");
    send_simple(fd, 200, "OK", "application/json", body);
    free(body);
}

static void handle_api_mkdir(int fd, const char* query) {
    char req[TS_MAX_PATH] = {0}, fs[TS_MAX_PATH] = {0};
    query_get(query, "path", req, sizeof(req));
    if (!req[0] || !safe_path(req, fs, sizeof(fs))) { send_json_error(fd, 400, "bad path"); return; }
    /* mkdir -p style for single level */
    char tmp[TS_MAX_PATH];
    snprintf(tmp, sizeof(tmp), "%s", fs);
    for (char* p = tmp + 6; *p; p++) {
        if (*p == '/') { *p = 0; mkdir(tmp, 0777); *p = '/'; }
    }
    if (mkdir(fs, 0777) != 0 && errno != EEXIST) { send_json_error(fd, 500, "mkdir failed"); return; }
    send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}");
}

static void handle_api_delete(int fd, const char* query) {
    char req[TS_MAX_PATH] = {0}, fs[TS_MAX_PATH] = {0};
    query_get(query, "path", req, sizeof(req));
    if (!req[0] || !safe_path(req, fs, sizeof(fs))) { send_json_error(fd, 400, "bad path"); return; }
    if (strcmp(fs, "sdmc:/") == 0 || strcmp(fs, "sdmc:/switch") == 0) { send_json_error(fd, 403, "refused"); return; }
    struct stat st;
    if (stat(fs, &st) != 0) { send_json_error(fd, 404, "not found"); return; }
    int rc = 0;
    if (S_ISDIR(st.st_mode)) {
        /* shallow recursive delete */
        DIR* d = opendir(fs);
        if (d) {
            struct dirent* e;
            while ((e = readdir(d)) != NULL) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                char child[TS_MAX_PATH]; snprintf(child, sizeof(child), "%s/%s", fs, e->d_name);
                struct stat cs; if (stat(child, &cs) == 0 && S_ISDIR(cs.st_mode)) {
                    /* one level deeper best-effort */
                    DIR* d2 = opendir(child); if (d2) { struct dirent* e2; while ((e2 = readdir(d2))) { if (!strcmp(e2->d_name, ".")||!strcmp(e2->d_name,"..")) continue; char c2[TS_MAX_PATH]; snprintf(c2,sizeof(c2),"%s/%s",child,e2->d_name); remove(c2);} closedir(d2);} rmdir(child);
                } else remove(child);
            }
            closedir(d);
        }
        rc = rmdir(fs);
    } else {
        rc = remove(fs);
    }
    if (rc != 0) { send_json_error(fd, 500, "delete failed"); return; }
    send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}");
}

static void handle_api_rename(int fd, const char* query) {
    char from[TS_MAX_PATH] = {0}, to[TS_MAX_PATH] = {0}, fs_from[TS_MAX_PATH] = {0}, fs_to[TS_MAX_PATH] = {0};
    query_get(query, "from", from, sizeof(from));
    query_get(query, "to", to, sizeof(to));
    if (!from[0] || !to[0] || !safe_path(from, fs_from, sizeof(fs_from)) || !safe_path(to, fs_to, sizeof(fs_to))) {
        send_json_error(fd, 400, "bad path"); return;
    }
    struct stat st;
    if (stat(fs_to, &st) == 0) { send_json_error(fd, 409, "already exists"); return; }
    if (rename(fs_from, fs_to) != 0) { send_json_error(fd, 500, "rename failed"); return; }
    send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}");
}

static void handle_api_move(int fd, const char* query) { handle_api_rename(fd, query); }

static void handle_api_create(TransferServer* s, int fd, const char* query) {
    char req[TS_MAX_PATH] = {0}, fs[TS_MAX_PATH] = {0};
    char sz[32] = {0};
    query_get(query, "path", req, sizeof(req));
    query_get(query, "size", sz, sizeof(sz));
    if (!req[0] || !safe_path(req, fs, sizeof(fs))) { send_json_error(fd, 400, "bad path"); return; }
    /* ensure parent */
    char tmp[TS_MAX_PATH]; snprintf(tmp, sizeof(tmp), "%s", fs);
    char* slash = strrchr(tmp, '/'); if (slash && slash > tmp + 5) { *slash = 0; for (char* p = tmp + 6; *p; p++) { if (*p=='/') { *p=0; mkdir(tmp,0777); *p='/'; } } mkdir(tmp,0777); }
    uint64_t want = sz[0] ? (uint64_t)strtoull(sz, NULL, 10) : 0;
    ul_forget(s, fs);
    FILE* f = fopen(fs, "wb");
    if (!f) { send_json_error(fd, 500, "create failed"); return; }
    /* Give the file its final size now: chunks are written at arbitrary
     * offsets and this filesystem cannot extend a file by seeking past EOF. */
    int sized = 1;
    if (want > 0) sized = (ftruncate(fileno(f), (off_t)want) == 0);
    fclose(f);
    if (!sized) { send_json_error(fd, 507, "cannot size file"); return; }
    /* reset job so progress starts clean for a new upload session */
    char xsess[48] = {0};
    query_get(query, "x", xsess, sizeof(xsess));
    mutexLock(&s->jobs_lock);
    for (int i = 0; i < s->job_count; i++) {
        if (strcmp(s->jobs[i].path, fs) == 0 && s->jobs[i].direction == 1) {
            s->jobs[i].bytes_done = 0;
            s->jobs[i].bytes_total = sz[0] ? (uint64_t)strtoull(sz,NULL,10) : s->jobs[i].bytes_total;
            s->jobs[i].done = 0; s->jobs[i].failed = 0; s->jobs[i].active = 1;
            s->jobs[i].bps = 0; s->jobs[i].window_bytes = 0; s->jobs[i].window_tick = 0;
            s->jobs[i].completed_tick = 0;
            snprintf(s->jobs[i].session, sizeof(s->jobs[i].session), "%s", xsess);
            break;
        }
    }
    mutexUnlock(&s->jobs_lock);
    send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}");
}

static int recv_headers(int fd, char* buf, size_t buf_size, size_t* out_len, char** body_start) {
    size_t len = 0;
    while (len + 1 < buf_size) {
        ssize_t n = recv(fd, buf + len, buf_size - 1 - len, 0);
        if (n <= 0) return -1;
        len += (size_t)n;
        buf[len] = 0;
        char* end = strstr(buf, "\r\n\r\n");
        if (end) { *body_start = end + 4; *out_len = len; return 0; }
    }
    return -1;
}

static const char* ci_find(const char* hay, const char* needle) {
    size_t nlen = strlen(needle);
    if (!nlen) return hay;
    for (const char* p = hay; *p; p++) {
        size_t i = 0;
        while (needle[i] && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nlen) return p;
    }
    return NULL;
}

static long header_content_length(const char* headers) {
    const char* p = ci_find(headers, "\r\nContent-Length:");
    if (!p) p = ci_find(headers, "Content-Length:");
    if (!p) return -1;
    p = strchr(p, ':'); if (!p) return -1;
    return strtol(p + 1, NULL, 10);
}

static void handle_ul(TransferServer* s, int fd, const char* url_path, char* headers, size_t hdr_len, char* body_start) {
    /* /ul/<path>?offset=N */
    const char* p = url_path + 3; /* skip /ul */
    char path_enc[TS_MAX_PATH] = {0};
    const char* q = strchr(p, '?');
    size_t plen = q ? (size_t)(q - p) : strlen(p);
    if (plen >= sizeof(path_enc)) plen = sizeof(path_enc) - 1;
    memcpy(path_enc, p, plen); path_enc[plen] = 0;
    char path_dec[TS_MAX_PATH] = {0};
    url_decode(path_enc, path_dec, sizeof(path_dec));
    char fs[TS_MAX_PATH] = {0};
    /* path_dec comes as /switch/... (no sdmc:) */
    if (!safe_path(path_dec, fs, sizeof(fs))) { send_json_error(fd, 400, "bad path"); return; }

    long offset = 0;
    long total_size = 0;
    if (q) {
        char off[32] = {0}; query_get(q + 1, "offset", off, sizeof(off)); if (off[0]) offset = strtol(off, NULL, 10);
        char sz[32] = {0}; query_get(q + 1, "size", sz, sizeof(sz));
        if (!sz[0]) query_get(q + 1, "total", sz, sizeof(sz));
        if (sz[0]) total_size = strtol(sz, NULL, 10);
    }
    long clen = header_content_length(headers);
    if (clen < 0) { send_json_error(fd, 400, "length required"); return; }
    if (offset < 0) offset = 0;
    uint64_t known_total = total_size > 0 ? (uint64_t)total_size : 0;
    uint64_t chunk_end = (uint64_t)offset + (uint64_t)clen;
    /* Writing past a file's end does not extend it on this filesystem, so a
     * chunked upload needs the final size up front (sent as total=). */
    if (known_total == 0) known_total = chunk_end;
    if (chunk_end > known_total) { send_json_error(fd, 400, "chunk past end"); return; }

    char xsess[48] = {0};
    if (q) query_get(q + 1, "x", xsess, sizeof(xsess));

    UlFile* uf = ul_acquire(s, fs, known_total);
    if (!uf) { send_json_error(fd, 503, "upload busy"); return; }
    job_begin(s, fs, 1, xsess);
    job_set_total(s, fs, 1, known_total);

    size_t already = hdr_len - (size_t)(body_start - headers);
    long remaining = clen;
    uint64_t woff = (uint64_t)offset;
    size_t pending = 0;
    int failed = 0;
    char* buf = (char*)malloc(TS_RECV_BUF);
    if (!buf) { ul_release(s, uf); job_finish(s, fs, 1, 1); send_json_error(fd, 500, "oom"); return; }
    if (already > 0) {
        size_t take = already > (size_t)remaining ? (size_t)remaining : already;
        if (ul_write(uf, woff, body_start, take) != 0) failed = 1;
        else { remaining -= (long)take; woff += take; pending += take; }
    }
    /* Keep reading the body even after a write error: answering while the
     * client is still sending makes the browser report "Failed to fetch"
     * instead of showing the real error. */
    while (remaining > 0) {
        size_t want = remaining > (long)TS_RECV_BUF ? (size_t)TS_RECV_BUF : (size_t)remaining;
        ssize_t n = recv(fd, buf, want, 0);
        if (n <= 0) { failed = 1; break; }
        remaining -= (long)n;
        if (failed) continue;
        if (ul_write(uf, woff, buf, (size_t)n) != 0) { failed = 1; continue; }
        woff += (uint64_t)n;
        pending += (size_t)n;
        if (pending >= 1048576) {
            ts_account_up(pending);
            job_add_bytes(s, fs, pending, 1);
            pending = 0;
        }
    }
    if (pending > 0) { ts_account_up(pending); job_add_bytes(s, fs, pending, 1); pending = 0; }
    free(buf);
    ul_release(s, uf);
    if (failed || remaining != 0) {
        job_finish(s, fs, 1, 1);
        send_json_error(fd, 500, failed ? "write failed" : "incomplete");
        return;
    }
    /* Complete only when every byte of the file arrived (chunked uploads send many requests). */
    job_finish(s, fs, 1, 0);
    char resp[128];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"written\":%ld}", clen);
    send_simple(fd, 200, "OK", "application/json", resp);
}

static void handle_dl(TransferServer* s, int fd, const char* url_path, const char* headers, int head_only) {
    const char* p = url_path + 3; /* /dl */
    char path_enc[TS_MAX_PATH] = {0};
    const char* q = strchr(p, '?');
    size_t plen = q ? (size_t)(q - p) : strlen(p);
    if (plen >= sizeof(path_enc)) plen = sizeof(path_enc) - 1;
    memcpy(path_enc, p, plen); path_enc[plen] = 0;
    char path_dec[TS_MAX_PATH] = {0};
    url_decode(path_enc, path_dec, sizeof(path_dec));
    char fs[TS_MAX_PATH] = {0};
    if (!safe_path(path_dec, fs, sizeof(fs))) { send_json_error(fd, 400, "bad path"); return; }
    struct stat st;
    if (stat(fs, &st) != 0 || S_ISDIR(st.st_mode)) { send_json_error(fd, 404, "not found"); return; }
    FILE* f = fopen(fs, "rb");
    if (!f) { send_json_error(fd, 500, "open failed"); return; }
    const char* name = strrchr(fs, '/'); name = name ? name + 1 : fs;

    /* HTTP Range: the web page downloads big files in parallel chunks
     * (one request per chunk). Without this the whole file was sent for
     * every chunk request, which duplicated traffic and broke progress. */
    uint64_t file_size = (uint64_t)st.st_size;
    uint64_t start = 0, len = file_size;
    int partial = 0;
    const char* rng = ci_find(headers, "\r\nRange:");
    if (rng) {
        const char* eq = strchr(rng, '=');
        unsigned long long a = 0, b = 0;
        if (eq && sscanf(eq + 1, "%llu-%llu", &a, &b) == 2 &&
            b >= a && a < file_size) {
            if (b >= file_size) b = file_size - 1;
            start = (uint64_t)a;
            len = (uint64_t)(b - a + 1);
            partial = 1;
        }
    }
    if (head_only) {
        send_fmt(fd, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %llu\r\nAccept-Ranges: bytes\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
                 (unsigned long long)file_size);
        fclose(f);
        return;
    }
    if (partial) {
        send_fmt(fd, "HTTP/1.1 206 Partial Content\r\nContent-Type: application/octet-stream\r\nContent-Length: %llu\r\nContent-Range: bytes %llu-%llu/%llu\r\nAccept-Ranges: bytes\r\nContent-Disposition: attachment; filename=\"%s\"\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
                 (unsigned long long)len,
                 (unsigned long long)start, (unsigned long long)(start + len - 1),
                 (unsigned long long)file_size, name);
    } else {
        send_fmt(fd, "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %llu\r\nAccept-Ranges: bytes\r\nContent-Disposition: attachment; filename=\"%s\"\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
                 (unsigned long long)file_size, name);
    }

    char xsess[48] = {0};
    if (q) query_get(q + 1, "x", xsess, sizeof(xsess));
    job_begin(s, fs, 0, xsess);
    job_set_total(s, fs, 0, file_size);
    if (start > 0) fseek(f, (long)start, SEEK_SET);

    char* buf = (char*)malloc(TS_RECV_BUF);
    if (!buf) { fclose(f); job_finish(s, fs, 0, 1); send_json_error(fd, 500, "oom"); return; }
    setvbuf(f, NULL, _IOFBF, TS_RECV_BUF);
    uint64_t left = len;
    size_t pending = 0;
    int failed = 0;
    while (left > 0) {
        size_t want = left > TS_RECV_BUF ? TS_RECV_BUF : (size_t)left;
        size_t n = fread(buf, 1, want, f);
        if (n == 0) { failed = 1; break; }
        if (send_all(fd, buf, n) != 0) { failed = 1; break; }
        left -= (uint64_t)n;
        pending += n;
        if (pending >= 1048576) { ts_account_down(pending); job_add_bytes(s, fs, pending, 0); pending = 0; }
    }
    if (pending > 0) { ts_account_down(pending); job_add_bytes(s, fs, pending, 0); }
    job_finish(s, fs, 0, failed);
    free(buf);
    fclose(f);
}

static void handle_screen(TransferServer* s, int fd) {
    /* mark remote view as wanted for 5 seconds (on-demand capture) */
    s->remote_wanted_until = armGetSystemTick() + armNsToTicks(5000000000ULL);
    /* Serve current frame as a simple 32-bit BMP (BGRX, bottom-up). */
    mutexLock(&s->frame_lock);
    if (!s->frame_valid || !s->frame) { mutexUnlock(&s->frame_lock); send_json_error(fd, 503, "no frame"); return; }
    const uint32_t w = UI_WIDTH, h = UI_HEIGHT;
    const uint32_t row_bytes = w * 4;
    const uint32_t pixel_bytes = row_bytes * h;
    const uint32_t file_size = 54 + pixel_bytes;
    unsigned char hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0]='B'; hdr[1]='M';
    memcpy(hdr+2, &file_size, 4);
    uint32_t off = 54; memcpy(hdr+10, &off, 4);
    uint32_t dib=40; memcpy(hdr+14, &dib, 4);
    memcpy(hdr+18, &w, 4);
    uint32_t hneg = h; /* top-down negative height not always loved; use bottom-up */
    memcpy(hdr+22, &hneg, 4);
    uint16_t planes=1; memcpy(hdr+26,&planes,2);
    uint16_t bpp=32; memcpy(hdr+28,&bpp,2);
    memcpy(hdr+34, &pixel_bytes, 4);
    /* Snapshot the frame under the lock (a fast memcpy), then send without
     * holding it. Holding frame_lock across the whole network send froze the
     * UI thread in transfer_server_capture_frame() for as long as a slow
     * browser took to drain the BMP -- the app appeared stopped while the
     * remote page was open. */
    u32* snapshot = (u32*)malloc(pixel_bytes);
    if (!snapshot) { mutexUnlock(&s->frame_lock); send_json_error(fd, 503, "oom"); return; }
    memcpy(snapshot, s->frame, pixel_bytes);
    mutexUnlock(&s->frame_lock);
    send_fmt(fd, "HTTP/1.1 200 OK\r\nContent-Type: image/bmp\r\nContent-Length: %u\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n", (unsigned)file_size);
    send_all(fd, hdr, sizeof(hdr));
    /* bottom-up rows, convert RGBA->BGRA */
    unsigned char* row = (unsigned char*)malloc(row_bytes);
    if (row) {
        for (int y = (int)h - 1; y >= 0; y--) {
            const u32* src = snapshot + (size_t)y * w;
            for (uint32_t x = 0; x < w; x++) {
                u32 px = src[x];
                row[x*4+0] = (unsigned char)(px & 0xFF);          /* B */
                row[x*4+1] = (unsigned char)((px >> 8) & 0xFF);   /* G */
                row[x*4+2] = (unsigned char)((px >> 16) & 0xFF);  /* R */
                row[x*4+3] = 0xFF;
            }
            if (send_all(fd, row, row_bytes) != 0) break;
        }
        free(row);
    }
    free(snapshot);
}

#include "transfer_page.h"

static const char REMOTE_HTML[] =
"<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>All NRO Store V5 NEXUS - Remote</title>"
"<style>"
"body{margin:0;background:#141720;color:#d9dbe8;font:14px system-ui,sans-serif}"
".top{display:flex;gap:10px;align-items:center;padding:10px 14px;background:#1d2233;border-bottom:1px solid #333a55;flex-wrap:wrap}"
".brand{font-weight:800;font-size:18px;margin-right:10px}.brand span{color:#9a7bff}"
".btn{display:inline-flex;align-items:center;gap:8px;background:linear-gradient(180deg,#708cff,#b27cff);color:#fff;text-decoration:none;font-size:13px;font-weight:700;padding:9px 18px;border-radius:999px;border:0;cursor:pointer}"
".btn2{background:#2a314a;color:#d9dbe8}"
".wrap{display:flex;gap:18px;padding:16px;flex-wrap:wrap;align-items:flex-start;justify-content:center}"
".screenBox{background:#111522;border:1px solid #333a55;border-radius:14px;padding:12px}"
"#shot{width:min(960px,72vw);aspect-ratio:16/9;display:block;background:#000;border-radius:8px;border:2px solid #2e3550;object-fit:contain;cursor:crosshair;touch-action:none}"
".hint{color:#9aa3ba;font-size:12px;margin:8px 0 0 0}"
".ctrl{background:#1b2030;border:1px solid #333a55;border-radius:18px;padding:16px;min-width:340px}"
".ctrl h3{margin:0 0 10px 0;font-size:14px;color:#cfd5ea;text-align:center}"
"svg .k{fill:#2a314a;stroke:#59627d;stroke-width:2;cursor:pointer}svg .k:hover{fill:#3a4568}svg .k:active{fill:#708cff}"
"svg .kl{fill:#35306a;stroke:#7a6ad0}svg .kl:hover{fill:#4a4090}"
"svg .abxy-a{fill:#2f6b4f;stroke:#6fd3a0}svg .abxy-b{fill:#6b3a3a;stroke:#ff9a9a}svg .abxy-x{fill:#3a4f7a;stroke:#9ac0ff}svg .abxy-y{fill:#6a5a2f;stroke:#ffd37a}"
"svg text{fill:#eef1ff;font:700 15px system-ui,sans-serif;pointer-events:none;dominant-baseline:middle;text-anchor:middle}"
"svg .sm{font-size:11px}"
"</style></head><body>"
"<div class='top'><div class='brand'>All NRO <span>Store</span></div>"
"<a class='btn btn2' href='/'>Files</a><a class='btn' href='/remote'>Remote View</a>"
"<button class='btn btn2' onclick='reloadShot()'>Refresh</button><span id='st' class='hint'>Click image = touch</span></div>"
"<div class='wrap'>"
"<div class='screenBox'><img id='shot' src='/api/screen.bmp?ts=0' alt='screen'><p class='hint'>Screen (16:9) ? click to send touch.</p></div>"
"<div class='ctrl'><h3>Controller</h3>"
"<svg viewBox='0 0 520 320' width='520' style='max-width:100%;height:auto;display:block'>"
"<defs><linearGradient id='bg' x1='0' x2='0' y1='0' y2='1'><stop offset='0%' stop-color='#4a5268'/><stop offset='100%' stop-color='#2a3142'/></linearGradient></defs>"
"<!-- body -->"
"<rect x='70' y='70' rx='50' ry='50' width='380' height='170' fill='url(#bg)' stroke='#6a748f' stroke-width='2'/>"
"<rect x='95' y='85' rx='24' ry='24' width='330' height='140' fill='#1a2030' stroke='#3f4863'/>"
"<!-- shoulders -->"
"<g onclick=\"press('ZL')\"><path class='k' d='M95 42 h75 l10 24 h-100 z'/><text x='132' y='56' class='sm'>ZL</text></g>"
"<g onclick=\"press('L')\"><rect class='k' x='185' y='40' rx='10' width='55' height='28'/><text x='212' y='54'>L</text></g>"
"<g onclick=\"press('R')\"><rect class='k' x='280' y='40' rx='10' width='55' height='28'/><text x='308' y='54'>R</text></g>"
"<g onclick=\"press('ZR')\"><path class='k' d='M350 42 h75 l15 24 h-100 z'/><text x='392' y='56' class='sm'>ZR</text></g>"
"<!-- dpad -->"
"<g onclick=\"press('Up')\"><rect class='k' x='150' y='110' rx='8' width='36' height='36'/><text x='168' y='128'>&#9650;</text></g>"
"<g onclick=\"press('Left')\"><rect class='k' x='114' y='146' rx='8' width='36' height='36'/><text x='132' y='164'>&#9664;</text></g>"
"<g onclick=\"press('Right')\"><rect class='k' x='186' y='146' rx='8' width='36' height='36'/><text x='204' y='164'>&#9654;</text></g>"
"<g onclick=\"press('Down')\"><rect class='k' x='150' y='182' rx='8' width='36' height='36'/><text x='168' y='200'>&#9660;</text></g>"
"<rect x='150' y='146' rx='6' width='36' height='36' fill='#262c42' stroke='#3f4863' stroke-width='2'/>"
"<!-- abxy -->"
"<g onclick=\"press('X')\"><circle class='k abxy-x' cx='372' cy='118' r='22'/><text x='372' y='118'>X</text></g>"
"<g onclick=\"press('Y')\"><circle class='k abxy-y' cx='332' cy='154' r='22'/><text x='332' y='154'>Y</text></g>"
"<g onclick=\"press('A')\"><circle class='k abxy-a' cx='412' cy='154' r='22'/><text x='412' y='154'>A</text></g>"
"<g onclick=\"press('B')\"><circle class='k abxy-b' cx='372' cy='190' r='22'/><text x='372' y='190'>B</text></g>"
"<!-- minus plus -->"
"<g onclick=\"press('Minus')\"><rect class='k kl' x='238' y='126' rx='10' width='34' height='22'/><text x='255' y='137' class='sm'>-</text></g>"
"<g onclick=\"press('Plus')\"><rect class='k kl' x='288' y='126' rx='10' width='34' height='22'/><text x='305' y='137' class='sm'>+</text></g>"
"<!-- sticks -->"
"<circle cx='250' cy='196' r='22' fill='#1a1f30' stroke='#59627d' stroke-width='3'/><circle cx='250' cy='196' r='10' fill='#2b334a'/>"
"<circle cx='300' cy='196' r='22' fill='#1a1f30' stroke='#59627d' stroke-width='3'/><circle cx='300' cy='196' r='10' fill='#2b334a'/>"
"</svg>"
"<p class='hint' style='text-align:center'>Click a button to send input.</p>"
"</div></div>"
"<script>"
"const shot=document.getElementById('shot'); const st=document.getElementById('st');"
"function reloadShot(){ shot.src='/api/screen.bmp?ts='+Date.now(); }"
"shot.onerror=function(){ st.textContent='No frame yet (open app screen and wait)...'; };"
"setInterval(reloadShot, 1000);"
"shot.addEventListener('click', async (e)=>{ const r=shot.getBoundingClientRect(); const x=Math.max(0,Math.min(1279,Math.round((e.clientX-r.left)*1280/r.width))); const y=Math.max(0,Math.min(719,Math.round((e.clientY-r.top)*720/r.height))); st.textContent='touch '+x+','+y; try{ await fetch('/api/touch?x='+x+'&y='+y,{method:'POST'}); }catch(err){ st.textContent='touch failed'; } });"
"async function press(b){ st.textContent='button '+b; try{ await fetch('/api/input?button='+encodeURIComponent(b),{method:'POST'}); }catch(err){ st.textContent='input failed'; } }"
"</script></body></html>";

static void handle_remote(TransferServer* s, int fd) { s->remote_wanted_until = armGetSystemTick() + armNsToTicks(8000000000ULL); send_simple(fd, 200, "OK", "text/html; charset=utf-8", REMOTE_HTML); }


static void handle_index(int fd) {
    size_t len = transfer_page_html_size;
    send_fmt(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n", len);
    send_all(fd, transfer_page_html, len);
}


static void handle_input(TransferServer* s, int fd, const char* query) {
    char btn[64] = {0};
    query_get(query, "button", btn, sizeof(btn));
    uint64_t mask = 0;
    if (strcasecmp(btn, "A")==0) mask = HidNpadButton_A;
    else if (strcasecmp(btn, "B")==0) mask = HidNpadButton_B;
    else if (strcasecmp(btn, "X")==0) mask = HidNpadButton_X;
    else if (strcasecmp(btn, "Y")==0) mask = HidNpadButton_Y;
    else if (strcasecmp(btn, "L")==0) mask = HidNpadButton_L;
    else if (strcasecmp(btn, "R")==0) mask = HidNpadButton_R;
    else if (strcasecmp(btn, "ZL")==0) mask = HidNpadButton_ZL;
    else if (strcasecmp(btn, "ZR")==0) mask = HidNpadButton_ZR;
    else if (strcasecmp(btn, "Plus")==0 || strcmp(btn,"+")==0) mask = HidNpadButton_Plus;
    else if (strcasecmp(btn, "Minus")==0 || strcmp(btn,"-")==0) mask = HidNpadButton_Minus;
    else if (strcasecmp(btn, "Up")==0) mask = HidNpadButton_Up;
    else if (strcasecmp(btn, "Down")==0) mask = HidNpadButton_Down;
    else if (strcasecmp(btn, "Left")==0) mask = HidNpadButton_Left;
    else if (strcasecmp(btn, "Right")==0) mask = HidNpadButton_Right;
    else { send_json_error(fd, 400, "unknown button"); return; }
    transfer_server_push_button(s, mask);
    send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}");
}

static void handle_api_log(int fd, const char* query) {
    /* Plain-text tail of the app log (default) or the USB bring-up log, so a
     * device that misbehaves can be diagnosed from the same PC session that is
     * already talking to port 7777. Read-only, size-capped. */
    char which[16] = {0};
    query_get(query, "file", which, sizeof(which));
    const char* fs_path = "sdmc:/allnrostore/allnrostore.log";
    if (strcasecmp(which, "usb") == 0)
        fs_path = "sdmc:/allnrostore/usb.log";
    else if (strcasecmp(which, "catalog") == 0)
        fs_path = "sdmc:/allnrostore/allnrostore.log";

    FILE* f = fopen(fs_path, "rb");
    if (!f) {
        send_simple(fd, 200, "OK", "text/plain; charset=utf-8",
                    "no log file yet\n");
        return;
    }
    uint64_t size = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        const long end = ftell(f);
        if (end > 0)
            size = (uint64_t)end;
    }
    const uint64_t cap = 200 * 1024;
    uint64_t start = size > cap ? size - cap : 0;
    if (fseek(f, (long)start, SEEK_SET) != 0) {
        fclose(f);
        send_json_error(fd, 500, "seek failed");
        return;
    }
    send_fmt(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n"
                 "Content-Length: %llu\r\nCache-Control: no-store\r\n"
                 "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
             (unsigned long long)(size - start));
    char buf[4096];
    uint64_t left = size - start;
    while (left > 0) {
        const size_t want = left > sizeof(buf) ? sizeof(buf) : (size_t)left;
        const size_t got = fread(buf, 1, want, f);
        if (got == 0)
            break;
        if (send_all(fd, buf, got) != 0)
            break;
        left -= got;
    }
    fclose(f);
}

static void handle_client(TransferServer* s, int fd) {
    char buf[TS_MAX_HDR];
    size_t hdr_len = 0;
    char* body = NULL;
    if (recv_headers(fd, buf, sizeof(buf), &hdr_len, &body) != 0) return;
    /* parse request line */
    char method[16] = {0}, url[1024] = {0};
    sscanf(buf, "%15s %1023s", method, url);
    char* qmark = strchr(url, '?');
    char path[1024] = {0};
    char query[1024] = {0};
    if (qmark) { size_t l=(size_t)(qmark-url); if(l>=sizeof(path))l=sizeof(path)-1; memcpy(path,url,l); path[l]=0; snprintf(query,sizeof(query),"%s",qmark+1); }
    else snprintf(path,sizeof(path),"%s",url);

    if (strcmp(method, "OPTIONS") == 0) {
        send_fmt(fd, "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET,POST,PUT,OPTIONS\r\nAccess-Control-Allow-Headers: *\r\nConnection: close\r\n\r\n");
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/") == 0) { handle_index(fd); return; }
    if (strcmp(method, "GET") == 0 && (strcmp(path, "/remote") == 0 || strcmp(path, "/remote/") == 0)) { handle_remote(s, fd); return; }
    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/screen.bmp") == 0) { handle_screen(s, fd); return; }
    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/list") == 0) { handle_api_list(fd, query); return; }
    if (strcmp(method, "GET") == 0 && (strcmp(path, "/api/log") == 0 || strcmp(path, "/api/usb.log") == 0)) {
        if (strcmp(path, "/api/usb.log") == 0)
            handle_api_log(fd, "file=usb");
        else
            handle_api_log(fd, query);
        return;
    }
    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/stat") == 0) {
        char req[TS_MAX_PATH]={0}, fs[TS_MAX_PATH]={0}; query_get(query, "path", req, sizeof(req));
        if (!req[0] || !safe_path(req, fs, sizeof(fs))) { send_json_error(fd,400,"bad path"); return; }
        struct stat st; if (stat(fs,&st)!=0) { send_simple(fd,200,"OK","application/json","{\"ok\":true,\"exists\":false}"); return; }
        char b[256]; snprintf(b,sizeof(b),"{\"ok\":true,\"exists\":true,\"size\":%llu,\"dir\":%s}",(unsigned long long)st.st_size,S_ISDIR(st.st_mode)?"true":"false");
        send_simple(fd,200,"OK","application/json",b); return;
    }
    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/hash") == 0) {
        char req[TS_MAX_PATH]={0}, fs[TS_MAX_PATH]={0}; query_get(query, "path", req, sizeof(req));
        if (!req[0] || !safe_path(req, fs, sizeof(fs))) { send_json_error(fd,400,"bad path"); return; }
        struct stat st; if (stat(fs,&st)!=0 || S_ISDIR(st.st_mode)) { send_json_error(fd,404,"not found"); return; }
        FILE* f = fopen(fs, "rb");
        if (!f) { send_json_error(fd,500,"open failed"); return; }
        Sha256Context sha; sha256ContextCreate(&sha);
        unsigned char bufh[65536]; size_t n; unsigned long long total=0;
        while ((n=fread(bufh,1,sizeof(bufh),f))>0) { sha256ContextUpdate(&sha, bufh, (u32)n); total += (unsigned long long)n; }
        fclose(f);
        u8 digest[SHA256_HASH_SIZE]; sha256ContextGetHash(&sha, digest);
        char hex[65]; for(int i=0;i<SHA256_HASH_SIZE;i++) snprintf(hex+i*2,3,"%02x",digest[i]); hex[64]=0;
        char b[320]; snprintf(b,sizeof(b),"{\"ok\":true,\"path\":\"%s\",\"size\":%llu,\"sha256\":\"%s\"}", req, total, hex);
        send_simple(fd,200,"OK","application/json",b); return;
    }
    if ((strcmp(method, "POST") == 0 || strcmp(method,"GET")==0) && strcmp(path, "/api/mkdir") == 0) { handle_api_mkdir(fd, query); return; }
    if ((strcmp(method, "POST") == 0 || strcmp(method,"GET")==0) && strcmp(path, "/api/delete") == 0) { handle_api_delete(fd, query); return; }
    if ((strcmp(method, "POST") == 0 || strcmp(method,"GET")==0) && strcmp(path, "/api/rename") == 0) { handle_api_rename(fd, query); return; }
    if ((strcmp(method, "POST") == 0 || strcmp(method,"GET")==0) && strcmp(path, "/api/move") == 0) { handle_api_move(fd, query); return; }
    if ((strcmp(method, "POST") == 0 || strcmp(method,"GET")==0) && strcmp(path, "/api/create") == 0) { handle_api_create(s, fd, query); return; }
    if ((strcmp(method, "POST") == 0) && strcmp(path, "/api/input") == 0) { handle_input(s, fd, query); return; }
    if ((strcmp(method, "POST") == 0) && strcmp(path, "/api/touch") == 0) {
        char xs[16]={0}, ys[16]={0}; query_get(query, "x", xs, sizeof(xs)); query_get(query, "y", ys, sizeof(ys));
        int x = atoi(xs), y = atoi(ys);
        if (x < 0) x = 0; if (x >= 1280) x = 1279; if (y < 0) y = 0; if (y >= 720) y = 719;
        transfer_server_push_touch_tap(s, x, y);
        send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}");
        return;
    }
    if (strncmp(path, "/dl/", 4) == 0 && (strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0)) {
        /* path above has the query stripped; handle_dl and handle_ul parse their
         * own options (?offset=, ?total=, ?x=) from the URL, so hand them a copy
         * that still has it. Without this every upload chunk was written at
         * offset 0 and sized to the chunk length, corrupting the file. */
        char with_q[2048];
        snprintf(with_q, sizeof(with_q), "%s%s%s", path, query[0] ? "?" : "", query);
        handle_dl(s, fd, with_q, buf, strcmp(method, "HEAD") == 0);
        return;
    }
    if (strncmp(path, "/ul/", 4) == 0 && strcmp(method, "PUT") == 0) {
        char with_q[2048];
        snprintf(with_q, sizeof(with_q), "%s%s%s", path, query[0] ? "?" : "", query);
        handle_ul(s, fd, with_q, buf, hdr_len, body);
        return;
    }
    if (strcmp(path, "/api/status") == 0 || strcmp(path, "/api/info") == 0) {
        uint64_t free_bytes = 0;
        struct statvfs vfs;
        if (statvfs("sdmc:/", &vfs) == 0) {
            free_bytes = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
        }
        char b[768];
#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif
        snprintf(b, sizeof(b),
                 "{\"ok\":true,\"running\":true,\"nexus\":true,\"name\":\"All NRO Store\",\"product\":\"NEXUS\",\"version\":\"" APP_VERSION "\","
                 "\"port\":%u,\"bytes_total\":%llu,\"bps\":%llu,\"active\":%d,\"free\":%llu,"
                 "\"transports\":{\"wifi_http\":true,\"usb_mtp\":true,\"usb_turbo_companion\":true},"
                 "\"large_file_windows\":{\"recommended\":\"usb_turbo_companion\",\"mtp_explorer_over_4gib\":false}}",
                 (unsigned)s->port,
                 (unsigned long long)g_ts_bytes_total,
                 (unsigned long long)g_ts_bps,
                 s->active_transfers,
                 (unsigned long long)free_bytes);
        send_simple(fd, 200, "OK", "application/json", b); return;
    }
    if (strcmp(path, "/api") == 0 || strcmp(path, "/api/capabilities") == 0 || strcmp(path, "/api/nexus") == 0) {
        char b[640];
#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif
        snprintf(b, sizeof(b),
                 "{\"ok\":true,\"nexus\":true,\"name\":\"All NRO Store\",\"version\":\"" APP_VERSION "\","
                 "\"api\":[\"/api/status\",\"/api/capabilities\",\"/api/list\",\"/api/stat\",\"/api/hash\",\"/api/mkdir\",\"/api/delete\",\"/api/rename\",\"/api/move\",\"/api/create\",\"/ul/{path}?offset=\",\"/dl/{path}\",\"/api/screen.bmp\",\"/api/remote\",\"/api/input\",\"/api/touch\"],"
                 "\"transports\":{\"wifi_http\":{\"enabled\":true,\"port\":%u,\"chunked_upload\":true,\"offset_bytes\":true,\"resume_model\":\"offset\"},"
                 "\"usb_mtp\":{\"enabled\":true,\"mode\":\"compatibility\",\"windows_explorer_over_4gib\":false},"
                 "\"usb_turbo_companion\":{\"enabled\":true,\"mode\":\"recommended_for_large_files\",\"offset_64bit\":true,\"requires_pc_companion\":true}},"
                 "\"notes\":{\"windows_large_files\":\"Use USB Turbo PC companion for files over 4 GiB. Windows Explorer MTP may abort >4 GiB.\"}}",
                 (unsigned)s->port);
        send_simple(fd, 200, "OK", "application/json", b); return;
    }
    if (strcmp(path, "/api/login") == 0 || strcmp(path, "/api/logout") == 0) {
        send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}"); return;
    }
        if (strcmp(path, "/api/jobs") == 0) {
        /* Stack-light response: avoid large Job[N] copy on limited thread stack. */
        char body[4096]; size_t off=0;
        off += snprintf(body+off, sizeof(body)-off, "{\"ok\":true,\"jobs\":[");
        mutexLock(&s->jobs_lock);
        int n = s->job_count;
        if (n > TS_MAX_JOBS) n = TS_MAX_JOBS;
        int emitted = 0;
        for (int i=0;i<n && off + 300 < sizeof(body); i++) {
            Job* j=&s->jobs[i];
            char name[96]; char pathbuf[192];
            snprintf(name,sizeof(name),"%.*s", (int)sizeof(j->name)-1, j->name);
            snprintf(pathbuf,sizeof(pathbuf),"%.*s", (int)sizeof(j->path)-1, j->path);
            for (char *p=name; *p; ++p) { if (*p=='"' || *p=='\\' || (unsigned char)*p < 32) *p='_'; }
            for (char *p=pathbuf; *p; ++p) { if (*p=='"' || *p=='\\' || (unsigned char)*p < 32) *p='_'; }
            off += snprintf(body+off, sizeof(body)-off,
                "%s{\"name\":\"%s\",\"path\":\"%s\",\"direction\":%d,\"active\":%s,\"done\":%s,\"failed\":%s,\"bytes_done\":%llu,\"bytes_total\":%llu,\"bps\":%llu}",
                (emitted?",":""), name, pathbuf, j->direction,
                j->active?"true":"false", j->done?"true":"false", j->failed?"true":"false",
                (unsigned long long)j->bytes_done, (unsigned long long)j->bytes_total, (unsigned long long)j->bps);
            emitted++;
        }
        mutexUnlock(&s->jobs_lock);
        if (off + 8 < sizeof(body)) off += snprintf(body+off, sizeof(body)-off, "]}");
        else snprintf(body,sizeof(body),"{\"ok\":true,\"jobs\":[]}");
        send_simple(fd, 200, "OK", "application/json", body); return;
    }
if (strcmp(path, "/api/cancel") == 0) {
        send_simple(fd, 200, "OK", "application/json", "{\"ok\":true}"); return;
    }
    if (strcmp(path, "/api/copy") == 0) {
        send_simple(fd, 200, "OK", "application/json", "{\"ok\":false,\"error\":\"copy not supported yet\"}"); return;
    }

    send_json_error(fd, 404, "no such endpoint");
}

typedef struct {
    TransferServer* s;
    int fd;
    int slot;
} ConnArg;

static void conn_worker(void* arg) {
    ConnArg* a = (ConnArg*)arg;
    TransferServer* s = a->s;
    int fd = a->fd;
    int slot = a->slot;
    free(a);
    s->active_transfers++;
    handle_client(s, fd);
    close(fd);
    s->active_transfers--;
    s->conn_fd[slot] = -1;
    s->conn_busy[slot] = 0;
}

static void server_thread(void* arg) {
    TransferServer* s = (TransferServer*)arg;
    while (s->running) {
        struct sockaddr_in addr;
        socklen_t alen = sizeof(addr);
        int cfd = accept(s->listen_fd, (struct sockaddr*)&addr, &alen);
        if (cfd < 0) {
            if (!s->running) break;
            svcSleepThread(10000000ULL);
            continue;
        }
        struct timeval tv; tv.tv_sec = 10; tv.tv_usec = 0;
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int one = 1; setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        int sb = 1024 * 1024;
        setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &sb, sizeof(sb));
        setsockopt(cfd, SOL_SOCKET, SO_RCVBUF, &sb, sizeof(sb));

        /* Give the connection its own thread so parallel chunked transfers
         * actually run at the same time instead of being handled one by one. */
        int slot = -1;
        for (int i = 0; i < TS_MAX_CONN; i++) {
            if (s->conn_busy[i]) continue;
            if (s->conn_started[i]) {
                threadWaitForExit(&s->conn_threads[i]);
                threadClose(&s->conn_threads[i]);
                s->conn_started[i] = 0;
            }
            slot = i;
            break;
        }
        if (slot < 0) {
            /* too many simultaneous connections: answer instead of dropping the
             * connection, so the browser can retry instead of "Failed to fetch" */
            send_json_error(cfd, 503, "busy");
            close(cfd);
            continue;
        }

        ConnArg* a = (ConnArg*)malloc(sizeof(*a));
        if (!a) { send_json_error(cfd, 503, "busy"); close(cfd); continue; }
        a->s = s; a->fd = cfd; a->slot = slot;
        s->conn_fd[slot] = cfd;
        s->conn_busy[slot] = 1;
        Result rc = threadCreate(&s->conn_threads[slot], conn_worker, a, NULL, 0x10000, 0x2B, -2);
        if (R_FAILED(rc)) {
            s->conn_fd[slot] = -1;
            s->conn_busy[slot] = 0;
            free(a);
            close(cfd);
            continue;
        }
        s->conn_started[slot] = 1;
        rc = threadStart(&s->conn_threads[slot]);
        if (R_FAILED(rc)) {
            threadClose(&s->conn_threads[slot]);
            s->conn_started[slot] = 0;
            s->conn_fd[slot] = -1;
            s->conn_busy[slot] = 0;
            free(a);
            close(cfd);
        }
    }
}

int transfer_server_start(TransferServer** out, uint16_t port, char* err, size_t err_size) {
    if (!out) return -1;
    *out = NULL;
    TransferServer* s = (TransferServer*)calloc(1, sizeof(TransferServer));
    if (!s) { set_err(err, err_size, "oom"); return -1; }
    mutexInit(&s->lock);
    mutexInit(&s->frame_lock);
    mutexInit(&s->input_lock);
    mutexInit(&s->jobs_lock);
    mutexInit(&s->ul_lock);
    ts_lock_init();
    for (int i = 0; i < TS_MAX_CONN; i++) { s->conn_fd[i] = -1; s->conn_busy[i] = 0; s->conn_started[i] = 0; }
    s->port = port ? port : 8181;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { set_err(err, err_size, "socket failed"); free(s); return -1; }
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(s->port);
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        set_err(err, err_size, "bind failed (port %u)", (unsigned)s->port);
        close(fd); free(s); return -1;
    }
    if (listen(fd, 32) != 0) { set_err(err, err_size, "listen failed"); close(fd); free(s); return -1; }

    s->listen_fd = fd;
    s->running = true;
    s->listening = true;
    /* best-effort IP display */
    /* nifmGetCurrentIpAddress gives IP on some setups; leave as 0.0.0.0 if unavailable */
    snprintf(s->bind_ip, sizeof(s->bind_ip), "0.0.0.0");

    Result rc = threadCreate(&s->thread, server_thread, s, NULL, 0x10000, 0x2B, -2);
    if (R_FAILED(rc)) {
        set_err(err, err_size, "threadCreate failed");
        close(fd); free(s->frame); free(s); return -1;
    }
    rc = threadStart(&s->thread);
    if (R_FAILED(rc)) {
        set_err(err, err_size, "threadStart failed");
        threadClose(&s->thread); close(fd); free(s->frame); free(s); return -1;
    }
    s->thread_started = true;
    *out = s;
    return 0;
}

void transfer_server_stop(TransferServer* s) {
    if (!s) return;
    s->running = false;
    if (s->listen_fd >= 0) { shutdown(s->listen_fd, SHUT_RDWR); close(s->listen_fd); s->listen_fd = -1; }
    if (s->thread_started) { threadWaitForExit(&s->thread); threadClose(&s->thread); s->thread_started = false; }
    /* stop any connection workers still running */
    for (int i = 0; i < TS_MAX_CONN; i++) {
        if (s->conn_fd[i] >= 0) { shutdown(s->conn_fd[i], SHUT_RDWR); }
    }
    for (int i = 0; i < TS_MAX_CONN; i++) {
        if (s->conn_started[i]) {
            threadWaitForExit(&s->conn_threads[i]);
            threadClose(&s->conn_threads[i]);
            s->conn_started[i] = 0;
            s->conn_busy[i] = 0;
        }
    }
    ul_close_all(s);
    mutexLock(&s->frame_lock);
    free(s->frame); s->frame = NULL; s->frame_valid = false;
    mutexUnlock(&s->frame_lock);
    free(s);
}


bool transfer_server_remote_wanted(TransferServer* s) {
    if (!s) return false;
    return armGetSystemTick() < s->remote_wanted_until;
}

void transfer_server_capture_frame(TransferServer* s, const unsigned int* pixels, unsigned int stride_pixels) {
    if (!s || !pixels) return;
    mutexLock(&s->frame_lock);
    if (!s->frame) {
        s->frame = (u32*)malloc((size_t)UI_WIDTH * UI_HEIGHT * 4);
        if (!s->frame) { mutexUnlock(&s->frame_lock); return; }
    }
    for (u32 y = 0; y < UI_HEIGHT; y++) {
        const u32* src = pixels + (size_t)y * stride_pixels;
        u32* dst = s->frame + (size_t)y * UI_WIDTH;
        for (u32 x = 0; x < UI_WIDTH; x++) {
            u32 p = src[x];
            u32 r = p & 0xFF;
            u32 g8 = (p >> 8) & 0xFF;
            u32 b = (p >> 16) & 0xFF;
            u32 a = (p >> 24) & 0xFF;
            dst[x] = (a << 24) | (r << 16) | (g8 << 8) | b; /* RGBA8 -> BGRA for BMP */
        }
    }
    s->frame_valid = true;
    s->frame_stride = UI_WIDTH * 4; /* bytes */
    mutexUnlock(&s->frame_lock);
}

void transfer_server_get_status(TransferServer* s, TransferServerStatus* out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s) return;
    out->running = s->running;
    out->listening = s->listening;
    out->port = s->port;
    snprintf(out->bind_ip, sizeof(out->bind_ip), "%s", s->bind_ip);
    snprintf(out->last_error, sizeof(out->last_error), "%s", s->last_error);
    out->bytes_sent = s->bytes_sent;
    out->bytes_recv = s->bytes_recv;
    out->active_transfers = s->active_transfers;

    /* sample speed history (1 sample per second). Also decay the global speed
     * to 0 when no bytes arrived for a full second, otherwise the last measured
     * speed stays frozen after a transfer completes. */
    u64 now = armGetSystemTick();
    u64 freq = armGetSystemTickFreq();
    ts_lock_init();
    mutexLock(&g_ts_lock);
    if (g_ts_last_tick && freq > 0) {
        u64 dt = now - g_ts_last_tick;
        if (dt >= freq) {
            g_ts_bps = (g_ts_bytes_window * freq) / dt;
            g_ts_down_bps = (g_ts_down_window * freq) / dt;
            g_ts_up_bps = (g_ts_up_window * freq) / dt;
            g_ts_bytes_window = 0;
            g_ts_down_window = 0;
            g_ts_up_window = 0;
            g_ts_last_tick = now;
        }
    } else if (!g_ts_last_tick) {
        g_ts_last_tick = now;
    }
    uint64_t cur_bps = g_ts_bps;
    uint64_t cur_down_bps = g_ts_down_bps;
    uint64_t cur_up_bps = g_ts_up_bps;
    mutexUnlock(&g_ts_lock);

    out->speed_bps = cur_bps;

    if (!s->hist_last_tick) s->hist_last_tick = now;
    if (now - s->hist_last_tick >= freq && freq > 0) {
        /* push sample (KB/s). Use decayed values so the graph returns to 0. */
        unsigned int down = (unsigned int)(cur_down_bps / 1000ULL);
        unsigned int up = (unsigned int)(cur_up_bps / 1000ULL);
        if (s->hist_count < TS_HIST) {
            s->hist_down[s->hist_count] = down;
            s->hist_up[s->hist_count] = up;
            s->hist_count++;
        } else {
            memmove(&s->hist_down[0], &s->hist_down[1], (TS_HIST - 1) * sizeof(unsigned int));
            memmove(&s->hist_up[0], &s->hist_up[1], (TS_HIST - 1) * sizeof(unsigned int));
            s->hist_down[TS_HIST - 1] = down;
            s->hist_up[TS_HIST - 1] = up;
        }
        s->hist_last_tick = now;
    }

    out->hist_count = s->hist_count;
    for (int i = 0; i < TS_HIST; i++) {
        out->hist_down[i] = s->hist_down[i];
        out->hist_up[i] = s->hist_up[i];
    }
    mutexLock(&s->jobs_lock);
    /* Newest first, and transfers still running before finished history,
     * so the live progress the user cares about is the top row. */
    int out_n = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = s->job_count - 1; i >= 0 && out_n < TS_MAX_JOBS; i--) {
            int want_active = (pass == 0);
            if ((s->jobs[i].active != 0) != want_active) continue;
            snprintf(out->jobs[out_n].name, sizeof(out->jobs[out_n].name), "%s", s->jobs[i].name);
            snprintf(out->jobs[out_n].path, sizeof(out->jobs[out_n].path), "%s", s->jobs[i].path);
            out->jobs[out_n].bytes_done = s->jobs[i].bytes_done;
            out->jobs[out_n].bytes_total = s->jobs[i].bytes_total;
            out->jobs[out_n].bps = s->jobs[i].bps;
            out->jobs[out_n].direction = s->jobs[i].direction;
            out->jobs[out_n].active = s->jobs[i].active;
            out->jobs[out_n].done = s->jobs[i].done;
            out->jobs[out_n].failed = s->jobs[i].failed;
            out_n++;
        }
    }
    out->job_count = out_n;
    mutexUnlock(&s->jobs_lock);
}

void transfer_server_publish_frame(TransferServer* s, const Ui* ui) {
    if (!s || !ui || !ui->pixels) return;
    /* Store packed BGRA with consistent stride (bytes) */
    transfer_server_capture_frame(s, ui->pixels, ui->stride / 4);
}

void transfer_server_push_button(TransferServer* s, uint64_t buttons) {
    if (!s) return;
    mutexLock(&s->input_lock);
    int next = (s->input_tail + 1) % 32;
    if (next != s->input_head) {
        s->input[s->input_tail].buttons = buttons;
        s->input[s->input_tail].touch_tap = false;
        s->input[s->input_tail].valid = true;
        s->input_tail = next;
    }
    mutexUnlock(&s->input_lock);
}

void transfer_server_push_touch_tap(TransferServer* s, int x, int y) {
    if (!s) return;
    mutexLock(&s->input_lock);
    int next = (s->input_tail + 1) % 32;
    if (next != s->input_head) {
        s->input[s->input_tail].buttons = 0;
        s->input[s->input_tail].touch_x = x;
        s->input[s->input_tail].touch_y = y;
        s->input[s->input_tail].touch_tap = true;
        s->input[s->input_tail].valid = true;
        s->input_tail = next;
    }
    mutexUnlock(&s->input_lock);
}

bool transfer_server_poll_input(TransferServer* s, uint64_t* buttons_down,
                                int* touch_x, int* touch_y, bool* touch_tap) {
    if (!s) return false;
    bool ok = false;
    mutexLock(&s->input_lock);
    if (s->input_head != s->input_tail) {
        InputEvent* e = &s->input[s->input_head];
        if (buttons_down) *buttons_down = e->buttons;
        if (touch_x) *touch_x = e->touch_x;
        if (touch_y) *touch_y = e->touch_y;
        if (touch_tap) *touch_tap = e->touch_tap;
        s->input_head = (s->input_head + 1) % 32;
        ok = true;
    }
    mutexUnlock(&s->input_lock);
    return ok;
}

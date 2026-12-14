// SPDX-License-Identifier: MIT
// Vendor-channel responder (interface 1): the Turbo command set only.
//
// It runs on its own endpoints and its own thread, so the MTP responder on
// interface 0 keeps serving Explorer at the same time. The wire format is the
// same MTP container the client already speaks:
//   command  : <len:u32> <type=1:u16> <code:u16> <tid:u32> <params...>
//   data     : <len=12+n:u32> <type=2:u16> <code:u16> <tid:u32> <payload>
//   response : <len:u32> <type=3:u16> <code:u16> <tid:u32> <params...>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <switch.h>

#include "transport.h"
#include "shared_file.h"
#include "status.h"

#define V_CMD_MAX 1024
#define V_DATA   (1u << 20)

#define OP_OPEN_SESSION   0x1002
#define OP_CLOSE_SESSION  0x1003
#define OP_TURBO_WRITE    0x9F01
#define OP_TURBO_READ     0x9F02
#define OP_TURBO_SET_PATH 0x9F03
#define OP_TURBO_OPEN     0x9F04
#define OP_TURBO_COMMIT   0x9F05
#define OP_TURBO_LIST     0x9F06
#define OP_TURBO_INFO     0x9F07
#define OP_TURBO_MKDIR    0x9F08
#define OP_TURBO_DELETE   0x9F09
#define OP_TURBO_ABORT    0x9F0A

#define RC_OK          0x2001
#define RC_GENERAL     0x2002
#define RC_BAD_PARAM   0x2006
#define RC_NO_OBJECT   0x2007
#define RC_ACCESS      0x2009
#define RC_STORE_FULL  0x200A
#define RC_TOO_LARGE   0x200B
#define RC_INCOMPLETE  0x200C

#define V_PATH_MAX 1024
#define V_TIMEOUT  8000u

static uint8_t g_cmd[V_CMD_MAX];
static uint8_t g_data[V_DATA];
static uint8_t g_carry[V_CMD_MAX];
static uint32_t g_carry_len;
static char g_rel[V_PATH_MAX] = "/";
static volatile int *g_stop;

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static bool stopping(void) { return g_stop && *g_stop; }

/* Reads exactly n bytes from the vendor IN endpoint (host -> device). */
static int read_exact(uint8_t *dst, uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        if (stopping()) return TP_STOPPED;
        uint32_t got = 0;
        int r = tp_vendor_read_begin(dst + done, n - done);
        if (r == TP_OK) r = tp_vendor_read_end(&got, V_TIMEOUT);
        if (r != TP_OK) return r;
        if (got == 0) return TP_DISCONNECTED;
        done += got;
    }
    return TP_OK;
}

/* Writes exactly n bytes to the vendor OUT endpoint (device -> host). */
static int write_exact(const uint8_t *src, uint32_t n)
{
    uint32_t done = 0;
    while (done < n) {
        if (stopping()) return TP_STOPPED;
        uint32_t chunk = n - done;
        if (chunk > V_DATA) chunk = V_DATA;
        uint32_t sent = 0;
        int r = tp_vendor_write_begin(src + done, chunk);
        if (r == TP_OK) r = tp_vendor_write_end(&sent, V_TIMEOUT);
        if (r != TP_OK) return r;
        done += sent ? sent : chunk;
    }
    return TP_OK;
}

/* After the command container the host may glue the data header to it, so the
 * bytes past the command go into a carry buffer that read_exact() drains. */
static int read_payload(uint8_t *dst, uint32_t n)
{
    uint32_t done = 0;
    if (g_carry_len) {
        uint32_t take = g_carry_len < n ? g_carry_len : n;
        memcpy(dst, g_carry, take);
        done = take;
        g_carry_len -= take;
        if (g_carry_len) memmove(g_carry, g_carry + take, g_carry_len);
    }
    return done == n ? TP_OK : read_exact(dst + done, n - done);
}

/* Consumes one data-out container: header + payload, streaming into a sink. */
typedef int (*sink_fn)(const uint8_t *data, uint32_t len, void *ctx);
static int recv_container(sink_fn sink, void *ctx, uint32_t *out_total)
{
    uint8_t hdr[12];
    int r = read_payload(hdr, 12);
    if (r != TP_OK) return r;
    if (rd16(hdr + 4) != 2) return TP_ERROR; /* not a data container */
    uint32_t total = rd32(hdr);
    if (total < 12) return TP_ERROR;
    uint32_t left = total - 12;
    *out_total = left;
    while (left) {
        uint32_t chunk = left < V_DATA ? left : V_DATA;
        r = read_payload(g_data, chunk);
        if (r != TP_OK) return r;
        if (sink && sink(g_data, chunk, ctx) != 0) return TP_ERROR;
        left -= chunk;
    }
    return TP_OK;
}

static int send_container(uint16_t code, uint32_t tid, const uint8_t *payload, uint32_t len)
{
    uint8_t hdr[12];
    uint32_t total = 12 + len;
    wr32(hdr, total);
    wr16(hdr + 4, 2);
    wr16(hdr + 6, code);
    wr32(hdr + 8, tid);
    int r = write_exact(hdr, 12);
    if (r == TP_OK && len) r = write_exact(payload, len);
    return r;
}

static int send_response(uint32_t tid, uint16_t code, const uint32_t *params, int np)
{
    uint8_t resp[64];
    uint32_t len = 12 + 4u * (uint32_t)np;
    wr32(resp, len);
    wr16(resp + 4, 3);
    wr16(resp + 6, code);
    wr32(resp + 8, tid);
    for (int i = 0; i < np; i++) wr32(resp + 12 + 4 * i, params[i]);
    return write_exact(resp, len);
}

/* ---- path handling --------------------------------------------------------- */

static bool resolve_path(const char *rel, char *out, size_t out_sz)
{
    char clean[V_PATH_MAX];
    size_t co = 0;
    const char *p = rel ? rel : "";
    while (*p == '/' || *p == '\\') p++;
    while (*p) {
        const char *end = p;
        while (*end && *end != '/' && *end != '\\') end++;
        size_t clen = (size_t)(end - p);
        if (clen) {
            if (clen == 2 && p[0] == '.' && p[1] == '.') return false;
            if (!(clen == 1 && p[0] == '.')) {
                if (co + 1 + clen + 1 >= sizeof(clean)) return false;
                clean[co++] = '/';
                for (size_t i = 0; i < clen; i++) {
                    unsigned char c = (unsigned char)p[i];
                    if (c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
                        c == '|' || c < 0x20)
                        c = '_';
                    clean[co++] = (char)c;
                }
            }
        }
        p = *end ? end + 1 : end;
    }
    clean[co] = 0;
    int w = snprintf(out, out_sz, "sdmc:%s", co ? clean : "/");
    return w > 0 && (size_t)w < out_sz;
}

static void mkdir_parents(const char *full)
{
    char tmp[V_PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", full);
    for (char *p = tmp + 6; *p; p++) { /* skip "sdmc:" */
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0777);
            *p = '/';
        }
    }
}

/* ---- operations ------------------------------------------------------------ */

typedef struct { int slot; uint64_t offset; int err; } write_ctx;

static int write_sink(const uint8_t *data, uint32_t len, void *ctx)
{
    write_ctx *w = ctx;
    if (sf_write_at(w->slot, w->offset, data, len) != 0) { w->err = 1; return -1; }
    w->offset += len;
    return 0;
}

static int op_write_chunk(const uint32_t *p, int np, uint32_t tid, bool *handled)
{
    *handled = true;
    if (np < 4) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    int slot = (int)p[0];
    uint64_t off = (uint64_t)p[1] | (uint64_t)p[2] << 32;
    write_ctx ctx = { slot, off, 0 };
    uint32_t total = 0;
    int r = recv_container(write_sink, &ctx, &total);
    if (r != TP_OK) return r;
    uint32_t resp = (uint32_t)(ctx.offset - off);
    uint16_t code = ctx.err ? RC_GENERAL : RC_OK;
    send_response(tid, code, &resp, 1);
    return TP_OK;
}

static int op_read_chunk(const uint32_t *p, int np, uint32_t tid, bool *handled)
{
    *handled = true;
    if (np < 4) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    int slot = (int)p[0];
    uint64_t off = (uint64_t)p[1] | (uint64_t)p[2] << 32;
    uint32_t want = p[3];
    bool ro = false;
    uint64_t fsize = 0;
    char nm[64];
    if (!sf_info(slot, &ro, &fsize, nm, sizeof(nm))) { send_response(tid, RC_NO_OBJECT, NULL, 0); return TP_OK; }
    if (off > fsize) off = fsize;
    uint64_t left = fsize - off;
    if (left > want) left = (uint64_t)want;

    uint8_t hdr[12];
    uint32_t total = 12 + (uint32_t)left;
    wr32(hdr, total);
    wr16(hdr + 4, 2);
    wr16(hdr + 6, OP_TURBO_READ);
    wr32(hdr + 8, tid);
    int r = write_exact(hdr, 12);
    uint64_t done = 0;
    while (r == TP_OK && done < left) {
        uint32_t chunk = (uint32_t)((left - done) < V_DATA ? (left - done) : V_DATA);
        uint32_t got = 0;
        if (sf_read_at(slot, off + done, g_data, chunk, &got) != 0) { r = TP_ERROR; break; }
        if (got == 0) { r = TP_ERROR; break; }
        r = write_exact(g_data, got);
        done += got;
    }
    if (r == TP_OK) {
        uint32_t resp = (uint32_t)done;
        send_response(tid, RC_OK, &resp, 1);
    }
    return r;
}

static int op_set_path(const uint32_t *p, int np, uint32_t tid, bool *handled)
{
    (void)p; (void)np;
    *handled = true;
    uint8_t hdr[12];
    int r = read_payload(hdr, 12);
    if (r != TP_OK) return r;
    if (rd16(hdr + 4) != 2) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    uint32_t total = rd32(hdr);
    if (total < 12 || total - 12 >= sizeof(g_rel)) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    r = read_payload((uint8_t *)g_rel, total - 12);
    if (r != TP_OK) return r;
    g_rel[total - 12] = 0;
    if (!g_rel[0]) { g_rel[0] = '/'; g_rel[1] = 0; }
    send_response(tid, RC_OK, NULL, 0);
    return TP_OK;
}

static int op_open(const uint32_t *p, int np, uint32_t tid, bool *handled)
{
    *handled = true;
    if (np < 3) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    bool read_only = p[0] != 0;
    uint64_t total = read_only ? UINT64_MAX : ((uint64_t)p[1] | (uint64_t)p[2] << 32);
    char full[V_PATH_MAX];
    if (!resolve_path(g_rel, full, sizeof(full))) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    if (!read_only) mkdir_parents(full);
    uint64_t fsize = 0;
    int slot = sf_open(full, total, read_only, &fsize);
    if (slot < 0) { send_response(tid, read_only ? RC_NO_OBJECT : RC_ACCESS, NULL, 0); return TP_OK; }
    uint32_t rp[3] = { (uint32_t)slot, (uint32_t)(fsize & 0xFFFFFFFFu), (uint32_t)(fsize >> 32) };
    send_response(tid, RC_OK, rp, 3);
    return TP_OK;
}

static int op_commit(const uint32_t *p, int np, uint32_t tid, bool *handled)
{
    *handled = true;
    if (np < 1) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    uint64_t done = 0;
    if (!sf_commit_slot((int)p[0], &done, NULL, 0)) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    status_log("USB vendor: committed %llu bytes", (unsigned long long)done);
    send_response(tid, RC_OK, NULL, 0);
    return TP_OK;
}

static int json_escape(char *out, size_t sz, const char *s)
{
    size_t o = 0;
    for (; s && *s && o + 8 < sz; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
        else if (c < 0x20) o += (size_t)snprintf(out + o, sz - o, "\\u%04x", c);
        else out[o++] = (char)c;
    }
    out[o] = 0;
    return (int)o;
}

static int op_list(int np, uint32_t tid, bool *handled)
{
    (void)np;
    *handled = true;
    char full[V_PATH_MAX];
    if (!resolve_path(g_rel, full, sizeof(full))) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    DIR *d = opendir(full);
    if (!d) { send_response(tid, RC_NO_OBJECT, NULL, 0); return TP_OK; }
    size_t cap = V_DATA, o = 0;
    char *out = malloc(cap);
    if (!out) { closedir(d); send_response(tid, RC_GENERAL, NULL, 0); return TP_OK; }
    o += (size_t)snprintf(out + o, cap - o, "[");
    bool first = true;
    struct dirent *e;
    char esc[600];
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p2[V_PATH_MAX];
        snprintf(p2, sizeof(p2), "%s/%s", full, e->d_name);
        struct stat st;
        if (stat(p2, &st) != 0) continue;
        json_escape(esc, sizeof(esc), e->d_name);
        int n = snprintf(out + o, cap - o, "%s{\"name\":\"%s\",\"is_dir\":%s,\"size\":%llu,\"mtime\":%lld}",
                         first ? "" : ",", esc, S_ISDIR(st.st_mode) ? "true" : "false",
                         (unsigned long long)(S_ISDIR(st.st_mode) ? 0 : st.st_size),
                         (long long)st.st_mtime);
        if (n <= 0 || (size_t)n >= cap - o) break;
        o += (size_t)n;
        first = false;
    }
    closedir(d);
    if (o + 2 < cap) { out[o++] = ']'; out[o] = 0; }
    int r = send_container(OP_TURBO_LIST, tid, (const uint8_t *)out, (uint32_t)o);
    free(out);
    if (r == TP_OK) send_response(tid, RC_OK, NULL, 0);
    return r;
}

static int op_info(uint32_t tid, bool *handled)
{
    *handled = true;
    char json[256];
    int n = snprintf(json, sizeof(json),
                     "{\"mps\":%u,\"speed_mps\":%u,\"vendor\":1}",
                     (unsigned)tp_vendor_mps(), (unsigned)tp_max_packet());
    int r = send_container(OP_TURBO_INFO, tid, (const uint8_t *)json, (uint32_t)n);
    if (r == TP_OK) send_response(tid, RC_OK, NULL, 0);
    return r;
}

static int op_mkdir(int np, uint32_t tid, bool *handled)
{
    (void)np;
    *handled = true;
    char full[V_PATH_MAX];
    if (!resolve_path(g_rel, full, sizeof(full))) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    mkdir_parents(full);
    send_response(tid, mkdir(full, 0777) == 0 || access(full, F_OK) == 0 ? RC_OK : RC_GENERAL, NULL, 0);
    return TP_OK;
}

static int op_delete(int np, uint32_t tid, bool *handled)
{
    (void)np;
    *handled = true;
    char full[V_PATH_MAX];
    if (!resolve_path(g_rel, full, sizeof(full))) { send_response(tid, RC_BAD_PARAM, NULL, 0); return TP_OK; }
    send_response(tid, remove(full) == 0 ? RC_OK : RC_GENERAL, NULL, 0);
    return TP_OK;
}

/* ---- loop ------------------------------------------------------------------ */

/* Reads one command container. Returns TP_TIMEOUT when nothing arrives. */
static int read_command(uint32_t *t_id, uint16_t *code, uint32_t *params, int *np, uint32_t *cmd_len)
{
    uint8_t hdr[12];
    uint32_t got = 0;
    int r = tp_vendor_read_begin(g_cmd, V_CMD_MAX);
    if (r == TP_OK) r = tp_vendor_read_end(&got, 1000);
    if (r == TP_TIMEOUT) return TP_TIMEOUT;
    if (r != TP_OK) return r;
    if (got < 12) return TP_TIMEOUT;
    uint32_t len = rd32(g_cmd);
    if (len < 12 || len > V_CMD_MAX) len = got;
    if (len > got) len = got;
    if (rd16(g_cmd + 4) != 1) return TP_TIMEOUT;
    *code = rd16(g_cmd + 6);
    *t_id = rd32(g_cmd + 8);
    *np = (int)((len - 12) / 4);
    for (int i = 0; i < *np && i < 5; i++) params[i] = rd32(g_cmd + 12 + 4 * i);
    *cmd_len = len;
    g_carry_len = got > len ? got - len : 0;
    if (g_carry_len) {
        if (g_carry_len > sizeof(g_carry)) g_carry_len = sizeof(g_carry);
        memcpy(g_carry, g_cmd + len, g_carry_len);
    }
    return TP_OK;
}

void vendor_srv_run(volatile int *stop)
{
    g_stop = stop;
    status_log("USB vendor: responder on interface 1 started");
    while (!stopping()) {
        uint32_t tid = 0, params[5] = {0};
        uint16_t code = 0;
        int np = 0;
        uint32_t clen = 0;
        if (!tp_is_configured()) {
            svcSleepThread(50ull * 1000ull * 1000ull);
            continue;
        }
        int r = read_command(&tid, &code, params, &np, &clen);
        if (r == TP_TIMEOUT || r == TP_DISCONNECTED) {
            svcSleepThread(20ull * 1000ull * 1000ull);
            continue;
        }
        if (r != TP_OK) { status_log("USB vendor: read stopped (%d)", r); break; }

        bool handled = false;
        int rr = TP_OK;
        switch (code) {
        case OP_OPEN_SESSION:
        case OP_CLOSE_SESSION:
            send_response(tid, RC_OK, NULL, 0);
            handled = true;
            break;
        case OP_TURBO_WRITE:    rr = op_write_chunk(params, np, tid, &handled); break;
        case OP_TURBO_READ:     rr = op_read_chunk(params, np, tid, &handled); break;
        case OP_TURBO_OPEN:     rr = op_open(params, np, tid, &handled); break;
        case OP_TURBO_COMMIT:   rr = op_commit(params, np, tid, &handled); break;
        case OP_TURBO_LIST:     rr = op_list(np, tid, &handled); break;
        case OP_TURBO_INFO:     rr = op_info(tid, &handled); break;
        case OP_TURBO_MKDIR:    rr = op_mkdir(np, tid, &handled); break;
        case OP_TURBO_DELETE:   rr = op_delete(np, tid, &handled); break;
        case OP_TURBO_ABORT:    send_response(tid, RC_OK, NULL, 0); handled = true; break;
        case OP_TURBO_SET_PATH: rr = op_set_path(params, np, tid, &handled); break;
        default:
            send_response(tid, 0x2005 /* OperationNotSupported */, NULL, 0);
            handled = true;
            break;
        }
        if (!handled) send_response(tid, RC_GENERAL, NULL, 0);
        if (rr != TP_OK) { status_log("USB vendor: transfer stopped (%d)", rr); break; }
    }
    status_log("USB vendor: responder stopped");
}

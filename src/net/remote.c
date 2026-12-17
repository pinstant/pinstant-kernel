// remote.c - remote control / debug service (see remote.h, PLATFORM_PLAN §3a).
//
// One lwIP raw-API listener on TCP 7800, up to RC_MAX connections. lwIP
// callbacks only queue received pbufs; all parsing, file I/O and sending
// happens in remote_poll(), which the kernel calls inside its per-frame
// network slice, so the service never blocks a frame for long. Received data
// is acknowledged to TCP (tcp_recved) only as it is consumed, so a slow sink
// (an SD write) throttles the PC instead of filling memory.
// SPDX-License-Identifier: GPL-2.0-or-later

#if USE_REMOTE

#include "../kernel/os_settings.h"
#include "../kernel/perf_overlay.h"
#include "remote.h"
#include "net.h"
#include "rxq.h"
#include "remote_secret.h"
#include "udpsink.h"
#include "lwip/tcp.h"
#include "lwip/ip_addr.h"
#include "../lib/sha256.h"
#include "../lib/json.h"
#include "../lib/clock.h"
#include "../kernel/kernel.h"
#include "../kernel/klog.h"
#include "../kernel/dbg.h"
#include "../kernel/hvs.h"
#include "../kernel/usbhid.h"
#include "../kernel/vinput.h"     // virtual keyboard / pad for /v1/input (agent F)
#include "../kernel/hidkeys.h"    // consumer-page keys for /v1/input/key (playpause, next, ...)
#include "../kernel/gamepad.h"
#include "../kernel/pointer.h"     // POST /v1/pointer (agent F)
#include "../kernel/sysui.h"
#include "../kernel/smp.h"
#include "../kernel/duo.h"                   // Pinstant Duo go/no-go: /v1/debug/duo
#include "../kernel/fg.h"
#include "../kernel/scrsave.h"
#include "../kernel/pin_debug_nav.h"
#include "../kernel/mb.h"
#include "../kernel/pin_abi.h"
#include "../kernel/audio.h"
#include "../ui/pin_shell.h"
#include "../fatfs/ff.h"
#include "../kernel/storage.h"
#include "../kernel/storage_int.h"
#include "../kernel/guest.h"
#include "../kernel/loader.h"          // (agent E) /v1/status "program"
#include "../kernel/games.h"
#include "view_account.h"
#include "view_audio.h"
#include "view.h"                     // agent H: the browser viewer (GET /view, /v1/view)
#include "devmode.h"                  // (agent C) developer mode = this service on (+ the store's dev channel)
#include "net_guard.h"
#include "../kernel/chore.h"
#include "../kernel/fgwork.h"
#include "../kernel/xfer.h"            // uploads on the transfer card

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifndef REMOTE_FORCE_ON          // dev kernels: on without system/remote.json
#define REMOTE_FORCE_ON 0
#endif
#ifndef REMOTE_HOSTNAME
#define REMOTE_HOSTNAME "pinstant.local"
#endif
#define RC_MAX        4
#define HEAD_MAX      4096
#define OBUF          16384
#define JBODY_MAX     8192
#define PAIR_MS       (5 * 60 * 1000)
#define PAIR_TRIES    5
#define MAX_TOKENS    8
#define IDLE_MS       120000      // drop idle connections (not streams)
#define DBG_PAIR_SLOT 4

// ------------------------------------------------------- system drive --
#include "../kernel/sysdrive.h"
#include "../kernel/bt_manage.h"            // /v1/debug/bt
#include "../kernel/bt/bt_store.h"
#include "../kernel/sysboot.h"
#include "../kernel/bootimg.h"
#include "../kernel/scrsave.h"                // agent F: a remote launch wakes the screensaver
int remote_sysdrive_ready(void) { return sysdrive_mounted(); }
static uint32_t sys_gen(void) { return sysdrive_generation(); }
int sdmigrate_active(void) __attribute__((weak));
static int migration_busy(void) { return sdmigrate_active && sdmigrate_active(); }
int remote_sysdrive_number(void) { return 1; }
static uint32_t fps_x10(void) { unsigned f, m; hvs_frame_stats(&f, &m); return f; }
static uint32_t frame_us_max(void) { unsigned f, m; hvs_frame_stats(&f, &m); return m; }

// ---------------------------------------------------------------- state --
enum { C_FREE, C_HEAD, C_BODY, C_SEND, C_WS, C_CLOSE, C_VIEW, C_OSFLUSH, C_FGWAIT, C_VIEW_AUDIO };
enum { P_NONE, P_MEM, P_LOG, P_SHOT, P_FILE, P_PLOG, P_BYTES };
enum { B_NONE, B_JSON, B_FILE, B_DISCARD };
enum { A_NONE, A_REBOOT, A_TRYBOOT, A_LAUNCH, A_INSTALL };

struct rconn {
    int state;
    struct tcp_pcb *pcb;
    rxq_t rx;                        // received, not yet consumed (any size)
    int rx_eof, dead;
    uint32_t t_last;
    // agent H, the browser viewer (zeroed on accept: keep above head)
    int is_view, view_on, view_sending;
    int is_audio, audio_on, audio_sending;
    uint32_t t_open;
    const uint8_t *bytes;            // P_BYTES: the next bytes to send
    char head[HEAD_MAX];
    int hlen;
    // request
    char method[8], path[256], query[512];
    char auth[100], ws_key[64], upgrade[16], conn_hdr[32];
    uint64_t clen, got;
    int keepalive, authed, body_kind;
    uint32_t account_view_until;
    char jbody[JBODY_MAX];
    uint32_t jlen;
    void (*on_body_done)(struct rconn *c);
    // response
    uint8_t obuf[OBUF];
    uint32_t olen, ooff;
    int prod;
    uint64_t prod_left;
    uint64_t log_cur;
    const uint8_t *shot;
    uint8_t *shot_own;               // malloc'd frame copy (freed when sent)
    uint32_t shot_w, shot_h, shot_pitch, shot_scale, shot_y, shot_x;
    int after;                       // A_* when the response has gone out
    char after_arg[96];
    sha256_ctx fsha;
    FIL f;
    int f_open;
    char fpath[300], ftmp[300];
    int os_deploy;                   // write os.json next to the kernel
    uint32_t os_lost, os_generation;
    uint32_t xid;                    // the transfer card's id for this upload (0 = none: small, or ended)
    char xtitle[48];
};

static struct rconn conns[RC_MAX];
// A slow USB key may take minutes to commit an OS upload. Keep serving
// status/input while it drains; a disconnected uploader does not cancel it.
static struct {
    int active;
    struct rconn *client;
    uint32_t start, progress, last_pending, lost, generation;
    char reply[256];
    uint32_t xid;                    // the upload's transfer card, ended here
} os_flush;
static int os_boot_unsafe;           // a failed/incomplete upload must never receive a tryboot command
static int os_upload_busy(void)
{
    if (os_flush.active) return 1;
    for (int i = 0; i < RC_MAX; i++)
        if (conns[i].state != C_FREE && conns[i].os_deploy) return 1;
    return 0;
}
static void os_upload_detach(struct rconn *c)
{
    if (os_flush.client == c) os_flush.client = 0;
    c->os_deploy = 0;
}
static struct tcp_pcb *listener;
static int enabled, cfg_loaded, cfg_on_disk;
// (agent C) developer mode: `enabled` (the service runs) = devmode_effective(choice, keyfile, REMOTE_FORCE_ON).
// choice = remote.json "enabled" (migrated by devmode_choice); keyfile = system/devmode on the system drive.
static int dm_choice, dm_keyfile;
static uint32_t t_cfg_check;

struct tok { int used; char id[12]; char name[40]; char created[24]; uint8_t hash[32]; int64_t last_used; };
static char cfg_extra[2048];         // remote.json members we do not know: kept on rewrite
static struct tok toks[MAX_TOKENS];

static char pair_code[7];
static uint32_t pair_until;
static int pair_tries;

static sha256_ctx pool;              // entropy pool (timer jitter, packet timing)
static uint32_t pool_n;

struct inev { uint32_t at; uint8_t rep[8]; };
static struct inev inq[32];
static int inq_n;
static int pending_action;
static int in_game;                  // remote_poll from inside a running program (the dashboard counts)
static char pending_arg[96];
static uint32_t action_at;

enum { FG_KEY, FG_PAD, FG_MOUSE, FG_POINTER, FG_RELEASE, FG_LAUNCH, FG_DEBUG_NAV,
       FG_OS_PREPARE, FG_OS_CONFIRM, FG_INSTALL, FG_VIEW, FG_PAIR_NOTICE, FG_SHOT, FG_ACCOUNT_START, FG_ACCOUNT_FINISH };
#define REMOTE_FG_MAX (RC_MAX + SMP_RING_SLOTS)
#define REMOTE_FG_TIMEOUT_MS 2000u
struct remote_fg_job {
    struct fgwork work;
    struct rconn *client;       // core 0 only; detached before connection reuse
    struct rconn *copy;         // isolated request/response; never a live pcb
    int kind;
    uint32_t start, epoch;
    char text[128];
    char account_key[65]; // private hash; foreground owns it until job completion
};
static struct remote_fg_job *fg_job[REMOTE_FG_MAX]; // core 0 only, bounded even if foreground hangs
static volatile uint32_t input_epoch;
static volatile uint32_t force_release;
static void fg_execute(struct fgwork *w, void *arg);
static int fg_submit(struct rconn *c, int kind);
static void fg_reap(void);
static void fg_detach(struct rconn *c);
static int fg_message(int kind, const char *text, uint32_t n);
static int network_core(void) { return (chore_moved & CH_NET) && smp_core_id() == 0; }


static uint32_t now_ms(void) { return net_now_ms(); }
static uint64_t parse_u64(const char *s)
{
    uint64_t v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10 + (uint64_t)(*s++ - '0');
    return v;
}

// ------------------------------------------------------------- entropy ---
static void stir(void)
{
    uint64_t t = read_cntpct();
    sha256_update(&pool, &t, sizeof t);
    pool_n++;
}
static void random_bytes(uint8_t *out, int n)
{
    static uint64_t ctr;
    while (n > 0) {
        stir();
        sha256_ctx c = pool;
        ctr++;
        uint64_t r = read_cntpct() ^ ((uint64_t)pool_n << 32);
        sha256_update(&c, &ctr, sizeof ctr);
        sha256_update(&c, &r, sizeof r);
        uint8_t d[32];
        sha256_final(&c, d);
        sha256_update(&pool, d, 32);         // forward: the pool moves on
        int k = n < 32 ? n : 32;
        memcpy(out, d, (size_t)k);
        out += k; n -= k;
    }
}
static void hexs(const uint8_t *p, int n, char *out)
{
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2 * i] = hx[p[i] >> 4]; out[2 * i + 1] = hx[p[i] & 15]; }
    out[2 * n] = 0;
}

// -------------------------------------------------------------- SHA-1 ---
// Only for the WebSocket handshake (RFC 6455 fixes it).
static void sha1(const uint8_t *msg, size_t len, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    uint8_t blk[64];
    uint64_t bits = (uint64_t)len * 8;
    size_t total = ((len + 8) / 64 + 1) * 64;
    for (size_t off = 0; off < total; off += 64) {
        for (int i = 0; i < 64; i++) {
            size_t k = off + (size_t)i;
            blk[i] = k < len ? msg[k] : k == len ? 0x80 : 0;
        }
        if (off + 64 == total) for (int i = 0; i < 8; i++) blk[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
        uint32_t w[80];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)blk[4 * i] << 24 | blk[4 * i + 1] << 16 | blk[4 * i + 2] << 8 | blk[4 * i + 3];
        for (int i = 16; i < 80; i++) { uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = x << 1 | x >> 31; }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = (a << 5 | a >> 27) + f + e + k + w[i];
            e = d; d = c; c = b << 30 | b >> 2; b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    for (int i = 0; i < 5; i++) for (int j = 0; j < 4; j++) out[4 * i + j] = (uint8_t)(h[i] >> (24 - 8 * j));
}
static void base64(const uint8_t *in, int n, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int o = 0;
    for (int i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = t[v >> 18 & 63]; out[o++] = t[v >> 12 & 63];
        out[o++] = i + 1 < n ? t[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = 0;
}

// ------------------------------------------------------------- config ---
// system/remote.json:
//   {"version":1,"enabled":true,"tokens":[{"id":"…","name":"…",
//    "sha256":"<hex of sha256(token)>","created":"<iso8601>"}]}
static int sys_ok(void) { return remote_sysdrive_ready(); }
static void sys_path(const char *rel, char *out, size_t cap)
{
    snprintf(out, cap, "%d:/%s", remote_sysdrive_number(), rel);
}

static int unhex(const char *s, uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) {
        int v = 0;
        for (int j = 0; j < 2; j++) {
            char ch = s[2 * i + j];
            int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 :
                    ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
            if (d < 0) return -1;
            v = v * 16 + d;
        }
        out[i] = (uint8_t)v;
    }
    return 0;
}

static void cfg_save(void);

static void cfg_load(void)
{
    cfg_loaded = 1;
    if (!sys_ok()) { cfg_loaded = 0; return; }
    char p[64];
    FILINFO fi;
    sys_path(DEVMODE_KEYFILE, p, sizeof p);
    dm_keyfile = f_stat(p, &fi) == FR_OK;                 // recovery override: developer mode stays on
    if (dm_keyfile) dbg_log("remote: developer mode forced on by system/devmode");
    sys_path("system/remote.json", p, sizeof p);
    FIL f;
    static char js[8192];
    static json_tok_t t[256];
    UINT n = 0;
    enabled = devmode_effective(dm_choice, dm_keyfile, REMOTE_FORCE_ON);
    os_settings_devmode_hint(enabled);   // only the overlay's default level; never read back
    if (f_open(&f, p, FA_READ) != FR_OK) return;          // no file: a new console, off unless forced
    f_read(&f, js, sizeof js - 1, &n);
    f_close(&f);
    js[n] = 0;
    int nt = json_parse(js, n, t, 256);
    if (nt <= 0) { dbg_log("remote: bad system/remote.json"); return; }
    cfg_on_disk = 1;
    cfg_extra[0] = 0;
    for (int i = 1, k = 0; k < t[0].size && i < nt; k++) {      // top-level members
        int kt = i, vt = i + 1;
        static const char *known[] = { "version", "enabled", "port", "lan_only", "tokens" };
        int kn = 0;
        for (unsigned j = 0; j < sizeof known / sizeof known[0]; j++) kn |= json_streq(js, &t[kt], known[j]);
        int a0 = t[kt].start - 1, a1 = t[vt].end + (t[vt].type == JSON_STR);
        size_t el = strlen(cfg_extra);
        if (!kn && a1 - a0 + 4 < (int)(sizeof cfg_extra - el))
            snprintf(cfg_extra + el, sizeof cfg_extra - el, ",\n  %.*s", a1 - a0, js + a0);
        i = json_next(t, nt, vt);
        if (i < 0) break;
    }
    struct devmode_file df = { 1, 0, 0, 0 };
    int v = json_obj_get(js, t, nt, 0, "enabled");
    if (v >= 0) json_bool(js, &t[v], &df.enabled);
    v = json_obj_get(js, t, nt, 0, "version");
    if (v >= 0 && t[v].type == JSON_NUM) df.version = atoi(js + t[v].start);
    int arr = json_obj_get(js, t, nt, 0, "tokens");
    if (arr >= 0 && t[arr].type == JSON_ARR)
        for (int i = 0, k = 0; i < t[arr].size && k < MAX_TOKENS; i++) {
            int o = json_arr_get(t, nt, arr, i);
            char hx[72];
            struct tok *tk = &toks[k];
            memset(tk, 0, sizeof *tk);
            if (o < 0) continue;
            hx[0] = 0;
            if (json_get_str(js, t, nt, o, "sha256", hx, sizeof hx) < 0) json_get_str(js, t, nt, o, "hash", hx, sizeof hx);
            if (strlen(hx) != 64 || unhex(hx, tk->hash, 32)) continue;
            char lu[24] = "";
            if (json_get_str(js, t, nt, o, "last_used", lu, sizeof lu) >= 0 && lu[0]) tk->last_used = clock_parse_iso8601(lu);
            if (tk->last_used < 0) tk->last_used = 0;
            json_get_str(js, t, nt, o, "id", tk->id, sizeof tk->id);
            json_get_str(js, t, nt, o, "name", tk->name, sizeof tk->name);
            json_get_str(js, t, nt, o, "created", tk->created, sizeof tk->created);
            tk->used = 1; k++;
        }
    for (int i = 0; i < MAX_TOKENS; i++) df.n_tokens += toks[i].used;
    int save = 0;
    dm_choice = devmode_choice(&df, &save);
    enabled = devmode_effective(dm_choice, dm_keyfile, REMOTE_FORCE_ON);
    os_settings_devmode_hint(enabled);   // only the overlay's default level; never read back
    if (save) {                                            // pre-developer-mode file: decided once, kept
        dbg_log(dm_choice ? "remote: remote.json v1 with paired PCs: developer mode on"
                          : "remote: remote.json v1: developer mode off");
        cfg_save();
    }
}

static void cfg_save(void)
{
    if (!sys_ok()) return;
    static char js[8192];
    int n = snprintf(js, sizeof js, "{\n  \"version\": %d,\n  \"enabled\": %s,\n  \"port\": %d,\n  \"lan_only\": true,\n  \"tokens\": [",
                     DEVMODE_JSON_VERSION, dm_choice ? "true" : "false", REMOTE_PORT);
    int first = 1;
    for (int i = 0; i < MAX_TOKENS; i++) {
        if (!toks[i].used) continue;
        char hx[65], nm[96];
        hexs(toks[i].hash, 32, hx);
        json_escape(nm, sizeof nm, toks[i].name);
        char lu[24] = "";
        if (toks[i].last_used > 0) clock_format_iso8601(toks[i].last_used, lu);
        n += snprintf(js + n, sizeof js - (size_t)n, "%s\n    {\"id\": \"%s\", \"name\": %s, \"sha256\": \"%s\", \"created\": \"%s\", \"last_used\": \"%s\"}",
                      first ? "" : ",", toks[i].id, nm, hx, toks[i].created, lu);
        first = 0;
    }
    n += snprintf(js + n, sizeof js - (size_t)n, "\n  ]%s\n}\n", cfg_extra);
    char p[64], tmp[64];
    sys_path("system/remote.json", p, sizeof p);
    sys_path("system/remote.json.tmp", tmp, sizeof tmp);
    char dir[32];
    sys_path("system", dir, sizeof dir);
    f_mkdir(dir);
    FIL f;
    UINT w;
    if (f_open(&f, tmp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { dbg_log("remote: cannot write remote.json"); return; }
    f_write(&f, js, (UINT)n, &w);
    f_close(&f);
    f_unlink(p);
    f_rename(tmp, p);
    cfg_on_disk = 1;
}

// --------------------------------------------------------------- tokens --
static int tok_check(const char *bearer)
{
    if (strlen(bearer) != 64) return 0;
    uint8_t raw[32], h[32];
    if (unhex(bearer, raw, 32)) return 0;
    sha256(raw, 32, h);
    int ok = 0;
    for (int i = 0; i < MAX_TOKENS; i++) {
        if (!toks[i].used) continue;
        uint8_t d = 0;
        for (int j = 0; j < 32; j++) d |= (uint8_t)(h[j] ^ toks[i].hash[j]);
        if (!d) {
            int64_t u = clock_now_utc();
            if (u > 0) toks[i].last_used = u;    // RAM; saved with the next config write
            ok = 1;
        }
    }
    return ok;
}

// The pair name of a bearer token (pinctl pair --name, else the PC's host name).
static void tok_name(const char *bearer, char *out, size_t n)
{
    out[0] = 0;
    uint8_t raw[32], h[32];
    if (strlen(bearer) != 64 || unhex(bearer, raw, 32)) return;
    sha256(raw, 32, h);
    for (int i = 0; i < MAX_TOKENS; i++)
        if (toks[i].used && !memcmp(h, toks[i].hash, 32)) { snprintf(out, n, "%s", toks[i].name); return; }
}

static int tok_new(const char *name, char token_hex[65], char id_out[12])
{
    int slot = -1;
    for (int i = 0; i < MAX_TOKENS; i++) if (!toks[i].used) { slot = i; break; }
    if (slot < 0) slot = 0;                  // full: replace the oldest slot
    uint8_t raw[32], idr[4];
    random_bytes(raw, 32);
    random_bytes(idr, 4);
    struct tok *t = &toks[slot];
    memset(t, 0, sizeof *t);
    t->used = 1;
    hexs(idr, 4, t->id);
    snprintf(t->name, sizeof t->name, "%s", name && *name ? name : "pc");
    int64_t u = clock_now_utc();
    if (u >= 0) clock_format_iso8601(u, t->created); else snprintf(t->created, sizeof t->created, "unknown");
    sha256(raw, 32, t->hash);
    hexs(raw, 32, token_hex);
    memcpy(id_out, t->id, sizeof t->id);
    cfg_save();
    return 0;
}

int remote_tokens(struct remote_token_info *out, int max)
{
    NET_GUARD;
    int n = 0;
    for (int i = 0; i < MAX_TOKENS && n < max; i++) {
        if (!toks[i].used) continue;
        memcpy(out[n].id, toks[i].id, sizeof out[n].id);
        memcpy(out[n].name, toks[i].name, sizeof out[n].name);
        memcpy(out[n].created, toks[i].created, sizeof out[n].created);
        n++;
    }
    return n;
}

int remote_revoke(const char *id)
{
    NET_GUARD;
    for (int i = 0; i < MAX_TOKENS; i++)
        if (toks[i].used && !strcmp(toks[i].id, id)) { toks[i].used = 0; cfg_save(); return 0; }
    return -1;
}

// -------------------------------------------------------------- pairing --
static void pair_new(void)
{
    uint8_t r[4];
    random_bytes(r, 4);
    uint32_t v = ((uint32_t)r[0] << 24 | r[1] << 16 | r[2] << 8 | r[3]) % 1000000u;
    snprintf(pair_code, sizeof pair_code, "%06u", (unsigned)v);
    pair_until = now_ms() + PAIR_MS;
    pair_tries = 0;
}

// The PC asked to pair: keep a code that is already showing (Settings), else
// make one; either way show it on the debug overlay too.
void remote_pair_begin(void)
{
    NET_GUARD;
    char cd[7];
    if (!remote_pair_code(cd, 0)) pair_new();
    char line[64];
    snprintf(line, sizeof line, "REMOTE PAIRING CODE: %s", pair_code);
    dbg_log(line);
    if (network_core()) fg_message(FG_PAIR_NOTICE,line,(uint32_t)strlen(line));
    else { dbg_pin(DBG_PAIR_SLOT, line); dbg_alert(); }
}

static void pair_end(void)
{
    pair_code[0] = 0;
    pair_until = 0;
    if (network_core()) fg_message(FG_PAIR_NOTICE,"",0);
    else dbg_pin(DBG_PAIR_SLOT, "");
}

int remote_pair_code(char code[7], uint32_t *ms_left)
{
    NET_GUARD;
    if (!pair_code[0]) return 0;
    uint32_t n = now_ms();
    if ((int32_t)(pair_until - n) <= 0) { pair_end(); return 0; }
    memcpy(code, pair_code, 7);
    if (ms_left) *ms_left = pair_until - n;
    return 1;
}

// ---------------------------------------------------------- enable/off ---
static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err);

static void listen_start(void)
{
    if (listener) return;
    struct tcp_pcb *p = tcp_new();
    if (!p) return;
    if (tcp_bind(p, IP4_ADDR_ANY, REMOTE_PORT) != ERR_OK) { tcp_close(p); dbg_log("remote: port 7800 busy"); return; }
    listener = tcp_listen(p);
    if (!listener) return;
    tcp_accept(listener, on_accept);
    net_mdns_set_hostname(REMOTE_HOSTNAME);
    dbg_log("remote: listening on tcp 7800 (" REMOTE_HOSTNAME ")");
}

static void conn_close(struct rconn *c, int abort_it);
static void xf_end(struct rconn *c, uint32_t state, const char *detail);

static void listen_stop(void)
{
    for (int i = 0; i < RC_MAX; i++) if (conns[i].state != C_FREE) conn_close(&conns[i], 1);
    if (listener) { tcp_close(listener); listener = 0; }
    net_mdns_set_hostname("");
    pair_end();
}

int remote_enabled(void) { NET_GUARD; return enabled; }
int remote_devmode_forced(void) { NET_GUARD; return dm_keyfile || REMOTE_FORCE_ON; }

// Developer mode on/off (Settings, recovery). Stored even while forced on;
// forced on keeps the service running. Paired PCs' tokens are kept either way.
int remote_set_enabled(int on)
{
    NET_GUARD;
    int was = enabled;
    dm_choice = on != 0;
    enabled = devmode_effective(dm_choice, dm_keyfile, REMOTE_FORCE_ON);
    os_settings_devmode_hint(enabled);   // only the overlay's default level; never read back
    cfg_save();
    if (enabled && !was) listen_start();
    if (!enabled && was) listen_stop();
    return 0;
}

void remote_init(void)
{
    NET_GUARD;
    sha256_init(&pool);
    stir();
    dm_choice = 0;
    enabled = devmode_effective(0, 0, REMOTE_FORCE_ON);
    os_settings_devmode_hint(enabled);   // only the overlay's default level; never read back
    cfg_load();
    if (enabled) listen_start();
}

// ------------------------------------------------------------ lwIP glue --
static int lan_source(const ip_addr_t *a)
{
    uint32_t be = ip4_addr_get_u32(ip_2_ip4(a)), ip = lwip_ntohl(be);
    return (ip >> 24) == 10 || (ip >> 20) == (172u << 4 | 1) || (ip >> 16) == (192u << 8 | 168) ||
           (ip >> 16) == (169u << 8 | 254) || (ip >> 24) == 127 ||
           net_is_local_subnet(be);      // the subnet of our ethernet or Wi-Fi netif
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    struct rconn *c = arg;
    (void)pcb; (void)err;
    if (!c) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p) { c->rx_eof = 1; return ERR_OK; }
    rxq_push(&c->rx, p);
    c->t_last = now_ms();
    stir();
    return ERR_OK;
}

static void on_err(void *arg, err_t err)
{
    struct rconn *c = arg;
    (void)err;
    if (!c) return;
    c->pcb = 0;                              // lwIP already freed it
    c->dead = 1;
}

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !pcb) return ERR_VAL;
    stir();
    if (!lan_source(&pcb->remote_ip)) { tcp_abort(pcb); return ERR_ABRT; }
    struct rconn *c = 0;
    for (int i = 0; i < RC_MAX; i++) if (conns[i].state == C_FREE) { c = &conns[i]; break; }
    if (!c) { tcp_abort(pcb); return ERR_ABRT; }
    memset(c, 0, offsetof(struct rconn, head));
    c->state = C_HEAD;
    c->pcb = pcb;
    c->hlen = 0;
    c->t_last = now_ms();
    tcp_arg(pcb, c);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    tcp_nagle_disable(pcb);
    return ERR_OK;
}

static void conn_close(struct rconn *c, int abort_it)
{
    fg_detach(c);
    os_upload_detach(c);              // commit survives disconnect; do not reply to a reused slot
    if (c->audio_on) { view_audio_close(); c->audio_on = 0; }
    if (c->view_on) { view_close(); c->view_on = 0; }      // agent H
    if (c->f_open) { f_close(&c->f); c->f_open = 0; if (c->ftmp[0]) f_unlink(c->ftmp); c->ftmp[0] = 0; }
    xf_end(c, PIN_XFER_FAILED, "The PC disconnected");
    rxq_clear(&c->rx);
    if (c->shot_own) { free(c->shot_own); c->shot_own = 0; }
    if (c->pcb) {
        tcp_arg(c->pcb, 0); tcp_recv(c->pcb, 0); tcp_err(c->pcb, 0);
        if (abort_it || tcp_close(c->pcb) != ERR_OK) tcp_abort(c->pcb);
        c->pcb = 0;
    }
    c->state = C_FREE;
}

// Take up to n consumed bytes from the queued pbufs; ACKs them to TCP.
static uint32_t rx_take(struct rconn *c, void *out, uint32_t n)
{
    uint32_t got = rxq_take(&c->rx, out, n);
    for (uint32_t left = got; left && c->pcb; ) {      // reopen the window (u16 per call)
        uint16_t k = left > 0xFFFF ? 0xFFFF : (uint16_t)left;
        tcp_recved(c->pcb, k);
        left -= k;
    }
    return got;
}
static uint32_t rx_avail(struct rconn *c) { return c->rx.n; }

// ------------------------------------------------------------- output ---
static int out_room(struct rconn *c) { return (int)(OBUF - c->olen); }

static void outf(struct rconn *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void outf(struct rconn *c, const char *fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int r = vsnprintf((char *)c->obuf + c->olen, (size_t)out_room(c), fmt, ap);
    __builtin_va_end(ap);
    if (r > 0) c->olen += (uint32_t)(r < out_room(c) ? r : out_room(c) - 1);
}

static const char *status_text(int code)
{
    switch (code) {
    case 200: return "OK"; case 101: return "Switching Protocols"; case 400: return "Bad Request";
    case 401: return "Unauthorized"; case 403: return "Forbidden"; case 404: return "Not Found";
    case 405: return "Method Not Allowed"; case 409: return "Conflict"; case 413: return "Payload Too Large";
    case 500: return "Internal Server Error"; case 503: return "Service Unavailable";
    default: return "Status";
    }
}

static void begin_resp(struct rconn *c, int code, const char *ctype, uint64_t len)
{
    c->olen = c->ooff = 0;
    outf(c, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %llu\r\nConnection: %s\r\n",
         code, status_text(code), ctype, (unsigned long long)len, c->keepalive ? "keep-alive" : "close");
}

// A complete small response (JSON or text) built in obuf.
static void reply(struct rconn *c, int code, const char *ctype, const char *body)
{
    size_t n = strlen(body);
    begin_resp(c, code, ctype, n);
    outf(c, "Cache-Control: no-store\r\n\r\n");
    if (n > (size_t)out_room(c)) n = (size_t)out_room(c);
    memcpy(c->obuf + c->olen, body, n);
    c->olen += (uint32_t)n;
    c->prod = P_NONE;
    c->state = C_SEND;
}
static void reply_err(struct rconn *c, int code, const char *msg)
{
    char b[200], e[160];
    json_escape(e, sizeof e, msg);
    snprintf(b, sizeof b, "{\"ok\":false,\"error\":%s}\n", e);
    reply(c, code, "application/json", b);
}

static void os_flush_step(void)
{
    if (!os_flush.active) return;
    uint32_t now = now_ms(), pending = (uint32_t)sysdrive_write_pending();
    if (pending < os_flush.last_pending) os_flush.progress = now;
    os_flush.last_pending = pending;
    const char *error = 0;
    if (!sysdrive_mounted() || sysdrive_generation() != os_flush.generation || sysdrive_write_lost() != os_flush.lost)
        error = "system drive changed or lost writes; OS upload is not safe to boot";
    else if (pending && ((uint32_t)(now - os_flush.progress) >= 15000 || (uint32_t)(now - os_flush.start) >= 600000))
        error = "system drive stopped writing; OS upload is not safe to boot";
    if (pending && !error) return;
    struct rconn *c = os_flush.client;
    os_flush.active = 0;
    os_flush.client = 0;
    sysdrive_prefer_writes(0);
    if (os_flush.xid)
        xfer_report("", os_flush.xid, PIN_XFER_UPLOAD, error ? PIN_XFER_FAILED : PIN_XFER_DONE, 0, 1, 1, 0,
                    error ? "The system drive did not take it" : "Saved: the new OS starts at the next restart");
    os_flush.xid = 0;
    if (error) {
        dbg_log("remote: OS upload flush failed; no success receipt");
        if (c) reply_err(c, 503, error);
    } else {
        os_boot_unsafe = 0;
        dbg_log("remote: OS upload safely flushed; replying with checksum");
        if (c) reply(c, 200, "application/json", os_flush.reply);
    }
}
static void reply_ok(struct rconn *c) { reply(c, 200, "application/json", "{\"ok\":true}\n"); }

// ------------------------------------------------------- request utils ---
static int qparam(const char *q, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    while (q && *q) {
        if (!strncmp(q, key, kl) && q[kl] == '=') {
            q += kl + 1;
            size_t n = 0;
            while (*q && *q != '&' && n + 1 < cap) {
                char ch = *q++;
                if (ch == '+') ch = ' ';
                else if (ch == '%' && q[0] && q[1]) {
                    char hx[3] = { q[0], q[1], 0 };
                    ch = (char)strtol(hx, 0, 16); q += 2;
                }
                out[n++] = ch;
            }
            out[n] = 0;
            return 0;
        }
        q = strchr(q, '&');
        if (q) q++;
    }
    return -1;
}

// "sys:/a/b" or "card:/a/b" -> FatFs path. 0 ok, -1 bad, -2 volume missing.
static int card_ok(void)
{
    card_state_t s = storage_state();
    return s == CARD_READY || s == CARD_FOREIGN || s == CARD_NEWER;
}
static int map_path(const char *in, char *out, size_t cap)
{
    if (migration_busy()) return -4; // the reviewed source/destination must stay immutable
    const char *rest;
    int drv;
    int sys = !strncmp(in, "sys:", 4);
    if (sys) { if (!sys_ok()) return -2; drv = remote_sysdrive_number(); rest = in + 4; }
    else if (!strncmp(in, "card:", 5)) { if (!card_ok()) return -2; drv = 0; rest = in + 5; }
    else return -1;
    if (strstr(rest, "..")) return -1;
    if (remote_secret_path(rest)) return -3;                  // system/wifi.json
    while (*rest == '/' || *rest == '\\') rest++;
    snprintf(out, cap, "%d:/%s", drv, rest);
    for (char *q = out; *q; q++) if (*q == '\\') *q = '/';
    size_t n = strlen(out);
    while (n > 3 && out[n - 1] == '/') out[--n] = 0;
    // Check every resolved component, including 8.3 aliases of protected
    // directories; checking only the last filename leaks files below an alias.
    for (char *q = out + 3; ; q++) {
        if (*q && *q != '/') continue;
        char saved = *q; *q = 0;
        FILINFO fi;
        int secret = f_stat(out, &fi) == FR_OK && remote_secret_name(fi.fname);
        *q = saved;
        if (secret) return -3;
        if (!saved) break;
    }
    return 0;
}

static void path_err(struct rconn *c, int e)
{
    if (e == -4) reply_err(c, 503, "storage migration is active; file transfers are paused");
    else if (e == -3) reply_err(c, 403, "this file is never served by remote tools");
    else if (e == -2) reply_err(c, 503, "volume not available");
    else reply_err(c, 400, "bad path");
}

// ------------------------------------------------------------ handlers ---
static void h_hello(struct rconn *c)
{
    char b[256];
    struct net_status ns;
    net_status(&ns);                 // "console": the ethernet MAC, a stable id across IP changes
    snprintf(b, sizeof b, "{\"service\":\"pinstant-remote\",\"api\":1,\"host\":\"%s\",\"console\":\"%02x%02x%02x%02x%02x%02x\",\"pairing\":%s}\n",
             REMOTE_HOSTNAME, ns.mac[0], ns.mac[1], ns.mac[2], ns.mac[3], ns.mac[4], ns.mac[5],
             pair_code[0] ? "true" : "false");
    reply(c, 200, "application/json", b);
}

static void h_pair_start(struct rconn *c)
{
    remote_pair_begin();
    reply(c, 200, "application/json", "{\"ok\":true,\"expires_s\":300,\"note\":\"code shown on the console\"}\n");
}

static void h_pair(struct rconn *c)
{
    static json_tok_t t[32];
    char code[16] = "", name[40] = "";
    int n = json_parse(c->jbody, c->jlen, t, 32);
    if (n > 0) {
        json_get_str(c->jbody, t, n, 0, "code", code, sizeof code);
        json_get_str(c->jbody, t, n, 0, "name", name, sizeof name);
    }
    char cur[7];
    if (!remote_pair_code(cur, 0)) { reply_err(c, 409, "no pairing in progress: POST /v1/pair/start"); return; }
    if (strcmp(code, cur)) {
        if (++pair_tries >= PAIR_TRIES) { pair_end(); reply_err(c, 403, "wrong code; pairing cancelled"); }
        else reply_err(c, 403, "wrong code");
        return;
    }
    char tok[65], id[12];
    tok_new(name, tok, id);
    pair_end();
    dbg_log2("remote: paired ", name[0] ? name : "pc");
    char b[256];
    snprintf(b, sizeof b, "{\"ok\":true,\"token\":\"%s\",\"id\":\"%s\",\"persisted\":%s}\n", tok, id,
             cfg_on_disk ? "true" : "false");
    reply(c, 200, "application/json", b);
}

// Core 1 snapshots loader-owned strings before they can be freed/replaced.
// Core 0 serves the last completed snapshot even while a game is wedged.
static char program_snapshot[2048] = ",\"program\":{\"front\":null,\"behind\":[],\"suspended\":null}";
static void program_capture(char out[2048])
{
    char b[2048]={0}; int n=0;
    static const char *const slot_names[SLOT_COUNT] = { "game", "shell", "saver", "micro", "background", "background", "background", "background" };
    static const char *const st_names[6] = { "free", "running", "suspended", "exited", "hung", "parked" };
    const char *fid = 0;
    int fs = loader_front(&fid);
    // SLOT_SAVER also holds modal apps (a DLNA window): "saver" only while a screensaver runs,
    // with its package id (a shader saver's front id is its engine)
    int saving = scrsave_running();
    n += snprintf(b + n, sizeof b - (size_t)n, ",\"program\":{\"front\":");
    if (fs == SLOT_SAVER && saving)
        n += snprintf(b + n, sizeof b - (size_t)n, "{\"id\":\"%s\",\"kind\":\"saver\",\"saver\":\"%s\"}", fid, scrsave_running_id());
    else if (fs >= 0) n += snprintf(b + n, sizeof b - (size_t)n, "{\"id\":\"%s\",\"kind\":\"%s\"}", fid, fs == SLOT_SAVER ? "modal" : slot_names[fs]);
    else n += snprintf(b + n, sizeof b - (size_t)n, "null");
    const char *bid[SLOT_COUNT];
    int bsl[SLOT_COUNT], bst[SLOT_COUNT];
    int nb = loader_behind(bid, bsl, bst, SLOT_COUNT);
    n += snprintf(b + n, sizeof b - (size_t)n, ",\"behind\":[");
    for (int i = 0; i < nb && n < (int)sizeof b - 160; i++)
        n += snprintf(b + n, sizeof b - (size_t)n, "%s{\"id\":\"%s\",\"kind\":\"%s\",\"state\":\"%s\"}", i ? "," : "",
                      bid[i], bsl[i] == SLOT_SAVER && !saving ? "modal" : slot_names[bsl[i]], bst[i] >= 0 && bst[i] < 6 ? st_names[bst[i]] : "?");

    const char *sus = loader_suspended_id();
    snprintf(b+n,sizeof b-(size_t)n,"],\"suspended\":%s%s%s}",sus?"\"":"",sus?sus:"null",sus?"\"":"");
    memcpy(out,b,sizeof b);
}

static void h_status(struct rconn *c)
{
    struct net_status ns;
    net_status(&ns);
    char ip[16], iso[24] = "";
    int64_t u = clock_now_utc();
    if (u >= 0) clock_format_iso8601(u, iso);
    static char b[4096];
    int n = snprintf(b, sizeof b,
        "{\"ok\":true,\"kernel\":{\"build\":\"%s\",\"abi\":\"%d.%d\",\"features\":[\"net\"%s%s]},"
        "\"uptime_ms\":%u,\"utc\":\"%s\",\"fps\":%.1f,\"frame_us_max\":%u,"
        "\"arm_mhz\":%u,\"temp_c\":%.1f,\"throttled\":%u,"
        "\"net\":{\"ip\":\"%s\",\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"link_mbps\":%d,\"rx\":%u,\"tx\":%u,\"rx_errors\":%u},"
        "\"remote\":{\"enabled\":%s,\"devmode\":%s,\"devmode_forced\":%s,\"tokens_persisted\":%s,\"sysdrive\":%s}",
        pi_kernel_build, PIN_ABI_MAJOR, PIN_ABI_MINOR,
        ",\"storage\"",
#if REMOTE_FORCE_ON
        ",\"remote-forced\"",
#else
        "",
#endif
        now_ms(), iso, fps_x10() / 10.0, frame_us_max(),
        mbox_get_clock(MBOX_CLK_ARM) / 1000000, mbox_get_temp() / 1000.0, mbox_get_throttled(),
        net_ip_str(ns.ip, ip), ns.mac[0], ns.mac[1], ns.mac[2], ns.mac[3], ns.mac[4], ns.mac[5],
        ns.link ? ns.speed_mbps : 0, ns.rx_frames, ns.tx_frames, ns.rx_errors,
        enabled ? "true" : "false", dm_choice ? "true" : "false", remote_devmode_forced() ? "true" : "false",
        cfg_on_disk ? "true" : "false", remote_sysdrive_ready() ? "true" : "false");
    storage_info_t si;
    storage_info(&si);
    n += snprintf(b + n, sizeof b - (size_t)n, ",\"card\":{\"state\":%d,\"size\":%llu,\"free\":%llu}",
                  (int)si.state, (unsigned long long)si.size_bytes, (unsigned long long)si.free_bytes);
    struct sysdrive_io_stats io;                   // (agent E) system key: cache and key latency
    sysdrive_io_stats(&io);
    n += snprintf(b + n, sizeof b - (size_t)n,
                  ",\"sysdrive_io\":{\"cache_hits\":%u,\"cache_misses\":%u,\"miss_ms_total\":%u,\"miss_ms_max\":%u,"
                  "\"miss_slow\":%u,\"write_ms_max\":%u,\"writes_slow\":%u,\"pending\":%u,"
                  "\"behind_write\":%u,\"behind_ms_max\":%u,\"writes_held\":%u}",
                  io.hits, io.misses, io.miss_ms_total, io.miss_ms_max, io.miss_slow, io.write_ms_max, io.writes_slow, io.pending,
                  io.behind_write, io.behind_ms_max, io.writes_held);
    n += snprintf(b + n, sizeof b - (size_t)n,
                  ",\"os_upload\":{\"busy\":%s,\"committing\":%s,\"pending_sectors\":%u,\"elapsed_ms\":%u,\"unsafe\":%s}",
                  os_upload_busy() ? "true" : "false", os_flush.active ? "true" : "false", io.pending,
                  os_flush.active ? (uint32_t)(now_ms() - os_flush.start) : 0, os_boot_unsafe ? "true" : "false");
    struct hvs_output ho;                          // the real HDMI output and how our 1920x1080 sits in it
    hvs_output(&ho);
    static const char *const fits[4] = { "mailbox", "native", "bars", "fill" };
    n += snprintf(b + n, sizeof b - (size_t)n,
                  ",\"display\":{\"channel\":%d,\"mode\":\"%ux%u\",\"view\":{\"x\":%u,\"y\":%u,\"w\":%u,\"h\":%u},"
                  "\"fit\":\"%s\",\"panel_mm\":[%u,%u]}",
                  ho.channel, ho.out_w, ho.out_h, ho.vp_x, ho.vp_y, ho.vp_w, ho.vp_h,
                  fits[ho.fit & 3], ho.panel_w_mm, ho.panel_h_mm);
    // (agent E) Who is using the console: the program on screen, the ones
    // behind it, and how long since a real keyboard / pad / mouse was used
    // (the remote's virtual devices don't count). Agents check this before
    // deploying or rebooting.
    if (!network_core()) program_capture(program_snapshot);
    n += snprintf(b+n,sizeof b-(size_t)n,"%s",program_snapshot);
    int64_t idle = input_physical_idle_ms();
    n += snprintf(b+n,sizeof b-(size_t)n,",\"input_idle_s\":");
    if (idle >= 0) n += snprintf(b + n, sizeof b - (size_t)n, "%lld", (long long)(idle / 1000));
    else n += snprintf(b + n, sizeof b - (size_t)n, "null");
    snprintf(b + n, sizeof b - (size_t)n, ",\"log_head\":%llu}\n", (unsigned long long)klog_head());
    reply(c, 200, "application/json", b);
}

static void h_logs(struct rconn *c)
{
    char v[24];
    if (!qparam(c->query, "previous", v, sizeof v)) {   // (agent E) the previous boot's log (klog.c)
        uint64_t ph = 0, pend = 0;
        uint32_t pf = 0, pseq = 0;
        if (!klog_prev_info(&ph, &pf, &pseq, &pend)) { reply_err(c, 404, "no previous boot log (this boot followed a power-up)"); return; }
        uint64_t pt = ph > KLOG_SIZE ? ph - KLOG_SIZE : 0;
        const char *why = (pf & KLOG_F_PANIC) ? "crash" : (pf & KLOG_F_REBOOT) ? "reboot" : "hang";
        begin_resp(c, 200, "text/plain; charset=utf-8", ph - pt);
        outf(c, "X-Log-Ended: %s\r\nX-Log-Uptime-Ms: %llu\r\nX-Log-Boot: %u\r\n\r\n", why, (unsigned long long)pend, pseq);
        c->prod = P_PLOG; c->log_cur = pt; c->prod_left = ph - pt;
        c->state = C_SEND;
        return;
    }
    uint64_t since = qparam(c->query, "since", v, sizeof v) ? klog_tail() : parse_u64(v);
    uint64_t head = klog_head(), tail = klog_tail();
    if (since < tail) since = tail;
    if (since > head) since = head;
    begin_resp(c, 200, "text/plain; charset=utf-8", head - since);
    outf(c, "X-Log-Cursor: %llu\r\nX-Log-Next: %llu\r\n\r\n", (unsigned long long)since, (unsigned long long)head);
    c->prod = P_LOG; c->log_cur = since; c->prod_left = head - since;
    c->state = C_SEND;
}

static void h_logs_ws(struct rconn *c)
{
    if (strcasecmp(c->upgrade, "websocket") || !c->ws_key[0]) { reply_err(c, 400, "websocket upgrade expected"); return; }
    char cat[128], acc[32];
    uint8_t d[20];
    snprintf(cat, sizeof cat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", c->ws_key);
    sha1((const uint8_t *)cat, strlen(cat), d);
    base64(d, 20, acc);
    char v[24];
    c->log_cur = qparam(c->query, "since", v, sizeof v) ? klog_head() : parse_u64(v);
    c->olen = c->ooff = 0;
    outf(c, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Accept: %s\r\n\r\n", acc);
    c->state = C_WS;
}

// Copy the frame now (the GPU / dashboard reuses its buffers), stream later.
static void inval_range(const void *p, size_t n)
{
    for (uintptr_t a = (uintptr_t)p & ~63ul; a < (uintptr_t)p + n; a += 64)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");       // GPU / DMA-written frames
    __asm__ volatile("dsb sy" ::: "memory");
}

// Every plane blended bottom to top into one W x H XRGB frame (nearest-
// neighbour scaling, plane-wide alpha; per-pixel straight alpha for ARGB
// overlays such as the pointer), as the HVS shows it.
#define SHOT_MAX_BYTES (64u * 1024u * 1024u)
static int shot_plane_ok(const struct hvs_plane *q)
{
    return q->buf && q->sw && q->sh && q->sw <= 4096 && q->sh <= 4096 &&
        q->pitch >= q->sw * 4 &&
        (uint64_t)(q->sh - 1) * q->pitch + q->sw * 4 <= SHOT_MAX_BYTES;
}
static uint8_t *shot_composite(const struct hvs_plane *pl, int np, unsigned W, unsigned H)
{
    if (!W || !H || W > 4096 || H > 4096) return 0;
    uint32_t *o = calloc((size_t)W * H, 4);
    if (!o) return 0;
    for (int k = 0; k < np; k++) {
        const struct hvs_plane *q = &pl[k];
        if (!shot_plane_ok(q) || !q->dw || !q->dh) continue;
        inval_range(q->buf, (size_t)(q->sh - 1) * q->pitch + q->sw * 4);
        uint32_t a = q->alpha12 > 0xFFF ? 0xFFF : q->alpha12;
        int argb = q->argb;
        for (unsigned y = 0; y < q->dh; y++) {
            int oy = q->y + (int)y;
            if (oy < 0 || oy >= (int)H) continue;
            const uint32_t *src = (const uint32_t *)((const uint8_t *)q->buf + (size_t)(y * q->sh / q->dh) * q->pitch);
            uint32_t *dst = o + (size_t)oy * W;
            int x0 = q->x < 0 ? -q->x : 0;
            int x1 = q->x + (int)q->dw > (int)W ? (int)W - q->x : (int)q->dw;
            if (argb) {                                   // straight alpha per pixel
                for (int x = x0; x < x1; x++) {
                    uint32_t s = src[(unsigned)x * q->sw / q->dw], d = dst[q->x + x], pa = (s >> 24) * a / 0xFFF, r = 0;
                    for (int sh = 0; sh < 24; sh += 8)
                        r |= ((((s >> sh) & 0xFF) * pa + ((d >> sh) & 0xFF) * (255 - pa)) / 255) << sh;
                    dst[q->x + x] = r;
                }
                continue;
            }
            if (a == 0xFFF && q->sw == q->dw) { if (x1 > x0) memcpy(dst + q->x + x0, src + x0, (size_t)(x1 - x0) * 4); continue; }
            for (int x = x0; x < x1; x++) {
                uint32_t s = src[(unsigned)x * q->sw / q->dw], d = dst[q->x + x];
                if (a == 0xFFF) { dst[q->x + x] = s; continue; }
                uint32_t r = 0;
                for (int sh = 0; sh < 24; sh += 8) {
                    uint32_t cs = (s >> sh) & 0xFF, cd = (d >> sh) & 0xFF;
                    r |= ((cs * a + cd * (0xFFF - a)) / 0xFFF) << sh;
                }
                dst[q->x + x] = r;
            }
        }
    }
    return (uint8_t *)o;
}

static void shot_response(struct rconn *c, unsigned w, unsigned h, unsigned pitch,
                          unsigned scale, int stale, uint32_t age_ms)
{
    c->shot = c->shot_own; c->shot_w = w; c->shot_h = h;
    c->shot_pitch = pitch; c->shot_scale = scale;
    c->shot_y = 0; c->shot_x = 0;
    unsigned ow = w / scale, oh = h / scale;
    char hdr[48];
    int hl = snprintf(hdr, sizeof hdr, "P6\n%u %u\n255\n", ow, oh);
    begin_resp(c, 200, "image/x-portable-pixmap", (uint64_t)hl + (uint64_t)ow * oh * 3);
    if (stale) outf(c, "X-Capture-Stale: 1\r\nX-Capture-Age-Ms: %u\r\n", age_ms);
    outf(c, "\r\n%s", hdr);
    c->prod = P_SHOT; c->prod_left = (uint64_t)ow * oh * 3;
    c->state = C_SEND;
}
// GET /v1/screenshot[?scale=1|2|4][&plane=N][&list=1]. Fresh source reads
// only run on the foreground; fgwork owns the isolated request/response.
// ?cached=1 explicitly requests a stale complete viewer-owned RGB frame,
// useful when the foreground hangs; no unsafe raw-BO network fallback.
static void h_shot(struct rconn *c)
{
    char v[8];
    int scale = qparam(c->query, "scale", v, sizeof v) ? 1 : atoi(v);
    if (scale != 2 && scale != 4) scale = 1;
    if (!qparam(c->query, "cached", v, sizeof v) && !strcmp(v, "1")) {
        unsigned w, h; uint32_t age;
        c->shot_own = 0;
        if (view_snapshot_copy(&c->shot_own, &w, &h, &age)) {
            reply_err(c, 503, "no complete private viewer snapshot cached"); return;
        }
        shot_response(c, w, h, w * 4, (unsigned)scale, 1, age);
        return;
    }
    if (network_core()) {
        if (fg_submit(c, FG_SHOT) < 0) reply_err(c, 503, "foreground snapshot queue full");
        return;
    }
    struct hvs_plane pl[16];
    int np = hvs_planes(pl, 16);
    if (np <= 0 || !shot_plane_ok(&pl[0])) {
        reply_err(c, 503, "no RGB frame to capture (YUV video is unavailable)"); return;
    }
    if (!qparam(c->query, "list", v, sizeof v)) {
        char b[4096];
        size_t k = (size_t)snprintf(b, sizeof b, "{\"ok\":true,\"planes\":[");
        for (int i = 0; i < np && k < sizeof b - 160; i++)
            k += (size_t)snprintf(b + k, sizeof b - k, "%s{\"plane\":%d,\"overlay\":%d,\"src\":[%u,%u],\"pos\":[%d,%d],\"size\":[%u,%u],\"alpha\":%u}",
                i ? "," : "", i, pl[i].overlay, pl[i].sw, pl[i].sh, pl[i].x, pl[i].y, pl[i].dw, pl[i].dh, pl[i].alpha12);
        snprintf(b + k, sizeof b - k, "]}\n");
        reply(c, 200, "application/json", b); return;
    }
    int one = qparam(c->query, "plane", v, sizeof v) ? -1 : atoi(v);
    if (one >= np) { reply_err(c, 404, "no such plane (see ?list=1)"); return; }
    unsigned w, h, pitch;
    c->shot_own = 0;
    if (one < 0) {
        w = pl[0].dw; h = pl[0].dh;
        hvs_screen_size(&w, &h); pitch = w * 4;
        c->shot_own = shot_composite(pl, np, w, h);
    } else {
        const struct hvs_plane *q = &pl[one];
        if (!shot_plane_ok(q)) { reply_err(c, 503, "invalid RGB capture source"); return; }
        w = q->sw; h = q->sh; pitch = w * 4;
        c->shot_own = malloc((size_t)h * pitch);
        if (c->shot_own) {
            inval_range(q->buf, (size_t)(h - 1) * q->pitch + pitch);
            /* Last BO row need not include pitch padding. Copy only pixels,
             * compacting rows; never read h*pitch past a validated BO end. */
            for (unsigned y = 0; y < h; y++)
                memcpy(c->shot_own + (size_t)y * pitch,
                    (const uint8_t *)q->buf + (size_t)y * q->pitch, pitch);
        }
    }
    if (!c->shot_own) { reply_err(c, 503, "capture allocation failed"); return; }
    shot_response(c, w, h, pitch, (unsigned)scale, 0, 0);
}

// ------------------------------------------------------------ input ---
static int key_usage(const char *k)
{
    static const struct { const char *n; uint8_t u; } names[] = {
        { "enter", 0x28 }, { "return", 0x28 }, { "esc", 0x29 }, { "escape", 0x29 }, { "backspace", 0x2A },
        { "tab", 0x2B }, { "space", 0x2C }, { "minus", 0x2D }, { "equal", 0x2E },
        { "home", 0x4A }, { "pageup", 0x4B }, { "delete", 0x4C }, { "end", 0x4D }, { "pagedown", 0x4E },
        { "right", 0x4F }, { "left", 0x50 }, { "down", 0x51 }, { "up", 0x52 }, { "insert", 0x49 },
    };
    char l[16];
    size_t n = 0;
    while (k[n] && n < sizeof l - 1) { char ch = k[n]; l[n++] = (char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch); }
    l[n] = 0;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcmp(l, names[i].n)) return names[i].u;
    if (n == 1 && l[0] >= 'a' && l[0] <= 'z') return 0x04 + (l[0] - 'a');
    if (n == 1 && l[0] >= '1' && l[0] <= '9') return 0x1E + (l[0] - '1');
    if (n == 1 && l[0] == '0') return 0x27;
    if (l[0] == 'f' && n >= 2 && n <= 3) { int f = atoi(l + 1); if (f >= 1 && f <= 12) return 0x3A + f - 1; }
    if (l[0] == '0' && l[1] == 'x') return (int)strtol(l, 0, 16) & 0xFF;
    return -1;
}

static uint8_t held_rep[8];

// /v1/input/pad drives a remote-owned virtual pad (agent F, docs/virtual-input.md).
struct padev { uint32_t at; uint32_t buttons, mask; int axis, aval, kind; };
static struct padev pq[32];
static int pq_n;

static void pq_push(uint32_t at, int kind, uint32_t buttons, uint32_t mask, int axis, int aval)
{
    if (pq_n >= (int)(sizeof pq / sizeof pq[0])) return;
    pq[pq_n] = (struct padev){ at, buttons, mask, axis, aval, kind };
    pq_n++;
}

static int pad_kind_name(const char *k)
{
    static const struct { const char *n; int k; } K[] = {
        { "xboxone", PAD_KIND_XBOXONE }, { "xbox", PAD_KIND_XBOXONE }, { "xbox360", PAD_KIND_XBOX360 },
        { "ps4", PAD_KIND_PS4 }, { "ps5", PAD_KIND_PS5 }, { "playstation", PAD_KIND_PS5 },
        { "switch", PAD_KIND_SWITCH }, { "nintendo", PAD_KIND_SWITCH }, { "generic", PAD_KIND_GENERIC } };
    for (unsigned i = 0; i < sizeof K / sizeof K[0]; i++) if (!strcasecmp(k, K[i].n)) return K[i].k;
    return -1;
}

static void h_pad(struct rconn *c, const json_tok_t *t, int n)
{
    static const struct { const char *n; int b; } B[] = {
        { "a", PAD_A }, { "b", PAD_B }, { "x", PAD_X }, { "y", PAD_Y }, { "lb", PAD_LB }, { "rb", PAD_RB },
        { "back", PAD_BACK }, { "select", PAD_BACK }, { "view", PAD_BACK }, { "share", PAD_BACK },
        { "start", PAD_START }, { "menu", PAD_START }, { "options", PAD_START }, { "ls", PAD_LS }, { "rs", PAD_RS },
        { "up", PAD_UP }, { "down", PAD_DOWN }, { "left", PAD_LEFT }, { "right", PAD_RIGHT },
        { "guide", PAD_GUIDE }, { "home", PAD_GUIDE }, { "ps", PAD_GUIDE }, { "misc", PAD_MISC },
        { "lt", -PAD_AX_LT - 1 }, { "rt", -PAD_AX_RT - 1 } };   // triggers are axes (digital past half travel)
    static const char *AX[] = { "lx", "ly", "rx", "ry", "lt", "rt" };
    char button[16] = "", action[8] = "tap", kindn[16] = "", axisn[8] = "";
    int64_t hold = 80, val = 0;
    json_get_str(c->jbody, t, n, 0, "button", button, sizeof button);
    json_get_str(c->jbody, t, n, 0, "action", action, sizeof action);
    json_get_str(c->jbody, t, n, 0, "kind", kindn, sizeof kindn);
    json_get_str(c->jbody, t, n, 0, "axis", axisn, sizeof axisn);
    json_get_int(c->jbody, t, n, 0, "hold_ms", &hold);
    json_get_int(c->jbody, t, n, 0, "value", &val);
    if (hold < 0 || hold > 10000) hold = 80;
    int kind = 0;
    if (kindn[0] && (kind = pad_kind_name(kindn)) < 0) { reply_err(c, 400, "kind: xboxone|xbox360|ps4|ps5|switch|generic"); return; }
    uint32_t tt = pq_n ? pq[pq_n - 1].at : now_ms();
    if (axisn[0]) {
        int a = -1;
        for (int i = 0; i < 6; i++) if (!strcasecmp(axisn, AX[i])) a = i;
        if (a < 0) { reply_err(c, 400, "axis: lx|ly|rx|ry|lt|rt"); return; }
        if (val < -32768 || val > 32767) { reply_err(c, 400, "value: -32768..32767"); return; }
        pq_push(tt, kind, 0, 0, a, (int)val);
        reply_ok(c);
        return;
    }
    int b = 99;
    for (unsigned i = 0; i < sizeof B / sizeof B[0]; i++) if (!strcasecmp(button, B[i].n)) b = B[i].b;
    if (b == 99) { reply_err(c, 400, "unknown button"); return; }
    if (strcmp(action, "tap") && strcmp(action, "down") && strcmp(action, "up")) { reply_err(c, 400, "action: tap|down|up"); return; }
    int down = strcmp(action, "up") != 0, tap = !strcmp(action, "tap");
    if (b < 0) {                                         // trigger
        int a = -b - 1;
        if (down) pq_push(tt, kind, 0, 0, a, 32767);
        if (tap || !down) pq_push(tt + (uint32_t)(tap ? hold : 0), 0, 0, 0, a, 0);
    } else {
        uint32_t m = 1u << b;
        if (down) pq_push(tt, kind, m, m, -1, 0);
        if (tap || !down) pq_push(tt + (uint32_t)(tap ? hold : 0), 0, 0, m, -1, 0);
    }
    if (tap) pq_push(tt + (uint32_t)hold + 40, 0, 0, 0, -1, 0);   // a gap so repeated taps stay distinct
    reply_ok(c);
}

static void in_push(uint32_t at, const uint8_t rep[8])
{
    if (inq_n >= (int)(sizeof inq / sizeof inq[0])) return;
    inq[inq_n].at = at;
    memcpy(inq[inq_n].rep, rep, 8);
    inq_n++;
}

static void input_service(void)
{
    uint32_t n = now_ms();
    while (inq_n && (int32_t)(n - inq[0].at) >= 0) {
        // One state per read of the merged report: a slow frame (or the idle
        // slice looping here) must not deliver a tap's release and the next
        // press together, or the program sees one long hold and auto-repeats.
        if (memcmp(inq[0].rep, held_rep, 8) && usbhid_unread()) break;   // (an unchanged state needs no read)
        memcpy(held_rep, inq[0].rep, 8);
        vinput_remote_kbd(held_rep);              // a virtual keyboard (docs/virtual-input.md)
        memmove(inq, inq + 1, sizeof inq[0] * (size_t)(inq_n - 1));
        inq_n--;
    }
    while (pq_n && (int32_t)(n - pq[0].at) >= 0) {
        vinput_remote_pad(pq[0].kind, pq[0].buttons, pq[0].mask, pq[0].axis, pq[0].aval);
        memmove(pq, pq + 1, sizeof pq[0] * (size_t)(pq_n - 1));
        pq_n--;
    }
}

static uint32_t in_tail_time(void) { return inq_n ? inq[inq_n - 1].at : now_ms(); }

static int do_key(int usage, int mods, const char *action, int hold)
{
    uint8_t r[8];
    memcpy(r, held_rep, 8);
    if (inq_n) memcpy(r, inq[inq_n - 1].rep, 8);
    int slot = -1, have = -1;
    for (int i = 2; i < 8; i++) { if (r[i] == usage) have = i; if (!r[i] && slot < 0) slot = i; }
    uint32_t t = in_tail_time();
    if (!strcmp(action, "down") || !strcmp(action, "tap")) {
        if (have < 0 && slot >= 0) r[slot] = (uint8_t)usage;
        r[0] |= (uint8_t)mods;
        in_push(t, r);
    }
    if (!strcmp(action, "up") || !strcmp(action, "tap")) {
        for (int i = 2; i < 8; i++) if (r[i] == usage) r[i] = 0;
        r[0] &= (uint8_t)~mods;
        in_push(t + (uint32_t)(!strcmp(action, "tap") ? hold : 0), r);
        if (!strcmp(action, "tap")) {        // small gap so repeated taps stay distinct
            in_push(t + (uint32_t)hold + 40, r);
        }
    }
    return 0;
}

// Consumer-page keys (hidkeys.h), as a media keyboard's own consumer
// interface sends them: a remote-owned device's held set, released by
// /v1/input/release. A tap presses and lets go at once.
static uint32_t remote_ck;
static int consumer_key(const char *k)
{
    static const struct { const char *n; int hk; } names[] = {
        { "playpause", HK_PLAY_PAUSE }, { "nexttrack", HK_NEXT }, { "prevtrack", HK_PREV }, { "stop", HK_STOP },
        { "mute", HK_MUTE }, { "volumeup", HK_VOL_UP }, { "volumedown", HK_VOL_DOWN },
    };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (!strcasecmp(k, names[i].n)) return names[i].hk;
    return -1;
}

static void h_key(struct rconn *c, int pad)
{
    static json_tok_t t[48];
    char key[24] = "", action[8] = "tap";
    int64_t hold = 80;
    int n = json_parse(c->jbody, c->jlen, t, 48);
    if (n <= 0) { reply_err(c, 400, "JSON body expected"); return; }
    if (pad) { h_pad(c, t, n); return; }
    json_get_str(c->jbody, t, n, 0, "key", key, sizeof key);
    json_get_str(c->jbody, t, n, 0, "action", action, sizeof action);
    json_get_int(c->jbody, t, n, 0, "hold_ms", &hold);
    if (hold < 0 || hold > 10000) hold = 80;
    int mods = 0;
    int m = json_obj_get(c->jbody, t, n, 0, "mods");
    if (m >= 0 && t[m].type == JSON_ARR)
        for (int i = 0; i < t[m].size; i++) {
            int e = json_arr_get(t, n, m, i);
            if (e < 0) break;
            if (json_streq(c->jbody, &t[e], "ctrl")) mods |= 0x01;
            else if (json_streq(c->jbody, &t[e], "shift")) mods |= 0x02;
            else if (json_streq(c->jbody, &t[e], "alt")) mods |= 0x04;
            else if (json_streq(c->jbody, &t[e], "gui")) mods |= 0x08;
        }
    int usage = key_usage(key);
    if (strcmp(action, "tap") && strcmp(action, "down") && strcmp(action, "up")) { reply_err(c, 400, "action: tap|down|up"); return; }
    int ck = usage < 0 ? consumer_key(key) : -1;
    if (ck >= 0) {
        if (strcmp(action, "up")) hidkeys_report(&remote_ck, remote_ck | 1u << ck);
        if (strcmp(action, "down")) hidkeys_report(&remote_ck, remote_ck & ~(1u << ck));
        reply_ok(c);
        return;
    }
    if (usage < 0 && !mods) { reply_err(c, 400, "unknown key"); return; }
    do_key(usage < 0 ? 0 : usage, mods, action, (int)hold);
    reply_ok(c);
}

// POST /v1/input/mouse (agent F): a remote-owned virtual mouse.
//   {"move": [dx, dy]}   {"button": "left|right|middle", "action": "click|down|up"}   {"wheel": n}
static void h_mouse(struct rconn *c)
{
    static json_tok_t t[16];
    int n = json_parse(c->jbody, c->jlen, t, 16);
    if (n <= 0) { reply_err(c, 400, "JSON body expected"); return; }
    int mv = json_obj_get(c->jbody, t, n, 0, "move");
    char button[8] = "", action[8] = "click";
    int64_t wheel = 0;
    int r = 0, did = 0;
    if (mv >= 0 && t[mv].type == JSON_ARR && t[mv].size == 2) {
        int a = json_arr_get(t, n, mv, 0), b = json_arr_get(t, n, mv, 1);
        long dx = a >= 0 ? strtol(c->jbody + t[a].start, 0, 10) : 0, dy = b >= 0 ? strtol(c->jbody + t[b].start, 0, 10) : 0;
        if (dx < -4000 || dx > 4000 || dy < -4000 || dy > 4000) { reply_err(c, 400, "move: |dx|, |dy| <= 4000"); return; }
        r |= vinput_remote_mouse(2 /* VEV_MOUSE_MOVE */, 0, (int)dx, (int)dy);
        did = 1;
    }
    if (json_get_str(c->jbody, t, n, 0, "button", button, sizeof button) == 0 && button[0]) {
        int code = !strcmp(button, "left") || !strcmp(button, "l") ? 0 : !strcmp(button, "right") || !strcmp(button, "r") ? 1 :
                   !strcmp(button, "middle") || !strcmp(button, "m") ? 2 : -1;
        json_get_str(c->jbody, t, n, 0, "action", action, sizeof action);
        if (code < 0) { reply_err(c, 400, "button: left|right|middle"); return; }
        if (strcmp(action, "click") && strcmp(action, "down") && strcmp(action, "up")) { reply_err(c, 400, "action: click|down|up"); return; }
        if (strcmp(action, "up")) r |= vinput_remote_mouse(3 /* VEV_MOUSE_BUTTON */, code, 1, 0);
        if (strcmp(action, "down")) r |= vinput_remote_mouse(3, code, 0, 0);
        did = 1;
    }
    if (json_get_int(c->jbody, t, n, 0, "wheel", &wheel) == 0 && wheel) {
        if (wheel < -100 || wheel > 100) { reply_err(c, 400, "wheel: -100..100"); return; }
        r |= vinput_remote_mouse(4 /* VEV_MOUSE_WHEEL */, 0, (int)wheel, 0);
        did = 1;
    }
    if (!did) { reply_err(c, 400, "move, button or wheel expected"); return; }
    if (r) { reply_err(c, 503, "no virtual mouse (limit reached or revoked)"); return; }
    reply_ok(c);
}

// POST /v1/pointer {"on": 1|0}: the OS pointer for the program on screen (a test)
static void h_pointer(struct rconn *c)
{
    static json_tok_t t[8];
    int64_t on = 1;
    int n = json_parse(c->jbody, c->jlen, t, 8);
    if (n > 0) json_get_int(c->jbody, t, n, 0, "on", &on);
    pointer_remote(on != 0);
    reply_ok(c);
}

static void h_release(struct rconn *c)
{
    view_input_reset();
    inq_n = 0;
    pq_n = 0;
    memset(held_rep, 0, sizeof held_rep);
    if (remote_ck) hidkeys_report(&remote_ck, 0);   // consumer keys let go too
    vinput_remote_release();                     // every remote-owned virtual device lets go and goes away
    reply_ok(c);
}

// --------------------------------------------------------- reboot ---
static void set_reboot_flags(uint32_t flags)
{
    mbox[0] = 7 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00038064;            // SET_REBOOT_FLAGS (1 = tryboot)
    mbox[3] = 4; mbox[4] = 0; mbox[5] = flags;
    mbox[6] = MBOX_TAG_LAST;
    mbox_call(MBOX_CH_PROP);
}

// POST /v1/os/confirm (agent E): the PC that deployed a tryboot kernel
// reaches it: it may be promoted once healthy (sysboot.c).
static void h_os_confirm(struct rconn *c)
{
    int w = sysboot_confirm();                    // 1 now, 2 already / promotion under way, 0 nothing to confirm
    reply(c, 200, "application/json", w == 1 ? "{\"ok\":true,\"confirmed\":true}\n"
                                    : w == 2 ? "{\"ok\":true,\"confirmed\":true,\"already\":true}\n"
                                    : "{\"ok\":true,\"confirmed\":false}\n");
}

static int reboot_no_save;
extern void safestop_request_stop(int how, int flags) __attribute__((weak));
static void h_reboot(struct rconn *c)
{
    if (migration_busy()) { reply_err(c, 503, "storage migration is active; reboot is paused"); return; }
    if (os_upload_busy()) { reply_err(c, 409, "OS upload is still being committed; wait before rebooting"); return; }
    static json_tok_t t[16];
    int tb = 0;
    int n = c->jlen ? json_parse(c->jbody, c->jlen, t, 16) : 0;
    if (n > 0) { int v = json_obj_get(c->jbody, t, n, 0, "tryboot"); if (v >= 0) json_bool(c->jbody, &t[v], &tb); }
    if (tb && os_boot_unsafe) { reply_err(c, 409, "last OS upload did not finish safely; upload it again before tryboot"); return; }
    // (agent D) save first, as the mini-dash's Restart does: a game that is open or held in memory
    // reaches the card before the reset. {"save":false} is the escape for a console that is wedged.
    int save = 1;
    if (n > 0) { int v = json_obj_get(c->jbody, t, n, 0, "save"); if (v >= 0) json_bool(c->jbody, &t[v], &save); }
    reboot_no_save = !save;
    dbg_log(tb ? "remote: tryboot request received" : "remote: reboot request received");
    char rb[96];
    snprintf(rb, sizeof rb, "{\"ok\":true,\"reboot\":\"%s\",\"save\":%s}\n", tb ? "tryboot" : "normal", save ? "true" : "false");
    reply(c, 200, "application/json", rb);
    c->after = tb ? A_TRYBOOT : A_REBOOT;
}

// ---------------------------------------------------------- files ---
static void h_ls(struct rconn *c)
{
    char p[300], fp[300];
    if (qparam(c->query, "path", p, sizeof p)) { reply_err(c, 400, "path=sys:/… or card:/…"); return; }
    int e = map_path(p, fp, sizeof fp);
    if (e) { path_err(c, e); return; }
    DIR d;
    FILINFO fi;
    if (f_opendir(&d, fp) != FR_OK) { reply_err(c, 404, "no such directory"); return; }
    static char b[OBUF - 512];
    int n = snprintf(b, sizeof b, "{\"ok\":true,\"path\":\"%s\",\"entries\":[", p);
    int first = 1, more = 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (remote_secret_name(fi.fname)) continue;     // never listed
        char nm[300];
        json_escape(nm, sizeof nm, fi.fname);
        if ((size_t)n + strlen(nm) + 80 >= sizeof b) { more = 1; break; }
        n += snprintf(b + n, sizeof b - (size_t)n, "%s{\"name\":%s,\"dir\":%s,\"size\":%llu}", first ? "" : ",", nm,
                      (fi.fattrib & AM_DIR) ? "true" : "false", (unsigned long long)fi.fsize);
        first = 0;
    }
    f_closedir(&d);
    snprintf(b + n, sizeof b - (size_t)n, "],\"truncated\":%s}\n", more ? "true" : "false");
    reply(c, 200, "application/json", b);
}

static void h_get(struct rconn *c)
{
    char p[300];
    if (qparam(c->query, "path", p, sizeof p)) { reply_err(c, 400, "path= missing"); return; }
    int e = map_path(p, c->fpath, sizeof c->fpath);
    if (e) { path_err(c, e); return; }
    if (f_open(&c->f, c->fpath, FA_READ) != FR_OK) { reply_err(c, 404, "not found"); return; }
    c->f_open = 1; c->ftmp[0] = 0;
    begin_resp(c, 200, "application/octet-stream", f_size(&c->f));
    outf(c, "\r\n");
    c->prod = P_FILE; c->prod_left = f_size(&c->f);
    c->state = C_SEND;
}

static void h_rm(struct rconn *c)
{
    char p[300], fp[300];
    if (qparam(c->query, "path", p, sizeof p)) { reply_err(c, 400, "path= missing"); return; }
    int e = map_path(p, fp, sizeof fp);
    if (e) { path_err(c, e); return; }
    FRESULT r = f_unlink(fp);
    if (r == FR_OK) guest_theme_path_changed(fp);
    if (r == FR_OK) reply_ok(c); else reply_err(c, r == FR_NO_FILE || r == FR_NO_PATH ? 404 : 409, "delete failed");
}

static void h_mkdir(struct rconn *c)
{
    char p[300], fp[300];
    if (qparam(c->query, "path", p, sizeof p)) { reply_err(c, 400, "path= missing"); return; }
    int e = map_path(p, fp, sizeof fp);
    if (e) { path_err(c, e); return; }
    FRESULT r = f_mkdir(fp);
    if (r == FR_OK || r == FR_EXIST) reply_ok(c); else reply_err(c, 409, "mkdir failed");
}

// Create every missing parent directory of a FatFs path.
static void mkparents(const char *fp)
{
    char t[300];
    snprintf(t, sizeof t, "%s", fp);
    for (char *s = t + 3; *s; s++)
        if (*s == '/') { *s = 0; f_mkdir(t); *s = '/'; }
}

// ---- the transfer card (xfer.c): "Receiving kernel8.img from DevKit01" ----
#define XFER_MIN_UPLOAD (256u * 1024u)       // smaller files come and go too fast to be worth a card
static void xf_start(struct rconn *c, const char *fp)
{
    c->xid = 0;
    if (c->clen < XFER_MIN_UPLOAD) return;
    const char *b = strrchr(fp, '/');
    b = b ? b + 1 : fp;
    char who[40], app[65] = "", name[48];
    tok_name(c->auth, who, sizeof who);
    // a package: its app id now, its display title once the card knows it (xfer.c, the registry)
    int pkg = xfer_pkg_app(b, app, sizeof app);
    snprintf(name, sizeof name, "%s", pkg ? app : b);
    if (who[0]) snprintf(c->xtitle, sizeof c->xtitle, "%.*s%cfrom %.20s", (int)(sizeof c->xtitle - 7 - (strlen(who) < 20 ? strlen(who) : 20)),
                         name, XFER_SRC_SEP, who);
    else snprintf(c->xtitle, sizeof c->xtitle, "%s", name);
    c->xid = xfer_new_id();
    xfer_report("", c->xid, PIN_XFER_UPLOAD, PIN_XFER_RUNNING, 0, 0, c->clen, c->xtitle, 0);
    if (pkg) xfer_set_app("", c->xid, app);
}
static void xf_end(struct rconn *c, uint32_t state, const char *detail)
{
    if (!c->xid) return;
    xfer_report("", c->xid, PIN_XFER_UPLOAD, state, 0, c->got, c->clen, 0, detail);
    c->xid = 0;
}

// Body -> <path>.tmp, then rename over <path> once complete.
static void put_done(struct rconn *c);
static int put_begin(struct rconn *c, const char *fp)
{
    snprintf(c->fpath, sizeof c->fpath, "%s", fp);
    snprintf(c->ftmp, sizeof c->ftmp, "%s.tmp", fp);
    mkparents(c->fpath);
    if (f_open(&c->f, c->ftmp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -1;
    c->f_open = 1;
    // (agent E) allocate the whole file now (one contiguous chain): the body's
    // writes then never read the FAT, so no read waits behind a queued write
    // on the system key (1.6 s each). No room in one piece: allocate as we go.
    if (c->clen) f_expand(&c->f, (FSIZE_t)c->clen, 1);
    c->os_deploy = 0;
    sha256_init(&c->fsha);
    c->body_kind = B_FILE;
    c->on_body_done = put_done;
    xf_start(c, fp);
    return 0;
}

static void put_done(struct rconn *c)
{
    if (c->os_deploy) dbg_log("remote: OS upload body complete; closing and renaming");
    f_close(&c->f);
    c->f_open = 0;
    if (c->got != c->clen) { f_unlink(c->ftmp); c->ftmp[0] = 0; xf_end(c, PIN_XFER_FAILED, "The upload was cut short"); reply_err(c, 400, "short body"); return; }
    f_unlink(c->fpath);
    if (f_rename(c->ftmp, c->fpath) != FR_OK) { f_unlink(c->ftmp); c->ftmp[0] = 0; xf_end(c, PIN_XFER_FAILED, "Could not save the file"); reply_err(c, 500, "rename failed"); return; }
    guest_theme_path_changed(c->fpath);
    c->ftmp[0] = 0;
    uint8_t d[32];
    char hx[65], b[256];
    sha256_final(&c->fsha, d);
    hexs(d, 32, hx);
    snprintf(b, sizeof b, "{\"ok\":true,\"size\":%llu,\"sha256\":\"%s\"}\n", (unsigned long long)c->got, hx);
    if (c->os_deploy) {              // os/<slot>/os.json (PLATFORM_PLAN 3a)
        int img = c->os_deploy == 2;  // (agent E) boot.img A/B: tryboot.img -> tryboot.json next to it
        c->os_deploy = 0;
        char jp[300], js[512], iso[24] = "unknown";
        snprintf(jp, sizeof jp, "%s", c->fpath);
        char *sl = strrchr(jp, '/');
        if (sl) strcpy(sl + 1, img ? "tryboot.json" : "os.json");
        int64_t u = clock_now_utc();
        if (u >= 0) clock_format_iso8601(u, iso);
        int n = snprintf(js, sizeof js, "{\"id\": \"org.pinstant.os\", \"version\": 0, \"version_name\": \"remote %s\",\n"
                         " \"sha256\": \"%s\", \"size\": %llu, \"installed\": \"%s\", \"source\": \"pinctl\"%s}\n",
                         iso, hx, (unsigned long long)c->got, iso, img ? ", \"format\": \"boot.img\"" : "");
        FIL f;
        UINT w;
        if (f_open(&f, jp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
            reply_err(c, 500, "cannot create OS metadata; image is not safe to boot"); return;
        }
        FRESULT wr = f_write(&f, js, (UINT)n, &w), cl = f_close(&f);
        if (wr != FR_OK || w != (UINT)n || cl != FR_OK) {
            reply_err(c, 500, "cannot write OS metadata; image is not safe to boot"); return;
        }
        // (agent E) A kernel is only "ok" once it is on the key, not just in
        // the write queue: pinctl reboots right after this reply.
        dbg_log("remote: OS upload metadata written; asynchronously flushing system drive");
        if (c->xid) {                              // still on the card until the key has it all
            xfer_report("", c->xid, PIN_XFER_UPLOAD, PIN_XFER_RUNNING, 0, c->got, c->clen, 0, "Saving to the system drive...");
            os_flush.xid = c->xid;
            c->xid = 0;
        }
        os_flush.active = 1;
        os_flush.client = c;
        os_flush.start = os_flush.progress = now_ms();
        os_flush.last_pending = (uint32_t)sysdrive_write_pending();
        os_flush.lost = c->os_lost;
        os_flush.generation = c->os_generation;
        snprintf(os_flush.reply, sizeof os_flush.reply, "%s", b);
        c->state = C_OSFLUSH;
        sysdrive_prefer_writes(1);
        return;                                    // no success reply until the key is durable
    }
    reply(c, 200, "application/json", b);
    if (c->after == A_INSTALL && c->xid) {          // the install follows on the same card (xfer.c follows storage)
        xfer_follow_install("", c->xid, 0);        // (the title stays: the app's, once known)
        c->xid = 0;
    } else xf_end(c, PIN_XFER_DONE, 0);
    if (c->after == A_INSTALL) {
        c->after = A_NONE;
        if (network_core()) {
            if (fg_submit(c,FG_INSTALL)<0) reply_err(c,503,"foreground busy; package saved in inbox");
        } else if (games_install_inbox_async() == 0) dbg_log("remote: installing from inbox");
    }
}

static void h_put(struct rconn *c)
{
    char p[300], fp[300];
    if (qparam(c->query, "path", p, sizeof p)) { reply_err(c, 400, "path= missing"); return; }
    int e = map_path(p, fp, sizeof fp);
    if (e) { path_err(c, e); return; }
    if (put_begin(c, fp)) reply_err(c, 500, "cannot create file");
}

// POST /v1/os/deploy?target=next|current: the kernel image to sys:/os/<t>/.
// (agent E, USE_BOOTIMG) target=img: a boot.img (mkbootdrive bootimg) to
// sys:/tryboot.img (+ tryboot.json), for a tryboot through boot_ramdisk.
static void h_deploy_os(struct rconn *c)
{
    if (migration_busy()) { reply_err(c, 503, "storage migration is active; OS uploads are paused"); return; }
    if (os_upload_busy()) { reply_err(c, 409, "another OS upload is being received or committed"); return; }
    char tg[16] = "next", fp[300];
    qparam(c->query, "target", tg, sizeof tg);
#if USE_BOOTIMG
    int img = !strcmp(tg, "img");
#else
    int img = 0;
#endif
    if (!img && strcmp(tg, "next") && strcmp(tg, "current")) { reply_err(c, 400, "target=next|current"); return; }
    if (!sys_ok()) { reply_err(c, 503, "no system drive"); return; }
    if (c->clen < 64 * 1024 || c->clen > (img ? 180ull << 20 : 64ull << 20)) { reply_err(c, 400, "image size looks wrong"); return; }
    char rel[64];
    snprintf(rel, sizeof rel, img ? "tryboot.img" : "os/%s/kernel8.img", tg);
    sys_path(rel, fp, sizeof fp);
    if (network_core()) {
        // Reserve the upload before posting; only the foreground may stop
        // promotion/change tryboot state. Do not consume body bytes yet.
        c->os_deploy = img ? 2 : 1;
        os_boot_unsafe = 1;
        snprintf(c->fpath, sizeof c->fpath, "%s", fp);
        snprintf(c->after_arg, sizeof c->after_arg, "%s", tg);
        if (fg_submit(c, FG_OS_PREPARE) < 0) {
            c->os_deploy = 0; c->body_kind = B_DISCARD;
            reply_err(c, 503, "foreground busy");
        }
        return;
    }
    sysboot_os_replaced(img ? "next" : tg);   // (agent E) no promotion may copy os/next over this
#if USE_BOOTIMG
    if (!img) sysboot_img_plain_deploy();
#endif
    os_boot_unsafe = 1;
    c->os_lost = sysdrive_write_lost();
    c->os_generation = sysdrive_generation();
    dbg_log("remote: OS upload accepted; opening and preallocating");
    if (put_begin(c, fp)) reply_err(c, 500, "cannot create file");
    else {
        c->os_deploy = img ? 2 : 1;
        dbg_log("remote: OS upload preallocation complete; receiving body");
    }
}

// POST /v1/shell/deploy?name=x.tar.zst: a package into the card inbox, then install.
static void h_deploy_pkg(struct rconn *c)
{
    if (migration_busy()) { reply_err(c, 503, "storage migration is active; package uploads are paused"); return; }
    char nm[96] = "remote.tar.zst", fp[300];
    qparam(c->query, "name", nm, sizeof nm);
    if (strchr(nm, '/') || strstr(nm, "..")) { reply_err(c, 400, "bad name"); return; }
    if (!card_ok()) { reply_err(c, 503, "no game card"); return; }
    snprintf(fp, sizeof fp, "0:/pinstant/inbox/%s", nm);
    if (put_begin(c, fp)) { reply_err(c, 500, "cannot create file"); return; }
    c->after = A_INSTALL;
}

static void h_launch(struct rconn *c)
{
    if (migration_busy()) { reply_err(c, 503, "storage migration is active; app launches are paused"); return; }
    static json_tok_t t[16];
    char id[96] = "";
    int n = json_parse(c->jbody, c->jlen, t, 16);
    if (n > 0) json_get_str(c->jbody, t, n, 0, "id", id, sizeof id);
    if (!id[0]) { reply_err(c, 400, "{\"id\":…} expected"); return; }
    // (agent C) a program is running (the dashboard counts): the launch waits until it exits
    reply(c, 200, "application/json", in_game ? "{\"ok\":true,\"deferred\":true}\n" : "{\"ok\":true,\"deferred\":false}\n");
    c->after = A_LAUNCH;
    snprintf(c->after_arg, sizeof c->after_arg, "%s", id);
}

// Foreground-only one-shot mailbox. A request expires rather than launching
// something unexpectedly after a shell has been replaced or left paused.
static struct pin_debug_nav_cmd debug_cmd;
static uint32_t debug_serial,debug_deadline,debug_taken;
static int debug_pending,debug_shell_ready;
void remote_debug_nav_reset(void){debug_pending=debug_shell_ready=0;debug_taken=0;}
static int debug_expired(void){return debug_pending && (int32_t)(now_ms()-debug_deadline)>=0;}
int remote_debug_nav_take(struct pin_debug_nav_cmd *out)
{
    debug_shell_ready=1;
    if(!debug_pending)return 0;
    if(debug_expired() || !remote_enabled()){debug_pending=0;return 0;}
    *out=debug_cmd;debug_taken=debug_cmd.serial;debug_pending=0;
    char b[80];snprintf(b,sizeof b,"remote: debug navigation %u dispatched",(unsigned)debug_taken);dbg_log(b);
    return 1;
}
int remote_debug_nav_report(uint32_t serial,int result)
{
    if(!serial||serial!=debug_taken)return PIN_E_INVAL;
    char b[80];snprintf(b,sizeof b,"remote: debug navigation %u result %d",(unsigned)serial,result);dbg_log(b);
    debug_taken=0;return 0;
}
// Exact, non-truncating JSON string validation. Embedded NUL or malformed
// capacity cannot turn an unrecognised target into an authorised operation.
static int debug_string(const char *js,const json_tok_t *t,int n,const char *key,char *out,size_t cap)
{
    int k=json_obj_get(js,t,n,0,key);
    if(k<0){out[0]=0;return 0;}
    int len=json_str(js,&t[k],out,cap);
    if(len<0||(size_t)len>=cap||strlen(out)!=(size_t)len)return -1;
    return 1;
}
static int debug_id_ok(const char *id){
    size_t n=strlen(id);if(!n||n>64||!strcmp(id,".")||!strcmp(id,".."))return 0;
    for(size_t i=0;i<n;i++){unsigned char c=id[i];if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-'))return 0;}
    return 1;
}
// Return 1 for shell targets, 2 for overlay targets, 0 invalid.
static int debug_target(const char *target,int *page,int *needs_id)
{
    static const char *const shell[]={"app","dashboard.home","dashboard.games","dashboard.emulated","dashboard.apps","dashboard.store","dashboard.settings","dashboard.settings.storage","dashboard.settings.account","dashboard.settings.stores","dashboard.settings.network","dashboard.settings.engines","dashboard.settings.system","dashboard.settings.theme","dashboard.settings.screensaver","dashboard.details"};
    static const struct {const char *name;int page;} overlay[]={
        {"overlay.home",SYSUI_PAGE_GAME},{"overlay.game",SYSUI_PAGE_GAME},{"overlay.apps",SYSUI_PAGE_APPS},{"overlay.status",SYSUI_PAGE_STATUS},{"overlay.devices",SYSUI_PAGE_DEVICES},{"overlay.settings",SYSUI_PAGE_SETTINGS},{"overlay.wifi",SYSUI_PAGE_WIFI},{"overlay.close",-1}};
    *needs_id=0;*page=-1;
    for(unsigned i=0;i<sizeof shell/sizeof shell[0];i++)if(!strcmp(target,shell[i])){*needs_id=i==0||i==15;return 1;}
    for(unsigned i=0;i<sizeof overlay/sizeof overlay[0];i++)if(!strcmp(target,overlay[i].name)){*page=overlay[i].page;return 2;}
    return 0;
}
static void h_debug_navigate(struct rconn *c)
{
    if(migration_busy()){reply_err(c,503,"storage migration is active");return;}
    json_tok_t t[16];struct pin_debug_nav_cmd cmd={.size=sizeof cmd};
    int n=json_parse(c->jbody,c->jlen,t,16),page,needs_id;
    if(n<=0||t[0].type!=JSON_OBJ||debug_string(c->jbody,t,n,"target",cmd.target,sizeof cmd.target)!=1){reply_err(c,400,"valid target expected");return;}
    int kind=debug_target(cmd.target,&page,&needs_id),id=debug_string(c->jbody,t,n,"id",cmd.id,sizeof cmd.id);
    if(!kind||id<0||(needs_id?(id!=1||!debug_id_ok(cmd.id)):id!=0)){reply_err(c,400,"invalid navigation target or app ID");return;}
    if(kind==2){
        if(page<0)sysui_overlay_close();else sysui_overlay_open_remote(page);   // no key opened it: the next remote key is a press
        reply(c,200,"application/json","{\"ok\":true,\"accepted\":true,\"serial\":0}\n");return;
    }
    int front=loader_front(0),saver=front==SLOT_SAVER && scrsave_running();
    if(front!=SLOT_SHELL&&!saver){reply_err(c,409,"dashboard must be foreground; no running app will be quit");return;}
    if(sysui_active()){reply_err(c,409,"close the system overlay first");return;}
    if(!debug_shell_ready){reply_err(c,503,"dashboard does not support debug navigation yet");return;}
    if(debug_expired())debug_pending=0;
    if(debug_pending||loader_request_pending()){reply_err(c,409,"dashboard navigation busy");return;}
    if(needs_id){
        int gi=games_find(cmd.id);game_info_t g;
        if(gi<0||games_internal(gi,&g,0,0,0)<0){reply_err(c,404,"app is not installed");return;}
        if(!strcmp(cmd.target,"app")&&!g.playable){reply_err(c,409,"app is not playable");return;}
    }
    cmd.serial=++debug_serial;if(!cmd.serial)cmd.serial=++debug_serial;
    debug_cmd=cmd;debug_pending=1;debug_deadline=now_ms()+5000;
    if(saver)scrsave_wake_any("debug navigation");
    char b[96];snprintf(b,sizeof b,"{\"ok\":true,\"accepted\":true,\"serial\":%u}\n",(unsigned)cmd.serial);
    reply(c,200,"application/json",b);
}

static void h_tokens(struct rconn *c)
{
    static char b[2048];
    int n = snprintf(b, sizeof b, "{\"ok\":true,\"tokens\":[");
    int first = 1;
    for (int i = 0; i < MAX_TOKENS; i++) {
        if (!toks[i].used) continue;
        char nm[96];
        json_escape(nm, sizeof nm, toks[i].name);
        n += snprintf(b + n, sizeof b - (size_t)n, "%s{\"id\":\"%s\",\"name\":%s,\"created\":\"%s\"}",
                      first ? "" : ",", toks[i].id, nm, toks[i].created);
        first = 0;
    }
    snprintf(b + n, sizeof b - (size_t)n, "]}\n");
    reply(c, 200, "application/json", b);
}

int bgsched_perf_json(char *out, int n) __attribute__((weak));   // src/kernel/bgsched.c (agent F)
int liverun_perf_json(char *out, int n) __attribute__((weak));   // src/kernel/liverun.c (agent D)
int v3d_perf_json(char *out,int n) __attribute__((weak));

int v3d_jobs_json(int part,char *out,int n) __attribute__((weak));
// Read-only GPU job diagnostics: ?part=0 snapshots totals and job classes,
// ?part=1 returns the recent-job trace of that same snapshot.
static void h_gpu_jobs(struct rconn *c)
{
    static char b[OBUF - 512];
    char v[8];
    int part = qparam(c->query, "part", v, sizeof v) ? 0 : atoi(v);
    if (!v3d_jobs_json || (part != 0 && part != 1)) { reply_err(c, 404, "no GPU job diagnostics"); return; }
    if (v3d_jobs_json(part, b, (int)sizeof b) <= 0) { reply_err(c, 500, "GPU job diagnostics did not fit"); return; }
    reply(c, 200, "application/json", b);
}

static void h_perf(struct rconn *c)
{
    struct net_status ns;
    net_status(&ns);
    // Core/lock counters and pointer modality diagnostics can exceed 1536.
    char b[4096];
    int o = snprintf(b, sizeof b, "{\"ok\":true,\"fps\":%.1f,\"frame_us_max\":%u,\"temp_c\":%.1f,\"arm_mhz\":%u,"
             "\"throttled\":%u,\"net\":{\"rx\":%u,\"tx\":%u,\"rx_errors\":%u,\"rx_ring_full\":%u,\"rx_no_pbuf\":%u},"
             "\"log_bytes\":%llu",
             fps_x10() / 10.0, frame_us_max(), mbox_get_temp() / 1000.0,
             mbox_get_clock(MBOX_CLK_ARM) / 1000000, mbox_get_throttled(),
             ns.rx_frames, ns.tx_frames, ns.rx_errors, ns.rx_ring_full, ns.rx_no_pbuf,
             (unsigned long long)klog_head());
    if (o > 0 && o < (int)sizeof b - 96) {      // performance overlay: what its repaints cost on this hardware
        uint32_t level, last_us, max_us, paints;
        perf_overlay_cost(&level, &last_us, &max_us, &paints);
        o += snprintf(b + o, sizeof b - o, ",\"overlay\":{\"level\":%u,\"paint_us\":%u,\"paint_us_max\":%u,\"paints\":%u}",
                      level, last_us, max_us, paints);
    }
    if (o > 0 && o < (int)sizeof b - 128) {     // agent D: which core the foreground thread is on, and what its hops cost
        char fgj[96];
        if (smp_fg_json(fgj, (int)sizeof fgj) > 0) o += snprintf(b + o, sizeof b - o, ",\"fg\":%s", fgj);
    }
#if USE_AUDIO
    if (o > 0 && o < (int)sizeof b - 160) {     // the owner filter: what muffling costs (docs/audio-filter.md)
        struct ax_filter_info fi;
        ax_filter_info(&fi);
        o += snprintf(b + o, sizeof b - o, ",\"audio_filter\":{\"voices\":%u,\"closed\":%u,\"frames\":%llu,\"calls\":%llu,\"mix_us\":%llu}",
                      fi.voices_filtering, fi.voices_closed, (unsigned long long)fi.frames,
                      (unsigned long long)fi.calls, (unsigned long long)fi.mix_us);
    }
#endif
    if(o>0 && o<(int)sizeof b-8 && v3d_perf_json) {
        int base=o;o+=snprintf(b+o,sizeof b-o,",\"gpu\":");
        int cap=(int)sizeof b-o-3;
        int added=v3d_perf_json(b+o,cap);
        if(added<=0 || added>=cap-1)o=base;else o+=added;
    }
    if (o > 0 && o < (int)sizeof b - 8 && bgsched_perf_json) {   // agent F: background microapp CPU time
        int base=o;
        o += snprintf(b + o, sizeof b - o, ",\"bg\":");
        int cap=(int)sizeof b-o-3;
        int added=bgsched_perf_json(b+o,cap);
        // Nested writers report capacity-1 when they truncate. Do not emit
        // a partial JSON object; keep the base health counters valid.
        if(added<=0||added>=cap-1)o=base;
        else o+=added;
    }
    if (o > 0 && o < (int)sizeof b - 8 && liverun_perf_json) {   // agent D: a game running under the dashboard
        int base=o;
        o += snprintf(b + o, sizeof b - o, ",\"live\":");
        int cap=(int)sizeof b-o-3;
        int added=liverun_perf_json(b+o,cap);
        if(added<=0||added>=cap-1)o=base;
        else o+=added;
    }
    if (o > 0 && o < (int)sizeof b - 2) snprintf(b + o, sizeof b - o, "}\n");
    reply(c, 200, "application/json", b);
}

// ----------------------------------------------------- browser viewer --
// (agent H, view.c) GET /view: the page. GET /v1/view: a WebSocket; the
// first message must be "auth <token>" (a browser cannot set headers on a
// WebSocket), checked like the Authorization header. Then JPEG frames out
// and input messages in, one viewer at a time.
static void ws_frame(struct rconn *c, int op, const void *p, uint32_t n);

// v1.1 viewer codes: `pinctl view` (any paired PC) asks POST /v1/view/code
// for a one-time 8-digit code; the page trades it at POST /v1/view/pair
// (open, 5 tries per code) for a viewer token. Viewer tokens are good for
// /v1/view and its audio socket only; live in RAM (4 slots, the oldest replaced): a reboot
// signs browsers out, a new `pinctl view` signs them back in. No TV needed.
#define VCODE_MS    (2 * 60 * 1000)
#define VCODE_TRIES 5
#define VTOK_N      4
static char vcode[9];
static uint32_t vcode_until;
static int vcode_tries;
static struct { uint8_t hash[32]; int used; uint32_t account_until; } vtok[VTOK_N];
static struct view_account_challenge account_challenges[8];
static unsigned account_challenge_next;
static uint32_t account_start_last;
static int vtok_next;

static int vtok_check(struct rconn *c, const char *hex)
{
    uint8_t raw[32], h[32];
    if (strlen(hex) != 64 || unhex(hex, raw, 32)) return 0;
    sha256(raw, 32, h);
    int ok = 0;
    for (int i = 0; i < VTOK_N; i++) {
        uint8_t d = 0;
        for (int j = 0; j < 32; j++) d |= (uint8_t)(h[j] ^ vtok[i].hash[j]);
        if (vtok[i].used && !d) {
            if (vtok[i].account_until && (int32_t)(vtok[i].account_until-now_ms())<=0) continue;
            c->account_view_until=vtok[i].account_until; ok=1;
        }
    }
    return ok;
}

static void h_view_code(struct rconn *c)
{
    uint8_t r[4];
    random_bytes(r, 4);
    uint32_t v = ((uint32_t)r[0] << 24 | r[1] << 16 | r[2] << 8 | r[3]) % 100000000u;
    snprintf(vcode, sizeof vcode, "%08u", (unsigned)v);
    vcode_until = now_ms() + VCODE_MS;
    vcode_tries = 0;
    char b[160];
    snprintf(b, sizeof b, "{\"ok\":true,\"code\":\"%s\",\"expires_s\":%d,\"path\":\"/view\"}\n", vcode, VCODE_MS / 1000);
    reply(c, 200, "application/json", b);
}

static void h_view_pair(struct rconn *c)
{
    static json_tok_t t[16];
    char code[16] = "";
    int n = json_parse(c->jbody, c->jlen, t, 16);
    if (n > 0) json_get_str(c->jbody, t, n, 0, "code", code, sizeof code);
    if (!vcode[0] || (int32_t)(vcode_until - now_ms()) <= 0) { vcode[0] = 0; reply_err(c, 409, "no viewer code: run pinctl view"); return; }
    uint8_t d = (uint8_t)(strlen(code) != 8);
    for (int i = 0; i < 8 && code[i]; i++) d |= (uint8_t)(code[i] ^ vcode[i]);
    if (d) {
        if (++vcode_tries >= VCODE_TRIES) { vcode[0] = 0; reply_err(c, 403, "wrong code; that code is cancelled"); }
        else reply_err(c, 403, "wrong code");
        return;
    }
    vcode[0] = 0;                                      // one use
    uint8_t raw[32];
    char hex[65];
    random_bytes(raw, 32);
    int k = vtok_next;
    vtok_next = (vtok_next + 1) % VTOK_N;
    sha256(raw, 32, vtok[k].hash);
    vtok[k].used = 1;
    vtok[k].account_until = 0;
    hexs(raw, 32, hex);
    dbg_log("remote: a browser got a viewer token (pinctl view code)");
    char b[160];
    snprintf(b, sizeof b, "{\"ok\":true,\"token\":\"%s\",\"scope\":\"view\"}\n", hex);
    reply(c, 200, "application/json", b);
}

// Storage reads stay on the foreground, with the existing cancellation-safe
// request ownership. Keys and account credentials are never sent to the browser.
static void account_read_key(char key[65])
{
    size_t n=0; char *js=0; key[0]=0;
    if (sysdrive_mounted()) js=st_read_file("1:/system/stores.json",256u*1024u,&n);
    if (!js) js=st_read_file("/pinstant/system/stores.json",256u*1024u,&n);
    if (js) { (void)view_account_key_json(js,n,key); view_account_wipe(js,n); free(js); }
}
static void h_account_ready(struct rconn *c,int finish,const char key[65])
{
    if (!key[0]) { reply_err(c,409,"Sign this console into pinstant.ezmuze.co.uk first"); return; }
    json_tok_t t[32];int nt=json_parse(c->jbody,c->jlen,t,32);
    char origin[VIEW_ACCOUNT_ORIGIN]="";
    int oi=nt>0?json_obj_get(c->jbody,t,nt,0,"origin"):-1;
    int origin_len=oi>=0?json_str(c->jbody,&t[oi],origin,sizeof origin):-1;
    if (nt<=0 || t[0].type!=JSON_OBJ || origin_len<0 || origin_len!=(int)strlen(origin) || !view_account_origin(origin)) {
        reply_err(c,400,"Open the viewer using the console's local IPv4 address");return;
    }
    if (!finish) {
        uint32_t now=now_ms();
        if (account_start_last && (uint32_t)(now-account_start_last)<500) {reply_err(c,429,"Please wait before signing in again");return;}
        account_start_last=now?now:1;
        uint8_t random[32];char nonce[65];random_bytes(random,32);hexs(random,32,nonce);view_account_wipe(random,sizeof random);
        struct view_account_challenge *ch=&account_challenges[account_challenge_next++%8];
        if (view_account_begin(ch,key,nonce,origin,now)) {reply_err(c,400,"Invalid sign-in request");return;}
        char response[384];
        snprintf(response,sizeof response,"{\"ok\":true,\"store\":\"https://pinstant.ezmuze.co.uk\",\"device\":\"%s\",\"nonce\":\"%s\",\"expires_s\":90}\n",ch->device,ch->nonce);
        reply(c,200,"application/json",response);return;
    }
    char nonce[65]="",sig[65]="";
    int no=json_obj_get(c->jbody,t,nt,0,"nonce"),so=json_obj_get(c->jbody,t,nt,0,"signature");
    if (no<0||so<0||t[no].end-t[no].start!=64||t[so].end-t[so].start!=64||
        json_str(c->jbody,&t[no],nonce,sizeof nonce)!=64||json_str(c->jbody,&t[so],sig,sizeof sig)!=64) {
        reply_err(c,400,"Invalid account authorization");return;
    }
    int accepted=0;
    for(int i=0;i<8;i++)if(account_challenges[i].used&&!strcmp(account_challenges[i].nonce,nonce)) {
        accepted=view_account_consume(&account_challenges[i],key,nonce,origin,sig,now_ms())==0;break;
    }
    if(!accepted){reply_err(c,403,"Sign-in expired or not authorized for this console; try again");return;}
    uint8_t raw[32];char hex[65],response[176];random_bytes(raw,32);hexs(raw,32,hex);
    int slot=vtok_next;vtok_next=(vtok_next+1)%VTOK_N;
    sha256(raw,32,vtok[slot].hash);vtok[slot].used=1;
    vtok[slot].account_until=now_ms()+VIEW_ACCOUNT_SESSION_MS;
    if(!vtok[slot].account_until)vtok[slot].account_until=1;
    view_account_wipe(raw,sizeof raw);
    snprintf(response,sizeof response,"{\"ok\":true,\"token\":\"%s\",\"scope\":\"view\",\"expires_s\":900}\n",hex);
    reply(c,200,"application/json",response);view_account_wipe(hex,sizeof hex);view_account_wipe(response,sizeof response);
}
static void h_view_account(struct rconn *c,int finish)
{
    if (network_core()) {
        if(fg_submit(c,finish?FG_ACCOUNT_FINISH:FG_ACCOUNT_START)<0)reply_err(c,503,"Console is busy; try again");
        return;
    }
    char key[65];account_read_key(key);h_account_ready(c,finish,key);view_account_wipe(key,sizeof key);
}

static void h_view_page(struct rconn *c)
{
    uint32_t n;
    const char *p = view_page(&n);
    begin_resp(c, 200, "text/html; charset=utf-8", n);
    outf(c, "Cache-Control: no-store\r\n\r\n");
    c->bytes = (const uint8_t *)p;
    c->prod = P_BYTES; c->prod_left = n;
    c->state = C_SEND;
}

static void ws_close_code(struct rconn *c, int code)
{
    uint8_t b[2] = { (uint8_t)(code >> 8), (uint8_t)code };
    ws_frame(c, 8, b, 2);
    c->state = C_CLOSE;
}

static void view_start(struct rconn *c)
{
    if(!c->authed) {ws_close_code(c,4001);return;}
    char h[64];int n;
    if(c->is_audio) {
        if(view_audio_open()) {ws_close_code(c,4009);return;}
        c->audio_on=1;n=view_audio_hello(h,sizeof h);
    } else {
        if(view_open()) {ws_close_code(c,4009);return;}
        c->view_on=1;n=view_hello(h,sizeof h);
    }
    ws_frame(c,1,h,(uint32_t)n);
}

static void h_view_ws(struct rconn *c)
{
    if (strcasecmp(c->upgrade, "websocket") || !c->ws_key[0]) { reply_err(c, 400, "websocket upgrade expected"); return; }
    char cat[128], acc[32];
    uint8_t d[20];
    snprintf(cat, sizeof cat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", c->ws_key);
    sha1((const uint8_t *)cat, strlen(cat), d);
    base64(d, 20, acc);
    c->olen = c->ooff = 0;
    outf(c, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Accept: %s\r\n\r\n", acc);
    c->is_audio = !strcmp(c->path,"/v1/view/audio");
    c->state = c->is_audio ? C_VIEW_AUDIO : C_VIEW;
    c->is_view = 1;
    c->t_open = now_ms();
    if (c->authed) view_start(c);                      // pinctl-style header auth
}

// The viewer's text messages: auth first, then view.c's input / acks.
static void view_text(struct rconn *c, const uint8_t *pl, uint32_t k)
{
    if (c->authed) {
        if(c->audio_on) {view_audio_msg(pl,k,now_ms());return;}
        if (c->view_on) {
            // Credits/settings are viewer-owned. Input belongs to core 1.
            if (network_core() && k && strchr("kmrbwpx", pl[0])) {
                if (fg_message(FG_VIEW, (const char *)pl, k) < 0) {
                    remote_view_release(); ws_close_code(c, 1013);
                }
            } else view_msg((const char *)pl, k);
        }
        return;
    }
    char t[65];
    if (k == 69 && !memcmp(pl, "auth ", 5)) {
        memcpy(t, pl + 5, 64);
        t[64] = 0;
        if (tok_check(t) || vtok_check(c,t)) { c->authed = 1; view_start(c); return; }
    }
    dbg_log("remote: viewer refused (bad token)");
    ws_close_code(c, 4001);
}

static void ws_bin_header(struct rconn *c, uint32_t n)
{
    uint8_t *h = c->obuf + c->olen;
    h[0] = 0x82;
    if (n < 126) { h[1] = (uint8_t)n; c->olen += 2; return; }
    if (n < 65536) { h[1] = 126; h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)n; c->olen += 4; return; }
    h[1] = 127;
    for (int i = 0; i < 8; i++) h[2 + i] = (uint8_t)((uint64_t)n >> (56 - 8 * i));
    c->olen += 10;
}

void remote_view_key(int usage, int mods, int down) { do_key(usage, mods, down ? "down" : "up", 0); }
void remote_view_release(void)
{
    if (network_core()) {
        __atomic_add_fetch(&input_epoch, 1, __ATOMIC_ACQ_REL);
        __atomic_store_n(&force_release, 1, __ATOMIC_RELEASE);
        return;
    }
    view_input_reset();
    inq_n = 0;
    pq_n = 0;
    memset(held_rep, 0, sizeof held_rep);
    vinput_remote_release();
}

// -------------------------------------------------------------- routing --
// UDP burst-loss measurement (pinctl udpburst): POST opens a sink
// (?port=&depth=&spin_ms=; spin blocks and drains continuously), GET
// reports, DELETE closes.
static void h_udpsink(struct rconn *c)
{
    char v[16], b[512];
    if (!strcmp(c->method, "DELETE")) { udpsink_stop(); reply_ok(c); return; }
    if (!strcmp(c->method, "POST")) {
        int port = qparam(c->query, "port", v, sizeof v) ? 5999 : atoi(v);
        int depth = qparam(c->query, "depth", v, sizeof v) ? 0 : atoi(v);
        int spin = qparam(c->query, "spin_ms", v, sizeof v) ? 0 : atoi(v);
        if (port <= 0 || port > 65535) { reply_err(c, 400, "port"); return; }
        int r = udpsink_start((uint16_t)port, depth > 0 ? (uint32_t)depth : 0, spin);
        if (r < 0) { reply_err(c, 500, "cannot open the socket"); return; }
        if (!spin) { reply_ok(c); return; }
    } else if (strcmp(c->method, "GET")) { reply_err(c, 405, "GET, POST or DELETE"); return; }
    udpsink_report(b, sizeof b);
    reply(c, 200, "application/json", b);
}

// Read-only pair and contention statistics. The dashboard owns launch.
static void h_duo(struct rconn *c)
{
    char b[768];
    if (strcmp(c->method, "GET")) { reply_err(c, 405, "GET only"); return; }
    int o = duo_json(b, 320);
    char fgj[320];
    if (o > 0 && fg_json(fgj, (int)sizeof fgj) > 0) {
        b[o - 1] = 0;                                    // drop the closing brace
        snprintf(b + o - 1, sizeof b - (size_t)o + 1, ",\"fg\":%s}", fgj);
    }
    reply(c, 200, "application/json", b);
}

static int is(struct rconn *c, const char *m, const char *p) { return !strcmp(c->method, m) && !strcmp(c->path, p); }

// Developer Bluetooth control (paired tokens only): GET lists what the
// Devices tab shows; POST ?scan=1 | ?connect= | ?disconnect= | ?forget=
// aa:bb:cc:dd:ee:ff queues the same actions. Never link keys.
static void h_bt(struct rconn *c)
{
    char v[24];
    if (!strcmp(c->method, "POST")) {
        uint8_t a[6];
        int r = -1;
        if (!qparam(c->query, "scan", v, sizeof v)) r = bt_devices_scan();
        else if (!qparam(c->query, "connect", v, sizeof v)) r = bts_addr_parse(v, a) ? -1 : bt_device_action(a, BT_DEVICE_CONNECT);
        else if (!qparam(c->query, "disconnect", v, sizeof v)) r = bts_addr_parse(v, a) ? -1 : bt_device_action(a, BT_DEVICE_DISCONNECT);
        else if (!qparam(c->query, "forget", v, sizeof v)) r = bts_addr_parse(v, a) ? -1 : bt_device_action(a, BT_DEVICE_FORGET);
        if (r < 0) { reply_err(c, 400, "bluetooth action refused (not up, bad address or queue full)"); return; }
    } else if (strcmp(c->method, "GET")) { reply_err(c, 405, "GET or POST"); return; }
    static struct bt_device_info d[32];
    static char b[8192];
    int n = bt_devices(d, 32);
    char note[96];
    bt_devices_notice(note, sizeof note);
    for (char *q = note; *q; q++) if (*q == '"' || *q == '\\' || *q < 32) *q = '?';
    int o = snprintf(b, sizeof b, "{\"ok\":true,\"scanning\":%d,\"notice\":\"%s\",\"devices\":[", bt_devices_scanning(), note);
    for (int i = 0; i < n && o < (int)sizeof b - 300; i++) {
        char addr[18], name[64];
        bts_addr_str(d[i].addr, addr);
        snprintf(name, sizeof name, "%s", d[i].name);
        for (char *q = name; *q; q++) if (*q == '"' || *q == '\\' || *q < 32) *q = '?';
        o += snprintf(b + o, sizeof b - (size_t)o,
                      "%s{\"addr\":\"%s\",\"name\":\"%s\",\"state\":%d,\"connected\":%d,\"paired\":%d,"
                      "\"supported\":%d,\"failed\":%d,\"fail_stage\":%u,\"fail_code\":%u,\"found\":%u}",
                      i ? "," : "", addr, name, d[i].state, d[i].connected, d[i].paired, d[i].supported,
                      d[i].failed, d[i].fail_stage, d[i].fail_code, (unsigned)d[i].found_order);
    }
    snprintf(b + o, sizeof b - (size_t)o, "]}\n");
    reply(c, 200, "application/json", b);
}

// Called when the head is complete. Either answers now, or sets up a body
// sink (JSON collected into jbody, or a file).
static void dispatch_head(struct rconn *c)
{
    c->body_kind = c->clen ? B_JSON : B_NONE;
    c->on_body_done = 0;
    c->jlen = 0;
    int open = is(c, "GET", "/v1/hello") || is(c, "POST", "/v1/pair/start") || is(c, "POST", "/v1/pair") ||
               is(c, "GET", "/view") || is(c, "GET", "/v1/view") || is(c, "GET", "/v1/view/audio") ||   // agent H: the viewer authenticates in-band
               is(c, "POST", "/v1/view/pair") || is(c,"POST","/v1/view/account/start") || is(c,"POST","/v1/view/account/finish");                          // agent H: a pinctl view code for a viewer token
    if (!open && !c->authed) { c->body_kind = c->clen ? B_DISCARD : B_NONE; reply_err(c, 401, "pair first (pinctl pair)"); return; }
    if (is(c, "PUT", "/v1/fs/file")) { h_put(c); return; }
    if (is(c, "POST", "/v1/os/deploy")) { h_deploy_os(c); return; }
    if (is(c, "POST", "/v1/os/confirm")) {
        if (network_core()) { if (fg_submit(c,FG_OS_CONFIRM)<0) reply_err(c,503,"foreground busy"); }
        else h_os_confirm(c);
        return;
    }
    if (is(c, "POST", "/v1/shell/deploy") || is(c, "POST", "/v1/app/deploy")) { h_deploy_pkg(c); return; }
    if (c->clen > JBODY_MAX) { c->body_kind = B_DISCARD; reply_err(c, 413, "body too large"); return; }
}

// Paired developer-only audio diagnosis. Requests are explicitly bounded;
// input is app-submitted PCM (never a microphone), output is the played
// mixer shadow. Chunked downloads avoid holding IRQs for a whole recording.
static void h_audio_capture(struct rconn *c)
{
#if USE_AUDIO
    if (!strcmp(c->method, "POST")) {
        char seconds[12] = "5", voice[12] = "-1";
        qparam(c->query, "seconds", seconds, sizeof seconds);
        qparam(c->query, "voice", voice, sizeof voice);
        int r = audio_capture_start(atoi(voice), (uint32_t)atoi(seconds));
        if (r) { reply_err(c, r == PIN_E_NOENT ? 404 : 400, "no PCM stream or invalid capture size (1..10 seconds)"); return; }
    } else if (!strcmp(c->method, "DELETE")) audio_capture_stop();
    else if (strcmp(c->method, "GET")) { reply_err(c, 400, "GET, POST or DELETE expected"); return; }
    char source[12];
    if (!strcmp(c->method, "GET") && !qparam(c->query, "source", source, sizeof source)) {
        if (strcmp(source, "input") && strcmp(source, "output")) { reply_err(c, 400, "source=input|output"); return; }
        char offset[20] = "0";
        qparam(c->query, "offset", offset, sizeof offset);
        uint64_t off = parse_u64(offset);
        if (off > 0xffffffffu) { reply_err(c, 400, "offset too large"); return; }
        uint8_t chunk[8192];
        long n = audio_capture_read(!strcmp(source, "input"), (uint32_t)off, chunk, sizeof chunk);
        begin_resp(c, 200, "application/octet-stream", (uint64_t)n);
        outf(c, "\r\n");
        memcpy(c->obuf + c->olen, chunk, (size_t)n);
        c->olen += (uint32_t)n; c->prod = P_NONE; c->state = C_SEND;
        return;
    }
    struct audio_capture_info in;
    audio_capture_info(&in);
    char name[64], body[800];
    json_escape(name, sizeof name, in.name);
    snprintf(body, sizeof body,
             "{\"ok\":true,\"active\":%s,\"voice\":%u,\"name\":%s,\"input_rate\":%u,\"input_channels\":%u,"
             "\"input_bytes\":%u,\"output_bytes\":%u,\"lost_output_frames\":%u,\"offered_frames\":%llu,\"accepted_frames\":%llu,"
             "\"short_writes\":%u,\"partial_fills\":%u,\"joins\":%u,\"late_gaps\":%u}\n",
             in.active ? "true" : "false", in.voice, name, in.input_rate, in.input_channels,
             in.input_bytes, in.output_bytes, in.lost_output_frames,
             (unsigned long long)in.offered_frames, (unsigned long long)in.accepted_frames,
             in.short_writes, in.partial_fills, in.joins, in.late_gaps);
    reply(c, 200, "application/json", body);
#else
    reply_err(c, 503, "audio unavailable");
#endif
}

// Paired developer-only: try the owner filter by ear and read its cost
// (docs/audio-filter.md). GET reports; POST takes any of
//   mode=open|muffled|closed [ramp=ms] [slot=N]   the game (or what is in front)
//   hz=N  db=N                                    the MUFFLED target, live (not stored)
//   default_ramp=ms  exempt=0|1  bench=frames
const void *audio_filter_debug_owner(int slot);
static void h_audio_filter(struct rconn *c)
{
#if USE_AUDIO
    char v[16];
    uint32_t bench = 0;
    int r = 0, have_bench = 0;
    if (!strcmp(c->method, "POST")) {
        int slot = qparam(c->query, "slot", v, sizeof v) ? -1 : atoi(v);
        const void *owner = audio_filter_debug_owner(slot);
        uint32_t hz = qparam(c->query, "hz", v, sizeof v) ? 0 : (uint32_t)atoi(v), gain = 0;
        if (!qparam(c->query, "db", v, sizeof v)) {          // attenuation in dB, 0..36, sign ignored
            int db = atoi(v);
            if (db < 0) db = -db;
            if (db > 36) db = 36;
            gain = 4096;
            for (int i = 0; i < db; i++) gain = gain * 3651 / 4096;   // -1 dB a step
        }
        if (hz || gain) ax_filter_tune(hz, gain);
        if (!qparam(c->query, "default_ramp", v, sizeof v)) ax_filter_set_ramp((uint32_t)atoi(v));
        if (!qparam(c->query, "exempt", v, sizeof v)) r = owner ? ax_owner_filter_exempt(owner, atoi(v)) : PIN_E_NOENT;
        if (!r && !qparam(c->query, "mode", v, sizeof v)) {
            uint32_t mode = !strcmp(v, "open") ? AX_FILTER_OPEN : !strcmp(v, "muffled") ? AX_FILTER_MUFFLED :
                            !strcmp(v, "closed") ? AX_FILTER_CLOSED : 99;
            char ramp[12] = "0";
            qparam(c->query, "ramp", ramp, sizeof ramp);
            r = owner ? ax_owner_filter(owner, mode, (uint32_t)atoi(ramp)) : PIN_E_NOENT;
        }
        if (r) { reply_err(c, r == PIN_E_NOENT ? 404 : 400, "no program, or mode=open|muffled|closed ramp=0..60000"); return; }
        if (!qparam(c->query, "bench", v, sizeof v)) { bench = ax_filter_bench((uint32_t)atoi(v)); have_bench = 1; }
    } else if (strcmp(c->method, "GET")) { reply_err(c, 400, "GET or POST expected"); return; }
    struct ax_filter_info fi;
    ax_filter_info(&fi);
    const void *owner = audio_filter_debug_owner(-1);
    char body[640];
    int o = snprintf(body, sizeof body,
             "{\"ok\":true,\"mode\":%d,\"muffled_hz\":%u,\"muffled_gain_q12\":%u,\"ramp_ms\":%u,"
             "\"owners_muffled\":%u,\"owners_closed\":%u,\"owners_exempt\":%u,\"voices\":%u,\"closed\":%u,"
             "\"frames\":%llu,\"calls\":%llu,\"mix_us\":%llu",
             owner ? ax_owner_filter_mode(owner) : -1, fi.muffled_hz, fi.muffled_gain_q12, fi.ramp_ms,
             fi.owners_muffled, fi.owners_closed, fi.owners_exempt, fi.voices_filtering, fi.voices_closed,
             (unsigned long long)fi.frames, (unsigned long long)fi.calls, (unsigned long long)fi.mix_us);
    if (have_bench) o += snprintf(body + o, sizeof body - (size_t)o, ",\"bench_ns_per_frame_x100\":%u", bench);
    snprintf(body + o, sizeof body - (size_t)o, "}\n");
    reply(c, 200, "application/json", body);
#else
    reply_err(c, 503, "audio unavailable");
#endif
}

// ---- frame burst (agent D): what the screen showed over a run of flips ----
// A screenshot takes longer than the 360 ms of the dashboard's morph, so the
// morph could never be looked at. This records the composed planes (the
// front program's, the view set under or over them, the overlays) at
// successive flips of the front program into memory, at 1/scale size, and
// hands the frames out afterwards.
//   POST /v1/debug/burst?frames=N&every=K&scale=S&start=now|front
//        start=front: from the first flip after the program in front changes
//   GET  /v1/debug/burst            {"armed","captured","frames","w","h","t_ms":[...]}
//   GET  /v1/debug/burst?frame=i    that frame, P6
//   DELETE /v1/debug/burst          frees it
// Captured on the foreground core at the flip (remote_burst_flip, abi.c).
#define BURST_MAX 240
static struct {
    volatile int armed;                  // 1 waiting for its start, 2 recording
    int want, every, scale, start_front, front0;
    volatile int got;
    unsigned w, h, flips;
    uint32_t *px;                        // want * w * h
    uint32_t t_ms[BURST_MAX];
    uint64_t t0;
} burst;
static void burst_one(uint32_t *o, unsigned W, unsigned H, unsigned S)
{
    struct hvs_plane pl[16];
    int np = hvs_planes(pl, 16);
    memset(o, 0, (size_t)W * H * 4);
    for (int k = 0; k < np; k++) {
        const struct hvs_plane *q = &pl[k];
        if (!shot_plane_ok(q) || !q->dw || !q->dh) continue;
        inval_range(q->buf, (size_t)(q->sh - 1) * q->pitch + q->sw * 4);
        uint32_t a = q->alpha12 > 0xFFF ? 0xFFF : q->alpha12;
        for (unsigned oy = 0; oy < H; oy++) {
            int sy = (int)(oy * S + S / 2) - q->y;                     // in the plane's rectangle on the screen
            if (sy < 0 || sy >= (int)q->dh) continue;
            const uint32_t *src = (const uint32_t *)((const uint8_t *)q->buf + (size_t)((unsigned)sy * q->sh / q->dh) * q->pitch);
            uint32_t *dst = o + (size_t)oy * W;
            for (unsigned ox = 0; ox < W; ox++) {
                int sx = (int)(ox * S + S / 2) - q->x;
                if (sx < 0 || sx >= (int)q->dw) continue;
                uint32_t s = src[(unsigned)sx * q->sw / q->dw], d = dst[ox];
                uint32_t pa = q->argb ? (s >> 24) * a / 0xFFF : a * 255 / 0xFFF, r = 0;
                if (pa >= 255) { dst[ox] = s & 0xFFFFFF; continue; }
                for (int sh = 0; sh < 24; sh += 8)
                    r |= ((((s >> sh) & 0xFF) * pa + ((d >> sh) & 0xFF) * (255 - pa)) / 255) << sh;
                dst[ox] = r;
            }
        }
    }
}
void remote_burst_flip(void)
{
    if (!burst.armed || !burst.px) return;
    if (burst.armed == 1) {
        if (burst.start_front && loader_front(0) == burst.front0) return;
        burst.armed = 2; burst.flips = 0; burst.t0 = now_ms();
    }
    if (burst.flips++ % (unsigned)burst.every) return;
    int i = burst.got;
    if (i >= burst.want) { burst.armed = 0; return; }
    burst_one(burst.px + (size_t)i * burst.w * burst.h, burst.w, burst.h, (unsigned)burst.scale);
    burst.t_ms[i] = (uint32_t)(now_ms() - burst.t0);
    burst.got = i + 1;
    if (burst.got >= burst.want) burst.armed = 0;
}
static void h_burst(struct rconn *c)
{
    char v[16];
    if (!strcmp(c->method, "DELETE")) {
        burst.armed = 0;
        uint32_t *p = burst.px; burst.px = 0; burst.got = 0;
        free(p);
        reply(c, 200, "application/json", "{\"ok\":true}\n"); return;
    }
    if (!strcmp(c->method, "POST")) {
        if (burst.armed) { reply_err(c, 409, "a burst is being recorded"); return; }
        int n = qparam(c->query, "frames", v, sizeof v) ? 30 : atoi(v);
        int ev = qparam(c->query, "every", v, sizeof v) ? 1 : atoi(v);
        int sc = qparam(c->query, "scale", v, sizeof v) ? 4 : atoi(v);
        if (n < 1 || n > BURST_MAX || ev < 1 || ev > 60 || (sc != 2 && sc != 3 && sc != 4 && sc != 6 && sc != 8)) { reply_err(c, 400, "frames 1..240, every 1..60, scale 2|3|4|6|8"); return; }
        unsigned w = 1920, h = 1080;
        hvs_screen_size(&w, &h);
        w /= (unsigned)sc; h /= (unsigned)sc;
        free(burst.px);
        burst.px = 0; burst.got = 0;
        uint32_t *p = malloc((size_t)n * w * h * 4);
        if (!p) { reply_err(c, 503, "no memory for that many frames (fewer, or a larger scale)"); return; }
        burst.w = w; burst.h = h; burst.want = n; burst.every = ev; burst.scale = sc;
        burst.start_front = !qparam(c->query, "start", v, sizeof v) && !strcmp(v, "front");
        burst.front0 = loader_front(0);
        burst.px = p;
        burst.armed = 1;
        reply(c, 200, "application/json", "{\"ok\":true,\"armed\":true}\n"); return;
    }
    if (!qparam(c->query, "frame", v, sizeof v)) {
        int i = atoi(v);
        if (!burst.px || i < 0 || i >= burst.got) { reply_err(c, 404, "no such frame"); return; }
        c->shot_own = malloc((size_t)burst.w * burst.h * 4);
        if (!c->shot_own) { reply_err(c, 503, "capture allocation failed"); return; }
        memcpy(c->shot_own, burst.px + (size_t)i * burst.w * burst.h, (size_t)burst.w * burst.h * 4);
        shot_response(c, burst.w, burst.h, burst.w * 4, 1, 0, 0);
        return;
    }
    char b[2600];
    int k = snprintf(b, sizeof b, "{\"ok\":true,\"armed\":%d,\"captured\":%d,\"frames\":%d,\"w\":%u,\"h\":%u,\"t_ms\":[", burst.armed, burst.got, burst.want, burst.w, burst.h);
    for (int i = 0; i < burst.got && k < (int)sizeof b - 16; i++) k += snprintf(b + k, sizeof b - (size_t)k, "%s%u", i ? "," : "", burst.t_ms[i]);
    snprintf(b + k, sizeof b - (size_t)k, "]}\n");
    reply(c, 200, "application/json", b);
}

static void dispatch(struct rconn *c)
{
    if (network_core()) {
        int kind = is(c,"POST","/v1/input/key") ? FG_KEY :
                   is(c,"POST","/v1/input/pad") ? FG_PAD :
                   is(c,"POST","/v1/input/mouse") ? FG_MOUSE :
                   is(c,"POST","/v1/pointer") ? FG_POINTER :
                   is(c,"POST","/v1/input/release") ? FG_RELEASE :
                   is(c,"POST","/v1/app/launch") ? FG_LAUNCH :
                   is(c,"POST","/v1/debug/navigate") ? FG_DEBUG_NAV : -1;
        if (kind >= 0) {
            if (fg_submit(c,kind)<0) reply_err(c,503,"foreground busy");
            return;
        }
    }
    if (is(c, "GET", "/v1/hello")) h_hello(c);
    else if (is(c, "POST", "/v1/pair/start")) h_pair_start(c);
    else if (is(c, "POST", "/v1/pair")) h_pair(c);
    else if (is(c, "GET", "/v1/status")) h_status(c);
    else if (is(c, "GET", "/v1/perf")) h_perf(c);
    else if (is(c, "GET", "/v1/gpu/jobs")) h_gpu_jobs(c);
    else if (!strcmp(c->path, "/v1/debug/audio/capture")) h_audio_capture(c);
    else if (!strcmp(c->path, "/v1/debug/audio/filter")) h_audio_filter(c);
    else if (is(c, "GET", "/v1/logs")) h_logs(c);
    else if (is(c, "GET", "/v1/logs/stream")) h_logs_ws(c);
    else if (is(c, "GET", "/v1/screenshot")) h_shot(c);
    else if (!strcmp(c->path, "/v1/debug/burst")) h_burst(c);
    else if (is(c, "POST", "/v1/input/key")) h_key(c, 0);
    else if (is(c, "POST", "/v1/input/pad")) h_key(c, 1);
    else if (is(c, "POST", "/v1/input/release")) h_release(c);
    else if (is(c, "POST", "/v1/pointer")) h_pointer(c);
    else if (is(c, "POST", "/v1/input/mouse")) h_mouse(c);
    else if (is(c, "POST", "/v1/reboot")) h_reboot(c);
    else if (!strcmp(c->path, "/v1/debug/udpsink")) h_udpsink(c);
    else if (!strcmp(c->path, "/v1/debug/duo")) h_duo(c);
    else if (!strcmp(c->path, "/v1/debug/bt")) h_bt(c);
    else if (is(c, "GET", "/v1/tokens")) h_tokens(c);
    else if (!strcmp(c->method, "DELETE") && !strncmp(c->path, "/v1/tokens/", 11)) {
        if (remote_revoke(c->path + 11)) reply_err(c, 404, "no such token"); else reply_ok(c);
    }
    else if (is(c, "GET", "/v1/fs/list")) h_ls(c);
    else if (is(c, "GET", "/v1/fs/file")) h_get(c);
    else if (is(c, "DELETE", "/v1/fs/file")) h_rm(c);
    else if (is(c, "POST", "/v1/fs/mkdir")) h_mkdir(c);
    else if (is(c, "POST", "/v1/app/launch")) h_launch(c);
    else if (is(c, "POST", "/v1/debug/navigate")) h_debug_navigate(c);
    else if (is(c, "GET", "/view")) h_view_page(c);              // agent H
    else if (is(c, "GET", "/v1/view") || is(c,"GET","/v1/view/audio")) h_view_ws(c);
    else if (is(c, "POST", "/v1/view/code")) h_view_code(c);    // agent H (v1.1)
    else if (is(c, "POST", "/v1/view/pair")) h_view_pair(c);
    else if (is(c,"POST","/v1/view/account/start")) h_view_account(c,0);
    else if (is(c,"POST","/v1/view/account/finish")) h_view_account(c,1);
    else reply_err(c, 404, "unknown endpoint");
}

// Parse the request head in c->head (NUL-terminated).
// fg_calls never contains a live TCP connection or a caller's stack pointer.
// Requests remain allocated after timeout/disconnect until the consumer has
// retired the ring reference, even if a new client reuses the connection slot.
static struct remote_fg_job *fg_allocate(int kind)
{
    int slot;
    for (slot=0;slot<REMOTE_FG_MAX && fg_job[slot];slot++) { }
    if (slot==REMOTE_FG_MAX) return 0;
    struct remote_fg_job *j=calloc(1,sizeof *j);
    if (!j) return 0;
    j->kind=kind; j->start=now_ms();
    j->epoch=__atomic_load_n(&input_epoch,__ATOMIC_ACQUIRE);
    fg_job[slot]=j;
    return j;
}
static void fg_free(struct remote_fg_job *j)
{
    for (int i=0;i<REMOTE_FG_MAX;i++) if (fg_job[i]==j) { fg_job[i]=0; break; }
    if (j->copy) free(j->copy->shot_own);
    view_account_wipe(j->account_key,sizeof j->account_key);
    free(j->copy); free(j);
}
static int fg_submit(struct rconn *c,int kind)
{
    struct remote_fg_job *j=fg_allocate(kind);
    if (!j) return -1;
    j->copy=calloc(1,sizeof *j->copy);
    if (!j->copy) { fg_free(j); return -1; }
    *j->copy=*c;
    j->copy->pcb=0; memset(&j->copy->rx,0,sizeof j->copy->rx);
    j->copy->shot_own=0; j->client=c;
    if (fgwork_post(&j->work,fg_execute,j)<0) { fg_free(j); return -1; }
    c->state=C_FGWAIT;
    return 0;
}
static int fg_message(int kind,const char *text,uint32_t n)
{
    struct remote_fg_job *j=fg_allocate(kind);
    if (!j) return -1;
    if (n>=sizeof j->text) n=sizeof j->text-1;
    memcpy(j->text,text,n); j->text[n]=0;
    if (fgwork_post(&j->work,fg_execute,j)<0) { fg_free(j); return -1; }
    return 0;
}
static void fg_detach(struct rconn *c)
{
    for (int i=0;i<REMOTE_FG_MAX;i++) if (fg_job[i] && fg_job[i]->client==c) {
        fg_job[i]->client=0;
        fgwork_cancel(&fg_job[i]->work);
    }
}
static void fg_execute(struct fgwork *w,void *arg)
{
    (void)w;
    struct remote_fg_job *j=arg;
    struct rconn *c=j->copy;
    assert_core(spin_fg_core,"remote foreground request");
    switch(j->kind) {
    case FG_KEY: h_key(c,0); break;
    case FG_PAD: h_key(c,1); break;
    case FG_MOUSE: h_mouse(c); break;
    case FG_POINTER: h_pointer(c); break;
    case FG_RELEASE: h_release(c); break;
    case FG_LAUNCH: h_launch(c); break;
    case FG_DEBUG_NAV: h_debug_navigate(c); break;
    case FG_OS_CONFIRM: h_os_confirm(c); break;
    case FG_SHOT: h_shot(c); break;
    case FG_ACCOUNT_START: case FG_ACCOUNT_FINISH: account_read_key(j->account_key); break;
    case FG_OS_PREPARE:
        sysboot_os_replaced(c->os_deploy==2 ? "next" : c->after_arg);
#if USE_BOOTIMG
        if (c->os_deploy!=2) sysboot_img_plain_deploy();
#endif
        break;
    case FG_INSTALL:
        if (games_install_inbox_async()==0) dbg_log("remote: installing from inbox");
        break;
    case FG_VIEW:
        if (j->epoch==__atomic_load_n(&input_epoch,__ATOMIC_ACQUIRE)) view_msg(j->text,(uint32_t)strlen(j->text));
        break;
    case FG_PAIR_NOTICE:
        dbg_pin(DBG_PAIR_SLOT,j->text);
        if (j->text[0]) dbg_alert();
        break;
    }
}
static void fg_reap(void)
{
    for (int i=0;i<REMOTE_FG_MAX;i++) {
        struct remote_fg_job *j=fg_job[i];
        if (!j) continue;
        struct rconn *c=j->client;
        if (fgwork_done(&j->work)) {
            if (c && !c->dead && c->state==C_FGWAIT) {
                if (j->kind==FG_ACCOUNT_START||j->kind==FG_ACCOUNT_FINISH) {
                    h_account_ready(c,j->kind==FG_ACCOUNT_FINISH,j->account_key);
                } else if (j->kind==FG_OS_PREPARE) {
                    int img=j->copy->os_deploy==2;
                    c->os_lost=sysdrive_write_lost(); c->os_generation=sysdrive_generation();
                    if (migration_busy()) { c->os_deploy=0; c->keepalive=0; c->got=c->clen; reply_err(c,503,"storage migration is active; OS uploads are paused"); }
                    else if (put_begin(c,j->copy->fpath)) { c->os_deploy=0; c->keepalive=0; c->got=c->clen; reply_err(c,500,"cannot create file"); }
                    else { c->os_deploy=img?2:1; c->state=C_BODY; }
                } else if (j->kind==FG_SHOT) {
                    c->olen=j->copy->olen; c->ooff=0;
                    memcpy(c->obuf,j->copy->obuf,c->olen);
                    c->shot_own=j->copy->shot_own; j->copy->shot_own=0;
                    c->shot=j->copy->shot;
                    c->shot_w=j->copy->shot_w; c->shot_h=j->copy->shot_h;
                    c->shot_pitch=j->copy->shot_pitch; c->shot_scale=j->copy->shot_scale;
                    c->shot_x=j->copy->shot_x; c->shot_y=j->copy->shot_y;
                    c->prod=j->copy->prod; c->prod_left=j->copy->prod_left;
                    c->state=C_SEND;
                } else {
                    c->olen=j->copy->olen; c->ooff=0;
                    memcpy(c->obuf,j->copy->obuf,c->olen);
                    c->prod=P_NONE; c->after=j->copy->after;
                    memcpy(c->after_arg,j->copy->after_arg,sizeof c->after_arg);
                    if (c->got<c->clen) c->body_kind=B_DISCARD;
                    c->state=C_SEND;
                }
            }
            fg_free(j);
        } else if ((uint32_t)(now_ms()-j->start)>=REMOTE_FG_TIMEOUT_MS) {
            fgwork_cancel(&j->work);
            j->client=0;
            if (c && !c->dead && c->state==C_FGWAIT) {
                // Reply immediately, including an OS body we never accepted;
                // do not wait to drain a multi-megabyte rejected upload first.
                c->os_deploy=0; c->keepalive=0; c->got=c->clen;
                c->body_kind=B_NONE;
                reply_err(c,503,"foreground busy");
            }
        }
    }
}

static int parse_head(struct rconn *c)
{
    char *s = c->head, *e = strstr(s, "\r\n");
    if (!e) return -1;
    *e = 0;
    char target[800];
    if (sscanf(s, "%7s %799s", c->method, target) != 2) return -1;
    char *q = strchr(target, '?');
    if (q) { *q++ = 0; snprintf(c->query, sizeof c->query, "%s", q); } else c->query[0] = 0;
    snprintf(c->path, sizeof c->path, "%s", target);
    if (c->xid) xf_end(c, PIN_XFER_GONE, 0);       // (an upload this connection never finished)
    c->clen = 0; c->got = 0; c->auth[0] = c->ws_key[0] = c->upgrade[0] = c->conn_hdr[0] = 0;
    c->keepalive = 1; c->after = A_NONE;
    for (char *l = e + 2; *l; ) {
        char *le = strstr(l, "\r\n");
        if (!le) break;
        *le = 0;
        char *colon = strchr(l, ':');
        if (colon) {
            *colon = 0;
            char *v = colon + 1;
            while (*v == ' ') v++;
            if (!strcasecmp(l, "Content-Length")) c->clen = parse_u64(v);
            else if (!strcasecmp(l, "Authorization") && !strncasecmp(v, "Bearer ", 7)) snprintf(c->auth, sizeof c->auth, "%s", v + 7);
            else if (!strcasecmp(l, "Sec-WebSocket-Key")) snprintf(c->ws_key, sizeof c->ws_key, "%s", v);
            else if (!strcasecmp(l, "Upgrade")) snprintf(c->upgrade, sizeof c->upgrade, "%s", v);
            else if (!strcasecmp(l, "Connection")) { snprintf(c->conn_hdr, sizeof c->conn_hdr, "%s", v); if (!strcasecmp(v, "close")) c->keepalive = 0; }
        }
        l = le + 2;
    }
    c->authed = c->auth[0] && tok_check(c->auth);
    return 0;
}

// ----------------------------------------------------- per-conn work ---
static void after_sent(struct rconn *c)
{
    if (c->after == A_REBOOT || c->after == A_TRYBOOT) {
        pending_action = c->after; action_at = now_ms() + 300;
    } else if (c->after == A_LAUNCH) {
        pending_action = A_LAUNCH; action_at = now_ms() + 50;
        memcpy(pending_arg, c->after_arg, sizeof pending_arg);
    }
    c->after = A_NONE;
}

// Fill obuf from the producer. Returns 1 if it added data.
static int produce(struct rconn *c)
{
    if (c->ooff == c->olen) c->olen = c->ooff = 0;
    int room = out_room(c);
    if (room < 1024 || !c->prod_left) return 0;
    uint32_t want = (uint32_t)(c->prod_left < (uint64_t)room ? c->prod_left : (uint64_t)room);
    uint32_t got = 0;
    switch (c->prod) {
    case P_PLOG:
        got = (uint32_t)klog_prev_read(&c->log_cur, (char *)c->obuf + c->olen, want);
        if (!got) { memset(c->obuf + c->olen, '\n', want); got = want; }
        break;
    case P_LOG:
        got = (uint32_t)klog_read(&c->log_cur, (char *)c->obuf + c->olen, want);
        if (!got) {                          // fell out of the ring: pad (length was promised)
            memset(c->obuf + c->olen, '\n', want); got = want;
        }
        break;
    case P_SHOT: {
        uint32_t s = c->shot_scale, ow = c->shot_w / s, oh = c->shot_h / s;
        uint8_t *o = c->obuf + c->olen;
        while (got + 3 <= want && c->shot_y < oh) {
            const uint32_t *px = (const uint32_t *)(c->shot + (size_t)c->shot_y * s * c->shot_pitch) + (size_t)c->shot_x * s;
            uint32_t v = *px;
            o[got++] = (uint8_t)(v >> 16); o[got++] = (uint8_t)(v >> 8); o[got++] = (uint8_t)v;
            if (++c->shot_x == ow) { c->shot_x = 0; c->shot_y++; }
        }
        break;
    }
    case P_BYTES:                            // agent H: page / JPEG from memory
        memcpy(c->obuf + c->olen, c->bytes, want);
        c->bytes += want;
        got = want;
        break;
    case P_FILE: {
        UINT n = 0;
        if (f_read(&c->f, c->obuf + c->olen, want, &n) != FR_OK || n == 0) { c->dead = 1; return 0; }
        got = n;
        break;
    }
    default: return 0;
    }
    c->olen += got;
    c->prod_left -= got;
    if (!c->prod_left) {
        if (c->prod == P_FILE && c->f_open) { f_close(&c->f); c->f_open = 0; }
        if (c->shot_own) { free(c->shot_own); c->shot_own = 0; }
        c->prod = P_NONE;
    }
    return got > 0;
}

// Push obuf into TCP. Returns 1 if all of obuf went out.
static int flush(struct rconn *c)
{
    if (!c->pcb) return 0;
    int wrote = 0;
    while (c->ooff < c->olen) {
        uint32_t room = tcp_sndbuf(c->pcb);
        if (room < 512 && room < c->olen - c->ooff) break;
        uint32_t n = c->olen - c->ooff;
        if (n > room) n = room;
        if (n > 0xFFFF) n = 0xFFFF;
        if (tcp_write(c->pcb, c->obuf + c->ooff, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) break;
        c->ooff += n;
        wrote = 1;
    }
    if (wrote) tcp_output(c->pcb);
    return c->ooff == c->olen;
}

static void ws_frame(struct rconn *c, int op, const void *p, uint32_t n)
{
    uint8_t h[4];
    int hl;
    h[0] = (uint8_t)(0x80 | op);
    if (n < 126) { h[1] = (uint8_t)n; hl = 2; }
    else { h[1] = 126; h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)n; hl = 4; }
    memcpy(c->obuf + c->olen, h, (size_t)hl);
    memcpy(c->obuf + c->olen + hl, p, n);
    c->olen += (uint32_t)hl + n;
}

// Client -> server frames: honour close and ping, drop the rest.
static void ws_input(struct rconn *c)
{
    for (;;) {
        uint32_t av = rx_avail(c);
        if (av < 2) return;
        uint8_t h[14];
        rxq_peek(&c->rx, h, av < 14 ? av : 14);
        int op = h[0] & 15, masked = h[1] & 0x80;
        uint64_t len = h[1] & 127;
        uint32_t hl = 2;
        if (len == 126) { if (av < 4) return; len = (uint64_t)h[2] << 8 | h[3]; hl = 4; }
        else if (len == 127) { c->state = C_CLOSE; return; }   // we never need big client frames
        if (masked) hl += 4;
        if (av < hl + len) return;
        uint8_t pl[128];
        rx_take(c, h, hl);
        uint32_t k = (uint32_t)(len < sizeof pl ? len : sizeof pl);
        rx_take(c, pl, k);
        if (len > k) rx_take(c, 0, (uint32_t)(len - k));
        if (masked) for (uint32_t i = 0; i < k; i++) pl[i] ^= h[hl - 4 + (i & 3)];
        if (op == 8) { if(c->audio_on){view_audio_close();c->audio_on=0;} c->state = C_CLOSE; return; }
        if (c->state == C_VIEW || c->state == C_VIEW_AUDIO) {                       // agent H
            if (op == 1) { view_text(c, pl, k); if (c->state != C_VIEW && c->state != C_VIEW_AUDIO) return; }
            continue;                                   // (no pong: it could land inside a JPEG frame)
        }
        if (op == 9 && out_room(c) > (int)k + 8) ws_frame(c, 10, pl, k);
    }
}

static void conn_step(struct rconn *c, uint64_t end)
{
    if (c->dead) { conn_close(c, 1); return; }
    if ((c->state==C_VIEW||c->state==C_VIEW_AUDIO)&&c->authed&&c->account_view_until&&
        (int32_t)(c->account_view_until-now_ms())<=0) { ws_close_code(c,4001); return; }
    switch (c->state) {
    case C_HEAD: {
        // read up to the blank line
        while (rx_avail(c) && c->hlen < HEAD_MAX - 1) {
            uint8_t ch;
            rx_take(c, &ch, 1);
            c->head[c->hlen++] = (char)ch;
            if (c->hlen >= 4 && !memcmp(c->head + c->hlen - 4, "\r\n\r\n", 4)) break;
        }
        c->head[c->hlen] = 0;
        if (c->hlen >= HEAD_MAX - 1) { reply_err(c, 400, "header too large"); c->keepalive = 0; return; }
        if (c->hlen < 4 || memcmp(c->head + c->hlen - 4, "\r\n\r\n", 4)) {
            if (c->rx_eof || (uint32_t)(now_ms() - c->t_last) > IDLE_MS) conn_close(c, 0);
            return;
        }
        c->hlen = 0;
        if (parse_head(c)) { c->keepalive = 0; reply_err(c, 400, "bad request"); return; }
        c->state = C_BODY;
        dispatch_head(c);
        if (c->state == C_FGWAIT) return;
        if (c->state == C_SEND) {                        // answered already
            if (!c->clen) return;
            if (c->body_kind != B_DISCARD) c->body_kind = B_DISCARD;   // refused upload: drop its body
        }
        /* fall through */
    }
    case C_BODY:
        // (agent E) an upload to the system key waits while 2 MB are queued
        // for it (TCP holds the rest): over half the queue, every write is
        // forced and every cache miss (the dashboard's too) waits behind one.
        while (c->got < c->clen && rx_avail(c) && read_cntpct() < end &&
               !(c->body_kind == B_FILE && c->fpath[0] == '1' && sysdrive_write_pending() > 4096)) {
            static uint8_t buf[16384];
            uint32_t want = (uint32_t)(c->clen - c->got < sizeof buf ? c->clen - c->got : sizeof buf);
            uint32_t n = rx_take(c, buf, want);
            if (!n) break;
            if (c->body_kind == B_JSON && c->jlen + n < JBODY_MAX) { memcpy(c->jbody + c->jlen, buf, n); c->jlen += n; }
            else if (c->body_kind == B_FILE && c->f_open) {
                UINT w = 0;
                sha256_update(&c->fsha, buf, n);
                if (f_write(&c->f, buf, n, &w) != FR_OK || w != n) {
                    xf_end(c, PIN_XFER_FAILED, "Could not write it (card full?)");
                    f_close(&c->f); c->f_open = 0; f_unlink(c->ftmp); c->ftmp[0] = 0;
                    c->keepalive = 0; c->body_kind = B_DISCARD; reply_err(c, 500, "write failed (card full?)");
                }
            }
            c->got += n;
        }
        if (c->xid) xfer_report("", c->xid, PIN_XFER_UPLOAD, PIN_XFER_RUNNING, 0, c->got, c->clen, 0, 0);
        if (c->got < c->clen) {
            if (c->rx_eof) conn_close(c, 0);
            return;
        }
        if (c->state == C_SEND) return;                  // error already queued, body drained
        c->jbody[c->jlen < JBODY_MAX ? c->jlen : JBODY_MAX - 1] = 0;
        if (c->on_body_done) c->on_body_done(c); else dispatch(c);
        return;
    case C_SEND:
        if (c->body_kind == B_DISCARD && c->got < c->clen) {   // drain a refused body
            uint32_t n = rx_take(c, 0, (uint32_t)(c->clen - c->got < 32768 ? c->clen - c->got : 32768));
            c->got += n;
            if (c->got < c->clen && !c->rx_eof) return;
        }
        while (read_cntpct() < end) {
            int all = flush(c);
            if (!all) break;
            if (c->prod == P_NONE) {
                after_sent(c);
                if (c->keepalive && !c->rx_eof) { c->state = C_HEAD; c->hlen = 0; c->olen = c->ooff = 0; }
                else c->state = C_CLOSE;
                return;
            }
            if (!produce(c)) break;
        }
        return;
    case C_OSFLUSH:
        if (c->rx_eof) conn_close(c, 0);
        return;                                    // os_flush_step runs even after the client disconnects
    case C_FGWAIT:
        if (c->rx_eof) conn_close(c, 0);
        return;                                    // fg_reap supplies the response or a bounded 503
    case C_WS:
        ws_input(c);
        if (c->state != C_WS) return;
        if (!flush(c)) return;
        c->olen = c->ooff = 0;
        if (klog_head() > c->log_cur && tcp_sndbuf(c->pcb) > 9000) {
            char t[8192];
            uint32_t n = (uint32_t)klog_read(&c->log_cur, t, sizeof t);
            if (n) { ws_frame(c, 1, t, n); flush(c); }
        }
        if (c->rx_eof) c->state = C_CLOSE;
        return;
    case C_VIEW_AUDIO: {
        ws_input(c);
        if(c->state!=C_VIEW_AUDIO)return;
        if(!c->authed) {
            flush(c);
            if((uint32_t)(now_ms()-c->t_open)>15000 || c->rx_eof)c->state=C_CLOSE;
            return;
        }
        view_audio_work(now_ms());
        if(view_audio_stalled()) {conn_close(c,1);return;} // abandon stale TCP audio; explicit Unmute retries
        int made=0;
        for(;;) {
            if(!flush(c))break;
            if(c->prod==P_BYTES) {if(!produce(c))break;continue;}
            if(c->audio_sending) {view_audio_sent();c->audio_sending=0;}
            c->olen=c->ooff=0;
            const uint8_t *p;uint32_t n;
            if(made || read_cntpct()>=end || !view_audio_frame(&p,&n,now_ms()))break;
            ws_bin_header(c,n);c->bytes=p;c->prod=P_BYTES;c->prod_left=n;
            c->audio_sending=1;made=1;
        }
        if(c->rx_eof) {if(c->audio_on){view_audio_close();c->audio_on=0;}c->state=C_CLOSE;}
        return;
    }
    case C_VIEW:                                     // agent H: the browser viewer
        ws_input(c);
        if (c->state != C_VIEW) return;
        if (!c->authed) {
            flush(c);
            if ((uint32_t)(now_ms() - c->t_open) > 15000 || c->rx_eof) c->state = C_CLOSE;
            return;
        }
        for (;;) {
            if (!flush(c)) break;
            if (c->prod == P_BYTES) { if (!produce(c)) break; continue; }
            if (c->view_sending) { view_sent(); c->view_sending = 0; }
            c->olen = c->ooff = 0;
            const uint8_t *p;
            uint32_t n;
            if (read_cntpct() >= end || !view_frame(&p, &n)) break;
            ws_bin_header(c, n);
            c->bytes = p; c->prod = P_BYTES; c->prod_left = n;
            c->view_sending = 1;
        }
        view_work();
        if (c->rx_eof) c->state = C_CLOSE;
        return;
    case C_CLOSE:
        if (c->pcb && c->ooff < c->olen && flush(c) == 0) return;
        conn_close(c, 0);
        return;
    }
}

int remote_busy(void)
{
    NET_GUARD;
    if (!enabled) return 0;
    for (int i = 0; i < RC_MAX; i++) {
        struct rconn *c = &conns[i];
        if (c->state == C_FREE) continue;
        if (c->rx.n || c->state == C_SEND || c->state == C_CLOSE) return 1;
        if (c->state == C_WS && klog_head() > c->log_cur) return 1;
        if (c->state == C_VIEW_AUDIO && (c->prod == P_BYTES || view_audio_busy())) return 1;
        if (c->state == C_VIEW && (c->prod == P_BYTES || view_busy())) return 1;   // agent H
    }
    return (!network_core() && inq_n > 0) || pending_action || os_flush.active;
}

static void run_action(int a,const char *arg)
{
    if (a == A_REBOOT || a == A_TRYBOOT) {
        { NET_GUARD;
          for (int i = 0; i < RC_MAX; i++) if (conns[i].state != C_FREE) conn_close(&conns[i], 0);
        }
        if (a == A_TRYBOOT) {
            dbg_log("remote: tryboot");
            sysboot_mark_remote_tryboot();   // (agent E) promoted only once the PC confirms it reaches the new kernel
#if USE_BOOTIMG
            {   // (agent E) a waiting tryboot.img needs boot_ramdisk=1 in tryboot.txt (older keys)
                char v[64];
                if (bootimg_tryboot_prepare(v, sizeof v) < 0) dbg_log("remote: tryboot.txt has no boot_ramdisk: the firmware tries os/next");
            }
#endif
            set_reboot_flags(1);
        }
        else dbg_log("remote: reboot");
        if (!reboot_no_save && safestop_request_stop) {
            // nobody at the console asked: it never asks, and a game that can't be saved puts the restart off
            safestop_request_stop(1 /* SAFESTOP_RESTART */, 4 | 8 /* SAFESTOP_F_UNATTENDED | SAFESTOP_F_TIMEOUT: put off a minute at most */);
            return;
        }
        pi_reboot();
    }
    if (a == A_LAUNCH) {
        dbg_log2("remote: launch ", arg);
        scrsave_wake_any("remote launch");           // agent F: parked or running, the screensaver ends first
        int r = games_launch(arg);
        if (r < 0) dbg_log2("remote: launch failed: ", games_last_error());
    }
}

// A JPEG/file connection can consume the shared slice. Service the single
// bounded audio packet first, without extending that slice or starving input.
static void service_connections(uint64_t end)
{
    unsigned serviced=0;
    for(int i=0;i<RC_MAX;i++) if(conns[i].state==C_VIEW_AUDIO) {
        serviced|=1u<<i;conn_step(&conns[i],end);
    }
    for(int i=0;i<RC_MAX;i++) {
        if((serviced&(1u<<i)) || conns[i].state==C_FREE)continue;
        conn_step(&conns[i],end);
    }
}

void remote_poll(uint64_t end)
{
    if (chore_fg_skip(CH_NET)) return;
    NET_GUARD;
    stir();
    static uint32_t gen;
    if (sys_gen() != gen) { gen = sys_gen(); cfg_loaded = 0; }     // drive (re)mounted
    if (!cfg_loaded && (uint32_t)(now_ms() - t_cfg_check) > 1000) {
        t_cfg_check = now_ms();
        int was = enabled;
        cfg_load();
        if (enabled && !was) listen_start();
        if (!enabled && was) listen_stop();
    }
    fg_reap();                                      // complete/detach work even if remote was disabled
    if (!enabled) return;
    os_flush_step();
    if (!network_core()) input_service();
    udpsink_poll();
    if (pair_code[0]) { char cd[7]; remote_pair_code(cd, 0); }
    service_connections(end);
    if (!network_core() && pending_action && (int32_t)(now_ms() - action_at) >= 0 &&
        !(pending_action==A_LAUNCH && in_game)) {
        int a=pending_action; pending_action=A_NONE;
        char arg[sizeof pending_arg]; memcpy(arg,pending_arg,sizeof arg);
        if (net_guard_held) { spin_unlock(L_NET); net_guard_held=0; }
        run_action(a,arg);
    }
}

void remote_foreground_poll(int idle)
{
    if (!(chore_moved & CH_NET) || !smp_on_fg_core()) return;
    // A file busy hook or foreground callback can reenter a pause point.
    // Never drain the SPSC consumer recursively or while holding a leaf lock.
    static int draining;
    if (draining || spin_held_by_me(L_NET) || spin_held_by_me(L_FS) || spin_held_by_me(L_USB)) return;
    draining=1;
    // No L_NET here: core 0 can be writing a file or serving another client.
    // In particular it never waits for this drain while holding that lock.
    in_game=!idle;
    if (__atomic_exchange_n(&force_release,0,__ATOMIC_ACQ_REL)) remote_view_release();
    smp_drain(&fg_calls,SMP_RING_SLOTS);
    input_service();
    char program[2048]; program_capture(program);
    // Lifecycle work only runs from the launch-safe idle loop. The claim is
    // try-only so a long cold upload operation cannot add input-frame latency.
    if (!spin_trylock(L_NET)) { draining=0; return; }
    memcpy(program_snapshot,program,sizeof program_snapshot);
    int a=pending_action;
    char arg[sizeof pending_arg];
    if (a && (int32_t)(now_ms()-action_at)>=0 && (a!=A_LAUNCH || idle)) {
        memcpy(arg,pending_arg,sizeof arg); pending_action=A_NONE;
    } else a=A_NONE;
    spin_unlock(L_NET);
    draining=0;
    if (a) run_action(a,arg);                        // never launch or reboot while holding L_NET
}

// ------------------------------------------------- dashboard (pin_shell) --
// pin_shell_remote*() in shell_host.c forward here (struct layouts from
// src/ui/pin_shell.h). Reading the info while on keeps a pairing code ready:
// the Settings page shows it (someone at the console can see it anyway).
void remote_shell_info(struct pin_remote_info *o)
{
    NET_GUARD;
    memset(o, 0, sizeof *o);
    o->enabled = enabled;
    o->listening = listener != 0;
    o->port = REMOTE_PORT;
    if (enabled) {
        char cd[7];
        uint32_t left = 0;
        if (!remote_pair_code(cd, &left)) { pair_new(); remote_pair_code(cd, &left); }
        memcpy(o->pairing_code, cd, 7);
        o->code_expires_s = (int)(left / 1000);
    }
    for (int i = 0; i < MAX_TOKENS; i++) o->n_paired += toks[i].used;
    struct net_status ns;
    net_status(&ns);
    if (ns.has_ip) net_ip_str(ns.ip, o->ip);
}

int remote_shell_pc(int idx, struct pin_remote_pc *o)
{
    NET_GUARD;
    for (int i = 0, k = 0; i < MAX_TOKENS; i++) {
        if (!toks[i].used || k++ != idx) continue;
        memset(o, 0, sizeof *o);
        snprintf(o->id, sizeof o->id, "%s", toks[i].id);
        snprintf(o->name, sizeof o->name, "%s", toks[i].name);
        int64_t t = clock_parse_iso8601(toks[i].created);
        o->paired = t > 0 ? t : 0;
        o->last_seen = toks[i].last_used;
        return 0;
    }
    return -1;
}

void remote_poll_ingame(uint64_t end)
{
    if (chore_fg_skip(CH_NET)) return;
    NET_GUARD;
    in_game = 1;
    remote_poll(end);
    in_game = 0;
}

#endif // USE_REMOTE

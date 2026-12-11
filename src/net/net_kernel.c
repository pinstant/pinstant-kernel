// net_kernel.c - network bring-up from the kernel main loop, the per-frame
// pump that gives downloads the frame's spare time, and an opt-in on-hardware
// self test (NET_DEMO=1): link, DHCP, mDNS, marketplace time, then the Quake
// package from the marketplace streamed through zstd + tar with every file's
// sha256 checked against its manifest. Results go to the debug overlay (F3).
// SPDX-License-Identifier: GPL-2.0-or-later


#include "net.h"
#include "nsock.h"
#include "ktls.h"
#include "../lib/http.h"
#include "../lib/clock.h"
#include "nettime.h"
#include "../lib/sha256.h"
#include "../lib/tar.h"
#include "../lib/json.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "../lib/zstd.h"
#include "../kernel/kernel.h"
#include "../kernel/dbg.h"
#include "../kernel/chore.h"
#include "net_abi.h"
#include "net_guard.h"
#if USE_REMOTE
#include "remote.h"
#endif

#include <stdio.h>
#include <string.h>

#ifndef NET_DEMO                      // opt-in self test (generates traffic)
#define NET_DEMO 0
#endif
#ifndef NET_DEMO_MARKET
#define NET_DEMO_MARKET "store.example.invalid:8095"
#endif
#ifndef NET_DEMO_MDNS                 // a host name on the local network to look up
#define NET_DEMO_MDNS "store.local"
#endif
#ifndef NET_DEMO_GAME
#define NET_DEMO_GAME "com.idsoftware.quake"
#endif
#ifndef NET_DEMO_REPEAT               // package downloads (more = steadier MB/s + fps)
#define NET_DEMO_REPEAT 6
#endif
#ifndef NET_DEMO_SYNC_MS              // run the self test during boot, up to this long
#define NET_DEMO_SYNC_MS 0
#endif

// Frame budget. The network gets a time slice per frame right before the
// present (net_kernel_idle). The slice adapts to the frame rate: while
// downloading, a frame that takes longer than one display period (plus
// NET_FRAME_SLACK_US of jitter) halves the slice and holds it for
// NET_SLICE_HOLD frames; after that each on-time frame grows it by
// NET_SLICE_STEP_US. So a 60 fps screen keeps (nearly) 60 fps and downloads
// take whatever time is really spare.
#ifndef NET_FRAME_US
#define NET_FRAME_US 16667
#endif
#ifndef NET_FRAME_SLACK_US
#define NET_FRAME_SLACK_US 600
#endif
#ifndef NET_SLICE_MIN_US
#define NET_SLICE_MIN_US 300
#endif
#ifndef NET_SLICE_MAX_US
#define NET_SLICE_MAX_US 12000
#endif
#ifndef NET_SLICE_STEP_US
#define NET_SLICE_STEP_US 25
#endif
#ifndef NET_SLICE_HOLD
#define NET_SLICE_HOLD 120
#endif
#define NET_CHUNK (8 * 1024)          // response bytes handled per http_poll in the slice

static int up;
static int http_running;
#if NET_DEMO
static int demo_pending(void);
static void demo_work(uint64_t end);
static uint32_t ring_free(void);
static uint32_t http_budget(void) { uint32_t f = ring_free(); return f < NET_CHUNK ? f : NET_CHUNK; }
#else
static int demo_pending(void) { return 0; }
static void demo_work(uint64_t end) { (void)end; }
static uint32_t http_budget(void) { return NET_CHUNK; }
#endif
static int http_poll_some(void)
{
    uint32_t b = http_budget();
    return b ? http_poll_budget(b) : http_running;   // ring full: leave the data in TCP
}              // requests in flight after the last http_poll
static int pumped;                    // net_kernel_idle ran in the last frame
static uint64_t t_frame;              // start of the current frame
static uint32_t slice_us = 2000;      // current network slice
static uint32_t frame_us = NET_FRAME_US;   // frame interval (average, informational)
static uint32_t slow_frames;          // download frames slower than normal
static uint32_t hold;                 // frames left before the slice may grow again
#ifndef REMOTE_FRAME_US               // remote service work at frame start, when idle
#define REMOTE_FRAME_US 400
#endif

void net_kernel_frame(void);

#if NET_DEMO
enum { D_LINK, D_DHCP, D_MDNS, D_TIME, D_GAME, D_PKG, D_IDLE };
static int st = D_LINK;
static uint32_t t_state;
static http_req req;
static char body[16384];
static size_t blen;
static int done, derr;
static int rh = -1;
static char pkg_url[200], pkg_sha[72];
static sha256_ctx sha;                // whole package (compressed)
static uint64_t t0_ticks, t_all;
static uint32_t frames_dl, frames_all, slow0;
static uint64_t bytes_all;
static int runs, runs_ok;
static ZSTD_DCtx *zd;
static tar_reader tr;
static uint8_t zout[1 << 17];
static uint64_t zraw;
static int tres;
static char line[112];

// manifest.json (the first tar member) and the per-file check
#define MF_MAX 64
static char mf[16384];
static size_t mf_len;
static int mf_state;                  // 0 none, 1 collecting, 2 parsed, -1 bad
static json_tok_t jt[1024];
static struct { char path[TAR_PATH_MAX]; char sha[65]; int64_t size; int seen, ok; } mfile[MF_MAX];
static int n_mfile;
static int cur = -2;                  // current tar member: -2 none, -1 manifest/unknown
static sha256_ctx fsha;
static uint64_t fgot;
static int files_ok, files_bad, files_unknown;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    __builtin_va_end(ap);
    net_log(line);
}

static void d_done(http_req *r, int err) { (void)r; done = 1; derr = err; }
static int d_keep(http_req *r, const void *d, size_t n)
{
    (void)r;
    size_t k = n;
    if (blen + k >= sizeof body) k = sizeof body - 1 - blen;
    memcpy(body + blen, d, k); blen += k; body[blen] = 0;
    return 0;
}

static void hex_of(sha256_ctx *c, char hex[65]) { uint8_t d[32]; sha256_final(c, d); sha256_hex(d, hex); }

static void mf_parse(void)
{
    int n = json_parse(mf, mf_len, jt, (int)(sizeof jt / sizeof jt[0]));
    int arr = n > 0 ? json_obj_get(mf, jt, n, 0, "files") : -1;
    if (arr < 0 || jt[arr].type != JSON_ARR) { mf_state = -1; return; }
    n_mfile = 0;
    for (int i = 0; i < jt[arr].size && n_mfile < MF_MAX; i++) {
        int o = json_arr_get(jt, n, arr, i);
        if (o < 0) break;
        if (json_get_str(mf, jt, n, o, "path", mfile[n_mfile].path, sizeof mfile[0].path) < 0 ||
            json_get_str(mf, jt, n, o, "sha256", mfile[n_mfile].sha, sizeof mfile[0].sha) < 0) continue;
        mfile[n_mfile].size = -1;
        json_get_int(mf, jt, n, o, "size", &mfile[n_mfile].size);
        mfile[n_mfile].seen = mfile[n_mfile].ok = 0;
        n_mfile++;
    }
    mf_state = 2;
}

static void member_end(void)
{
    if (cur == -1 && mf_state == 1) mf_parse();
    if (cur >= 0) {
        char hex[65];
        hex_of(&fsha, hex);
        mfile[cur].seen = 1;
        mfile[cur].ok = !strcmp(hex, mfile[cur].sha) && (mfile[cur].size < 0 || (uint64_t)mfile[cur].size == fgot);
        if (mfile[cur].ok) files_ok++;
        else { files_bad++; logf_("  BAD %s", mfile[cur].path); }
    }
    cur = -2;
}

static int t_entry(void *u, const char *path, uint64_t size, int type)
{
    (void)u; (void)size;
    member_end();
    if (type != TAR_FILE) return 0;
    if (!strcmp(path, "manifest.json")) { cur = -1; mf_state = 1; mf_len = 0; return 0; }
    cur = -1;
    if (mf_state != 2) { files_unknown++; return 0; }       // manifest must come first
    for (int i = 0; i < n_mfile; i++)
        if (!strcmp(mfile[i].path, path)) { cur = i; break; }
    if (cur < 0) { files_unknown++; logf_("  not in manifest: %.60s", path); return 0; }
    sha256_init(&fsha); fgot = 0;
    return 0;
}
static int t_data(void *u, const void *p, size_t n)
{
    (void)u;
    if (cur >= 0) { sha256_update(&fsha, p, n); fgot += n; }
    else if (cur == -1 && mf_state == 1) {
        if (mf_len + n > sizeof mf) { mf_state = -1; return 0; }
        memcpy(mf + mf_len, p, n); mf_len += n;
    }
    return 0;
}
static int t_end(void *u) { (void)u; member_end(); return 0; }

// Received package bytes go into a ring; decompressing, hashing and tar
// parsing run from net_kernel_idle in small time-checked steps (16 KB of
// output each), so no single step can blow the frame. The HTTP poll budget
// is capped by the ring's free space, so a full ring holds TCP back.
#define ZRING (1u << 20)
static uint8_t zring[ZRING];
static uint32_t zr_head, zr_tail;     // free-running: written, consumed
static int zerr;
static uint32_t ring_free(void) { return ZRING - (zr_head - zr_tail); }

static int d_zst(http_req *r, const void *d, size_t n)
{
    (void)r;
    if (n > ring_free()) { logf_("pkg: ring overflow"); return -1; }
    sha256_update(&sha, d, n);
    const uint8_t *p = d;
    while (n) {
        uint32_t at = zr_head % ZRING, k = ZRING - at;
        if (k > n) k = (uint32_t)n;
        memcpy(zring + at, p, k);
        zr_head += k; p += k; n -= k;
    }
    return 0;
}

static int demo_pending(void) { return st == D_PKG && zr_head != zr_tail && !zerr; }

static void demo_work(uint64_t end)
{
    while (demo_pending() && read_cntpct() < end) {
        uint32_t at = zr_tail % ZRING, k = zr_head - zr_tail;
        if (k > ZRING - at) k = ZRING - at;
        ZSTD_inBuffer in = { zring + at, k, 0 };
        ZSTD_outBuffer o = { zout, 16384, 0 };
        size_t e = ZSTD_decompressStream(zd, &o, &in);
        if (ZSTD_isError(e)) { logf_("zstd: %s", ZSTD_getErrorName(e)); zerr = 1; return; }
        zr_tail += (uint32_t)in.pos;
        zraw += o.pos;
        if (o.pos && tres == 0) { tres = tar_feed(&tr, zout, o.pos); if (tres < 0) zerr = 1; }
        if (!in.pos && !o.pos) break;
    }
}

static void start(const char *url, int (*on_data)(http_req *, const void *, size_t))
{
    static char u[240];
    snprintf(u, sizeof u, "%s", url);
    http_req_init(&req, "GET", u);
    req.on_data = on_data; req.on_done = d_done;
    blen = 0; body[0] = 0; done = 0; derr = 0;
    sha256_init(&sha);
    t0_ticks = read_cntpct();
    frames_dl = 0;
    int e = http_request(&req);
    if (e) { done = 1; derr = e; }
}

static void start_pkg(void)
{
    if (!zd) zd = ZSTD_createDCtx();
    ZSTD_DCtx_reset(zd, ZSTD_reset_session_only);
    ZSTD_DCtx_setParameter(zd, ZSTD_d_windowLogMax, 27);
    memset(&tr, 0, sizeof tr);
    tr.on_entry = t_entry; tr.on_data = t_data; tr.on_end = t_end;
    tar_init(&tr);
    tres = 0; zraw = 0; mf_state = 0; n_mfile = 0; cur = -2;
    zr_head = zr_tail = 0; zerr = 0;
    files_ok = files_bad = files_unknown = 0;
    start(pkg_url, d_zst);
}

static double secs(uint64_t ticks) { return (double)ticks / read_cntfrq(); }
static void next(int s) { st = s; t_state = net_now_ms(); }

static void demo_step(void)
{
    struct net_status ns;
    char a[16], b[16], c[16];
    uint32_t now = net_now_ms();
    switch (st) {
    case D_LINK:
        net_status(&ns);
        if (ns.link) next(D_DHCP);
        else if (now - t_state > 15000) { net_log("net: no link after 15 s"); next(D_IDLE); }
        break;
    case D_DHCP:
        net_status(&ns);
        if (ns.has_ip) {
            logf_("net: dhcp %s gw %s dns %s (%u ms)", net_ip_str(ns.ip, a), net_ip_str(ns.gw, b), net_ip_str(ns.dns[0], c), now - t_state);
            rh = nsock_resolve_start(NET_DEMO_MDNS);
            next(D_MDNS);
        } else if (now - t_state > 20000) { net_log("net: no DHCP lease after 20 s"); next(D_IDLE); }
        break;
    case D_MDNS: {
        uint32_t ip;
        int e = nsock_resolve_result(rh, &ip);
        if (e == 0) break;
        if (e > 0) logf_("mdns: " NET_DEMO_MDNS " = %s (%u ms)", net_ip_str(ip, a), now - t_state);
        else logf_("mdns: " NET_DEMO_MDNS " FAILED (%d)", e);
        start("http://" NET_DEMO_MARKET "/api/v1/time", d_keep);
        next(D_TIME);
        break;
    }
    case D_TIME:
        if (!done) break;
        if (derr) logf_("market time: error %d", derr);
        else {
            char iso[24] = "?";
            if (clock_now_utc() >= 0) clock_format_iso8601(clock_now_utc(), iso);
            logf_("market: %d %.60s", req.status, body);
            logf_("clock: %s (from Date: %.31s)", iso, req.date);
        }
        start("http://" NET_DEMO_MARKET "/api/v1/games/" NET_DEMO_GAME, d_keep);
        next(D_GAME);
        break;
    case D_GAME: {
        if (!done) break;
        int n = (derr || req.status != 200) ? -1 : json_parse(body, blen, jt, (int)(sizeof jt / sizeof jt[0]));
        int full = n > 0 ? json_obj_get(body, jt, n, 0, "full") : -1;
        char path[160];
        if (full < 0 || json_get_str(body, jt, n, full, "url", path, sizeof path) < 0 ||
            json_get_str(body, jt, n, full, "sha256", pkg_sha, sizeof pkg_sha) < 0) {
            logf_("game info: error %d status %d (%u B)", derr, req.status, (unsigned)blen);
            next(D_IDLE);
            break;
        }
        snprintf(pkg_url, sizeof pkg_url, "http://" NET_DEMO_MARKET "%s", path);
        logf_("pkg: %.80s", path);
        runs = runs_ok = 0; frames_all = 0; bytes_all = 0; t_all = read_cntpct();
        slow0 = slow_frames;
        start_pkg();
        next(D_PKG);
        break;
    }
    case D_PKG: {
        frames_dl++; frames_all++;
        if (!done || demo_pending()) break;
        double s = secs(read_cntpct() - t0_ticks);
        char hex[65];
        hex_of(&sha, hex);
        int ok = !derr && req.status == 200 && !strcmp(hex, pkg_sha) && tres == TAR_END &&
                 mf_state == 2 && files_ok == n_mfile && !files_bad && !files_unknown;
        runs++; runs_ok += ok; bytes_all += req.received;
        logf_("quake #%d: %llu B %.0f ms %.1f MB/s pkg sha %s, files %d/%d ok, tar %s",
              runs, (unsigned long long)req.received, s * 1000, req.received / s / 1e6,
              strcmp(hex, pkg_sha) ? "BAD" : "OK", files_ok, n_mfile, tres == TAR_END ? "end" : "INCOMPLETE");
        if (runs < NET_DEMO_REPEAT && !derr) { start_pkg(); break; }
        double sa = secs(read_cntpct() - t_all);
        logf_("quake x%d: %d ok, %.1f MB/s, %.1f fps while downloading", runs, runs_ok, bytes_all / sa / 1e6, frames_all / sa);
        logf_("  slow frames %u of %u, slice now %u us", slow_frames - slow0, frames_all, slice_us);
        net_status(&ns);
        logf_("net: rx %u tx %u err %u ringfull %u nopbuf %u", ns.rx_frames, ns.tx_frames, ns.rx_errors, ns.rx_ring_full, ns.rx_no_pbuf);
        next(D_IDLE);
        break;
    }
    }
}
#endif // NET_DEMO

void net_kernel_init(void)
{
    if (net_init() != 0) return;
    http_set_transport(ktls_transport());       // plain + verified TLS (ktls.c)
    up = 1;
#if USE_REMOTE
    remote_init();
#endif
#if NET_DEMO && NET_DEMO_SYNC_MS
    // Test builds: run the self test now, so its results stay in the boot log.
    uint64_t end = deadline_ms(NET_DEMO_SYNC_MS);
    while (!expired(end) && st != D_IDLE) {
        net_kernel_frame();
        net_poll();
        http_running = http_poll_some();
        demo_work(read_cntpct() + read_cntfrq() / 100);
#ifdef BOOT_WATCHDOG
        pi_watchdog_arm(15 << 16);
#endif
    }
#endif
}

void net_kernel_frame(void)
{
#if USE_REMOTE
    if (chore_fg_skip(CH_NET)) remote_foreground_poll(0);
#endif
    uint64_t now = read_cntpct();
#if NET_DEMO
    static uint64_t replay;           // test builds: keep the results on screen
    if (!replay) replay = deadline_ms(8000);
    if (expired(replay)) { net_log_replay(); replay = deadline_ms(8000); }
#endif
    if (t_frame) {
        uint32_t dt = (uint32_t)((now - t_frame) * 1000000 / read_cntfrq());
        if (dt < 100000) frame_us = (frame_us * 15 + dt) / 16;
        if (!pumped) {
        } else if (dt > NET_FRAME_US + NET_FRAME_SLACK_US) {
            slow_frames++;
            slice_us /= 2;
            if (slice_us < NET_SLICE_MIN_US) slice_us = NET_SLICE_MIN_US;
            hold = NET_SLICE_HOLD;
        } else if (hold) {
            hold--;
        } else if (slice_us < NET_SLICE_MAX_US) {
            slice_us += NET_SLICE_STEP_US;
        }
    }
    pumped = 0;
    t_frame = now;
    if (!up) return;
    net_poll();
    { NET_GUARD; http_running = http_poll_some(); }   // callbacks stay on the foreground
    if (!chore_fg_skip(CH_NET)) { NET_GUARD; nettime_poll(); }
#if USE_REMOTE
    if (!chore_fg_skip(CH_NET)) remote_poll(read_cntpct() + (uint64_t)read_cntfrq() * REMOTE_FRAME_US / 1000000);
#endif
#if NET_DEMO
    demo_step();
#endif
}

// Called right before the frame is presented: while transfers run, spend
// this frame's network slice moving packets and response data.
void net_kernel_idle(void)
{
#if USE_REMOTE
    int rb = up && !chore_fg_skip(CH_NET) && remote_busy();
#else
    int rb = 0;
#endif
    if (!up || (!http_running && !demo_pending() && !rb)) return;
    uint64_t end = read_cntpct() + (uint64_t)read_cntfrq() * slice_us / 1000000;
    pumped = 1;
    do {
        net_poll();
        { NET_GUARD;
          http_running = http_poll_some();
          demo_work(end);
        }
#if USE_REMOTE
        if (rb) { remote_poll(end); rb = remote_busy(); }
#endif
    } while ((http_running || demo_pending() || rb) && read_cntpct() < end);
}

// The NIC and lwIP timers have one pumping core. The lock serializes hot
// socket ABI calls and foreground HTTP client steps with this bounded pass.
// Never wait here for a foreground call; remote_poll retains pending replies.
void net_kernel_chore(void)
{
    if (!up) return;
    NET_GUARD;
    assert_core(0, "net_kernel_chore");
    net_poll();
    nettime_poll();
#if USE_REMOTE
    remote_poll(read_cntpct() + (uint64_t)read_cntfrq() * REMOTE_FRAME_US / 1000000);
#endif
    uint32_t flags = netabi_flags();
    static uint32_t last = ~0u;
    if (flags != last) {
        last = flags;
        chore_status_begin();
        struct chore_status *st = chore_status_w();
        st->net_flags = (int32_t)flags;
        st->net_changes++;
        chore_status_end();
    }
}


// view.c - the browser remote viewer (see view.h). (agent H)
// GPL-2.0-or-later.
//
// Picture: every HVS plane (hvs_planes: the game or dashboard, overlays,
// the pointer) is blended bottom to top straight into the stream size
// (nearest-neighbour downscale; only the source rows that are used are
// read, a span at a time with 16-byte loads into cached scratch). Then
// JPEG (jpegenc.c), 4:2:0. Frames are only made while a viewer is
// connected and has acknowledged the last ones (it draws, then acks), so
// a slow link or browser just lowers the rate.
//
// Cost: the work runs in the front program's spare time. view_present()
// is called at each present, before the flip (bgsched_present), with the
// time left to the next vblank: the program then only waits for the latch,
// so the viewer targets 2 ms before it (one capture/MCU row of slack).
// When nobody is flipping steadily (an idle dashboard), or no frame got
// out for a second (a game with no spare time), remote_poll's network
// slice encodes owned pixels while foreground ABI/idle callbacks capture,
// inside a token bucket: `share` percent, at most `slice` us in one go.
// With USE_SMP and core 3 up, JPEG encoding runs on core 3.
// RGB source sampling is foreground-only:
// no raw app/overlay pointer survives a bounded capture call.
//
// SMP: present (the program's core) and remote_poll (chores) may run at
// once on different cores. V.lock (try-only on the work paths) keeps one
// worker at a time; settings from the client are applied at the next
// frame start; credits are atomic; the buffers are never freed once made.
//
// Protocol (WebSocket, after "auth <token>" was accepted by remote.c):
//   server -> client: text "ok <screen w> <h> <stream w> <h>"; binary = one JPEG
//   client -> server text messages:
//     a                      drawn one frame (credit +1, max 3 in flight)
//     s <w> <q> <fps> <share> stream width (h follows 16:9), JPEG quality,
//                            frame-rate cap, CPU share percent
//     k <usage> <0|1>        HID key usage up/down (0xE0-0xE7: modifiers)
//     m <x> <y>              pointer to x, y (1920x1080 screen space)
//     r <dx> <dy>            relative mouse move (pointer lock)
//     b <0|1|2> <0|1>        mouse button left/right/middle up/down
//     w <n>                  wheel
//     p <bits> <lx> <ly> <rx> <ry> <lt> <rt>   pad state: bits = W3C
//                            "standard" gamepad button indices; axes
//                            -32768..32767 (triggers 0..32767)
//     x                      release everything
#include "view.h"
#include "jpegenc.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef HOST
#include "view_host.h"                  // test/view: stubs for the kernel side
#else
#include "../kernel/kernel.h"
#include "../kernel/hvs.h"
#include "../kernel/dbg.h"
#include "../kernel/vinput.h"
#include "../kernel/gamepad.h"
#include "../kernel/pointer.h"
#include "../kernel/smp.h"
#include "../kernel/spin.h"
#endif

#define SCR_W 1920                      // overlay / plane coordinates (hvs.h)
#define SCR_H 1080
#define MAX_W 1280
#define MAX_H 720
#define JPG_CAP (1024 * 1024)

enum { S_IDLE, S_COMPOSE, S_ENCODE, S_READY };

static volatile int view_pad_reset;
static uint64_t cur_c, cur_e;
static struct {
    int on;
    int w, h, q, fps, share, slice_us;  // settings (w, h, q: of the frame being made)
    int nw, nh, nq;                     // asked for: applied at the next frame start
    int credit;                         // atomic
    int lock;                           // one worker at a time (atomic)
    int stage, y, rgb_valid;
    uint64_t t_rgb;
    uint32_t *frame;
    uint8_t *jpg[2];                    // [cur]: being made; the other: being sent
    int cur;
    const uint8_t *send_p;
    uint32_t send_n;
    int sending;
    struct jpe e;
    uint64_t t_frame, t_bucket, t_spare, t_done;   // t_spare: last present with spare time
    int64_t bucket;                     // ticks we may spend
    // stats (per log period)
    uint64_t t_log, c_ticks, e_ticks, c_max, e_max;
    uint32_t frames, bytes;
    // pad state

    // core 3
    volatile int job_state;             // 0 none, 1 running, 2 done, 3 failed
    // stats: frames made in spare time / by the fallback bucket
    uint32_t n_spare, n_bucket, n_jobs, n_contended;
} V;

static int lock_try(void) { return !__atomic_exchange_n(&V.lock, 1, __ATOMIC_ACQUIRE); }
static void lock_drop(void) { __atomic_store_n(&V.lock, 0, __ATOMIC_RELEASE); }
static void lock_wait(void) { while (!lock_try()) { } }

static int is_on(void) { return __atomic_load_n(&V.on, __ATOMIC_ACQUIRE); }
static int foreground(void)
{
#ifdef HOST
    return view_host_foreground;
#else
    return !spin_live || smp_core_id() == 1;
#endif
}
static uint64_t tps(void) { return read_cntfrq(); }

// ---- capture ---------------------------------------------------------------------
// No cache maintenance: app frames are CPU-written cached RAM (coherent) or
// GPU memory mapped non-cacheable, so a plain load sees what the HVS shows.
// Copy n pixels with 16-byte loads (the source may be non-cacheable memory,
// where every load is a bus round trip).
typedef uint32_t v4u __attribute__((vector_size(16), aligned(4)));
static void copy_px(uint32_t *d, const uint32_t *s, int n)
{
    int i = 0;
    while (i < n && ((uintptr_t)(s + i) & 15)) { d[i] = s[i]; i++; }
    for (; i + 4 <= n; i += 4) *(v4u *)(d + i) = *(const v4u *)(s + i);
    for (; i < n; i++) d[i] = s[i];
}

static int plane_ok(const struct hvs_plane *q)
{
    return q->buf && q->dw && q->dh && q->sw && q->sh &&
        q->sw <= 4096 && q->sh <= 4096 && q->sw * 4 <= q->pitch;   // 32-bit pixels only
}

// Output row oy of the stream: every plane blended, nearest neighbour.
static void compose_row(uint32_t *dst, int oy, const struct hvs_plane *pl, int np)
{
    static uint32_t span[4096 + 8];
    int W = V.w, H = V.h;
    int sy = (int)((int64_t)oy * SCR_H / H) + (SCR_H / H) / 2;      // the screen row sampled
    memset(dst, 0, (size_t)W * 4);
    for (int k = 0; k < np; k++) {
        const struct hvs_plane *q = &pl[k];
        if (!plane_ok(q) || sy < q->y || sy >= q->y + (int)q->dh) continue;
        int srow = (int)((int64_t)(sy - q->y) * q->sh / q->dh);
        // output columns this plane covers
        int ox0 = (int)(((int64_t)(q->x < 0 ? 0 : q->x) * W + SCR_W - 1) / SCR_W);
        int ox1 = (int)(((int64_t)(q->x + (int)q->dw > SCR_W ? SCR_W : q->x + (int)q->dw) * W + SCR_W - 1) / SCR_W);
        if (ox1 > W) ox1 = W;
        if (ox0 >= ox1) continue;
        // source columns: px(ox) = (sx(ox) - x) * sw / dw, sx(ox) = ox * SCR_W / W, in 16.16
        int64_t f0 = ((((int64_t)ox0 * SCR_W / W) - q->x) * (int64_t)q->sw << 16) / q->dw;
        int64_t fs = ((int64_t)SCR_W * q->sw << 16) / ((int64_t)W * q->dw);
        int px0 = (int)(f0 >> 16), px1 = (int)((f0 + fs * (ox1 - ox0 - 1)) >> 16) + 1;
        if (px0 < 0) px0 = 0;
        if (px1 > (int)q->sw) px1 = (int)q->sw;
        if (px1 <= px0 || px1 - px0 > (int)(sizeof span / 4)) continue;
        const uint32_t *src = (const uint32_t *)((const uint8_t *)q->buf + (size_t)srow * q->pitch);
        copy_px(span, src + px0, px1 - px0);
        uint32_t a = q->alpha12 > 0xFFF ? 0xFFF : q->alpha12;
        int argb = q->argb;
        int64_t f = f0 - ((int64_t)px0 << 16);
        int lim = px1 - px0 - 1;
        for (int ox = ox0; ox < ox1; ox++, f += fs) {
            int i = (int)(f >> 16);
            if (i > lim) i = lim;
            uint32_t s = span[i];
            if (argb) {
                uint32_t pa = (s >> 24) * a / 0xFFF;
                if (pa == 255) { dst[ox] = s & 0xFFFFFF; continue; }
                if (!pa) continue;
                uint32_t d = dst[ox], r = 0;
                for (int sh = 0; sh < 24; sh += 8)
                    r |= ((((s >> sh) & 0xFF) * pa + ((d >> sh) & 0xFF) * (255 - pa)) / 255) << sh;
                dst[ox] = r;
            } else if (a == 0xFFF) {
                dst[ox] = s & 0xFFFFFF;
            } else {
                uint32_t d = dst[ox], r = 0;
                for (int sh = 0; sh < 24; sh += 8)
                    r |= ((((s >> sh) & 0xFF) * a + ((d >> sh) & 0xFF) * (0xFFF - a)) / 0xFFF) << sh;
                dst[ox] = r;
            }
        }
    }
}

// ---- buffers -------------------------------------------------------------------
// Made at the first viewer and kept (another core may still be finishing a
// frame into them when the viewer goes).
static int bufs_alloc(void)
{
    if (!V.frame) V.frame = malloc((size_t)MAX_W * MAX_H * 4);
    if (!V.jpg[0]) V.jpg[0] = malloc(JPG_CAP);
    if (!V.jpg[1]) V.jpg[1] = malloc(JPG_CAP);
    return V.frame && V.jpg[0] && V.jpg[1] ? 0 : -1;
}

// ---- session ---------------------------------------------------------------------
static void set_size(int w)
{
    if (w < 320) w = 320;
    if (w > MAX_W) w = MAX_W;
    w &= ~15;
    V.nw = w;
    V.nh = (w * 9 / 16) & ~1;
}

int view_open(void)
{
    if (is_on()) return -1;
    if (__atomic_load_n(&V.job_state, __ATOMIC_ACQUIRE) == 1) return -1;   // core 3 still on the last session's frame
    if (bufs_alloc()) return -1;
    lock_wait();
    __atomic_store_n(&V.job_state, 0, __ATOMIC_RELEASE);
    set_size(960);
    V.w = V.nw; V.h = V.nh;
    V.q = V.nq = 60; V.fps = 30; V.share = 25; V.slice_us = 2000;
    __atomic_store_n(&V.credit, 2, __ATOMIC_RELEASE);
    __atomic_store_n(&V.stage, S_IDLE, __ATOMIC_RELEASE);
    V.sending = 0;
    __atomic_store_n(&view_pad_reset,1,__ATOMIC_RELEASE);
    V.t_frame = V.t_bucket = V.t_log = V.t_done = read_cntpct();
    V.t_spare = 0;
    V.bucket = 0;
    cur_c = cur_e = 0;
    V.rgb_valid = 0;
    V.frames = V.bytes = V.n_spare = V.n_bucket = V.n_jobs = V.n_contended = 0; V.c_ticks = V.e_ticks = V.c_max = V.e_max = 0;
    __atomic_store_n(&V.on, 1, __ATOMIC_RELEASE);
    lock_drop();
    dbg_log("view: viewer connected");
    return 0;
}

void view_close(void)
{
    if (!is_on()) return;
    lock_wait();
    __atomic_store_n(&V.on, 0, __ATOMIC_RELEASE);
    /* A job only touches private buffers; don't mutate its encoder/stage.
     * Reopen waits for its release-store completion before reusing them. */
    if (__atomic_load_n(&V.job_state, __ATOMIC_ACQUIRE) != 1)
        __atomic_store_n(&V.stage, S_IDLE, __ATOMIC_RELEASE);
    lock_drop();
    remote_view_release();
    dbg_log("view: viewer gone");
}

int view_hello(char *out, int cap)
{
    lock_wait();
    int n = snprintf(out, (size_t)cap, "ok %d %d %d %d", SCR_W, SCR_H, V.nw, V.nh);
    lock_drop();
    return n;
}

// ---- input -------------------------------------------------------------------------
static const int8_t std_to_pad[17] = {
    PAD_A, PAD_B, PAD_X, PAD_Y, PAD_LB, PAD_RB, PAD_LT, PAD_RT, PAD_BACK, PAD_START,
    PAD_LS, PAD_RS, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_GUIDE };

static uint32_t view_pad_bits;
static int view_pad_ax[6], view_pad_on;
void view_input_reset(void) { view_pad_on=0; view_pad_bits=0; memset(view_pad_ax,0,sizeof view_pad_ax); }

static void pad_state(uint32_t bits, const int ax[6])
{
    uint32_t b = 0;
    for (int i = 0; i < 17; i++) if (bits & (1u << i)) b |= 1u << std_to_pad[i];
    if (!view_pad_on || b != view_pad_bits) vinput_remote_pad(0, b, (1u << PAD_NBUTTONS) - 1, -1, 0);
    for (int i = 0; i < 6; i++)
        if (!view_pad_on || ax[i] != view_pad_ax[i]) vinput_remote_pad(0, 0, 0, i, ax[i]);
    view_pad_bits = b;
    memcpy(view_pad_ax, ax, sizeof view_pad_ax);
    view_pad_on = 1;
}

static int clampi(long v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : (int)v; }

void view_msg(const char *m, uint32_t n)
{
    char b[128];
    if (!is_on() || !n) return;
    if (strchr("kmrbwpx",m[0]) && __atomic_exchange_n(&view_pad_reset,0,__ATOMIC_ACQ_REL)) view_input_reset();
    if (n >= sizeof b) n = sizeof b - 1;
    memcpy(b, m, n);
    b[n] = 0;
    long a[8] = { 0 };
    int na = 0;
    char *p = b + 1;
    while (na < 8) {
        while (*p == ' ') p++;
        if (!*p) break;
        char *e;
        a[na] = strtol(p, &e, 0);
        if (e == p) break;
        na++;
        p = e;
    }
    switch (b[0]) {
    case 'a': {
        int c = __atomic_load_n(&V.credit, __ATOMIC_RELAXED);
        while (c < 3 && !__atomic_compare_exchange_n(&V.credit, &c, c + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) { }
        break;
    }
    case 's':
        lock_wait();
        if (na >= 1) set_size((int)a[0]);
        if (na >= 2) V.nq = clampi(a[1], 10, 95);
        if (na >= 3) V.fps = clampi(a[2], 1, 60);
        if (na >= 4) V.share = clampi(a[3], 5, 60);
        lock_drop();
        break;
    case 'k': {
        if (na < 2) break;
        int u = clampi(a[0], 0, 255), down = a[1] != 0;
        if (u >= 0xE0 && u <= 0xE7) remote_view_key(0, 1 << (u - 0xE0), down);
        else if (u >= 4) remote_view_key(u, 0, down);
        break;
    }
    case 'm': {
        if (na < 2) break;
        struct pin_pointer_state st;
        if (pointer_abi_get(&st)) break;
        int dx = clampi(a[0] - st.x, -4000, 4000), dy = clampi(a[1] - st.y, -4000, 4000);
        if (dx || dy) vinput_remote_mouse(VEV_MOUSE_MOVE, 0, dx, dy);
        break;
    }
    case 'r':
        if (na >= 2) vinput_remote_mouse(VEV_MOUSE_MOVE, 0, clampi(a[0], -4000, 4000), clampi(a[1], -4000, 4000));
        break;
    case 'b':
        if (na >= 2 && a[0] >= 0 && a[0] <= 2) vinput_remote_mouse(VEV_MOUSE_BUTTON, (int)a[0], a[1] != 0, 0);
        break;
    case 'w':
        if (na >= 1 && a[0]) vinput_remote_mouse(VEV_MOUSE_WHEEL, 0, clampi(a[0], -100, 100), 0);
        break;
    case 'p': {
        if (na < 7) break;
        int ax[6];
        for (int i = 0; i < 6; i++) ax[i] = clampi(a[1 + i], i >= 4 ? 0 : -32768, 32767);
        pad_state((uint32_t)a[0], ax);
        break;
    }
    case 'x':
        remote_view_release();
        view_pad_on = 0;
        break;
    }
}

// ---- frames ------------------------------------------------------------------------
static void stats_log(void)
{
    uint64_t now = read_cntpct();
    if (now - V.t_log < 10 * tps()) return;
    if (V.frames) {
        char l[160];
        uint64_t t = tps() / 1000000 ? tps() / 1000000 : 1;   // ticks per us
        snprintf(l, sizeof l, "view: %ux%u q%d %u fr/10s (spare %u, bucket %u), kB %u, cmp %u/%u us, enc %u/%u us",
                 V.w, V.h, V.q, V.frames, V.n_spare, V.n_bucket, V.bytes / V.frames / 1024,
                 (unsigned)(V.c_ticks / t / V.frames), (unsigned)(V.c_max / t),
                 (unsigned)(V.e_ticks / t / V.frames), (unsigned)(V.e_max / t));
        dbg_log(l);
        snprintf(l, sizeof l, "view: JPEG jobs %u, core3 busy %u (safe sliced fallback)", V.n_jobs, V.n_contended);
        dbg_log(l);
    }
    V.t_log = now;
    V.frames = V.bytes = V.n_spare = V.n_bucket = V.n_jobs = V.n_contended = 0;
    V.c_ticks = V.e_ticks = V.c_max = V.e_max = 0;
}

static void frame_start(void)
{
    V.w = V.nw; V.h = V.nh; V.q = V.nq;                 // the client's settings, between frames only
    V.y = 0;
    V.rgb_valid = 0;
    __atomic_store_n(&V.stage, S_COMPOSE, __ATOMIC_RELEASE);
    V.t_frame = read_cntpct();
}

// Encoder input is exclusively viewer-owned V.frame, immutable until the
// job finishes. Sources are sampled only within one foreground call below.
static int encode_offload(void);
static int encode_step(uint64_t end)
{
    uint64_t t0 = read_cntpct();
    int r = 0;
    while (is_on() && (r = jpe_rows(&V.e, 1)) == 0 && read_cntpct() < end) { }
    cur_e += read_cntpct() - t0;
    if (!is_on() || r < 0) return -1;
    return r > 0;
}
static int frame_step(uint64_t end, int capture)
{
    if (V.stage == S_COMPOSE) {
        if (!capture || !foreground()) return 0;
        /* Metadata and source memory belong to the foreground. Never keep
         * these descriptors across a yield/BO free or hand them to core3.
         * A sliced capture may sample successive display frames; it is not
         * an atomic scanout snapshot. Every individual read stays in lifetime. */
        struct hvs_plane pl[16];
        int np = hvs_planes(pl, 16);
        if (np < 0) np = 0;
        if (np > 16) np = 16;
        uint64_t t0 = read_cntpct();
        while (V.y < V.h) {
            compose_row(V.frame + (size_t)V.y * V.w, V.y, pl, np);
            V.y++;
            if (read_cntpct() >= end) break;
        }
        cur_c += read_cntpct() - t0;
        if (V.y < V.h) return 0;
        V.rgb_valid = 1;
        V.t_rgb = read_cntpct();
        if (jpe_begin(&V.e, V.frame, V.w, V.h, V.w, V.q, V.jpg[V.cur], JPG_CAP)) return -1;
        __atomic_store_n(&V.stage, S_ENCODE, __ATOMIC_RELEASE);
        if (encode_offload() || read_cntpct() >= end) return 0;
    }
    return V.stage == S_ENCODE ? encode_step(end) : 0;
}

static void frame_done(void)
{
    V.send_p = V.jpg[V.cur];
    V.send_n = V.e.len;
    V.cur ^= 1;
    V.frames++;
    V.bytes += V.e.len;
    V.c_ticks += cur_c; V.e_ticks += cur_e;
    if (cur_c > V.c_max) V.c_max = cur_c;
    if (cur_e > V.e_max) V.e_max = cur_e;
    cur_c = cur_e = 0;
    V.t_done = read_cntpct();
    __atomic_store_n(&V.stage, S_READY, __ATOMIC_RELEASE);
}

// Core3 reads no HVS/app/overlay memory, only the owned immutable frame.
static void job(void)
{
    uint64_t far = read_cntpct() + tps();
    int r;
    do r = encode_step(far); while (!r && is_on());
    __atomic_store_n(&V.job_state, r > 0 ? 2 : 3, __ATOMIC_RELEASE);
}
static int core3_up(void)
{
#ifdef HOST
    return view_host_core3;
#else
    return __atomic_load_n(&smp_cpu[3].alive, __ATOMIC_ACQUIRE) != 0;
#endif
}
static int encode_offload(void)
{
    if (!core3_up()) return 0;
    __atomic_store_n(&V.job_state, 1, __ATOMIC_RELEASE);
    if (!smp_run_on(3, job)) { V.n_jobs++; return 1; }
    __atomic_store_n(&V.job_state, 0, __ATOMIC_RELEASE);
    V.n_contended++;
    return 0; // app worker owns core3: retain bounded local/network encode
}
// Under V.lock. Only the foreground can start a capture; a network caller
// may collect/offload/slice JPEG encoding but cannot inspect plane pointers.
static int frame_due(uint64_t now, int capture)
{
    int js = __atomic_load_n(&V.job_state, __ATOMIC_ACQUIRE);
    if (js == 1) return 0;
    if (js) {
        __atomic_store_n(&V.job_state, 0, __ATOMIC_RELEASE);
        if (js == 2 && is_on()) frame_done();
        else { cur_c = cur_e = 0; __atomic_store_n(&V.stage, S_IDLE, __ATOMIC_RELEASE); }
    }
    if (V.stage == S_READY) return 0;
    if (V.stage == S_IDLE) {
        if (!capture || !foreground() || __atomic_load_n(&V.credit, __ATOMIC_ACQUIRE) <= 0) return 0;
        if (now - V.t_frame < tps() / (uint64_t)V.fps) return 0;
        frame_start();
        __atomic_fetch_sub(&V.credit, 1, __ATOMIC_ACQ_REL);
    } else if (V.stage == S_ENCODE && encode_offload()) return 0;
    return capture || V.stage == S_ENCODE;
}

#define SPARE_MARGIN_US 2000            // stop this long before the vblank (the flip, a row of slack)
#define SPARE_STALE_MS  100             // no present with spare time for this long: the bucket takes over
#define STARVE_MS       1000            // no frame for this long: the bucket helps out (games with no spare time)

void view_present(uint32_t headroom_us)
{
    if (!is_on() || !headroom_us || !foreground()) return;                 // 0: not flipping steadily
    uint64_t now = read_cntpct();
    if (!lock_try()) return;
    V.t_spare = now; // a steady front: the bucket stays off
    if (headroom_us <= SPARE_MARGIN_US) { lock_drop(); return; }
    if (is_on() && frame_due(now, 1)) {
        uint64_t end = now + (uint64_t)(headroom_us - SPARE_MARGIN_US) * tps() / 1000000;
        int done = frame_step(end, 1);
        if (done > 0) { frame_done(); V.n_spare++; }
        else if (done < 0) { cur_c = cur_e = 0; __atomic_store_n(&V.stage, S_IDLE, __ATOMIC_RELEASE); }
    }
    lock_drop();
}

// The fallback, from remote_poll: should the token bucket run now?
static int bucket_on(uint64_t now)
{
    uint64_t ms = tps() / 1000;
    return !V.t_spare || now - V.t_spare > SPARE_STALE_MS * ms || now - V.t_done > STARVE_MS * ms;
}

static int work(int capture)
{
    if (!is_on() || (capture && !foreground())) return 0;
    if (!lock_try()) return 0;
    if (!is_on()) { lock_drop(); return 0; }
    stats_log();
    uint64_t now = read_cntpct();
    int r = 0;
    if (!frame_due(now, capture)) {
        r = __atomic_load_n(&V.job_state, __ATOMIC_ACQUIRE) == 2;   // (host: core 3 already done)
        goto out;
    }
    if (!bucket_on(now)) { V.t_bucket = now; V.bucket = 0; goto out; }   // spare time does it
    // the token bucket: `share` % of wall time, at most `slice_us` at once
    uint64_t dt = now - V.t_bucket;
    V.t_bucket = now;
    int64_t cap = (int64_t)tps() * V.slice_us / 1000000;
    V.bucket += (int64_t)(dt * (uint64_t)V.share / 100);
    if (V.bucket > cap) V.bucket = cap;
    r = 1;
    if (V.bucket < cap / 8) goto out;                   // not enough saved up yet
    uint64_t end = now + (uint64_t)V.bucket;
    int done = frame_step(end, capture);
    V.bucket -= (int64_t)(read_cntpct() - now);
    if (done > 0) { frame_done(); V.n_bucket++; }
    else if (done < 0) { cur_c = cur_e = 0; __atomic_store_n(&V.stage, S_IDLE, __ATOMIC_RELEASE); }
    r = V.stage == S_ENCODE || (capture && V.stage == S_COMPOSE);
out:
    lock_drop();
    return r;
}

int view_work(void) { return work(0); }
void view_foreground(void) { (void)work(1); }

int view_frame(const uint8_t **p, uint32_t *n)
{
    if (!is_on() || V.sending || __atomic_load_n(&V.stage, __ATOMIC_ACQUIRE) != S_READY) return 0;
    if (!lock_try()) return 0;
    int ok = V.stage == S_READY;
    if (ok) {
        *p = V.send_p; *n = V.send_n;
        V.sending = 1;
        __atomic_store_n(&V.stage, S_IDLE, __ATOMIC_RELEASE);
    }
    lock_drop();
    return ok;
}

void view_sent(void) { V.sending = 0; }

// remote_busy: keep the network slice going? Only for the fallback bucket;
// in spare time the present hook does the work.
int view_busy(void)
{
    if (!is_on() || !lock_try()) return 0;
    int js = __atomic_load_n(&V.job_state, __ATOMIC_ACQUIRE);
    int r = js == 2 || js == 3 || (js != 1 && (V.stage == S_READY ||
        (V.stage == S_ENCODE && bucket_on(read_cntpct()))));
    lock_drop();
    return r;
}

// Safe diagnostic fallback: copy the most recent complete private RGB frame.
// Never reads HVS/app memory; unavailable during partial replacement capture.
// Kept across close, invalidated on reopen/new capture. Caller owns the copy.
int view_snapshot_copy(uint8_t **out, unsigned *w, unsigned *h, uint32_t *age_ms)
{
    if (!out || !w || !h || !age_ms || !lock_try()) return -1;
    int r = -1;
    if (V.rgb_valid && V.frame && V.stage != S_COMPOSE) {
        size_t bytes = (size_t)V.w * V.h * 4;
        uint8_t *copy = malloc(bytes);
        if (copy) {
            memcpy(copy, V.frame, bytes);
            *out = copy; *w = (unsigned)V.w; *h = (unsigned)V.h;
            uint64_t age = (read_cntpct() - V.t_rgb) * 1000 / tps();
            *age_ms = age > 0xffffffffu ? 0xffffffffu : (uint32_t)age;
            r = 0;
        }
    }
    lock_drop();
    return r;
}

// ---- the page ----------------------------------------------------------------------
#include "view_page.h"                  // generated from view.html (tools/embed.py)
const char *view_page(uint32_t *len) { *len = (uint32_t)sizeof view_html - 1; return view_html; }

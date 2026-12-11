#include "appthreads.h"
// watch.c - the app watcher. See watch.h. GPL-2.0-or-later (this project). Agent A.
//
// Cost when nothing is wrong: one counter store per heartbeat, and a 10 Hz
// interrupt that saves the registers (bgsched.c's entry), compares two
// numbers and returns (a few microseconds a second; measured: see the
// "watch:" line logged when a program ends).
#include "watch.h"
#include "chore.h"

// ======================================================= pure part ======

void watch_cfg_default(struct watch_cfg *c)
{
    c->limit_ms[WATCH_GAME]  = 5000;     // games and full-screen apps
    c->limit_ms[WATCH_MODAL] = 5000;
    c->limit_ms[WATCH_MICRO] = 1500;     // a microapp over the mini-dash: much shorter
    c->limit_ms[WATCH_SAVER] = 5000;     // as apps (still closed without asking)
    c->limit_ms[WATCH_SHELL] = 10000;    // the dashboard: relaunched without asking (loader_shell_session)
    c->kernel_extra_ms = 5000;           // inside an ABI call: drivers may be slow (still < the 15 s hardware watchdog)
    c->loading_cap_ms = 30000;
    c->wait_ms = 10000;
    c->ask_timeout_ms = 30000;
    c->start_grace_ms = 10000;           // every kind: start-up before the first frame
}

int watch_verdict(const struct watch_cfg *c, const struct watch_st *s)
{
    if (!c || !s || s->kind < 0 || s->kind >= WATCH_KINDS) return WV_OK;
    if (s->quit_deadline_ms && s->now_ms > s->quit_deadline_ms) return WV_CLOSE;   // ignored QUIT_REQUEST
    uint32_t lim = c->limit_ms[s->kind];
    if (!lim) return WV_OK;
    if (!s->started && lim < c->start_grace_ms) lim = c->start_grace_ms;
    if (s->in_kernel) lim += c->kernel_extra_ms;
    if (s->now_ms <= s->beat_ms || s->now_ms - s->beat_ms <= lim) return WV_OK;
    if (s->loading_until_ms && s->now_ms < s->loading_until_ms) return WV_OK;
    if (s->wait_until_ms && s->now_ms < s->wait_until_ms) return WV_OK;
    return s->kind == WATCH_MICRO || s->kind == WATCH_SAVER || s->kind == WATCH_SHELL ? WV_CLOSE : WV_ASK;
}

uint64_t watch_loading_until(const struct watch_cfg *c, uint64_t now_ms, uint32_t ms)
{
    if (!ms) return 0;
    return now_ms + (ms > c->loading_cap_ms ? c->loading_cap_ms : ms);
}

// Rounded corners as per-pixel alpha (non-premultiplied ARGB, as toast.c):
// outside the radius alpha 0, a 1 px anti-aliased edge, inside 255. The
// colour bytes are kept.
void watch_round_corners(uint32_t *px, int w, int h, int stride, int r)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t a = 255;
            int cx = x < r ? r : x >= w - r ? w - r - 1 : x, cy = y < r ? r : y >= h - r ? h - r - 1 : y;
            if (cx != x && cy != y) {
                int dx = x - cx, dy = y - cy, d2 = dx * dx + dy * dy;
                if (d2 >= (r + 1) * (r + 1)) a = 0;
                else if (d2 > (r - 1) * (r - 1)) {
                    int d16 = 0;                         // integer sqrt * 16
                    while ((d16 + 1) * (d16 + 1) <= d2 * 256) d16++;
                    int cov = (r * 16 + 8 - d16) * 255 / 16;
                    a = cov < 0 ? 0 : cov > 255 ? 255 : (uint32_t)cov;
                }
            }
            uint32_t *p = &px[y * stride + x];
            *p = (*p & 0xFFFFFF) | a << 24;
        }
}

// ======================================================= kernel part ====
#ifndef WATCH_HOST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"
#include "loader_int.h"
#include "storage_int.h"
#include "storage.h"
#include "sysdrive.h"
#include "scrsave.h"
#include "games.h"
#include "klog.h"
#include "kbd.h"
#include "hvs.h"
#include "fb.h"
#include "dbg.h"
#include "sysui_draw.h"
#if USE_AUDIO
#include "audio.h"
#endif

#define GICD          0xFF841000UL
#define GICD_CTLR     (GICD + 0x000)
#define GICD_ISENABLER0 (GICD + 0x100)
#define GICD_IPRIORITYR (GICD + 0x400)
#define GICC          0xFF842000UL
#define GICC_CTLR     (GICC + 0x000)
#define GICC_PMR      (GICC + 0x004)
#define TICK_MS       100                // 10 Hz
#define MAX_DEPTH     4                  // shell > modal app / screensaver > ...

volatile uint64_t watch_beat_ticks;
void ctx_switch(struct ctx *save, const struct ctx *load);

static inline void w32(unsigned long a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline uint32_t r32(unsigned long a) { return *(volatile uint32_t *)a; }
static inline void irq_on(void)  { __asm__ volatile("msr daifclr, #2" ::: "memory"); }
static inline void irq_off(void) { __asm__ volatile("msr daifset, #2" ::: "memory"); }
// The IRQ mask is shared (agent H's audio refill keeps IRQs on in the kernel):
// put back what was there instead of switching IRQs off.
static inline uint64_t daif_get(void) { uint64_t d; __asm__ volatile("mrs %0, daif" : "=r"(d)); return d; }
static inline void daif_set(uint64_t d) { __asm__ volatile("msr daif, %0" :: "r"(d) : "memory"); }
static void timer_arm_us(uint32_t us)
{
    uint64_t t = (uint64_t)us * read_cntfrq() / 1000000;
    if (!t) t = 1;
    __asm__ volatile("msr cntp_tval_el0, %0; msr cntp_ctl_el0, %1; isb" :: "r"(t), "r"(1ULL) : "memory");
}
static void timer_off(void) { __asm__ volatile("msr cntp_ctl_el0, %0; isb" :: "r"(2ULL) : "memory"); }   // disabled, masked
static uint64_t t2ms(uint64_t t) { return t * 1000 / read_cntfrq(); }
static uint64_t now_ms(void) { return t2ms(read_cntpct()); }

struct watched {
    struct prog *p;
    uint64_t loading_until, wait_until;
    uint64_t ticks, cyc_sum, cyc_max;
    uint64_t daif;                       // the IRQ mask before watch_enter
    int started;                         // reached a pause point
};
static struct {
    int init, ok;
    volatile int irq_seen;
    struct watch_cfg cfg;
    struct watched st[MAX_DEPTH];
    int depth;
    // the hang being handled
    struct ctx resume;
    int verdict, in_kernel;
    uint64_t pc, lr, sp, silent_ms, hung_at_ms;
} W;

static struct watched *top(void) { return W.depth ? &W.st[W.depth - 1] : 0; }

static int kind_of(const struct prog *p)
{
    switch (p->slot) {
    case SLOT_GAME:  return WATCH_GAME;
    case SLOT_SHELL: return WATCH_SHELL;
    case SLOT_MICRO: return WATCH_MICRO;
    case SLOT_SAVER: return scrsave_running() ? WATCH_SAVER : WATCH_MODAL;
    default:         return -1;          // background microapps: bgsched.c's 2 ms budget
    }
}
static const char *kind_name(int k)
{
    static const char *n[] = { "game", "modal app", "microapp", "screensaver", "shell" };
    return k >= 0 && k < WATCH_KINDS ? n[k] : "program";
}

static void init(void)
{
    if (W.init) return;
    W.init = 1;
    watch_cfg_default(&W.cfg);
    // GIC: bgsched_init set up the distributor / CPU interface; add our PPI
    w32(GICD_CTLR, r32(GICD_CTLR) | 1);
    *(volatile uint8_t *)(GICD_IPRIORITYR + WATCH_PPI) = 0xA0;
    w32(GICD_ISENABLER0, 1u << WATCH_PPI);
    if ((r32(GICC_PMR) & 0xFF) < 0xB0) w32(GICC_PMR, 0xF0);
    w32(GICC_CTLR, r32(GICC_CTLR) | 1);
    // self-test: a 100 us timer must interrupt us within 5 ms
    W.irq_seen = 0;
    timer_arm_us(100);
    uint64_t end = read_cntpct() + read_cntfrq() / 200;
    uint64_t daif = daif_get();
    irq_on();
    while (!W.irq_seen && read_cntpct() < end) { }
    daif_set(daif);
    timer_off();
    W.ok = W.irq_seen;
    st_log("watch: timer interrupt %s; app watcher %s", W.ok ? "works" : "did NOT arrive", W.ok ? "on" : "off");
}

void watch_enter(struct prog *p)
{
    init();
    if (!W.ok || W.depth >= MAX_DEPTH) return;
    struct watched *w = &W.st[W.depth++];
    memset(w, 0, sizeof *w);
    w->p = p;
    w->daif = daif_get();                                // put back at watch_leave
    watch_beat();
    timer_arm_us(TICK_MS * 1000);
    irq_on();
}

void watch_leave(struct prog *p)
{
    irq_off();                                           // no tick while the stack changes
    struct watched *w = top();
    if (!w || w->p != p) return;
    uint64_t daif = w->daif;
    if (w->ticks && p->state != PROG_PARKED)          // agent D: a screensaver parking every second isn't logged each time
        st_log("watch: %s: %llu ticks, avg %llu ns, max %llu ns", p->id, (unsigned long long)w->ticks,
               (unsigned long long)(w->cyc_sum * 1000000000ULL / read_cntfrq() / w->ticks),
               (unsigned long long)(w->cyc_max * 1000000000ULL / read_cntfrq()));
    W.depth--;
    if (W.depth) { watch_beat(); timer_arm_us(TICK_MS * 1000); }   // the outer program (IRQs on at its next pause point)
    else timer_off();
    daif_set(daif);                                      // IRQs as they were before watch_enter
}

void watch_pause_point(struct prog *p)
{
    watch_beat();
    struct watched *w = top();
    if (w && w->p == p) { w->started = 1; irq_on(); }
}

uint32_t watch_loading(struct prog *p, uint32_t ms)
{
    struct watched *w = top();
    if (!w || w->p != p) return 0;
    watch_beat();
    w->loading_until = watch_loading_until(&W.cfg, now_ms(), ms);
    return w->loading_until ? (uint32_t)(w->loading_until - now_ms()) : 0;
}

struct ctx *watch_resume_ctx(void) { return &W.resume; }

#ifdef WATCH_SELFTEST
void watch_selftest_log(const char *msg, size_t len)
{
    static const char k[] = "watch-test: spin in kernel";
    if (len >= sizeof k - 1 && !memcmp(msg, k, sizeof k - 1)) {
        st_log("watch: self-test: spinning inside sys_log");
        for (;;) __asm__ volatile("" ::: "memory");
    }
}
#endif

// ---- the tick -------------------------------------------------------------
// Two halves, so SMP (docs/smp-design.md, decision 6) keeps this API: the
// check runs wherever the watching happens (today: this core's timer tick;
// with SMP: core 0, which then sends SGI 1 to the game's core), the preempt
// runs on the program's own core from its interrupt (today the same tick).
int watch_check(uint64_t now_ticks, uint64_t pc)
{
    struct watched *w = top();
    if (!w) return WV_OK;
    struct prog *p = w->p;
    if (cur != p || p->state != PROG_RUNNING) return WV_OK;   // a background tick, mid-exit / mid-suspend
    struct watch_st s;
    s.kind = kind_of(p);
    s.in_kernel = !(pc >= p->base && pc < p->base + p->size);
    s.started = w->started;
    s.now_ms = t2ms(now_ticks);
    s.beat_ms = t2ms(watch_beat_ticks);
    s.loading_until_ms = w->loading_until;
    s.wait_until_ms = w->wait_until;
    s.quit_deadline_ms = p->quit_deadline ? p->quit_deadline - st_ms() + s.now_ms : 0;   // st_ms() -> this base
    int v = watch_verdict(&W.cfg, &s);
    if (v != WV_OK) {
        W.verdict = v;
        W.in_kernel = s.in_kernel;
        W.silent_ms = s.now_ms - s.beat_ms;
        W.hung_at_ms = s.now_ms;
    }
    return v;
}

// Frame (bgsched.c): x0..x30 = frame[0..30], elr = frame[31], spsr = frame[32];
// 800 bytes on the interrupted stack.
void watch_preempt(uint64_t *frame)
{
    struct watched *w = top();
    if (!w) return;
    struct prog *p = w->p;
    W.pc = frame[31];
    W.lr = frame[30];
    W.sp = (uint64_t)(uintptr_t)frame + 800;
    timer_off();
    p->state = PROG_HUNG;
    ctx_switch(&W.resume, p->ret);                       // to loader_run_prog; back here on Wait
    irq_off();                                           // no nested IRQ may clobber ELR/SPSR before the eret
    timer_arm_us(TICK_MS * 1000);                        // then eret: it carries on where it was
}

void watch_irq(uint64_t *frame)
{
    uint64_t t0 = read_cntpct();
    W.irq_seen = 1;
    struct watched *w = top();
    if (!w || !W.ok) { timer_off(); return; }
    timer_arm_us(TICK_MS * 1000);
    w->ticks++;
    if (watch_check(t0, frame[31]) != WV_OK) { watch_preempt(frame); return; }
    uint64_t dt = read_cntpct() - t0;
    w->cyc_sum += dt;
    if (dt > w->cyc_max) w->cyc_max = dt;
}

// ---- the question -----------------------------------------------------------
#define DW 600
#define DH 220
#define DLG_SLOT 3                       // the mini-dash's HVS slot (sysui.c SYSUI_SLOT)
static uint32_t *dlg_px;          // DW x DH, from the heap at the first dialog (528 KB of BSS otherwise)

static void title_of(const struct prog *p, char *out, size_t n)
{
    const char *key = p->egame_id[0] ? p->egame_id : p->id;
    static game_info_t info;
    int i = games_find(key);
    if (i >= 0 && games_internal(i, &info, 0, 0, 0) == 0 && info.title[0]) { snprintf(out, n, "%s", info.title); return; }
    const char *dot = strrchr(key, '.');
    snprintf(out, n, "%s", dot && dot[1] ? dot + 1 : key);
}

static void dlg_draw(const char *title, int sel, int secs_left)
{
    struct surf s = { dlg_px, DW, DH, DW };
    char line[128];
    sysui_fonts_init();
    su_fill(&s, 0, 0, DW, DH, SU_CARBON);              // the corners are cut by alpha below
    snprintf(line, sizeof line, "%s stopped responding", title);
    su_text(&s, &sysui_f_title, 32, 26, line, SU_WHITE, DW - 32);
    snprintf(line, sizeof line, "Wait for it, or close it (closing in %d s).", secs_left);
    su_text(&s, &sysui_f_small, 32, 70, line, SU_MIST, DW - 32);
    static const char *lbl[2] = { "Wait", "Close" };
    for (int i = 0; i < 2; i++) {
        int x = 32 + i * 180, y = 140, bw = 160, bh = 48;
        su_rrect(&s, x, y, bw, bh, 24, i == sel ? SU_RASP_CORE : SU_SLATE);
        int tw = su_text_w(&sysui_f_body, lbl[i]);
        su_text(&s, &sysui_f_body, x + (bw - tw) / 2, y + 12, lbl[i], SU_WHITE, x + bw);
    }
    watch_round_corners(dlg_px, DW, DH, DW, 24);       // outside the corners: transparent
    dcache_clean_range(dlg_px, DW * DH * 4);
    hvs_set_overlay_argb(DLG_SLOT, 1);                 // per-pixel alpha, as the toasts
    hvs_set_overlay(DLG_SLOT, dlg_px, DW, DH, DW * 4, (int)(width - DW) / 2, (int)(height - DH) / 2);
    hvs_refresh();
}

void net_kernel_frame(void);                         // src/net/net_kernel.c (agent B)

// 1 = Wait, 0 = Close (chosen, or no answer)
static int ask(const struct prog *p)
{
    char title[64];
    title_of(p, title, sizeof title);
    if (!dlg_px) {
        static void *raw;
        if (!raw) raw = malloc(DW * DH * 4 + 64);
        if (!raw) { st_log("watch: no memory for the dialog: closing"); return 0; }
        dlg_px = (uint32_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
    }
    unsigned prev = 0, k = 0;
    kbd_poll(&prev);                                 // keys held now don't count: a new press is needed
    int sel = 0, shown = -1, choice = -1;
    uint64_t start = now_ms(), end = start + W.cfg.ask_timeout_ms;
    while (choice < 0) {
        chore_fg_beat();                            // recovery UI is alive even though the program stopped
#ifdef BOOT_WATCHDOG
        uint64_t beat = watch_beat_ticks;
        pi_watchdog_arm(15 << 16);                   // the board's watchdog, not a heartbeat of the program
        watch_beat_ticks = beat;
#endif
        uint64_t t = now_ms();
        if (t >= end) { choice = 0; break; }
        // The network keeps running (pinctl keys and logs reach the dialog),
        // unless the program was stopped inside a kernel call: that call may
        // be the network's own, so nothing of it is re-entered.
        if (!W.in_kernel) net_kernel_frame();
        kbd_poll(&k);
        unsigned edge = k & ~prev;
        prev = k;
        if (edge & (K_LEFT | K_RIGHT)) sel ^= 1;
        if (edge & K_ESC) choice = 1;                // B / Esc: Wait
        if (edge & (K_USE | K_FIRE)) choice = sel == 0;
        int left = (int)((end - t + 999) / 1000);
        int key = sel * 1000 + left;
        if (key != shown) { dlg_draw(title, sel, left); shown = key; }
        else { uint64_t u = read_cntpct() + read_cntfrq() / 200; while (read_cntpct() < u) { } }   // ~5 ms
    }
    hvs_set_overlay(DLG_SLOT, 0, 0, 0, 0, 0, 0);
    hvs_set_overlay_argb(DLG_SLOT, 0);                 // the slot is the mini-dash's: leave it as found
    hvs_refresh();
    return choice;
}

// ---- crash report -------------------------------------------------------------
static void report(const struct prog *p, int kind, const char *outcome)
{
    static char buf[12 * 1024];
    const char *dir = sysdrive_mounted() ? SYS_DRV "/system/logs" : "/pinstant/logs";
    if (!sysdrive_mounted() && !storage_mounted()) return;
    st_mkdir_p(dir);
    const char *key = p->egame_id[0] ? p->egame_id : p->id;
    uint32_t ver = 0;
    int gi = games_find(key);
    if (gi >= 0) { game_info_t g; if (games_internal(gi, &g, 0, 0, 0) == 0) ver = (uint32_t)g.version; }
    uint64_t up = now_ms();
    char where[48];
    if (W.in_kernel) snprintf(where, sizeof where, "in the kernel");
    else snprintf(where, sizeof where, "in the app, +0x%llx", (unsigned long long)(W.pc - p->base));
    int n = snprintf(buf, sizeof buf,
        "# app stopped responding\n"
        "app: %s\nran: %s\nversion: %u\nkind: %s\n"
        "uptime_ms: %llu\nunix: %lld\n"
        "silent_ms: %llu\nlimit_ms: %u\n"
        "pc: 0x%llx (%s)\nlr: 0x%llx\nsp: 0x%llx\n"
        "outcome: %s\n"
        "--- last log lines ---\n",
        key, p->id, (unsigned)ver, kind_name(kind),
        (unsigned long long)up, (long long)st_wall_time(),
        (unsigned long long)W.silent_ms, (unsigned)W.cfg.limit_ms[kind < 0 ? 0 : kind] + (W.in_kernel ? W.cfg.kernel_extra_ms : 0),
        (unsigned long long)W.pc, where,
        (unsigned long long)W.lr, (unsigned long long)W.sp, outcome);
    if (n < 0) return;
    uint64_t cur_ = klog_head() > 8192 ? klog_head() - 8192 : 0;
    n += (int)klog_read(&cur_, buf + n, sizeof buf - (size_t)n - 1);
    char path[96];
    FIL f;
    UINT bw;
    snprintf(path, sizeof path, "%s/app-hang.log", dir);
    if (f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) { f_write(&f, buf, (UINT)n, &bw); f_close(&f); }
    // one line per hang, for history (capped at 64 KB: then started over)
    snprintf(path, sizeof path, "%s/app-hangs.log", dir);
    if (f_open(&f, path, FA_OPEN_APPEND | FA_WRITE) == FR_OK) {
        if (f_size(&f) > 64 * 1024) { f_lseek(&f, 0); f_truncate(&f); }
        char l[256];
        int m = snprintf(l, sizeof l, "%lld %s v%u %s pc=0x%llx %s silent=%llums %s\n", (long long)st_wall_time(), key,
                         (unsigned)ver, kind_name(kind), (unsigned long long)W.pc, W.in_kernel ? "kernel" : "app",
                         (unsigned long long)W.silent_ms, outcome);
        f_write(&f, l, (UINT)m, &bw);
        f_close(&f);
    }
}

int watch_handle_hung(struct prog *p)
{
    appthreads_pause(p);
    struct watched *w = top();
    int kind = kind_of(p);
    st_log("watch: %s stopped responding: no heartbeat for %llu ms, pc 0x%llx in %s", p->id,
           (unsigned long long)W.silent_ms, (unsigned long long)W.pc, W.in_kernel ? "the kernel" : "the app");
    const char *outcome;
    if (W.verdict == WV_CLOSE) {
        outcome = p->quit_deadline ? "force-closed (ignored the quit request)"
                : kind == WATCH_SHELL ? "closed without asking; the dashboard is started again" : "closed without asking";
    } else {
#if USE_AUDIO
        audio_mute(1);
#endif
        int wait = ask(p);
#if USE_AUDIO
        audio_mute(0);
#endif
        if (wait && w && w->p == p) {
            w->wait_until = now_ms() + W.cfg.wait_ms;
            st_log("watch: %s: the player chose Wait (%u s)", p->id, W.cfg.wait_ms / 1000);
            appthreads_resume(p);
            return 1;
        }
        outcome = wait ? "closed" : "closed by the player (or no answer)";
    }
    report(p, kind, outcome);
    st_log("watch: %s %s, %llu ms after its last heartbeat", p->id, outcome,
           (unsigned long long)(now_ms() - (W.hung_at_ms - W.silent_ms)));
    return 0;
}
#endif /* WATCH_HOST */

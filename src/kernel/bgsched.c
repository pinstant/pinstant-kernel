// bgsched.c - background ticks for microapps. See bgsched.h and
// docs/modal-apps.md ("Background ticks"). GPL-2.0-or-later.
//
// How a tick is bounded without the app's help:
//   - Only app code is ever preempted. The tick runs with IRQs unmasked and
//     the EL2 physical timer (CNTHP, PPI 26 via the GIC-400) armed for its
//     budget. The interrupt saves the whole register file (x0-x30, q0-q31,
//     FPCR/FPSR, ELR/SPSR) on the tick's stack. If ELR is inside the app's
//     slot, the handler switches straight back to the scheduler: the slice
//     is over, the tick is parked mid-instruction, and the next slice
//     resumes it exactly there (its heap is never left half-updated, unlike
//     an abort). If ELR is in kernel code (an ABI call such as a net send),
//     the kernel is not re-entrant, so the timer is re-armed for 50 us and
//     the app is preempted as soon as the call returns into its own code.
//   - Outside ticks IRQs stay masked, exactly as before this file existed.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "bgsched.h"
#include "watch.h"                  // agent A: the app watcher's tick (CNTP, PPI 30) shares this IRQ entry
#include "media.h"
#if USE_V3D
#include "v3d.h"
#endif

// ======================================================= pure part ======

void bg_cfg_default(struct bg_cfg *c)
{
    c->period_frames = 10;
    c->tick_us = 2000;
    c->margin_us = 1500;
    c->spare_pct = 50;
    c->spare_min_us = 500;
    c->spare_cap_us = 4000;
    c->force_after = 10;
    c->force_guard_us = 300;
    c->force_late_ok = 0;
    c->park_overruns = 5;
    c->frame_us = 16667;
}

uint32_t bg_headroom_us(const struct bg_cfg *c, uint64_t now, uint64_t last_latch)
{
    if (!last_latch || now < last_latch || !c->frame_us) return 0;
    uint64_t since = now - last_latch;
    if (since > 8ULL * c->frame_us) return 0;          // stale: nobody is flipping, don't guess
    uint64_t next = last_latch + (since / c->frame_us + 1) * c->frame_us;
    return (uint32_t)(next - now);
}

uint32_t bg_plan(const struct bg_cfg *c, struct bg_acct *a, uint32_t headroom, int *kind)
{
    *kind = BG_NONE;
    a->since++;
    if (a->parked) return 0;
    uint32_t usable = headroom > c->margin_us ? (headroom - c->margin_us) * c->spare_pct / 100 : 0;
    if (a->since >= c->period_frames) {                  // a base tick is due
        if (usable >= c->tick_us) { *kind = BG_BASE; return c->tick_us; }
        if (++a->waited > c->force_after) {
            // overdue: the base budget out of the raw headroom (no 50 % share),
            // still never past the vblank unless that is explicitly allowed
            if (headroom >= c->tick_us + c->force_guard_us || c->force_late_ok) { *kind = BG_FORCED; return c->tick_us; }
            a->starved++;
        }
        return 0;
    }
    if (a->wants_more && usable >= c->spare_min_us) {
        *kind = BG_SPARE;
        return usable < c->spare_cap_us ? usable : c->spare_cap_us;
    }
    return 0;
}

int bg_account(const struct bg_cfg *c, struct bg_acct *a, int kind, uint32_t used, int preempted, int more)
{
    a->slices++;
    a->cpu_us += used;
    if (used > a->max_us) a->max_us = used;
    a->wants_more = more || preempted;
    if (kind == BG_SPARE) { a->spare_slices++; a->spare_us += used; }
    else {
        a->since = 0;
        a->waited = 0;
        a->ticks++;
        if (kind == BG_FORCED) a->forced++;
    }
    // Running out of a spare slice is normal (it was asked to use what it
    // could); running out of the base budget is an overrun.
    if (preempted && kind != BG_SPARE) {
        a->overruns++;
        if (++a->overrun_run >= c->park_overruns && !a->parked) { a->parked = 1; return 1; }
    } else if (kind != BG_SPARE) a->overrun_run = 0;
    return 0;
}

int bg_next(const int *usable, int n, int last)
{
    for (int k = 1; k <= n; k++) {
        int i = ((last < 0 ? -1 : last) + k) % n;
        if (i < 0) i += n;
        if (usable[i]) return i;
    }
    return -1;
}

// ===================================================== kernel part ======
#ifndef BGSCHED_HOST
#include <stdlib.h>
#include "pin_abi.h"
#include "loader.h"
#include "loader_int.h"
#include "kernel.h"
#include "storage.h"
#include "storage_int.h"
#include "games.h"
#include "hvs.h"
#include "sysui.h"
#include "guest.h"
#include "toast.h"
#include "vinput.h"
#include "pointer.h"
#include "smp.h"
#if USE_AUDIO
#include "audio.h"
#include "hdmi_audio.h"
#endif

#ifndef USE_BGSCHED
#define USE_BGSCHED 1
#endif
#define BG_N          2                 // resident background instances (SLOT_BG0, SLOT_BG1)
#define TICK_STACK    (128 * 1024)
#define DEFER_US      50                // in kernel code: look again this soon
#define INIT_MAX_US   2000000           // CPU time to reach micro_background(), else parked
#define LOAD_EVERY_US 2000000           // the dashboard loads at most one per 2 s
#ifndef PIN_LAUNCH_BACKGROUND
#define PIN_LAUNCH_BACKGROUND 9         // proposal (docs/modal-apps-abi.patch)
#endif

// GIC-400 (low-peripheral mode) and the EL2 physical timer
#define GICD          0xFF841000UL
#define GICC          0xFF842000UL
#define GICD_CTLR     (GICD + 0x000)
#define GICD_ISENABLER0 (GICD + 0x100)
#define GICD_ICENABLER(n) (GICD + 0x180 + 4 * (n))
#define GICD_IPRIORITYR (GICD + 0x400)
#define GICD_ISENABLER(n) (GICD + 0x100 + 4 * (n))
#define GICD_ITARGETSR  (GICD + 0x800)
#define GICC_CTLR     (GICC + 0x000)
#define GICC_PMR      (GICC + 0x004)
#define GICC_IAR      (GICC + 0x00C)
#define GICC_EOIR     (GICC + 0x010)
#define PPI_HYP_TIMER 26
#define PPI_AUDIO_TIMER 27              // agent H: EL1 virtual timer (CNTV) = audio refill (audio.c); 30 is A's watcher

static inline void w32(unsigned long a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline uint32_t r32(unsigned long a) { return *(volatile uint32_t *)a; }
static inline void irq_on(void)  { __asm__ volatile("msr daifclr, #2" ::: "memory"); }
static inline void irq_off(void) { __asm__ volatile("msr daifset, #2" ::: "memory"); }
static void timer_arm_us(uint32_t us)
{
    uint64_t t = (uint64_t)us * read_cntfrq() / 1000000;
    if (!t) t = 1;
    __asm__ volatile("msr cnthp_tval_el2, %0; msr cnthp_ctl_el2, %1; isb" :: "r"(t), "r"(1ULL) : "memory");
}
static void timer_off(void) { __asm__ volatile("msr cnthp_ctl_el2, %0; isb" :: "r"(2ULL) : "memory"); }   // disabled, masked
static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }

void ctx_switch(struct ctx *save, const struct ctx *load);
extern struct prog progs[];

enum { PH_EMPTY = 0, PH_INIT, PH_READY, PH_DEAD };
struct bgapp {
    int phase;
    struct prog *p;
    int (*tick)(uint32_t budget_us);
    struct ctx resume;                  // a preempted / yielded slice continues here
    int resume_live;
    struct ctx parked_main;             // the init context after micro_background() (never resumed)
    uint8_t *stack;
    uint32_t init_us;
    struct bg_acct a;
};

static struct {
    int ok;                             // the timer interrupt works (self-test)
    struct bg_cfg cfg;
    struct bgapp app[BG_N];
    struct bgapp *running;
    struct ctx sched;                   // where every slice comes back to
    volatile int preempted, irq_seen;
    uint32_t budget;                    // of the slice now running
    uint32_t defers, irqs_other;
    int last;
    uint64_t next_load_us;
    int scan_done;
    uint32_t games_gen;                  // a newly mounted/installed app may arrive after an empty scan
    // CPU time the front program spends per frame: from the last flip's
    // latch to its next present (what decides whether ticks fit, and
    // which games are heavy). Reset when the front program changes.
    struct { const struct prog *p; char id[65]; uint64_t n, sum_us, max_us, over15, over_frame; } F;
} B = { .last = -1 };

// ---- the interrupt -----------------------------------------------------
// Frame: x0..x30 (0..247), elr/spsr (248, 256), fpcr/fpsr (264, 272),
// q0..q31 (288..799). 800 bytes on the interrupted stack.
__asm__(
    ".text\n"
    ".global bg_irq_entry\n"
    ".balign 16\n"
    "bg_irq_entry:\n"
    "    sub  sp, sp, #800\n"
    "    stp  x0, x1, [sp, #0]\n"    "    stp  x2, x3, [sp, #16]\n"
    "    stp  x4, x5, [sp, #32]\n"   "    stp  x6, x7, [sp, #48]\n"
    "    stp  x8, x9, [sp, #64]\n"   "    stp  x10, x11, [sp, #80]\n"
    "    stp  x12, x13, [sp, #96]\n" "    stp  x14, x15, [sp, #112]\n"
    "    stp  x16, x17, [sp, #128]\n" "    stp x18, x19, [sp, #144]\n"
    "    stp  x20, x21, [sp, #160]\n" "    stp x22, x23, [sp, #176]\n"
    "    stp  x24, x25, [sp, #192]\n" "    stp x26, x27, [sp, #208]\n"
    "    stp  x28, x29, [sp, #224]\n"
    "    str  x30, [sp, #240]\n"
    "    mrs  x0, elr_el2\n"  "    mrs  x1, spsr_el2\n"  "    stp  x0, x1, [sp, #248]\n"
    "    mrs  x0, fpcr\n"     "    mrs  x1, fpsr\n"      "    stp  x0, x1, [sp, #264]\n"
    "    add  x0, sp, #288\n"
    "    stp  q0, q1, [x0, #0]\n"     "    stp  q2, q3, [x0, #32]\n"
    "    stp  q4, q5, [x0, #64]\n"    "    stp  q6, q7, [x0, #96]\n"
    "    stp  q8, q9, [x0, #128]\n"   "    stp  q10, q11, [x0, #160]\n"
    "    stp  q12, q13, [x0, #192]\n" "    stp  q14, q15, [x0, #224]\n"
    "    stp  q16, q17, [x0, #256]\n" "    stp  q18, q19, [x0, #288]\n"
    "    stp  q20, q21, [x0, #320]\n" "    stp  q22, q23, [x0, #352]\n"
    "    stp  q24, q25, [x0, #384]\n" "    stp  q26, q27, [x0, #416]\n"
    "    stp  q28, q29, [x0, #448]\n" "    stp  q30, q31, [x0, #480]\n"
    "    mov  x0, sp\n"
    "    bl   bg_irq_c\n"
    "    add  x0, sp, #288\n"
    "    ldp  q0, q1, [x0, #0]\n"     "    ldp  q2, q3, [x0, #32]\n"
    "    ldp  q4, q5, [x0, #64]\n"    "    ldp  q6, q7, [x0, #96]\n"
    "    ldp  q8, q9, [x0, #128]\n"   "    ldp  q10, q11, [x0, #160]\n"
    "    ldp  q12, q13, [x0, #192]\n" "    ldp  q14, q15, [x0, #224]\n"
    "    ldp  q16, q17, [x0, #256]\n" "    ldp  q18, q19, [x0, #288]\n"
    "    ldp  q20, q21, [x0, #320]\n" "    ldp  q22, q23, [x0, #352]\n"
    "    ldp  q24, q25, [x0, #384]\n" "    ldp  q26, q27, [x0, #416]\n"
    "    ldp  q28, q29, [x0, #448]\n" "    ldp  q30, q31, [x0, #480]\n"
    "    ldp  x0, x1, [sp, #264]\n"   "    msr  fpcr, x0\n"     "    msr  fpsr, x1\n"
    "    ldp  x0, x1, [sp, #248]\n"   "    msr  elr_el2, x0\n"  "    msr  spsr_el2, x1\n"
    "    ldp  x2, x3, [sp, #16]\n"    "    ldp  x4, x5, [sp, #32]\n"
    "    ldp  x6, x7, [sp, #48]\n"    "    ldp  x8, x9, [sp, #64]\n"
    "    ldp  x10, x11, [sp, #80]\n"  "    ldp  x12, x13, [sp, #96]\n"
    "    ldp  x14, x15, [sp, #112]\n" "    ldp  x16, x17, [sp, #128]\n"
    "    ldp  x18, x19, [sp, #144]\n" "    ldp  x20, x21, [sp, #160]\n"
    "    ldp  x22, x23, [sp, #176]\n" "    ldp  x24, x25, [sp, #192]\n"
    "    ldp  x26, x27, [sp, #208]\n" "    ldp  x28, x29, [sp, #224]\n"
    "    ldr  x30, [sp, #240]\n"
    "    ldp  x0, x1, [sp, #0]\n"
    "    add  sp, sp, #800\n"
    "    eret\n"
    // a fresh tick starts here: x19 = its bgapp
    ".global bg_tick_tramp\n"
    "bg_tick_tramp:\n"
    "    mov  x0, x19\n"
    "    mov  x29, #0\n"
    "    bl   bg_tick_main\n"
    "1:  b    1b\n");
void bg_irq_entry(void);
void bg_tick_tramp(void);

void bg_irq_c(uint64_t *frame)
{
    uint32_t iar = r32(GICC_IAR), id = iar & 0x3FF;
    if (id >= 1020) return;                              // spurious
    if (id == WATCH_PPI) { w32(GICC_EOIR, iar); watch_irq(frame); return; }   // agent A: app watcher tick
#if USE_V3D
    if(id==V3D_IRQ_ID) {v3d_irq();w32(GICC_EOIR,iar);return;}
#endif
#if USE_AUDIO
    if ((int)id == hdmi_audio_dma_irq_id()) {           // agent H: audio period, every 4 ms (audio v2 step 1)
        audio_dma_irq();
        w32(GICC_EOIR, iar);
        return;
    }
    if (id == PPI_AUDIO_TIMER) {                         // agent H: audio refill, every 2 ms (audio.c)
        audio_timer_irq();
        w32(GICC_EOIR, iar);
        return;
    }
#endif
    if (id != PPI_HYP_TIMER) {                           // nobody else should be enabled: switch it off
        w32(GICD_ICENABLER(id / 32), 1u << (id % 32));
        w32(GICC_EOIR, iar);
        B.irqs_other++;
        return;
    }
    timer_off();
    w32(GICC_EOIR, iar);
    B.irq_seen = 1;
    struct bgapp *b = B.running;
    if (!b) return;
    uint64_t elr = frame[31];
    if (elr >= b->p->base && elr < b->p->base + b->p->size) {   // in its own code: stop it here
        B.preempted = 1;
        b->resume_live = 1;
        ctx_switch(&b->resume, &B.sched);                // ... and later carry on from here
        irq_off();                                       // agent H: resumed with IRQs on: no nested IRQ may clobber ELR/SPSR before the eret
        return;                                          // resumed: back to the app (eret)
    }
    B.defers++;                                          // in the kernel: once it's back in app code
    timer_arm_us(DEFER_US);
}

// ---- slices --------------------------------------------------------------
enum { OUT_DONE = 0, OUT_MORE, OUT_PREEMPTED, OUT_EXITED, OUT_REGISTERED };
static int out_why;

void bg_tick_main(struct bgapp *b)
{
    int more = b->tick(B.budget);                    // this slice's budget (2 ms base, or the spare share)
    irq_off();
    out_why = more ? OUT_MORE : OUT_DONE;
    b->resume_live = 0;
    struct ctx dead;
    ctx_switch(&dead, &B.sched);
    for (;;) ;
}

static int run_slice(struct bgapp *b, uint32_t budget, uint32_t *used)
{
    struct prog *prev = cur;
    const struct ctx *target;
    struct ctx fresh;
    if (b->resume_live) target = &b->resume;
    else if (b->phase == PH_INIT) target = &b->p->ctx;
    else {
        memset(&fresh, 0, sizeof fresh);
        fresh.x[0] = (uint64_t)(uintptr_t)b;             // x19
        fresh.x[11] = (uint64_t)(uintptr_t)bg_tick_tramp; // x30
        fresh.sp = ((uint64_t)(uintptr_t)(b->stack + TICK_STACK)) & ~15ULL;
        target = &fresh;
    }
    b->resume_live = 0;
    b->p->ret = &B.sched;                                // sys_exit comes back here too
    b->p->state = PROG_RUNNING;
    cur = b->p;
    B.running = b;
    B.preempted = 0;
    B.budget = budget;
    out_why = OUT_DONE;
    uint64_t t0 = us_now();
    uint64_t daif;                                       // agent H: the caller's IRQ state (on once the audio timer runs)
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    timer_arm_us(budget);
    irq_on();
    ctx_switch(&B.sched, target);
    irq_off();
    timer_off();
    __asm__ volatile("msr daif, %0" :: "r"(daif) : "memory");
    *used = (uint32_t)(us_now() - t0);
    B.running = 0;
    cur = prev;
    if (b->p->state == PROG_EXITED) return OUT_EXITED;
    if (B.preempted) return OUT_PREEMPTED;
    return out_why;
}

// ---- the restricted table a background instance gets ----------------------
// rc8 entries appended after the rc7 table (docs/modal-apps-abi.patch order):
// screensaver_run, screensaver_inhibit, theme_get, micro_badge,
// micro_notify_at, micro_background, toast, route_take.
static struct { struct pin_abi t; void *ext[ABI_EXT_N]; } bg_table;   // layout: bgsched.h ABI_EXT_*
static long bg_denied_(void) { return PIN_E_ACCES; }
static int bg_request_quit(uint32_t flags) { return cur ? loader_app_request_quit(cur, flags) : PIN_E_INVAL; }
_Static_assert(sizeof bg_table == 16 + 8 * 151, "rc7 + extensions: 151 entries");
static long denied(void) { return PIN_E_ACCES; }

static int bg_event_poll(struct pin_event *out, uint32_t max) { (void)out; (void)max; return 0; }
static struct bgapp *bg_of(struct prog *p)
{
    for (int i = 0; i < BG_N; i++) if (B.app[i].p == p && B.app[i].phase != PH_EMPTY) return &B.app[i];
    return 0;
}
// Only the currently executing resident owns this separately allocated tick stack.
// Do not grant access to another resident, an init/main stack, or a parked slice.
int bgsched_stack_range_ok(const struct prog *p, const void *m, uint64_t n)
{
    const struct bgapp *b = B.running;
    if (!p || p != cur || p->state != PROG_RUNNING || !m || !b || b->p != p ||
        b->phase != PH_READY || !b->stack) return 0;
    uintptr_t a = (uintptr_t)m, base = (uintptr_t)b->stack;
    return a >= base && n <= TICK_STACK && a - base <= TICK_STACK - n;
}
static void bg_yield(void)                               // sys_yield / sleep: this slice is over, carry on next time
{
    struct bgapp *b = bg_of(cur);
    if (!b || B.running != b) return;
    irq_off();
    out_why = OUT_MORE;
    b->resume_live = 1;
    ctx_switch(&b->resume, &B.sched);
    irq_on();                                            // resumed in a later slice
}
static void bg_sleep(uint64_t us) { (void)us; bg_yield(); }
static int bg_micro_background(int (*tick)(uint32_t))
{
    struct bgapp *b = bg_of(cur);
    if (!b || b->phase != PH_INIT || !tick) return PIN_E_ACCES;
    // Register/pin before reporting ready: empty resident inboxes must survive
    // unrelated foreground consumers until the first queue arrives.
    int r = media_resident_register(b->p, b->p->id);
    if (r) return r;
    irq_off();
    b->tick = tick;
    b->phase = PH_READY;
    st_log("bgsched: %s ready (init took %u us of CPU)", b->p->id, b->init_us);
    out_why = OUT_REGISTERED;
    ctx_switch(&b->parked_main, &B.sched);               // its main context stays here for good
    for (;;) ;
}
static int bg_toast(const void *t) { return toast_abi(cur, t); }
static int bg_badge(uint32_t c, const char *t) { return guest_abi_micro_badge(c, t); }
static int bg_notify_at(uint64_t w, const char *t) { return guest_abi_micro_notify_at(w, t); }
static int bg_theme(void *t) { return guest_abi_theme_get(t); }

static void table_build(void)
{
    const struct pin_abi *full = abi_get_table(1, sizeof(struct pin_abi));
    void **dst = (void **)((char *)&bg_table + 16);
    for (unsigned i = 0; i < (sizeof bg_table - 16) / sizeof(void *); i++) dst[i] = (void *)denied;
    bg_table.t.abi_major = full->abi_major;
    bg_table.t.abi_minor = full->abi_minor;
    bg_table.t.size = sizeof bg_table;
    // allowed as they are
    bg_table.t.sys_log = full->sys_log;
    bg_table.t.sys_exit = full->sys_exit;
    bg_table.t.sys_info = full->sys_info;
    bg_table.t.mem_region = full->mem_region;
    bg_table.t.mem_cache_clean = full->mem_cache_clean;
    bg_table.t.mem_cache_invalidate = full->mem_cache_invalidate;
    bg_table.t.mem_icache_sync = full->mem_icache_sync;
    bg_table.t.time_us = full->time_us;
    bg_table.t.time_utc = full->time_utc;
    bg_table.t.sys_permissions = full->sys_permissions;
    bg_table.t.sys_random = full->sys_random;
    bg_table.t.net_info = full->net_info;
    bg_table.t.net_resolve_start = full->net_resolve_start;
    bg_table.t.net_resolve_result = full->net_resolve_result;
    bg_table.t.net_resolve_cancel = full->net_resolve_cancel;
    bg_table.t.net_tcp_connect = full->net_tcp_connect;
    bg_table.t.net_state = full->net_state;
    bg_table.t.net_send = full->net_send;
    bg_table.t.net_send_space = full->net_send_space;
    bg_table.t.net_recv = full->net_recv;
    bg_table.t.net_recv_avail = full->net_recv_avail;
    bg_table.t.net_close = full->net_close;
    bg_table.t.net_abort = full->net_abort;
    bg_table.t.net_udp_open = full->net_udp_open;
    bg_table.t.net_udp_sendto = full->net_udp_sendto;
    bg_table.t.net_udp_recvfrom = full->net_udp_recvfrom;
    // pause points become "this slice is over"; no events, no drawing
    bg_table.t.sys_yield = bg_yield;
    bg_table.t.time_sleep_us = bg_sleep;
    bg_table.t.event_poll = bg_event_poll;
#if PIN_ABI_SIZE_1_0 >= 16 + 8 * 98
    bg_table.t.screensaver_run = full->screensaver_run;           // shell-only checks are E's
    bg_table.t.screensaver_inhibit = full->screensaver_inhibit;
#endif
    bg_table.ext[EXT_THEME] = (void *)bg_theme;
    bg_table.ext[EXT_BADGE] = (void *)bg_badge;
    bg_table.ext[EXT_NOTIFY_AT] = (void *)bg_notify_at;
    bg_table.ext[EXT_BACKGROUND] = (void *)bg_micro_background;
    bg_table.ext[EXT_TOAST] = (void *)bg_toast;
    bg_table.ext[EXT_VIN_CREATE] = (void *)vinput_abi_create;     // "input.inject" checked inside
    bg_table.ext[EXT_VIN_PUSH] = (void *)vinput_abi_push;
    bg_table.ext[EXT_VIN_RELEASE] = (void *)vinput_abi_release;
    bg_table.ext[EXT_VIN_DESTROY] = (void *)vinput_abi_destroy;
    bg_table.ext[EXT_REQ_QUIT] = (void *)bg_request_quit;        // 108; 109..111 and the pointer: not for background ticks
    bg_table.ext[EXT_REQ_SUSPEND] = (void *)bg_denied_;
    bg_table.ext[EXT_LOADING] = (void *)bg_denied_;
    bg_table.ext[EXT_SUSPEND_CARD] = (void *)bg_denied_;
    for (int i = EXT_PTR_SHOW; i <= EXT_PTR_CONFIG; i++) bg_table.ext[i] = (void *)bg_denied_;
    // agent H: music players (docs/media-session.md): UDP deep queues, the OS
    // mixer's sounds / voices / streams (no events here: audio_voice_state and
    // pin_voice_state.marks_played), and the media session
    // ABI_FULL_EXT indexes the complete function table, not the ext[] tail.
    for (int i = 0; i < 3; i++) bg_table.ext[EXT_UDP_QUEUE0 + i] = ABI_FULL_EXT(full, 120 + i);
    for (int i = 0; i < 14; i++) bg_table.ext[EXT_AUDIO0 + i] = ABI_FULL_EXT(full, 127 + i);
    bg_table.ext[EXT_GROUP] = ABI_FULL_EXT(full, 149);
    for (int i = 0; i < 5; i++) bg_table.ext[EXT_MEDIA0 + i] = ABI_FULL_EXT(full, 141 + i);
}

const void *bgsched_get_abi(uint32_t major, uint32_t min_size)
{
    if (major != 1 || min_size > sizeof bg_table) return 0;
    return &bg_table;
}

int bgsched_is_bg(const struct prog *p) { return p && p->slot >= SLOT_BG0 && p->slot < SLOT_BG0 + BG_N; }

// ---- boot ------------------------------------------------------------------
void bgsched_init(void)
{
    bg_cfg_default(&B.cfg);
    table_build();
#if USE_BGSCHED
    // route physical IRQs to EL2 (nothing runs at EL1), then the GIC
    uint64_t hcr;
    __asm__ volatile("mrs %0, hcr_el2" : "=r"(hcr));
    hcr |= 1ULL << 4;                                    // IMO
    __asm__ volatile("msr hcr_el2, %0; isb" :: "r"(hcr));
    w32(GICD_CTLR, r32(GICD_CTLR) | 1);
    *(volatile uint8_t *)(GICD_IPRIORITYR + PPI_HYP_TIMER) = 0xA0;
    w32(GICD_ISENABLER0, 1u << PPI_HYP_TIMER);
    w32(GICC_PMR, 0xF0);
    w32(GICC_CTLR, r32(GICC_CTLR) | 1);
    // self-test: a 100 us timer must interrupt us within 5 ms
    B.irq_seen = 0;
    timer_arm_us(100);
    irq_on();
    uint64_t end = us_now() + 5000;
    while (!B.irq_seen && us_now() < end) ;
    irq_off();
    timer_off();
    B.ok = B.irq_seen;
    st_log("bgsched: timer interrupt %s; background ticks %s", B.ok ? "works" : "did NOT arrive", B.ok ? "on" : "off");
#if USE_AUDIO && !defined(NO_AUDIO_IRQ)
    // agent H: audio refill timer (PLATFORM_PLAN 2026-12-05). From here IRQs stay
    // unmasked on core 0 outside ticks too: the audio code masks them around
    // its own state, nothing else in the kernel is entered from an IRQ.
    if (B.ok) {
        // audio v2 step 1: the DMA's period interrupt (an SPI, core 0). It
        // stays only if periods actually arrive; else the CNTV timer as before.
        int dma_id = hdmi_audio_dma_irq_id(), dma_ok = 0;
#ifndef NO_AUDIO_DMA_IRQ
        if (dma_id >= 32) {
            *(volatile uint8_t *)(GICD_IPRIORITYR + dma_id) = 0xA0;
            *(volatile uint8_t *)(GICD_ITARGETSR + dma_id) = 0x01;     // core 0
            w32(GICD_ISENABLER(dma_id / 32), 1u << (dma_id % 32));
            if (audio_dma_irq_start() == 0) {
                uint32_t n0 = audio_dma_irq_count();
                // a period is 4 ms, but INTEN reaches the DMA's current block
                // only on the next lap of the 192 ms ring: allow 250 ms
                uint64_t end = us_now() + 250000;
                while (audio_dma_irq_count() - n0 < 3 && us_now() < end) ;
                dma_ok = audio_dma_irq_count() - n0 >= 3;
                if (!dma_ok) {
                    audio_dma_irq_stop();
                    w32(GICD_ICENABLER(dma_id / 32), 1u << (dma_id % 32));
                }
            }
            st_log("bgsched: audio period interrupt %s (INTID %d)", dma_ok ? "on" : "did NOT arrive", dma_id);
        }
#endif
        if (!dma_ok) {
            *(volatile uint8_t *)(GICD_IPRIORITYR + PPI_AUDIO_TIMER) = 0xA0;
            w32(GICD_ISENABLER0, 1u << PPI_AUDIO_TIMER);
            st_log("bgsched: audio refill timer %s", audio_timer_start() == 0 ? "on" : "off (no HDMI audio)");
        }
    }
#endif
#endif
}

// ---- loading (dashboard idle time) ------------------------------------------
static void load_one(void)
{
    int free_i = -1;
    for (int i = 0; i < BG_N; i++) if (B.app[i].phase == PH_EMPTY) { free_i = i; break; }
    if (free_i < 0) return;
    for (int gi = 0; gi < games_all_count(); gi++) {
        game_info_t info;
        int type = 0;
        const char *entry = "game.elf";
        if (games_internal(gi, &info, &entry, &type, 0) || !info.playable || !info.background) continue;
        if (guest_presentation(type, info.presentation) != GUEST_MICRO) continue;
        int have = 0;
        for (int i = 0; i < BG_N; i++) if (B.app[i].phase != PH_EMPTY && !strcmp(B.app[i].p->id, info.id)) have = 1;
        if (have) continue;
        struct bgapp *b = &B.app[free_i];
        char gdir[128], sdir[128], err[96] = "";
        snprintf(gdir, sizeof gdir, PIN_GAMES "/%s", info.id);
        snprintf(sdir, sizeof sdir, PIN_SAVES "/%s", info.id);
        st_mkdir_p(sdir);
        if (!b->stack) b->stack = malloc(TICK_STACK);
        struct prog *p = 0;
        if (!b->stack || loader_start_bg(SLOT_BG0 + free_i, info.id, gdir, sdir, entry, PIN_LAUNCH_BACKGROUND,
                                         bgsched_get_abi, &p, err, sizeof err)) {
            st_log("bgsched: %s not loaded: %s", info.id, err[0] ? err : "no memory");
            B.app[free_i].phase = PH_DEAD;               // don't retry every 2 s; a reboot does
            B.app[free_i].p = &progs[SLOT_BG0 + free_i];
            return;
        }
        memset(&b->a, 0, sizeof b->a);
        b->p = p;
        b->phase = PH_INIT;
        b->resume_live = 0;
        b->init_us = 0;
        b->a.wants_more = 1;                              // init runs in spare slices too
        b->a.since = B.cfg.period_frames;                 // and starts at the next present
        return;
    }
    B.scan_done = 1;                                      // nothing more until the registry changes
}

static int migration_quiesced;
void bgsched_shell_frame(struct prog *shell)
{
    (void)shell;
    if (!B.ok || migration_quiesced) return;
    uint32_t generation = games_generation();
    if (generation != B.games_gen) {
        B.games_gen = generation;
        B.scan_done = 0;
        B.next_load_us = 0;
    }
    if (B.scan_done) return;
    uint64_t now = us_now();
    if (now < B.next_load_us) return;
    B.next_load_us = now + LOAD_EVERY_US;
    load_one();
}

static void finish(struct bgapp *b, const char *why)
{
    st_log("bgsched: %s %s", b->p->id, why);
    abi_teardown(b->p);
    b->p->state = PROG_FREE;
    b->phase = PH_DEAD;
}
int bgsched_migration_quiesce(int enable)
{
    if (B.running) return PIN_E_BUSY;
    migration_quiesced = enable != 0;
    if (enable) for (int i = 0; i < BG_N; i++) {
        struct bgapp *b = &B.app[i];
        if (b->phase != PH_EMPTY && b->phase != PH_DEAD && b->p) finish(b, "stopped for SD migration");
    }
    /* PH_DEAD remains dead. Releasing the gate never restarts music. */
    return 0;
}

// ---- at every present of the front program ----------------------------------
static void front_measure(const struct prog *p)
{
    uint64_t latch = hvs_last_latch_us(), now = us_now();
    if (!latch || now < latch || now - latch > 8ULL * B.cfg.frame_us) return;   // not flipping steadily
    if (B.F.p != p || strcmp(B.F.id, p->id)) {
        memset(&B.F, 0, sizeof B.F);
        B.F.p = p;
        snprintf(B.F.id, sizeof B.F.id, "%s", p->id);
    }
    uint64_t busy = now - latch;
    B.F.n++;
    B.F.sum_us += busy;
    if (busy > B.F.max_us) B.F.max_us = busy;
    if (busy >= 15000) B.F.over15++;
    if (busy >= B.cfg.frame_us) B.F.over_frame++;
}

// The browser viewer's spare-time worker (src/net/view.c; weak: host tests
// and builds without the network have none). Agent H.
void view_present(uint32_t headroom_us) __attribute__((weak));

static void bg_round(int music_only, uint32_t head);
void bgsched_present(struct prog *p)
{
    pointer_present(p);                                   // the OS pointer plane for this frame
    if (view_present && p && !bgsched_is_bg(p) && !B.running)   // agent H: the remote viewer, in the time to the vblank
        view_present(bg_headroom_us(&B.cfg, us_now(), hvs_last_latch_us()));
    if (p && !bgsched_is_bg(p) && !B.running && p->slot < SLOT_SAVER && !loader_overlay_active()) front_measure(p);
    if (!B.ok || B.running || !p || bgsched_is_bg(p)) return;
    // guests, screensaver, mini-dash: no ticks, except for music players (the
    // user's rule: music never drops; docs/media-session.md)
    int music_only = p->slot >= SLOT_SAVER || loader_overlay_active();
    bg_round(music_only, bg_headroom_us(&B.cfg, us_now(), hvs_last_latch_us()));
}

// agent H: a background instance with a stream or voice playing
int ax_owner_playing(const void *owner) __attribute__((weak));
int bgsched_bg_playing(const struct prog *p) { return p && bgsched_is_bg(p) && ax_owner_playing && ax_owner_playing(p); }
// audio.c: the overlay / modal mute leaves background instances' voices alone
int audio_owner_unmuted(const void *owner) { return bgsched_is_bg((const struct prog *)owner); }

void bgsched_overlay_frame(void)
{
    static uint64_t last_us;
    if (!B.ok || B.running) return;
    uint64_t now = us_now();
    if (now - last_us < B.cfg.frame_us) return;          // one "frame" per refresh period
    last_us = now;
    bg_round(1, B.cfg.frame_us);                          // the program underneath is paused: the whole frame is spare
}

static void bg_round(int music_only, uint32_t head)
{
    int usable[BG_N], any = 0;
    for (int i = 0; i < BG_N; i++) {
        struct bgapp *b = &B.app[i];
        usable[i] = (b->phase == PH_INIT || b->phase == PH_READY) && !b->a.parked;
        // A player must be able to receive its first play-queue command and
        // buffer HTTP data while its UI is open, before an audio voice exists.
        // Idle non-media ticks remain suppressed under overlays.
        if (music_only && usable[i])
            usable[i] = b->phase == PH_INIT || bgsched_bg_playing(b->p) ||
                        media_waiting(b->p->id) > 0 || media_app_buffering(b->p->id);
        any |= usable[i];
    }
    if (!any) return;
    // one slice per present, round robin; the others still count the frame
    int pick = -1, kind = BG_NONE;
    uint32_t budget = 0;
    for (int k = 0, i = B.last; k < BG_N; k++) {
        i = bg_next(usable, BG_N, i);
        if (i < 0) break;
        int kd;
        uint32_t bu = bg_plan(&B.cfg, &B.app[i].a, pick < 0 ? head : 0, &kd);
        if (pick < 0 && bu) { pick = i; kind = kd; budget = bu; }
        else if (bu && kd != BG_SPARE) B.app[i].a.since = B.cfg.period_frames;   // still due next time
        if (k + 1 >= BG_N) break;
    }
    if (pick < 0) return;
    B.last = pick;
    struct bgapp *b = &B.app[pick];
    uint32_t used = 0;
    int why = run_slice(b, budget, &used);
    if (why == OUT_EXITED) { finish(b, "exited"); return; }
    if (b->phase == PH_INIT && why != OUT_REGISTERED) {
        b->init_us += used;
        b->a.wants_more = 1;
        b->a.since = B.cfg.period_frames;                 // keep going at the next present
        if (b->init_us > INIT_MAX_US) { b->a.parked = 1; st_log("bgsched: %s parked: no micro_background() after %u us", b->p->id, b->init_us); }
        return;
    }
    if (why == OUT_REGISTERED) return;
    int parked = bg_account(&B.cfg, &b->a, kind, used, why == OUT_PREEMPTED, why == OUT_MORE);
    if (parked)
        st_log("bgsched: %s parked: over its %u us budget %u times in a row (longest %llu us)",
               b->p->id, B.cfg.tick_us, B.cfg.park_overruns, (unsigned long long)b->a.max_us);
}

int bgsched_perf_json(char *out, int n)
{
    int o = snprintf(out, n, "{\"on\":%s,\"defers\":%u", B.ok ? "true" : "false", B.defers);
    if (B.F.n && o < n)
        o += snprintf(out + o, n - o, ",\"front\":{\"id\":\"%s\",\"frames\":%llu,\"busy_us_avg\":%llu,"
                      "\"busy_us_max\":%llu,\"over_15ms\":%llu,\"over_frame\":%llu}",
                      B.F.id, (unsigned long long)B.F.n, (unsigned long long)(B.F.sum_us / B.F.n),
                      (unsigned long long)B.F.max_us, (unsigned long long)B.F.over15, (unsigned long long)B.F.over_frame);
    for (int i = 0; i < BG_N && o < n; i++) {
        struct bgapp *b = &B.app[i];
        if (b->phase == PH_EMPTY || !b->p) continue;
        o += snprintf(out + o, n - o, ",\"%s\":{\"state\":\"%s\",\"cpu_ms\":%llu,\"ticks\":%llu,\"slices\":%llu,"
                      "\"spare_ms\":%llu,\"overruns\":%llu,\"forced\":%llu,\"starved\":%llu,\"max_us\":%llu}",
                      b->p->id, b->a.parked ? "parked" : b->phase == PH_READY ? "ready" : b->phase == PH_INIT ? "init" : "dead",
                      (unsigned long long)(b->a.cpu_us / 1000), (unsigned long long)b->a.ticks,
                      (unsigned long long)b->a.slices, (unsigned long long)(b->a.spare_us / 1000),
                      (unsigned long long)b->a.overruns, (unsigned long long)b->a.forced, (unsigned long long)b->a.starved,
                      (unsigned long long)b->a.max_us);
    }
    if (o + 10 < n) {                                     // SMP stage 1: which cores are up
        o += snprintf(out + o, n - o, ",\"cores\":");
        o += smp_cores_json(out + o, n - o - 2);
    }
    if (o + 10 < n) {                                     // the OS pointer's render cost
        o += snprintf(out + o, n - o, ",\"pointer\":");
        o += pointer_perf_json(out + o, n - o - 2);
    }
    if (o < n) o += snprintf(out + o, n - o, "}");
    return o < n ? o : n - 1;
}

#endif // BGSCHED_HOST

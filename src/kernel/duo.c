// duo.c - Pinstant Duo, phase 0 (go/no-go). duo.h. GPL-2.0-or-later.
#include "duo.h"

void duo_half(int split, int i, uint32_t sw, uint32_t sh, struct duo_rect *r)
{
    if (split == DUO_SPLIT_STACKED) {
        uint32_t h = (sh / 2) & ~1u;
        r->x = 0; r->y = i ? (int32_t)(sh - h) : 0; r->w = sw; r->h = h;
    } else {
        uint32_t w = (sw / 2) & ~15u;                // a multiple of 16: pitch / scaler friendly
        r->x = i ? (int32_t)(sw - w) : 0; r->y = 0; r->w = w; r->h = sh;
    }
}

int duo_os_player(unsigned base, unsigned local)
{
    if (local != 0 || base >= 8) return -1;
    return (int)base;
}

#include <string.h>

// Serialized by L_FG. No shared user pointers. Reset before either copy runs.
// The join request can wait in the kernel while the host loads its map.
#define LINK_DEPTH 16
struct duo_queue {
    unsigned head, count;
    int len[LINK_DEPTH];
    unsigned char data[LINK_DEPTH][PIN_DUO_MAX];
};
static struct duo_queue queues[2];
static int link_mode;
static enum { IDLE, PENDING, CONNECTED, CLOSED } link_state;
void duo_link_reset(int mode)
{
    link_mode = mode;
    link_state = IDLE;
    for (int i = 0; i < 2; ++i) queues[i].head = queues[i].count = 0;
}
int duo_link_call(unsigned side, unsigned op, void *buf, unsigned size)
{
    if (side > 1) return -1;
    if (op == PIN_DUO_INDEX) return (int)side;
    if (op == PIN_DUO_MODE) return link_mode;
    if (op == PIN_DUO_JOIN && side == 1 && link_state == IDLE) {
        link_state = PENDING;
        return 1;
    }
    if (op == PIN_DUO_ACCEPT && side == 0) {
        if (link_state != PENDING) return 0;
        link_state = CONNECTED;
        return 1;
    }
    if (op == PIN_DUO_CLOSE) { link_state = CLOSED; return 1; }
    if (link_state == CLOSED || link_state == IDLE) return -1;
    struct duo_queue *q = &queues[side];
    if (op == PIN_DUO_SPACE) return LINK_DEPTH - q->count;
    if (!buf || !size || size > PIN_DUO_MAX) return -1;
    if (op == PIN_DUO_RECV) {
        q = &queues[1 - side];
        if (!q->count) return 0;
        int result = q->len[q->head];
        unsigned n = result & ~PIN_DUO_FAST_FLAG;
        if (size < n) return -1;
        memcpy(buf, q->data[q->head], n);
        q->head = (q->head + 1) % LINK_DEPTH;
        --q->count;
        return result;
    }
    if (op != PIN_DUO_SEND && op != PIN_DUO_FAST) return -1;
    // Leave room for reliable messages during a burst of position updates.
    if (q->count >= (unsigned)LINK_DEPTH - (op == PIN_DUO_FAST)) return 0;
    unsigned tail = (q->head + q->count) % LINK_DEPTH;
    memcpy(q->data[tail], buf, size);
    q->len[tail] = size | (op == PIN_DUO_FAST ? PIN_DUO_FAST_FLAG : 0);
    ++q->count;
    return 1;
}

#ifndef DUO_HOST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"
#include "loader_int.h"
#include "fg.h"
#include "smp.h"
#include "spin.h"
#include "hvs.h"
#include "kernel.h"

void st_log(const char *fmt, ...);
uint64_t st_ms(void);
void ctx_switch(struct ctx *save, const struct ctx *load);
void abi_event_push(struct prog *p, int type, int code, int value);
void abi_teardown(struct prog *p);
void abi_duo_view_off(void);
uint32_t abi_screen_w(void), abi_screen_h(void);
int loader_run_secondary(struct prog *p);          // loader.c: run p on the calling thread until it ends

static volatile int active, split, tables;
static struct prog *pp[2];
static struct duo_rect rects[2];

// copy 2's thread
static struct ctx thread_ctx, *loop_ctx;
#define DUO_STACK (128u * 1024)
static uint8_t thread_stack[DUO_STACK] __attribute__((aligned(16)));
static volatile uint32_t go, running, done, started;
static uint64_t t_begin_ms, runs;
static int exit2;
extern uint64_t fg_wait_ticks[];
static uint64_t frames[2], win_frames[2], win_t0, win_wait[4];
static float last_fps[2];

int  duo_active(void) { return active; }
int  duo_tables(void) { return tables; }
int  duo_is(const struct prog *p) { return active && p && (p == pp[0] || p == pp[1]); }
int  duo_secondary(const struct prog *p) { return active && p && p == pp[1]; }
unsigned duo_player_base(const struct prog *p) { return duo_secondary(p) ? 1 : 0; }
int  duo_rect_of(const struct prog *p, struct duo_rect *r)
{
    if (!duo_is(p)) return 0;
    *r = rects[p == pp[1]];
    return 1;
}
struct prog *duo_core_prog(void)
{
    if (!__atomic_load_n(&running, __ATOMIC_ACQUIRE) || smp_core_id() != 3) return 0;
    return pp[1];
}

void duo_prepare(int mode)
{
    duo_link_reset(mode);
    tables = 1;
}

void duo_abort(void) { tables = 0; }

void duo_relax(void)
{
    if (!fg_live()) { __asm__ volatile("yield"); return; }
    unsigned d = fg_wait_begin();
    uint64_t t0, t, f;                               // ~50 us off the lock between polls
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t0));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    do { __asm__ volatile("yield"); __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t)); } while (t - t0 < f / 20000);
    fg_wait_end(d);
}

// ---- copy 2's thread on core 3 ---------------------------------------------
static void thread_main(void)
{
    for (;;) {
        struct prog *p = pp[1];
        __atomic_store_n(&running, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
        st_log("duo: copy 2 (%s) runs on core %u", p->id, (unsigned)smp_core_id());
        exit2 = loader_run_secondary(p);
        __atomic_store_n(&running, 0, __ATOMIC_RELEASE);
        st_log("duo: copy 2 ended (%d)", exit2);
        fg_enter();                                  // copy 1 is still running: tell it, and take copy 2 off the screen
        abi_duo_view_off();
        if (pp[0] && pp[0]->state == PROG_RUNNING && !pp[0]->quit_deadline) {
            abi_event_push(pp[0], PIN_EV_QUIT_REQUEST, 0, 0);
            pp[0]->quit_deadline = st_ms() + 5000;
        }
        abi_teardown(p);
        p->state = PROG_FREE;
        fg_leave();
        __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
        ctx_switch(&thread_ctx, loop_ctx);           // back to core 3's loop; the next pair starts here
    }
}

int duo_take(struct ctx *loop)
{
    if (!__atomic_exchange_n(&go, 0, __ATOMIC_ACQ_REL)) return 0;
    loop_ctx = loop;
    runs++;
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    __asm__ volatile("msr daifset, #2" ::: "memory");   // copy 2 runs with interrupts masked (nothing routed here needs it)
    ctx_switch(loop, &thread_ctx);
    __asm__ volatile("msr daif, %0" :: "r"(daif) : "memory");
    return 1;
}

int duo_stacked(void) { return active && split == DUO_SPLIT_STACKED; }

void abi_duo_relayout(struct prog *second);
void duo_set_stacked(int stacked)
{
    // The Game tab runs in the primary pump. L_FG serializes both
    // display_info and plane commits with this change to both halves.
    if (!active || !!stacked == duo_stacked()) return;
    split = stacked ? DUO_SPLIT_STACKED : DUO_SPLIT_SIDE;
    for (int i = 0; i < 2; ++i)
        duo_half(split, i, abi_screen_w(), abi_screen_h(), &rects[i]);
    // If player 2 is between frames its cached view still uses the old
    // coordinates. Rebuild it before the primary's next display list.
    abi_duo_relayout(pp[1]);
    st_log("duo: layout %s, halves %ux%u", stacked ? "stacked" : "side-by-side", rects[0].w, rects[0].h);
}

void duo_begin(struct prog *p1, struct prog *p2, int s)
{
    pp[0] = p1; pp[1] = p2; split = s;
    uint32_t sw = abi_screen_w(), sh = abi_screen_h();
    duo_half(s, 0, sw, sh, &rects[0]);
    duo_half(s, 1, sw, sh, &rects[1]);
    if (!thread_ctx.sp) {
        memset(&thread_ctx, 0, sizeof thread_ctx);
        thread_ctx.x[11] = (uint64_t)(uintptr_t)thread_main;   // x30: ctx_switch "returns" into it
        thread_ctx.sp = ((uint64_t)(uintptr_t)thread_stack + DUO_STACK) & ~15ULL;
    }
    done = 0; started = 0;
    t_begin_ms = st_ms();
    frames[0] = frames[1] = 0; win_t0 = 0; last_fps[0] = last_fps[1] = 0;
    fg_go_live();
    active = 1;
    st_log("duo: pair %s: copy 1 %llx (%lluM), copy 2 %llx (%lluM), %s split, halves %ux%u",
           p1->id, (unsigned long long)p1->base, (unsigned long long)(p1->size >> 20),
           (unsigned long long)p2->base, (unsigned long long)(p2->size >> 20),
           s == DUO_SPLIT_STACKED ? "stacked" : "side-by-side", rects[0].w, rects[0].h);
    __atomic_store_n(&go, 1, __ATOMIC_RELEASE);       // core 3's loop takes it once the foreground thread has hopped to core 1
    __asm__ volatile("sev" ::: "memory");
}

void duo_primary_done(struct prog *p1)
{
    if (!active || p1 != pp[0]) return;
    struct prog *p2 = pp[1];
    if (__atomic_exchange_n(&go, 0, __ATOMIC_ACQ_REL)) {  // cancelled before core 3 claimed the thread
        st_log("duo: copy 2 never started");
        abi_teardown(p2);
        p2->state = PROG_FREE;
        done = 1;
    }
    if (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) {
        fg_enter();
        if (p2->state == PROG_RUNNING && !p2->quit_deadline) {
            abi_event_push(p2, PIN_EV_QUIT_REQUEST, 0, 0);
            p2->quit_deadline = st_ms() + 3000;      // then killed at its next pause point
        }
        fg_leave();
        uint64_t until = st_ms() + 8000;
        while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE) && st_ms() < until) __asm__ volatile("yield");
        // Never give the upper half of the game slot to a new program
        // while core 3 can still write it.
        if (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) pi_watchdog_emergency();
    }
    fg_enter();
    abi_duo_view_off();
    fg_leave();
    active = 0; tables = 0;
    fg_go_off();
    st_log("duo: pair ended after %llu s (copy 1 %d, copy 2 %d)", (unsigned long long)((st_ms() - t_begin_ms) / 1000),
           p1->exit_code, exit2);
}

// Frames per copy, and once every 5 s a log line with both rates and what
// the foreground lock cost each core.
void duo_note_frame(const struct prog *p)
{
    if (!duo_is(p)) return;
    int i = p == pp[1];
    __atomic_add_fetch(&frames[i], 1, __ATOMIC_RELAXED);
    if (i) return;                                   // copy 1 (core 1) keeps the window
    uint64_t now = st_ms();
    if (!win_t0) { win_t0 = now; win_frames[0] = frames[0]; win_frames[1] = frames[1]; for (int c = 0; c < 4; c++) win_wait[c] = fg_wait_ticks[c]; return; }
    if (now - win_t0 < 5000) return;
    uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    float dt = (float)(now - win_t0) / 1000.0f;
    for (int k = 0; k < 2; k++) last_fps[k] = (float)(frames[k] - win_frames[k]) / dt;
    st_log("duo: fps %.1f / %.1f, L_FG waits core1 %llu ms core3 %llu ms in %.1f s", (double)last_fps[0], (double)last_fps[1],
           (unsigned long long)((fg_wait_ticks[1] - win_wait[1]) * 1000 / f), (unsigned long long)((fg_wait_ticks[3] - win_wait[3]) * 1000 / f),
           (double)dt);
    win_t0 = now; win_frames[0] = frames[0]; win_frames[1] = frames[1];
    for (int c = 0; c < 4; c++) win_wait[c] = fg_wait_ticks[c];
}

int duo_json(char *out, int n)
{
    return snprintf(out, (size_t)n, "{\"stacked\":%d,\"active\":%d,\"copy2_running\":%u,\"runs\":%llu,"
                    "\"frames\":[%llu,%llu],\"fps\":[%.1f,%.1f]}",
                    duo_stacked(), (int)active, (unsigned)running, (unsigned long long)runs,
                    (unsigned long long)frames[0], (unsigned long long)frames[1], (double)last_fps[0], (double)last_fps[1]);
}
#endif

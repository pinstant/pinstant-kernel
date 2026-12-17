#include "subsystem_guard.h"
// pointer.c - the OS mouse pointer (see pointer.h, docs/pointer.md). GPL-2.0-or-later.
//
// Off until a program turns it on. Then every mouse event moves it (USB and
// virtual mice alike, via vinput.c), and at each present (bgsched_present,
// at the start of show_planes) the glass pointer is rendered from the pixels
// under it and shown as HVS overlay plane 5, above everything. The refraction
// samples the frame on screen now (the one this present replaces: one frame
// old, which nobody can see). Under SMP stage 2 this runs on core 0.

#include "pointer.h"
#include "glassptr.h"
#include "hvs.h"
#ifndef POINTER_HOST
#include "kernel.h"
#endif
#include "kbd.h"
#include "fb.h"
#include "loader.h"
#include "loader_int.h"
#include "storage_int.h"
#include "vinput.h"
#include "pin_abi.h"
#if USE_PADS
#include "gamepad.h"
#include "touchpad.h"
#endif
#include <string.h>
#include <stdio.h>

#define SLOT_POINTER 5                     // hvs.c overlay slot (topmost)
#define SCR_W 1920
#define SCR_H 1080

#ifdef POINTER_HOST
extern uint64_t pointer_host_us;            // test/pointer_host
static uint64_t us_now(void) { return pointer_host_us; }
#else
static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }
#endif

static struct {
    struct prog *owner;
    int on, hidden, drawn;
    float x, y;
    uint32_t buttons;
    uint32_t flags, idle_ms, speed_pct, height;
    uint64_t last_move_us, last_render_us, last_present_us;
    int dirty;
    // stats
    uint32_t renders, render_us_max, cap_fallbacks;
    uint32_t touch_reports, touch_ignored, pad_hides, key_hides, idle_hides;
    uint32_t pad_button_hides,pad_axis_hides;
    uint64_t render_us_sum, cap_us_sum;
} P = { .x = SCR_W / 2, .y = SCR_H / 2, .flags = PIN_POINTER_HIDE_ON_PAD | PIN_POINTER_HIDE_ON_KEY,
        .idle_ms = 5000, .speed_pct = 100 };

#include <stdlib.h>
static struct glassptr *gp;                // on the heap (~600 KB, CPU only)
#define G (*gp)
static int g_ready;
// what the HVS reads: below 1 GB, so static (the drawn box, at most the frame)
static uint32_t __attribute__((aligned(64))) pbuf[2][GP_MAX_PIX];
static int pcur;
#define cap (gp->cap)

// Breadcrumbs for the first renders (they survive a hang: pinctl logs --previous).
#define CRUMB(...) do { if (P.renders < 2) st_log(__VA_ARGS__); } while (0)

static void build_style(void)
{
    struct gp_style st;
    gp_style_default(&st);
    if (P.height >= 24 && P.height <= 128) st.height = (float)P.height;
    if (P.flags & PIN_POINTER_NO_JELLY) st.bend = 0;
    if (!gp && !(gp = malloc(sizeof *gp))) { st_log("pointer: no memory for the renderer"); return; }
    CRUMB("pointer: malloc ok %p", (void *)gp);
#if !defined(POINTER_HOST)
    {   // what the MMU really gives the renderer's memory (AT at EL2 -> PAR_EL1): [63:56] is
        // the MAIR attribute (0xff = Normal write-back, 0x44 non-cacheable)
        uint64_t par, sctlr;
        __asm__ volatile("at s1e2r, %1; isb; mrs %0, par_el1" : "=r"(par) : "r"((uint64_t)gp) : "memory");
        __asm__ volatile("mrs %0, sctlr_el2" : "=r"(sctlr));
        st_log("pointer: heap %p attr %02x (par %llx), sctlr C %d I %d", (void *)gp, (unsigned)(par >> 56),
               (unsigned long long)par, (int)((sctlr >> 2) & 1), (int)((sctlr >> 12) & 1));
    }
#endif
    gp_init(gp, &st);
    gp->clk = us_now;
    g_ready = 1;
}

static void hide_plane(void)
{
    if (P.drawn) hvs_set_overlay(SLOT_POINTER, 0, 0, 0, 0, 0, 0);
    P.drawn = 0;
}

static int showing(struct prog *p)
{
    return P.on && P.owner == p && !P.hidden && !loader_overlay_active();
}

// ---- input --------------------------------------------------------------
#if USE_PADS
// Both sources serialize under USB. A pointer event consumes earlier pad
// history for this private cursor only; it cannot hide a later mouse event.
static uint32_t pad_cursor;
static int pad_cursor_ok;
// A touched DS4 is in mouse mode, including subpixel reports at low speed.
// Expire if reports stop, and clear immediately on lift/disconnect/app ownership.
static uint64_t touch_until[PAD_MAX];
// A held or drifting stick must not repeatedly steal mouse mode. Hysteresis
// rearms at the neutral zone; a substantial move farther in the same direction
// still counts as intentional controller activity.
static int16_t axis_ref[PAD_MAX][PAD_NAXES];
static int8_t axis_zone[PAD_MAX][PAD_NAXES];
static int axis_sign(int v,int threshold){return v>threshold?1:v<-threshold?-1:0;}
static void snapshot_pad_axes(void){
    for(int s=0;s<PAD_MAX;s++){
        struct pad_state st;
        if(gamepad_state(s,&st)!=0){memset(axis_ref[s],0,sizeof axis_ref[s]);memset(axis_zone[s],0,sizeof axis_zone[s]);continue;}
        for(int a=0;a<PAD_NAXES;a++){
            axis_ref[s][a]=st.axis[a];axis_zone[s][a]=(int8_t)axis_sign(st.axis[a],12000);
        }
    }
}
static int intentional_axis(const struct pad_event *e){
    if(e->slot>=PAD_MAX||e->code>=PAD_NAXES)return 0;
    int s=e->slot,a=e->code,v=e->value,z=axis_sign(v,16000);
    if(!axis_sign(v,12000)){axis_zone[s][a]=0;axis_ref[s][a]=(int16_t)v;return 0;}
    if(!z)return 0;
    int delta=v-axis_ref[s][a];if(delta<0)delta=-delta;
    if(z!=axis_zone[s][a]||delta>=4096){axis_zone[s][a]=(int8_t)z;axis_ref[s][a]=(int16_t)v;return 1;}
    return 0;
}
#endif
void pointer_touch_contact(int slot,int active)
{
    USB_GUARD;
#if USE_PADS
    if(slot<0 || slot>=PAD_MAX)return;
    if(!active){touch_until[slot]=0;return;}
    uint64_t now=us_now();
    int new_contact=!touch_until[slot]||now>=touch_until[slot];
    touch_until[slot]=now+150000;
    P.touch_reports++;
    if(P.on){
        if(new_contact){P.hidden=0;P.dirty=1;}
        P.last_move_us=now;
    }
#else
    (void)slot;(void)active;
#endif
}
void pointer_mouse(int type, int code, int value, int value2)
{
    USB_GUARD;
    (void)code;
    if (!P.on) return;
    if (type == VEV_MOUSE_MOVE) {
        P.x += value * (float)P.speed_pct / 100;
        P.y += value2 * (float)P.speed_pct / 100;
        if (P.x < 0) P.x = 0;
        if (P.y < 0) P.y = 0;
        if (P.x > SCR_W - 1) P.x = SCR_W - 1;
        if (P.y > SCR_H - 1) P.y = SCR_H - 1;
    } else if (type == VEV_MOUSE_BUTTON && code < 8) {
        if (value) P.buttons |= 1u << code; else P.buttons &= ~(1u << code);
    }
#if USE_PADS
    pad_cursor=gamepad_cursor();
    pad_cursor_ok=1;
    snapshot_pad_axes();
#endif
    P.hidden = 0;
    P.last_move_us = us_now();
    P.dirty = 1;
}

// Pad or keyboard input hides it (if asked), as does a long rest.
static void input_hiding(void)
{
#if USE_PADS
    struct pad_event e[16];
    int n, button_pad=0, axis_pad=0;
    if (!pad_cursor_ok) { pad_cursor = gamepad_cursor(); pad_cursor_ok = 1; snapshot_pad_axes(); }
    uint64_t now=us_now();
    int touch_mode=touchpad_mouse_enabled();
    while ((n = gamepad_events(&pad_cursor, e, 16)) > 0)
        for (int i = 0; i < n; i++) {
            if (e[i].slot<PAD_MAX && (e[i].type==PADEV_REMOVED||e[i].type==PADEV_ADDED)) {
                if(e[i].type==PADEV_REMOVED)touch_until[e[i].slot]=0;
                memset(axis_ref[e[i].slot],0,sizeof axis_ref[e[i].slot]);memset(axis_zone[e[i].slot],0,sizeof axis_zone[e[i].slot]);
            }
            if (touch_mode && e[i].slot<PAD_MAX && touch_until[e[i].slot]>now &&
                (e[i].type==PADEV_BUTTON||e[i].type==PADEV_AXIS)) {
                // This physical controller is currently a touch mouse. Other
                // controllers can still switch the UI back to pad mode.
                if(e[i].type==PADEV_AXIS)(void)intentional_axis(&e[i]);
                P.touch_ignored++;continue;
            }
            if (e[i].type == PADEV_BUTTON && e[i].value) {
                struct pad_state state;
                // A DS4 touchpad click is already a mouse button. Do not hide
                // the same pointer it just pressed; app-owned touch stays pad input.
                int touch_mouse=e[i].code==PAD_MISC && touchpad_mouse_enabled() &&
                    gamepad_state(e[i].slot,&state)==0 && state.kind==PAD_KIND_PS4;
                if(!touch_mouse)button_pad=1;
            } else if (e[i].type == PADEV_AXIS && intentional_axis(&e[i])) axis_pad=1;
        }
    if ((button_pad||axis_pad) && (P.flags & PIN_POINTER_HIDE_ON_PAD)) {if(!P.hidden){P.pad_hides++;if(button_pad)P.pad_button_hides++;if(axis_pad)P.pad_axis_hides++;}P.hidden=1;}
#endif
    static unsigned char prev[8];
    const unsigned char *r = kbd_report();
    if (r) {
        int down = 0;
        for (int i = 2; i < 8; i++) {
            if (!r[i]) continue;
            int was = 0;
            for (int j = 2; j < 8; j++) if (prev[j] == r[i]) was = 1;
            if (!was) down = 1;
        }
        memcpy(prev, r, 8);
        if (down && (P.flags & PIN_POINTER_HIDE_ON_KEY)) {if(!P.hidden)P.key_hides++;P.hidden=1;}
    }
    if (P.idle_ms && us_now() - P.last_move_us > (uint64_t)P.idle_ms * 1000 && !(gp && gp_moving(gp))) {if(!P.hidden)P.idle_hides++;P.hidden=1;}
}

// ---- drawing ------------------------------------------------------------
static void inval_range(const void *p, unsigned long n)
{
#ifdef POINTER_HOST
    (void)p; (void)n;
#else
    unsigned long a = (unsigned long)p & ~63UL, end = (unsigned long)p + n;
    for (; a < end; a += 64) __asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
#endif
}

// Row copy with 16-byte loads (ld1 needs only 4-byte alignment): on
// non-cacheable memory every load is a bus transaction.
#if defined(__aarch64__) && !defined(POINTER_HOST)
#include <arm_neon.h>
static void copy_px(uint32_t *d, const uint32_t *s, int n)
{
    int i = 0;
    for (; i + 16 <= n; i += 16) {
        uint32x4_t a = vld1q_u32(s + i), b = vld1q_u32(s + i + 4), c = vld1q_u32(s + i + 8), e = vld1q_u32(s + i + 12);
        vst1q_u32(d + i, a); vst1q_u32(d + i + 4, b); vst1q_u32(d + i + 8, c); vst1q_u32(d + i + 12, e);
    }
    for (; i + 4 <= n; i += 4) vst1q_u32(d + i, vld1q_u32(s + i));
    for (; i < n; i++) d[i] = s[i];
}
#else
static void copy_px(uint32_t *d, const uint32_t *s, int n) { memcpy(d, s, (size_t)n * 4); }
#endif

// The pixels under the glass from the main plane on screen now (scaled
// planes: nearest source pixel). 0 = unknown (frosted-only look).
static int capture(int cx, int cy, int cw, int ch)
{
    if (P.flags & PIN_POINTER_PLAIN) return 0;
    struct hvs_plane pl[8];
    int n = hvs_planes(pl, 8), m = -1;
    for (int i = 0; i < n; i++) if (pl[i].overlay == -1) m = i;
    if (m < 0 || !pl[m].buf || !pl[m].dw || !pl[m].dh) { P.cap_fallbacks++; return 0; }
    const struct hvs_plane *s = &pl[m];
    CRUMB("pointer: main plane %p %ux%u pitch %u at %d,%d %ux%u", s->buf, s->sw, s->sh, s->pitch, s->x, s->y, s->dw, s->dh);
    int prev_row = -1;
    for (int y = 0; y < ch; y++) {
        int Y = cy + y;
        if (Y < s->y) Y = s->y;
        if (Y >= s->y + (int)s->dh) Y = s->y + (int)s->dh - 1;
        int sy = (int)((unsigned)(Y - s->y) * s->sh / s->dh);
        const uint32_t *row = (const uint32_t *)((const char *)s->buf + (size_t)sy * s->pitch);
        if (sy != prev_row) {                         // GPU-written: drop stale cache lines first
            int X0 = cx < s->x ? s->x : cx, X1 = cx + cw > s->x + (int)s->dw ? s->x + (int)s->dw : cx + cw;
            if (X1 > X0) {
                int a = (int)((unsigned)(X0 - s->x) * s->sw / s->dw), b = (int)((unsigned)(X1 - 1 - s->x) * s->sw / s->dw);
                inval_range(row + a, (unsigned long)(b - a + 1) * 4);
            }
            prev_row = sy;
        }
        uint32_t *o = &cap[y * cw];
        int X0 = cx < s->x ? s->x : cx, X1 = cx + cw > s->x + (int)s->dw ? s->x + (int)s->dw : cx + cw;
        if (s->sw == s->dw && X1 > X0) {
            // Unity: one block copy per row. GPU frames are Normal
            // non-cacheable, where one 4-byte load per pixel cost ~2 ms per
            // render at 96 px; 16-byte loads cut the bus transactions by 4.
            copy_px(o + (X0 - cx), row + (X0 - s->x), X1 - X0);
            for (int x = 0; x < X0 - cx; x++) o[x] = o[X0 - cx];             // clamp at the plane's edges
            for (int x = X1 - cx; x < cw; x++) o[x] = o[X1 - cx - 1];
            continue;
        }
        for (int x = 0; x < cw; x++) {
            int X = cx + x;
            if (X < s->x) X = s->x;
            if (X >= s->x + (int)s->dw) X = s->x + (int)s->dw - 1;
            int sx = (int)((unsigned)(X - s->x) * s->sw / s->dw);
            o[x] = row[sx];                               // (gp_render ignores the top byte)
        }
    }
    return 1;
}

static void render(void)
{
    CRUMB("pointer: render %u: style %d", (unsigned)P.renders, g_ready);
    if (!g_ready) build_style();
    if (!g_ready) return;
    CRUMB("pointer: style ok (gp %p, %u bytes)", (void *)gp, (unsigned)sizeof *gp);
    uint64_t t0 = us_now();
    float dt = P.last_render_us ? (float)(t0 - P.last_render_us) / 1e6f : 1 / 60.0f;
    P.last_render_us = t0;
    int px = (int)P.x, py = (int)P.y;
    gp_step(&G, P.x, P.y, dt);
    int cx, cy, cw, ch;
    gp_cap_rect(&G, px, py, &cx, &cy, &cw, &ch);
    CRUMB("pointer: step ok, capture %d,%d %dx%d", cx, cy, cw, ch);
    uint64_t tc = us_now();
    int have = capture(cx, cy, cw, ch);
    P.cap_us_sum += us_now() - tc;
    CRUMB("pointer: capture %d", have);
    gp_render(&G, have ? cap : 0, cw, ch);
    CRUMB("pointer: glass ok");
    // the drawn box on screen, clipped (right edge: hvs.c crops)
    int sx = px - G.hx - G.margin + G.bx0, sy = py - G.hy - G.margin + G.by0;
    int fx = G.bx0, fy = G.by0, w = G.bx1 - G.bx0, h = G.by1 - G.by0;
    if (sx < 0) { fx -= sx; w += sx; sx = 0; }
    if (sy < 0) { fy -= sy; h += sy; sy = 0; }
    if (sy + h > SCR_H) h = SCR_H - sy;
    if (w <= 0 || h <= 0 || sx >= SCR_W) { hide_plane(); return; }
    int pitch = (w + 3) & ~3;
    uint32_t *b = pbuf[pcur ^= 1];
    for (int y = 0; y < h; y++) memcpy(b + y * pitch, &G.frame[(fy + y) * G.W + fx], (size_t)w * 4);
    dcache_clean_range(b, (unsigned long)h * (unsigned long)pitch * 4);
    hvs_set_overlay_argb(SLOT_POINTER, 1);
    hvs_set_overlay(SLOT_POINTER, b, (unsigned)w, (unsigned)h, (unsigned)pitch * 4, sx, sy);
    CRUMB("pointer: plane set %d,%d %dx%d", sx, sy, w, h);
    P.drawn = 1;
    P.dirty = 0;
    uint32_t us = (uint32_t)(us_now() - t0);
    P.renders++; P.render_us_sum += us;
    if (us > P.render_us_max) P.render_us_max = us;
}

static int claim_next;                      // pointer_remote(1): the next presenter owns it

void pointer_remote(int on)
{
    USB_GUARD;
    st_log("pointer: remote %s", on ? "on (the next program to present gets it)" : "off");
    if (on) claim_next = 1;
    else { P.on = 0; P.owner = 0; claim_next = 0; hide_plane(); }
}

void pointer_present(struct prog *p)
{
    USB_GUARD;
    P.last_present_us = us_now();
    if (claim_next && p) {
        claim_next = 0;
        P.owner = p; P.on = 1; P.hidden = 0; P.dirty = 1;
        P.flags = PIN_POINTER_HIDE_ON_PAD | PIN_POINTER_HIDE_ON_KEY; P.idle_ms = 5000; P.speed_pct = 100;
        P.last_move_us = us_now();
        st_log("pointer: on for %s (remote)", p->id);
    }
    if (!P.on) { hide_plane(); return; }
    if (!showing(p)) {
        static uint64_t last_why;
        if (P.owner != p && (!last_why || P.last_present_us - last_why > 5000000)) {   // why it isn't drawn (rarely)
            last_why = P.last_present_us;
            st_log("pointer: not drawn: %s presents, owner %s", p ? p->id : "-", P.owner ? P.owner->id : "-");
        }
        hide_plane();
        return;
    }
    // At rest only the picture under the glass can change: refresh that at
    // 15 Hz instead of every frame (moving or just changed: every frame).
    static unsigned rest;
    if (P.drawn && !P.dirty && !(gp && gp_moving(gp)) && (++rest & 3)) return;
    int first = !P.renders;
    render();
    if (first) st_log("pointer: first frame at %d,%d (%u us, %s)", (int)P.x, (int)P.y, (unsigned)P.render_us_max,
                      P.cap_fallbacks ? "frosted only" : "refracting");
}

void pointer_tick(struct prog *front)
{
    USB_GUARD;
    if (!P.on) return;
    input_hiding();
    if (!showing(front)) { if (P.drawn) { hide_plane(); hvs_refresh(); } return; }
    // a program that doesn't present every frame: move it ourselves
    uint64_t now = us_now();
    if ((P.dirty || (gp && gp_moving(gp)) || !P.drawn) && now - P.last_present_us > 25000 && now - P.last_render_us > 15000) {
        render();
        hvs_refresh();
    }
}

void pointer_owner_gone(struct prog *p)
{
    USB_GUARD;
    if (!p || P.owner != p) return;
    P.on = 0;
    P.owner = 0;
    hide_plane();
}

int pointer_perf_json(char *b, int n)
{
    USB_GUARD;
    unsigned r = P.renders ? P.renders : 1;
    return snprintf(b, (size_t)n, "{\"on\":%d,\"visible\":%d,\"renders\":%u,\"avg_us\":%u,\"capture_avg_us\":%u,"
                    "\"frost_avg_us\":%u,\"glass_avg_us\":%u,\"bend_avg_us\":%u,\"max_us\":%u,\"no_capture\":%u,\"touch_reports\":%u,\"touch_ignored\":%u,\"pad_hides\":%u,\"key_hides\":%u,\"idle_hides\":%u,\"pad_button_hides\":%u,\"pad_axis_hides\":%u}",
                    P.on, P.on && !P.hidden, (unsigned)P.renders,
                    (unsigned)(P.render_us_sum / r), (unsigned)(P.cap_us_sum / r),
                    (unsigned)(gp ? gp->t_us[0] / r : 0), (unsigned)(gp ? gp->t_us[1] / r : 0), (unsigned)(gp ? gp->t_us[2] / r : 0),
                    (unsigned)P.render_us_max, (unsigned)P.cap_fallbacks, P.touch_reports,P.touch_ignored,P.pad_hides,P.key_hides,P.idle_hides,P.pad_button_hides,P.pad_axis_hides);
}

// ---- ABI --------------------------------------------------------------
int pointer_abi_show(uint32_t on)
{
    USB_GUARD;
    if (!cur) return PIN_E_INVAL;
    if (on) {
        if (P.owner != cur) {                      // a new owner starts from the defaults
            P.flags = PIN_POINTER_HIDE_ON_PAD | PIN_POINTER_HIDE_ON_KEY;
            P.idle_ms = 5000; P.speed_pct = 100;
            if (P.height) { P.height = 0; g_ready = 0; }
        }
        P.owner = cur;
        P.on = 1;
        P.hidden = 1;                              // appears on the first mouse movement
        P.last_move_us = us_now();
        st_log("pointer: on for %s", cur->id);
    } else if (P.owner == cur) {
        P.on = 0;
        P.owner = 0;
        hide_plane();
    }
    return 0;
}

int pointer_abi_set_pos(int32_t x, int32_t y)
{
    USB_GUARD;
    if (P.owner != cur) return PIN_E_ACCES;
    P.x = (float)(x < 0 ? 0 : x > SCR_W - 1 ? SCR_W - 1 : x);
    P.y = (float)(y < 0 ? 0 : y > SCR_H - 1 ? SCR_H - 1 : y);
    if (gp) gp->have_pos = 0;                      // a jump, not a swipe: no jelly
    P.dirty = 1;
    return 0;
}

int pointer_visible_at(int *x, int *y)
{
    USB_GUARD;
    if (!P.on || P.hidden || !P.drawn) return 0;
    *x = (int)P.x; *y = (int)P.y;
    return 1;
}

int pointer_abi_get(struct pin_pointer_state *o)
{
    USB_GUARD;
    if (!o) return PIN_E_INVAL;
    memset(o, 0, sizeof *o);
    o->x = (int32_t)P.x; o->y = (int32_t)P.y;
    o->buttons = P.buttons;
    o->visible = (uint32_t)(P.owner == cur && P.on && !P.hidden);
    return 0;
}

int pointer_abi_config(const struct pin_pointer_config *c)
{
    USB_GUARD;
    if (!c || c->size < 20) return PIN_E_INVAL;
    if (P.owner != cur) return PIN_E_ACCES;        // pointer_show first
    uint32_t old_flags = P.flags, old_h = P.height;
    P.flags = c->flags & 15u;
    P.idle_ms = c->idle_hide_ms > 600000 ? 600000 : c->idle_hide_ms;
    P.speed_pct = c->speed_pct ? (c->speed_pct > 1000 ? 1000 : c->speed_pct) : 100;
    P.height = c->height_px;
    if (((old_flags ^ P.flags) & PIN_POINTER_NO_JELLY) || old_h != P.height) g_ready = 0;
    return 0;
}

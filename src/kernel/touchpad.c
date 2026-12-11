// touchpad.c - the DualShock 4 touchpad as a mouse (see touchpad.h).
// DS4 input report 0x01 (USB layout): [7] bit 1 = pad click, [10..11]
// timestamp (5.33 us units), [33] touch packets, [35..38] and [39..42] the
// two fingers: byte 0 bit 7 = not touching, bits 0..6 = tracking id, then
// 12-bit x and 12-bit y. GPL-2.0-or-later. Agent G.
#include <string.h>
#include "touchpad.h"

#define TAP_MS       250      // a touch shorter than this ...
#define TAP_TRAVEL   40       // ... that moved less than this (touch units) is a tap
#define JITTER       1        // |dx| + |dy| at or under this: a resting finger
#define WHEEL_STEP   48       // touch units of two-finger drag per wheel click

void tpad_init(struct tpad *t)
{
    memset(t, 0, sizeof *t);
    t->cfg.natural_scroll = 1;
    t->cfg.speed_pct = 100;
}

static int iabs(int v) { return v < 0 ? -v : v; }

// Gain in 1/256: 1.0 for slow, precise moves, rising to 3.0 for fast swipes
// (speed in touch units per ms; a slow drag is ~0.3, a fast swipe 3+).
static int gain(int dist, uint32_t dt_us)
{
    if (!dt_us) dt_us = 4000;                         // unknown: assume 250 Hz
    int v100 = (int)((uint64_t)dist * 100000 / dt_us);  // units/ms x 100
    if (v100 <= 50) return 256;
    if (v100 >= 300) return 768;
    return 256 + (v100 - 50) * 512 / 250;
}

static void finger(const uint8_t *p, struct tp_finger *f)
{
    f->on = !(p[0] & 0x80);
    f->id = p[0] & 0x7F;
    f->x = p[1] | ((p[2] & 0x0F) << 8);
    f->y = (p[2] >> 4) | (p[3] << 4);
}

int tpad_release(struct tpad *t, struct tp_ev *e)
{
    memset(e, 0, sizeof *e);
    e->up = (uint8_t)t->held;
    t->held = 0;
    t->f[0].on = t->f[1].on = 0;
    t->ref_ok[0] = t->ref_ok[1] = 0;
    t->touching = 0; t->wheel_acc = 0;
    return e->up != 0;
}

static int touch_sample(struct tpad *t,const struct tp_finger f[2],int click,
                        uint32_t dt_us,uint32_t now_ms,struct tp_ev *e)
{
    memset(e,0,sizeof *e);
    int nf = f[0].on + f[1].on;

    // the touch as a whole (taps)
    if (nf && !t->touching) {
        t->touching = 1; t->max_fingers = 0; t->travel = 0; t->clicked = 0;
        t->touch_start_ms = now_ms; t->wheel_acc = 0;
    }
    if (nf > t->max_fingers) t->max_fingers = nf;

    // pad click: right with two fingers down, else left; released as pressed
    if (click && !t->held) {
        t->held = nf >= 2 ? 2 : 1;
        e->down |= (uint8_t)t->held;
        t->clicked = 1;
    } else if (!click && t->held) {
        e->up |= (uint8_t)t->held;
        t->held = 0;
    }

    // a finger that is new, lifted or re-identified gets a fresh reference: no jumps
    for (int i = 0; i < 2; i++)
        if (!f[i].on || !t->f[i].on || f[i].id != t->f[i].id) t->ref_ok[i] = 0;

    if (nf == 1) {
        int i = f[0].on ? 0 : 1;
        if (!t->ref_ok[i]) { t->ref_ok[i] = 1; t->rx[i] = f[i].x; t->ry[i] = f[i].y; }
        else {
            int dx = f[i].x - t->rx[i], dy = f[i].y - t->ry[i];
            if (iabs(dx) + iabs(dy) > JITTER) {
                t->travel += iabs(dx) + iabs(dy);
                int g = gain(iabs(dx) + iabs(dy), dt_us) * t->cfg.speed_pct / 100;
                int px = dx * g + t->remx, py = dy * g + t->remy;
                e->dx = px / 256; e->dy = py / 256;
                t->remx = px - e->dx * 256; t->remy = py - e->dy * 256;
                t->rx[i] = f[i].x; t->ry[i] = f[i].y;
            }
        }
    } else if (nf == 2) {
        // both fingers: the wheel from the vertical drag of their midpoint
        int my = (f[0].y + f[1].y) / 2;
        if (t->ref_ok[0] && t->ref_ok[1]) {
            int dy = my - (t->ry[0] + t->ry[1]) / 2;
            t->travel += iabs(dy);
            t->wheel_acc += t->cfg.natural_scroll ? dy : -dy;
            while (t->wheel_acc >= WHEEL_STEP) { e->wheel++; t->wheel_acc -= WHEEL_STEP; }
            while (t->wheel_acc <= -WHEEL_STEP) { e->wheel--; t->wheel_acc += WHEEL_STEP; }
        }
        for (int i = 0; i < 2; i++) { t->ref_ok[i] = 1; t->rx[i] = f[i].x; t->ry[i] = f[i].y; }
        t->remx = t->remy = 0;
    }

    // all fingers lifted: a short, still touch without a pad click is a tap
    if (!nf && t->touching) {
        t->touching = 0;
        if (!t->clicked && now_ms - t->touch_start_ms < TAP_MS && t->travel < TAP_TRAVEL && !t->held) {
            int b = t->max_fingers >= 2 ? 2 : (t->cfg.tap_click ? 1 : 0);
            if (b) { e->down |= (uint8_t)b; e->up |= (uint8_t)b; }
        }
    }
    t->f[0] = f[0]; t->f[1] = f[1];
    return e->dx || e->dy || e->wheel || e->down || e->up;
}

// Process every declared sample in wire order (USB up to3, Bluetooth up to4).
// A zero count means no new touch sample, not an invented finger release.
int tpad_ds4(struct tpad *t,const uint8_t *d,unsigned n,uint32_t now_ms,struct tp_ev *e)
{
    memset(e,0,sizeof *e);
    if(!d||n<34||d[0]!=1)return 0;
    unsigned count=d[33],available=(n-34)/9;if(available>4)available=4;
    if(count>available)return 0;
    uint16_t ts=(uint16_t)(d[10]|d[11]<<8);
    uint32_t dt=t->ts_ok?(uint32_t)(uint16_t)(ts-t->ts)*16/3:0;
    t->ts=ts;t->ts_ok=1;
    int click=(d[7]&2)!=0;
    if(!count){struct tp_finger previous[2]={t->f[0],t->f[1]};return touch_sample(t,previous,click,dt,now_ms,e);}
    for(unsigned i=0;i<count;i++){
        const uint8_t *record=d+34+i*9;struct tp_finger f[2];struct tp_ev part;
        finger(record+1,f);finger(record+5,f+1);
        // Common button state describes the latest sample. Earlier records
        // must not choose a two-finger click using an obsolete contact count.
        int sample_click=i+1==count?click:t->held!=0;
        touch_sample(t,f,sample_click,dt/count,now_ms,&part);
        e->dx+=part.dx;e->dy+=part.dy;e->wheel+=part.wheel;e->down|=part.down;e->up|=part.up;
    }
    return e->dx||e->dy||e->wheel||e->down||e->up;
}

#ifndef HOST
// ---- kernel glue -------------------------------------------------------
#include "gamepad.h"
#include "kernel.h"
#include "loader.h"
#include "storage_int.h"
#include <stdio.h>
#include "vinput.h"
#include "inputdev.h"
#include "pointer.h"

static struct tpad pads[PAD_MAX];
static uint8_t inited[PAD_MAX];

// The program in front takes the touchpad (manifest "touchpad": "app")?
// Looked up again only when the front program changes.
static uint32_t front_touch_policy;
void touchpad_foreground_frame(void)
{
    static char last[72];
    static uint32_t last_generation = UINT32_MAX;
    const char *id = 0;
    if (loader_front(&id) < 0 || !id) id = "";
    uint32_t generation = games_generation();
    if (generation != last_generation || strcmp(id, last)) {
        snprintf(last, sizeof last, "%s", id);
        game_info_t gi;
        int i = id[0] ? games_find(id) : -1;
        int takes = i >= 0 && !games_internal(i, &gi, 0, 0, 0) && !strcmp(gi.touchpad, "app");
        __atomic_store_n(&front_touch_policy, (uint32_t)takes, __ATOMIC_RELEASE);
        last_generation = generation;
    }
}
static int front_takes_touch(void)
{
    return (int)__atomic_load_n(&front_touch_policy, __ATOMIC_ACQUIRE);
}

int touchpad_mouse_enabled(void){return !front_takes_touch();}

static void deliver(int slot,const struct tp_ev *e)
{
    inputdev_pad_mouse(slot,e->dx,e->dy,e->wheel,e->down,e->up);
    for (int b = 0; b < 2; b++)
        if (e->down & (1u << b)) vinput_hw_mouse(VEV_MOUSE_BUTTON, b, 1, 0);
    if (e->dx || e->dy) vinput_hw_mouse(VEV_MOUSE_MOVE, 0, e->dx, e->dy);
    if (e->wheel) vinput_hw_mouse(VEV_MOUSE_WHEEL, 0, e->wheel, 0);
    for (int b = 0; b < 2; b++)
        if (e->up & (1u << b)) vinput_hw_mouse(VEV_MOUSE_BUTTON, b, 0, 0);
}

void gamepad_touch_hook(int slot, const uint8_t *d, unsigned n)
{
    if (slot < 0 || slot >= PAD_MAX) return;
    struct tpad *t = &pads[slot];
    if (!inited[slot]) { tpad_init(t); inited[slot] = 1; }
    // Publish mouse capability even for a stationary/no-touch report, so
    // player consumers can establish a baseline before the first movement.
    inputdev_pad_mouse(slot,0,0,0,0,0);
    int speed=inputdev_pad_touch_speed(slot);
    if(t->cfg.speed_pct!=speed) {
        t->cfg.speed_pct=speed;
        t->remx=t->remy=0; // no remainder from the previous scale
    }
    struct tp_ev e;
    if (front_takes_touch()) { pointer_touch_contact(slot,0); if (tpad_release(t, &e)) deliver(slot,&e); return; }
    uint32_t now_ms = (uint32_t)(read_cntpct() * 1000 / read_cntfrq());
    int moved=tpad_ds4(t, d, n, now_ms, &e);
    // A valid sample (including no new sample) can keep touch modality alive.
    if(d && n>=34 && d[0]==1 && d[33]<=(n-34)/9 && d[33]<=4)
        pointer_touch_contact(slot,t->touching);
    if(moved)deliver(slot,&e);
}

void gamepad_touch_gone(int slot)
{
    if (slot < 0 || slot >= PAD_MAX || !inited[slot]) return;
    struct tp_ev e;
    pointer_touch_contact(slot,0);
    if (tpad_release(&pads[slot], &e)) deliver(slot,&e);
    inited[slot] = 0;
}
#endif

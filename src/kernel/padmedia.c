// padmedia.c - see padmedia.h. Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#include <string.h>
#include "padmedia.h"
#include "pin_abi.h"

#define SLOTS 8
enum { K_START, K_BACK };

struct slot {
    int held[2];            // Start / Select physically down
    int deferred[2];        // its press is held back (the game hasn't seen it)
    uint32_t t0[2];         // when it was pressed
    int combo;              // Start + Select engaged: combo buttons are ours
    int engaged;            // this hold has been a combo (its Start / Select releases are swallowed)
    uint32_t swallow;       // buttons whose release is ours (bit = code)
    int vol_dir;            // LT / RT held in the combo: -1 / +1
    uint32_t vol_next;      // next repeat
    int32_t trig[2];        // last LT / RT axis value seen, and whether one was swallowed
    int trig_swallowed[2];
};
static struct slot S[SLOTS];

void padmedia_reset_slot(unsigned slot) { if(slot<SLOTS)memset(&S[slot],0,sizeof S[slot]); }
void padmedia_reset(void) { memset(S, 0, sizeof S); }

static int which(uint16_t code) { return code == PIN_PAD_START ? K_START : code == PIN_PAD_BACK ? K_BACK : -1; }
static uint16_t code_of(int k) { return k == K_START ? PIN_PAD_START : PIN_PAD_BACK; }

static void emit_btn(const struct padmedia_io *io, int slot, uint16_t code, int down)
{
    struct pm_event e = { PM_BUTTON, (uint8_t)slot, code, down };
    io->emit(io->ctx, &e);
}

static void flush(const struct padmedia_io *io, int slot, int k)    // a held-back press goes to the game
{
    struct slot *s = &S[slot];
    if (!s->deferred[k]) return;
    s->deferred[k] = 0;
    emit_btn(io, slot, code_of(k), 1);
}

static void flush_all(const struct padmedia_io *io, int slot)
{
    struct slot *s = &S[slot];
    // in press order
    int first = s->deferred[K_START] && s->deferred[K_BACK] && (int32_t)(s->t0[K_BACK] - s->t0[K_START]) < 0 ? K_BACK : K_START;
    flush(io, slot, first);
    flush(io, slot, !first);
}

static void combo_end(const struct padmedia_io *io, int slot)
{
    struct slot *s = &S[slot];
    s->combo = 0;
    s->vol_dir = 0;
    for (int t = 0; t < 2; t++)                          // the game's trigger axes catch up
        if (s->trig_swallowed[t]) {
            s->trig_swallowed[t] = 0;
            struct pm_event e = { PM_AXIS, (uint8_t)slot, (uint16_t)(PIN_PAD_AXIS_LT + t), s->trig[t] };
            io->emit(io->ctx, &e);
        }
}

void padmedia_input(const struct padmedia_io *io, const struct pm_event *e, uint32_t now, int active)
{
    // Removal cancels delayed presses/repeats; never resurrect a departed player.
    if (e->slot < SLOTS && e->type == 4) memset(&S[e->slot],0,sizeof S[e->slot]);
    if (e->slot >= SLOTS || (e->type != PM_BUTTON && e->type != PM_AXIS)) { io->emit(io->ctx, e); return; }
    struct slot *s = &S[e->slot];
    if (e->type == PM_AXIS) {
        int t = e->code == PIN_PAD_AXIS_LT ? 0 : e->code == PIN_PAD_AXIS_RT ? 1 : -1;
        if (t >= 0) {
            s->trig[t] = e->value;
            if (s->combo) { s->trig_swallowed[t] = 1; return; }
        }
        io->emit(io->ctx, e);
        return;
    }
    int k = which(e->code), down = e->value != 0;
    if (k >= 0) {
        if (down) {
            if (s->held[k]) return;                       // a repeat: nothing new
            s->held[k] = 1;
            if (active && (s->held[!k] || s->combo)) {   // the partner is down: a combo
                if (s->deferred[!k]) s->deferred[!k] = 0; // ... and the game never saw it
                s->combo = s->engaged = 1;
                return;
            }
            if (!active) { emit_btn(io, e->slot, e->code, 1); return; }
            s->deferred[k] = 1;
            s->t0[k] = now;
            return;
        }
        if (!s->held[k]) { io->emit(io->ctx, e); return; }
        s->held[k] = 0;
        if (s->engaged) {                                 // part of a combo: ours
            if (s->combo) combo_end(io, e->slot);         // the combo needs both
            if (!s->held[!k]) s->engaged = 0;
            return;
        }
        if (s->deferred[k]) flush(io, e->slot, k);        // a tap: down then up, now
        emit_btn(io, e->slot, e->code, 0);
        return;
    }
    // any other button
    uint32_t bit = e->code < 32 ? 1u << e->code : 0;
    if (s->combo && active && down) {
        uint32_t cmd = 0;
        int step = 0;
        switch (e->code) {
        case PIN_PAD_RB: cmd = PIN_MEDIA_CMD_NEXT; break;
        case PIN_PAD_LB: cmd = PIN_MEDIA_CMD_PREV; break;
        case PIN_PAD_A: cmd = PIN_MEDIA_CMD_TOGGLE; break;
        case PIN_PAD_LT: cmd = PIN_MEDIA_CMD_VOLUME; step = -1; break;
        case PIN_PAD_RT: cmd = PIN_MEDIA_CMD_VOLUME; step = 1; break;
        default: break;
        }
        if (cmd) {
            s->swallow |= bit;
            io->command(io->ctx, cmd, step);
            if (step) { s->vol_dir = step; s->vol_next = now + PADMEDIA_REPEAT_MS; }
            return;
        }
    }
    if (!down && (s->swallow & bit)) {                    // the release of a combo button
        s->swallow &= ~bit;
        if ((e->code == PIN_PAD_LT && s->vol_dir < 0) || (e->code == PIN_PAD_RT && s->vol_dir > 0)) s->vol_dir = 0;
        return;
    }
    if (s->deferred[K_START] || s->deferred[K_BACK]) flush_all(io, e->slot);   // keep the order
    io->emit(io->ctx, e);
}

void padmedia_tick(const struct padmedia_io *io, uint32_t now, int active)
{
    for (int i = 0; i < SLOTS; i++) {
        struct slot *s = &S[i];
        for (int k = 0; k < 2; k++)
            if (s->deferred[k] && (!active || (int32_t)(now - s->t0[k]) >= PADMEDIA_WINDOW_MS)) flush(io, i, k);
        if (s->combo && s->vol_dir && active && (int32_t)(now - s->vol_next) >= 0) {
            io->command(io->ctx, PIN_MEDIA_CMD_VOLUME, s->vol_dir);
            s->vol_next = now + PADMEDIA_RATE_MS;
        }
    }
}

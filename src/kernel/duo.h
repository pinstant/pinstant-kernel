// duo.h - Pinstant Duo: two copies of a game at once,
// copy 1 in the game slot on core 1, copy 2 in SLOT_DUO on core 3, each in
// half the screen, each with its own player. os7/DUO-PLAN.md, docs/duo.md.
// GPL-2.0-or-later.
//
// Pair ownership:
//   - A shell launch selects a pair for one opted-in native game.
//   - The game slot is split while Duo runs: copy 1 0x8000_0000 (512 MB),
//     copy 2 0xA000_0000 (512 MB). Programs are static-PIE: same ELF, two bases.
//   - Copy 1 runs on the kernel's foreground thread (core 1), as any game.
//     Copy 2 runs on a second kernel thread that core 3's worker loop takes
//     (duo_take), with interrupts masked; P() names it on core 3.
//   - Both get the foreground-lock table (abi_fg_table): every ABI call holds
//     L_FG, and the long waits (flip latch, GPU fence, sleep) give it up.
//   - Copy 1's planes are the app planes in the left half; copy 2's go to
//     the HVS view set in the right half. Each sees its half as the screen.
//   - Input: copy k's player 0 is OS player (k + 1); it sees no other player.
#ifndef DUO_H
#define DUO_H
#include <stdint.h>

#define DUO_SPLIT_SIDE    0      // side by side (default): two 960x1080 halves
#define DUO_SPLIT_STACKED 1      // top / bottom: two 1920x540 halves

// ---- pure (host-tested: test/duo_host) ----------------------------------
struct duo_rect { int32_t x, y; uint32_t w, h; };
// Half i (0 = left/top, 1 = right/bottom) of a sw x sh screen.
void duo_half(int split, int i, uint32_t sw, uint32_t sh, struct duo_rect *r);
// The OS player behind a copy's local player: base + local, or -1 when the
// copy does not see that player (only local player 0 is a Duo copy's).
int duo_os_player(unsigned base, unsigned local);

#include "pin_duo_link.h"
void duo_link_reset(int mode);
int duo_link_call(unsigned side, unsigned op, void *buf, unsigned size);
#ifndef DUO_HOST
struct prog;
struct ctx;

int  duo_stacked(void);
void duo_set_stacked(int stacked);   // mini-dash, under L_FG
int  duo_active(void);               // a pair is loaded
int  duo_is(const struct prog *p);   // p is copy 1 or copy 2 of the running pair
int  duo_secondary(const struct prog *p);   // p is copy 2
unsigned duo_player_base(const struct prog *p);   // 0 / 1 (0 for anything else)
int  duo_rect_of(const struct prog *p, struct duo_rect *r);   // 1 + its half, 0 = not Duo
struct prog *duo_core_prog(void);    // on core 3 inside copy 2's thread: copy 2; else 0
int  duo_tables(void);               // hand out the foreground-lock ABI table

// loader.c
void duo_prepare(int mode);
void duo_begin(struct prog *p1, struct prog *p2, int split);   // both loaded: go
void duo_primary_done(struct prog *p1);   // copy 1 ended: end copy 2, tear the pair down
void duo_abort(void);                // copy 2 could not be loaded: cancel the launch
// core 3's worker loop (appthreads_platform.c): run copy 2's thread when due. 1 = it ran.
int  duo_take(struct ctx *loop);
// Give the foreground lock up for a moment inside a wait (no-op unless live).
void duo_relax(void);
void duo_note_frame(const struct prog *p);   // a copy committed a frame (fps in the log and duo_json)
int  duo_json(char *out, int n);     // /v1/debug/duo
#endif
#endif

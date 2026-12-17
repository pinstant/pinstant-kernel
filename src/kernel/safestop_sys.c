// safestop_sys.c - carries out the save-first stop (safestop.h rules,
// safestop_ui.h cards) in the kernel. docs/safe-stop.md. GPL-2.0-or-later.
//
// A stop is asked for from anywhere (the mini-dash, the shell's sys_reboot,
// Ctrl+Alt+Del, a system update) and only noted. It starts at the next pause
// point of whatever program is running, the one place a game can be frozen
// cleanly:
//   game in front     SUSPENDING, freeze, snapshot to the card (the loader's
//                     ordinary card suspend), then safestop_game_frozen()
//   game held in RAM  (the dashboard is in front) written to the card here
//   can't snapshot    quit request with its save window, then safestop_game_exited()
// then the drives are flushed and the console resets, or halts on "Safe to
// unplug". A save that fails stops and asks; nothing is lost silently.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "kernel.h"
#include "loader.h"
#include "loader_int.h"
#include "appthreads.h"
#include "applife.h"
#include "suspend.h"
#include "storage.h"
#include "sysui.h"
#include "sysui_draw.h"
#include "hvs.h"
#include "spin.h"
#include "fb.h"
#include "audio.h"
void st_log(const char *fmt, ...);
const char *sysui_program_title(void);              // loader.c
#include "kbd.h"
#include "chore.h"
#include "watch.h"
#include "guest.h"
#include "scrsave.h"
#include "safestop.h"
#include "safestop_ui.h"
#include "toast.h"

// Real power-off is unproven on the Pi 400 (docs/safe-stop.md, "Power-off
// spike"). Until it is, a shut down ends on the "Safe to unplug" screen.
#ifndef SAFESTOP_TRY_POWEROFF
#define SAFESTOP_TRY_POWEROFF 0
#endif
#define CARD_SLOT 3                                  // the mini-dash's HVS slot (its panel is closed first)

extern struct prog progs[];
static struct safestop S;
static int pend_how, pend_flags;                     // asked for; taken at the next pause point
static char game_title[64];
static char wait_title[64];                          // the game an unattended restart waits for
uint64_t st_ms(void);                                 // storage.c: monotonic ms
static uint64_t deferred_at;                         // st_ms() when the restart was put off
static uint32_t *card_px;

static void beat(void)
{
    chore_fg_beat();                                 // the foreground is alive although no program runs
    watch_beat();                                    // and the program waiting under a card is not "hung"
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
}
static void wait_ms(unsigned ms)
{
    uint64_t u = read_cntpct() + read_cntfrq() / 1000 * ms;
    while (read_cntpct() < u) { }
}

static void card_show(const struct safestop_card *c)
{
    if (!card_px) {
        void *raw = malloc(SSC_W * SSC_H * 4 + 64);
        if (!raw) return;                            // no card: the stop itself goes on
        card_px = (uint32_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
    }
    safestop_card_draw(card_px, c);
    dcache_clean_range(card_px, SSC_W * SSC_H * 4);
    hvs_set_overlay_argb(CARD_SLOT, 1);
    hvs_set_overlay(CARD_SLOT, card_px, SSC_W, SSC_H, SSC_W * 4, ((int)width - SSC_W) / 2, ((int)height - SSC_H) / 2);
    hvs_refresh();
}
static void card_hide(void)
{
    hvs_set_overlay(CARD_SLOT, 0, 0, 0, 0, 0, 0);
    hvs_set_overlay_argb(CARD_SLOT, 0);              // the slot is the mini-dash's: left as found
    hvs_refresh();
}
static int hint_style(void) { return sysui_input_pad() ? 1 + sysui_pad_style() : 0; }

// ---- the end ---------------------------------------------------------------------
static void __attribute__((noreturn)) finish(void)
{
    struct safestop_card c = { SSC_WORKING, S.how, 0, 0, S.unsaved, game_title };
    if (sysui_active()) sysui_overlay_close();
    card_show(&c);
    st_log("safe stop: %s%s", S.how == SAFESTOP_POWEROFF ? "shutting down" : "restarting",
           S.unsaved ? " (a game's resume point was not written)" : "");
    if (!storage_write_flush(15000)) st_log("safe stop: the game card's queued writes did not all finish");
    if (S.how != SAFESTOP_POWEROFF) pi_reboot();     // finishes a tryboot promotion, flushes the system drive, resets
    pi_stop_prepare();                               // the same, without the reset
    if (SAFESTOP_TRY_POWEROFF) pi_poweroff_attempt();   // kernel.c; returns if the power stayed on
    audio_mute(1);
    c.kind = SSC_UNPLUG;
    unsigned prev = 0, k = 0;
    kbd_poll(&prev);
    for (int shown = -1;;) {                         // halted: nothing is written from here on
        beat();
        kbd_poll(&k);
        if ((k & ~prev) & (K_USE | K_FIRE)) pi_reboot();   // "Start again"
        prev = k;
        if (hint_style() != shown) { shown = hint_style(); card_show(&c); }
        else wait_ms(5);
    }
}

// The question (SS_DO_ASK). No timeout: an unattended stop waits rather than lose the game.
static int ask(void)
{
    struct safestop_card c = { SSC_ASK, S.how, S.fail, 0, 0, game_title };
    if (sysui_active()) sysui_overlay_close();
    unsigned prev = 0, k = 0;
    kbd_poll(&prev);                                 // keys held now don't count
    st_log("safe stop: asking (%s)", S.fail == SS_FAIL_NOSNAPSHOT ? "the game can't be suspended"
                                   : S.fail == SS_FAIL_FULL ? "no room for its resume point" : "writing its resume point failed");
    for (int shown = -1;;) {
        beat();
        kbd_poll(&k);
        unsigned edge = k & ~prev;
        prev = k;
        if (edge & (K_LEFT | K_RIGHT)) c.sel ^= 1;
        if (edge & K_ESC) { card_hide(); return SS_ANSWER_BACK; }
        if (edge & (K_USE | K_FIRE)) { card_hide(); return c.sel ? SS_ANSWER_STOP_ANYWAY : SS_ANSWER_BACK; }
        int key = c.sel * 16 + hint_style();
        if (key != shown) { shown = key; card_show(&c); }
        else wait_ms(5);
    }
}

static int fail_of(const struct prog *g)
{
    return suspend_room(g) < 0 ? SS_FAIL_FULL : SS_FAIL_WRITE;
}

// Carry out what the rules say next. Returns when the stop waits for the
// front game (it freezes or exits on its own context) or was cancelled.
static void run(int act)
{
    struct prog *g = &progs[SLOT_GAME];
    for (;;) {
        switch (act) {
        case SS_DO_SUSPEND_FRONT:
            if (sysui_active()) sysui_overlay_close();
            loader_request_suspend();                // to the card; safestop_game_frozen() follows
            return;
        case SS_DO_PERSIST_HELD:
            act = safestop_saved(&S, suspend_persist(g) == 0 ? SS_FAIL_NONE : fail_of(g));
            continue;
        case SS_DO_CLOSE_GAME: {
            struct safestop_card c = { SSC_CLOSING, S.how, 0, 0, 0, game_title };
            if (sysui_active()) sysui_overlay_close();
            card_show(&c);
            if (S.game == SS_GAME_FRONT && cur && cur->slot == SLOT_GAME && cur->state == PROG_RUNNING) {
                loader_request_quit();               // QUIT_REQUEST + 5 s; safestop_game_exited() follows
                return;
            }
            loader_quit_suspended(APPLIFE_QUIT_GRACE_MS);
            act = safestop_closed(&S);
            continue;
        }
        case SS_DO_ASK:
            act = safestop_answer(&S, ask());
            continue;
        case SS_DO_FINISH:
            finish();
        case SS_DO_CANCELLED:
            st_log("safe stop: cancelled, nothing stops");
            card_hide();
            return;
        case SS_DO_DEFER: {
            // Unattended (a system update) and the game can't be saved: the
            // restart waits for the game. A notice now, a row in the Status
            // tab until it happens, and safestop_pause_point tries again.
            char body[96];
            snprintf(wait_title, sizeof wait_title, "%s", game_title[0] ? game_title : "the game");
            safestop_wait_text(S.deferred_fail, wait_title, body, sizeof body);
            st_log("safe stop: unattended restart put off (%s): %s stays open", S.deferred_fail == SS_FAIL_NOSNAPSHOT ? "can't be suspended"
                   : S.deferred_fail == SS_FAIL_FULL ? "no room for its resume point" : "writing its resume point failed", wait_title);
            card_hide();
            deferred_at = st_ms();
            toast_post(0, S.deferred_flags & SAFESTOP_F_TIMEOUT ? "Restart waiting" : "Update waiting", body, TOAST_HIGH, TT_NONE, 0);
            return;
        }
        default:
            return;
        }
    }
}

// ---- entry points ----------------------------------------------------------------
void safestop_request_stop(int how, int flags)
{
    if (safestop_busy(&S) || pend_how) {
        if (flags & SAFESTOP_F_FORCE) { st_log("safe stop: asked again while stopping: reset now"); pi_reboot(); }
        return;
    }
    st_log("safe stop: %s asked for", how == SAFESTOP_POWEROFF ? "shut down" : "restart");
    pend_flags = flags;
    __atomic_store_n(&pend_how, how, __ATOMIC_RELEASE);
    if (!cur) {                                      // nothing is running (boot, recovery): no pause point will come
        pend_how = 0; S.how = how; S.state = SS_FINISHING;
        if (spin_live && !smp_on_fg_core()) pi_reboot();   // not the foreground core: no card, as before
        finish();
    }
}
int safestop_pending(void) { return pend_how || safestop_busy(&S); }
// A stop that the next pause point of p would start now: asked for and not
// yet taken, or a PC's put-off restart whose minute is up. The mini-dash's
// paused loop closes for it (abi.c), else it would wait as long as the panel is open.
int safestop_due(const struct prog *p)
{
    if (p != cur || safestop_busy(&S) || (p->slot != SLOT_GAME && p->slot != SLOT_SHELL)) return 0;
    if (__atomic_load_n(&pend_how, __ATOMIC_ACQUIRE)) return 1;
    return S.deferred && (S.deferred_flags & SAFESTOP_F_TIMEOUT) && st_ms() - deferred_at >= SAFESTOP_DEFER_MAX_MS;
}
int safestop_waiting(char *title, int n)
{
    if (!S.deferred) return 0;
    if (title && n > 0) snprintf(title, (size_t)n, "%s", wait_title);
    return S.deferred_fail ? S.deferred_fail : SS_FAIL_WRITE;
}

// From prog_pause_point (loader.c), on the running program's context.
void safestop_pause_point(struct prog *p)
{
    int how = __atomic_load_n(&pend_how, __ATOMIC_ACQUIRE);
    if ((!how && !S.deferred) || safestop_busy(&S) || p != cur) return;
    if (p->slot != SLOT_GAME && p->slot != SLOT_SHELL) {
        // A screensaver, modal app or microapp is on top: it goes first (as
        // holding Home does), and the stop starts at the program under it.
        if (!scrsave_wake_home()) guest_home();
        return;
    }
    struct prog *g = &progs[SLOT_GAME];
    int game = SS_GAME_NONE, can = 0;
    if (p->slot == SLOT_GAME) {
        game = SS_GAME_FRONT;
        can = appthreads_suspendable(p) && p->susp_mode != PIN_SUSPEND_NONE;
        snprintf(game_title, sizeof game_title, "%s", sysui_program_title());
    } else if (g->state == PROG_SUSPENDED && !g->persisted) {
        game = SS_GAME_HELD;
        can = g->susp_mode != PIN_SUSPEND_NONE;
        const char *id = g->egame_id[0] ? g->egame_id : g->id, *dot = strrchr(id, '.');
        snprintf(game_title, sizeof game_title, "%s", dot && dot[1] ? dot + 1 : id);
    } else game_title[0] = 0;
    if (!how && (how = safestop_deferred_timeout(&S, (unsigned long)(st_ms() - deferred_at))) != 0) {
        // A PC's restart (pinctl reboot, a deploy's tryboot or its fallback)
        // waits a minute at most: the game is then closed with its quit
        // window, so it saves what it can itself.
        st_log("safe stop: the restart waited %d s for %s: closing it (its own saves get their window)", SAFESTOP_DEFER_MAX_MS / 1000, wait_title);
        pend_flags = SAFESTOP_F_TOLD;
    } else if (!how) {
        // A restart that was put off: again once no unsaved game is open.
        how = safestop_deferred_due(&S, game);
        if (!how) return;
        st_log("safe stop: the restart that was waiting for %s goes ahead", wait_title);
        pend_flags = S.deferred_flags & SAFESTOP_F_TIMEOUT ? SAFESTOP_F_UNATTENDED | SAFESTOP_F_TIMEOUT : SAFESTOP_F_UNATTENDED;
    }
    pend_how = 0;
    run(safestop_request(&S, how, pend_flags, game, can));
}

// From loader_run_prog: the front game is frozen and its card write was tried.
void safestop_game_frozen(struct prog *p, int write_failed)
{
    if (S.state != SS_SAVING || p->slot != SLOT_GAME) return;
    run(safestop_saved(&S, !write_failed ? SS_FAIL_NONE : fail_of(p)));
}
// From loader_run_prog: a game ended.
void safestop_game_exited(struct prog *p)
{
    if ((S.state != SS_CLOSING && S.state != SS_SAVING) || p->slot != SLOT_GAME) return;
    run(safestop_closed(&S));
}

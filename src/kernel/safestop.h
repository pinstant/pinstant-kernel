// safestop.h - the one save-first way the console stops: shut down, restart,
// a system-update reboot and Ctrl+Alt+Del all go through it, so a running
// game (or one held in memory) reaches the card before the reset.
// The rules are here (pure, host-tested: test/safestop_host); safestop_sys.c
// carries them out. docs/safe-stop.md. GPL-2.0-or-later.
#ifndef SAFESTOP_H
#define SAFESTOP_H

enum { SAFESTOP_RESTART = 1, SAFESTOP_POWEROFF = 2 };
// Request flags.
enum {
    SAFESTOP_F_TOLD  = 1,   // the player was already told what happens to the game (the mini-dash's power screen)
    SAFESTOP_F_FORCE = 2,   // asked again while a stop is under way: reset now (Ctrl+Alt+Del twice)
    SAFESTOP_F_UNATTENDED = 4,   // nobody asked for it at the console (a system update): it never asks and never
                            // loses a game. Where it would ask, it is put off instead (SS_DO_DEFER)
    SAFESTOP_F_TIMEOUT = 8, // with UNATTENDED: a PC asked (pinctl reboot, a deploy's tryboot, its fallback). Put off
                            // at most SAFESTOP_DEFER_MAX_MS, then the game is closed with its quit window (its own
                            // saves), never forever. A system update's restart never has it
};
#define SAFESTOP_DEFER_MAX_MS 60000
// The game the stop has to deal with.
enum { SS_GAME_NONE, SS_GAME_FRONT, SS_GAME_HELD };   // HELD: frozen in memory, not yet on the card
// Why a save did not happen.
enum { SS_FAIL_NONE, SS_FAIL_WRITE, SS_FAIL_FULL, SS_FAIL_NOSNAPSHOT };
enum { SS_IDLE, SS_SAVING, SS_CLOSING, SS_ASKING, SS_FINISHING };
// What the caller does next.
enum {
    SS_DO_NOTHING,          // already under way
    SS_DO_SUSPEND_FRONT,    // SUSPENDING, freeze, snapshot to the card; then safestop_saved()
    SS_DO_PERSIST_HELD,     // write the held game to the card; then safestop_saved()
    SS_DO_CLOSE_GAME,       // quit request with its save window; then safestop_closed()
    SS_DO_ASK,              // tell the player (s->fail) and let them choose; then safestop_answer()
    SS_DO_FINISH,           // flush the drives, then reset or halt (s->how)
    SS_DO_CANCELLED,        // "Go back": nothing stops; the game is where the freeze left it
    SS_DO_FORCE,            // reset now, nothing saved
    SS_DO_DEFER,            // unattended and the game could not be saved: nothing stops; leave a notice
                            // (s->deferred, s->deferred_fail) and try again when safestop_deferred_due()
};
enum { SS_ANSWER_BACK, SS_ANSWER_STOP_ANYWAY };

struct safestop {
    int state, how, flags;
    int game;               // SS_GAME_*
    int fail;               // SS_FAIL_* while asking
    int unsaved;            // the stop went ahead without the game's resume point
    int deferred;           // SAFESTOP_* of an unattended stop that was put off, 0 none
    int deferred_fail;      // SS_FAIL_*: why
    int deferred_flags;     // the put-off request's flags (SAFESTOP_F_TIMEOUT: it doesn't wait forever)
};

int safestop_request(struct safestop *s, int how, int flags, int game, int can_snapshot);
int safestop_saved(struct safestop *s, int fail);      // SS_FAIL_NONE = it is on the card
int safestop_closed(struct safestop *s);               // the game has exited
int safestop_answer(struct safestop *s, int answer);
// An unattended stop that was put off is due again once no unsaved game is
// open (it was closed, or it reached the card since). Returns SAFESTOP_* or 0.
int safestop_deferred_due(const struct safestop *s, int game);
// A put-off stop that may time out (SAFESTOP_F_TIMEOUT), waiting_ms since it was put off: the stop to
// make now with SAFESTOP_F_TOLD (the game is closed with its quit window), 0 = keep waiting.
int safestop_deferred_timeout(struct safestop *s, unsigned long waiting_ms);
static inline int safestop_busy(const struct safestop *s) { return s->state != SS_IDLE; }

// ---- the kernel side (safestop_sys.c) ----
// Ask for a stop: noted, and started at the running program's next pause
// point. Safe to call from any context. With SAFESTOP_F_FORCE a second call
// while one is under way resets at once.
void safestop_request_stop(int how, int flags);
int  safestop_pending(void);
struct prog;
int  safestop_due(const struct prog *p);   // a stop p's next pause point would start now (the mini-dash closes for it)
// An unattended restart is waiting for a game to be closed: its SS_FAIL_*
// (0 = none waiting); title = the game's name.
int  safestop_waiting(char *title, int n);
struct prog;
void safestop_pause_point(struct prog *p);                 // loader.c prog_pause_point
void safestop_game_frozen(struct prog *p, int write_failed);   // loader.c: frozen, card write tried
void safestop_game_exited(struct prog *p);                 // loader.c: a game ended

#endif

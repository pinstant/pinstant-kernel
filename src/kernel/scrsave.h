// scrsave.h - screensavers (docs/screensavers.md): the idle timer, launching
// the chosen screensaver over the dashboard, and the instant exit on input.
//
// A screensaver is an app package with "type": "app" and "category":
// "Screen savers" (or "screensaver"). It runs in its own memory slot (SLOT_SAVER) NESTED inside
// the shell's pause point: the shell is frozen where it was, never unloaded,
// so on an unhandled key, button or stick the kernel shows the shell's last frame at
// once, kills the screensaver without asking it, and the shell carries on.
// GPL-2.0-or-later (this project).
#ifndef SCRSAVE_H
#define SCRSAVE_H

#include <stdint.h>
#include <stddef.h>

// ---- pure part (no kernel calls; test/scrsave_host drives it) ----------

#define SCRSAVE_DEFAULT_MIN 5           // idle timeout when there is no config
#define SCRSAVE_AXIS_DZ     8000        // stick/trigger counts as input past this (of 32767)
#define SCRSAVE_MOUSE_PX    12          // mouse travel (|dx| + |dy|) that counts as input ...
#define SCRSAVE_MOUSE_MS    1000        // ... within this window: jitter and empty reports don't

#define SCRSAVE_MAX 64
struct scrsave_rotation {
    int configured, count;
    char id[SCRSAVE_MAX][65];
};
struct scrsave_cfg {
    struct scrsave_rotation rotation[2];  // regular, audio (an explicit [] disables that rotation)
    int  timeout_min;                   // 0 = off; else minutes of idle (1 2 5 10 15 30)
    char choice[72];                    // app id, or "" = random among the installed ones
    // "When music plays" (MUSIC-VIZ-PLAN.md 5): while a media session is PLAYING the idle
    // screensaver is a music visualiser instead. music_on 0 = off (the default);
    // music_choice = its app id, or "" = random among the installed music visualisers.
    int  music_on;
    char music_choice[72];
};

// Parse timeout_min, rotation and audio_rotation. Import the legacy single choices.
// Missing / bad keys keep the defaults. Returns 0 (always fills *c).
int scrsave_cfg_parse(const char *js, size_t n, struct scrsave_cfg *c);

// Does this event count as the user being there (resets idle; wakes a
// running screensaver)? type/value as in struct pin_event. Mouse moves are
// never activity on their own here: see scrsave_mouse_travel. A mouse
// button counts when pressed (a release follows a press), a wheel when it
// turned.
int scrsave_is_activity(int type, int value);

// Mouse travel: adds |dx| + |dy| to *acc (restarted when the last move was
// more than SCRSAVE_MOUSE_MS before now_ms) and returns 1 once it reaches
// SCRSAVE_MOUSE_PX (then starts again). Reports with no movement, a sensor
// jittering a pixel now and then, never get there.
int scrsave_mouse_travel(uint32_t *acc, uint64_t *last_ms, uint64_t now_ms, int dx, int dy);

// Pick one of n candidates for "random": never the previous pick when there
// is another, using the seed. Returns an index 0..n-1 (or -1 when n == 0).
int scrsave_pick(int n, int prev, uint64_t seed);

// Is a manifest category the screensaver one ("Screen savers" or "screensaver", any case)?
int scrsave_category_is_saver(const char *category);

// ---- kernel part --------------------------------------------------------
struct prog;

// abi.c: every event pushed to a program (input or not). value2: a mouse
// move's dy, a wheel's horizontal clicks.
int scrsave_event(struct prog *p, int type, int code, int value, int value2);
// abi.c: every pause point (pump), before the program's lifecycle checks.
// For the shell this may run the screensaver (returns when it has ended).
void scrsave_frame(struct prog *p);
// loader.c: Home / guide pressed. 1 = it woke a screensaver (swallowed).
int  scrsave_wake_home(void);
// Run a screensaver now over the shell (Preview; rc7 proposal
// screensaver_run). id NULL or "" = the configured choice. Must be called on
// the shell's context. Returns its exit code (-9 = woken by input), or < 0
// PIN_E_* when none could run.
int  scrsave_run(struct prog *shell, const char *id, int preview);
int  scrsave_visualiser(struct prog *owner);    // explicit mini-dash action, even when idle start is off
// Shell-side inhibit (rc7 proposal screensaver_inhibit): 1 = no idle launch.
void scrsave_inhibit(struct prog *p, int on);
// 1 while a screensaver is running.
int  scrsave_running(void);
// The running screensaver's package id (a shader saver: the package, not its engine); "" when none.
const char *scrsave_running_id(void);

// ---- background tick (agent D; docs/screensavers.md "Background tick") ---
// An idle screensaver (not a Preview) steps aside every SCRSAVE_TICK_MS from
// its own pause point (prog_park) and the shell's pause point returns with
// PIN_EV_BG_TICK, so the shell can poll the network (web store long-poll,
// phone uploads, downloads). The screensaver keeps the screen: the shell's
// display commits are kept but not shown, and its input isn't read (keys
// stay queued for the screensaver, which wakes on them). The slice ends at
// the shell's next display commit / wait_vsync, or at any pause point after
// SCRSAVE_SLICE_MAX_MS; then the screensaver runs on. A launch, a resume or
// screensaver_inhibit(1) from the shell in its slice ends the screensaver
// first (as a wake). Everything stays on the caller's (foreground) thread.
#define SCRSAVE_EV_BG_TICK    PIN_EV_BG_TICK   // shells; value = ms to the next slice (pin_abi.h, rc10)
#define SCRSAVE_TICK_MS       1000
#define SCRSAVE_SLICE_MAX_MS  100
// 1 while p is the shell in a background slice under a screensaver
// (abi.c: don't show its planes, don't read input for it).
int  scrsave_covers(const struct prog *p);
// abi.c: the shell committed a frame / waited for vsync in its slice: the
// slice ends at this pause point.
void scrsave_slice_done(const struct prog *p);
// abi.c: the shell asks for something that needs the screen (launch,
// resume, inhibit): a screensaver parked under it ends now, as a wake.
void scrsave_wake_for_shell(const struct prog *p);
// An outside request that needs the screen (remote launch / deploy; F's
// remote.c via fg_call): whatever state the screensaver is in - parked under
// the shell's slice (ended now) or running (killed at its next pause point,
// the shell's frame shown at once) - it goes, as a wake.
void scrsave_wake_any(const char *why);
// loader.c: the shell ended (exit, crash, watcher): a parked screensaver is
// torn down without touching the display.
void scrsave_shell_gone(void);

#endif

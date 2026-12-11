// applife.h - the program's own lifecycle requests (sys_request_quit /
// sys_request_suspend, rc9 proposal: docs/app-lifecycle-abi.patch): which
// requests the console accepts. Pure code (no kernel calls), so
// test/applife_host can check every refusal; loader.c fills the state.
// GPL-2.0-or-later (this project). Agent A.
#ifndef APPLIFE_H
#define APPLIFE_H

#include <stdint.h>

enum {
    APPLIFE_GAME = 0,      // a game or a full-screen app (the game slot)
    APPLIFE_MODAL,         // modal app over the frozen dashboard
    APPLIFE_MICRO,         // microapp over the mini-dash
    APPLIFE_SAVER,         // screensaver
    APPLIFE_SHELL,         // the dashboard (or another shell)
    APPLIFE_BACKGROUND,    // background microapp tick
};

#define APPLIFE_INPUT_WINDOW_MS 30000   // a suspend request must follow a press this recent
#define APPLIFE_QUIT_GRACE_MS   5000    // as the mini-dash's Quit

struct applife_state {
    int kind;              // APPLIFE_*
    int susp_mode;         // PIN_SUSPEND_* (0 image, 1 state, 2 none)
    int quitting;          // QUIT_REQUEST already sent (grace running)
    int suspending;        // a suspend requested or under way
    int killing;
    int minidash_open;     // the player is in the mini-dash
    uint64_t now_ms;
    uint64_t last_input_ms;   // 0 = no press since the program started / resumed
    int room;              // 1 = a snapshot fits (card mounted, within the budget)
};

// 0 = accept (or, for quit, already on its way: also 0), else PIN_E_*.
int applife_quit_check(const struct applife_state *s);
int applife_suspend_check(const struct applife_state *s);

// Launching while another game stays resident (suspended in RAM, held
// with Home; later SMP stage 4: still running on core 1): it is first
// suspended to the card, so it survives being evicted, then the launch
// goes ahead and it waits on Home as "Suspended". If it can't be (opted
// out, no space, the snapshot failed) the launch is refused with
// PIN_E_NOSUSPEND until the dashboard asks the player and calls again
// with PIN_LAUNCH_F_QUIT_OK: then it is quit the normal way (QUIT_REQUEST,
// the save window) and the new one starts.
enum {
    SWITCH_GO = 0,         // nothing in the way (or only a copy already on the card)
    SWITCH_PERSIST,        // write its snapshot first, then plan again
    SWITCH_QUIT,           // the player agreed: quit it, then launch
    SWITCH_ASK,            // refuse: PIN_E_NOSUSPEND
};
struct applife_switch {
    int resident;          // a game is in the game slot (suspended / held)
    int same;              // ... and it is the one being launched (it just continues)
    int persisted;         // its current state is on the card already
    int susp_mode;         // PIN_SUSPEND_* of the resident game
    int persist_failed;    // SWITCH_PERSIST was tried and failed (no space, error)
    int quit_ok;           // PIN_LAUNCH_F_QUIT_OK
};
int applife_switch_plan(const struct applife_switch *s);
// The same question before anything is done (PIN_LAUNCH_F_CHECK): would a
// launch be refused with PIN_E_NOSUSPEND? room_rc is suspend_room() of the
// resident game: 0 = its snapshot fits, anything else = it does not.
// 1 = it would ask, 0 = it goes ahead.
int applife_switch_would_ask(const struct applife_switch *s, int room_rc);

// app_suspend_list: every suspended game, the one held in RAM first (merged
// with its card copy, if any), then the card's snapshots newest first.
struct applife_susp {
    char     id[72];
    int      valid;        // resumable now (RAM: always)
    int      reason;       // !valid: PIN_SUSPEND_BAD_*
    int      in_ram;
    uint64_t bytes;        // on the card (0 = RAM only)
    int64_t  created_us;   // unix microseconds (0 unknown)
    int      saves_changed;  // the save folder changed since the suspend (user: ask every time)
};
// items[0..n) = the card's snapshots (reordered in place; room for n + 1).
// Returns the total count; copies entries [first, first + max) to out.
int applife_suspend_list(struct applife_susp *items, int n, const char *ram_key,
                         uint32_t first, struct applife_susp *out, uint32_t max);

#endif

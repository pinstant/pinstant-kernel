// The save-first stop's rules (src/kernel/safestop.c). GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "../../src/kernel/safestop.h"
static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)
int main(void)
{
    struct safestop s;
    // nothing running: straight to the flush, for both kinds of stop
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_POWEROFF, 0, SS_GAME_NONE, 0) == SS_DO_FINISH && s.how == SAFESTOP_POWEROFF && !s.unsaved, "no game: finish");
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, 0, SS_GAME_NONE, 1) == SS_DO_FINISH && s.how == SAFESTOP_RESTART, "no game: restart");
    // a game in front is always suspended to the card first
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_POWEROFF, SAFESTOP_F_TOLD, SS_GAME_FRONT, 1) == SS_DO_SUSPEND_FRONT && safestop_busy(&s), "front game: suspend first");
        CHECK(safestop_saved(&s, SS_FAIL_NONE) == SS_DO_FINISH && !s.unsaved, "saved: finish");
    CHECK(safestop_saved(&s, SS_FAIL_NONE) == SS_DO_NOTHING, "finish happens once");
    memset(&s, 0, sizeof s);
    safestop_request(&s, SAFESTOP_RESTART, 0, SS_GAME_FRONT, 1);
    CHECK(safestop_closed(&s) == SS_DO_FINISH && s.unsaved, "the game ended while being saved: the stop goes on, marked unsaved");
    // a game held in memory (the dashboard is in front) is written first
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, 0, SS_GAME_HELD, 1) == SS_DO_PERSIST_HELD, "held game: write it first");
    CHECK(safestop_saved(&s, SS_FAIL_NONE) == SS_DO_FINISH, "held game written: finish");
    // write fails / card full: ask; Go back cancels the stop and keeps the game
    for (int fail = SS_FAIL_WRITE; fail <= SS_FAIL_FULL; fail++) {
        memset(&s, 0, sizeof s);
        safestop_request(&s, SAFESTOP_POWEROFF, SAFESTOP_F_TOLD, SS_GAME_FRONT, 1);
        CHECK(safestop_saved(&s, fail) == SS_DO_ASK && s.fail == fail, "a failed save asks, even after the power screen");
        CHECK(safestop_request(&s, SAFESTOP_RESTART, 0, SS_GAME_NONE, 0) == SS_DO_NOTHING, "another request while asking changes nothing");
        CHECK(safestop_answer(&s, SS_ANSWER_BACK) == SS_DO_CANCELLED && !safestop_busy(&s) && !s.unsaved, "Go back: nothing stops");
        CHECK(safestop_answer(&s, SS_ANSWER_STOP_ANYWAY) == SS_DO_NOTHING, "no answer is taken twice");
        safestop_request(&s, SAFESTOP_POWEROFF, 0, SS_GAME_HELD, 1);
        safestop_saved(&s, fail);
        CHECK(safestop_answer(&s, SS_ANSWER_STOP_ANYWAY) == SS_DO_FINISH && s.unsaved, "Shut down without saving: finish, marked unsaved");
    }
    // a game that can't be snapshotted: the player is told and chooses ...
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, 0, SS_GAME_FRONT, 0) == SS_DO_ASK && s.fail == SS_FAIL_NOSNAPSHOT, "no snapshot possible: ask (Ctrl+Alt+Del, an update)");
    CHECK(safestop_answer(&s, SS_ANSWER_STOP_ANYWAY) == SS_DO_CLOSE_GAME && s.unsaved, "chosen: close it with its save window");
    CHECK(safestop_saved(&s, SS_FAIL_NONE) == SS_DO_NOTHING, "closing is not saving");
    CHECK(safestop_closed(&s) == SS_DO_FINISH, "it exited: finish");
    memset(&s, 0, sizeof s);
    safestop_request(&s, SAFESTOP_RESTART, 0, SS_GAME_HELD, 0);
    CHECK(safestop_answer(&s, SS_ANSWER_BACK) == SS_DO_CANCELLED && !safestop_busy(&s), "or go back");
    // ... unless the mini-dash's power screen already said so
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_POWEROFF, SAFESTOP_F_TOLD, SS_GAME_FRONT, 0) == SS_DO_CLOSE_GAME && s.unsaved, "told on the power screen: close without asking again");
    CHECK(safestop_closed(&s) == SS_DO_FINISH, "closed: finish");
    // Ctrl+Alt+Del a second time while a stop is stuck: reset now
    memset(&s, 0, sizeof s);
    safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_FORCE, SS_GAME_FRONT, 1);
    CHECK(safestop_busy(&s), "the first Ctrl+Alt+Del saves first");
    CHECK(safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_FORCE, SS_GAME_FRONT, 1) == SS_DO_FORCE, "the second forces the reset");
    CHECK(safestop_request(&s, SAFESTOP_POWEROFF, 0, SS_GAME_FRONT, 1) == SS_DO_NOTHING, "a menu request never forces");
    // ---- unattended (a system update's restart): never asks, never loses a game ----
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED, SS_GAME_NONE, 0) == SS_DO_FINISH, "unattended, no game: restart");
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED, SS_GAME_FRONT, 1) == SS_DO_SUSPEND_FRONT, "unattended, a game that can be saved: save first");
    CHECK(safestop_saved(&s, SS_FAIL_NONE) == SS_DO_FINISH && !s.unsaved && !s.deferred, "saved: restart, nothing waits");
    for (int fail = SS_FAIL_WRITE; fail <= SS_FAIL_FULL; fail++) {
        memset(&s, 0, sizeof s);
        safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED, SS_GAME_HELD, 1);
        CHECK(safestop_saved(&s, fail) == SS_DO_DEFER && !safestop_busy(&s) && s.deferred == SAFESTOP_RESTART && s.deferred_fail == fail && !s.unsaved,
              "unattended and the save failed: put off, no question, the game kept");
        CHECK(safestop_answer(&s, SS_ANSWER_STOP_ANYWAY) == SS_DO_NOTHING, "there is no question to answer");
    }
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED, SS_GAME_FRONT, 0) == SS_DO_DEFER && !safestop_busy(&s) &&
          s.deferred == SAFESTOP_RESTART && s.deferred_fail == SS_FAIL_NOSNAPSHOT, "unattended and the game can't be suspended: put off, the game is not closed");
    // when it is tried again
    CHECK(safestop_deferred_due(&s, SS_GAME_FRONT) == 0 && safestop_deferred_due(&s, SS_GAME_HELD) == 0, "not while the game is open, in front or held unsaved");
    CHECK(safestop_deferred_due(&s, SS_GAME_NONE) == SAFESTOP_RESTART, "due once no unsaved game is open");
    // the player uses the console meanwhile: their own restart asks as usual, and going back keeps the update waiting
    CHECK(safestop_request(&s, SAFESTOP_POWEROFF, 0, SS_GAME_FRONT, 0) == SS_DO_ASK, "an interactive stop still asks");
    CHECK(safestop_deferred_due(&s, SS_GAME_NONE) == 0, "nothing is retried while a stop is under way");
    CHECK(safestop_answer(&s, SS_ANSWER_BACK) == SS_DO_CANCELLED && s.deferred == SAFESTOP_RESTART, "Go back: the update still waits");
    // the retry
    CHECK(safestop_request(&s, safestop_deferred_due(&s, SS_GAME_NONE), SAFESTOP_F_UNATTENDED, SS_GAME_NONE, 0) == SS_DO_FINISH && !s.deferred,
          "the game is closed: the restart goes ahead");
    // a retry that meets another unsaved game waits again
    memset(&s, 0, sizeof s);
    safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED, SS_GAME_FRONT, 0);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED, SS_GAME_HELD, 0) == SS_DO_DEFER && s.deferred, "still not possible: waits again");
    CHECK(safestop_deferred_due(&s, SS_GAME_NONE) && safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED | SAFESTOP_F_FORCE, SS_GAME_NONE, 0) == SS_DO_FINISH, "then goes");
    // a PC's restart (SAFESTOP_F_TIMEOUT) is put off a minute at most, then the game is closed
    memset(&s, 0, sizeof s);
    CHECK(safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED | SAFESTOP_F_TIMEOUT, SS_GAME_FRONT, 0) == SS_DO_DEFER, "a PC's restart over a game that can't be saved: put off");
    CHECK(safestop_deferred_timeout(&s, SAFESTOP_DEFER_MAX_MS - 1) == 0 && s.deferred, "under a minute: still waiting");
    CHECK(safestop_deferred_timeout(&s, SAFESTOP_DEFER_MAX_MS) == SAFESTOP_RESTART && !s.deferred, "a minute: the restart goes ahead");
    CHECK(safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_TOLD, SS_GAME_FRONT, 0) == SS_DO_CLOSE_GAME, "... closing the game with its quit window");
    memset(&s, 0, sizeof s);
    safestop_request(&s, SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED, SS_GAME_FRONT, 0);
    CHECK(safestop_deferred_timeout(&s, 3600000) == 0 && s.deferred, "a system update's restart never times out: it waits for the game");
    puts(fails ? "safe stop: FAILED" : "safe stop: no game, front game, held game, write failure, card full, no-snapshot game, go back, stop anyway, forced reset, unattended put-off and retry PASS");
    return fails != 0;
}

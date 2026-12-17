// sysui_power.c - the mini-dash's confirm screens for the things that end a
// game: Quit game (this file's first half) and the power screen.
// GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "sysui.h"
#include "sysui_draw.h"
#include "sysui_int.h"
#include "safestop_ui.h"

// The notice for a system update's restart that waits for a game: one short
// line, for the toast and the Status tab's row (here so every build of the
// panel has it).
void safestop_wait_text(int fail, const char *title, char *out, int n)
{
    if (!title || !title[0]) title = "the game";
    if (fail == SS_FAIL_NOSNAPSHOT) snprintf(out, (size_t)n, "Restarts when %s is closed", title);
    else snprintf(out, (size_t)n, "%s could not be saved. Close it to restart", title);
}

// ---- Quit game: one question, Cancel first ------------------------------------
// Quitting deletes the game's resume point (loader_run_prog: suspend_delete
// when it ends), which the player can see, so it asks.
static int quit_focus;
int su_quit_hold_note;                   // opened by holding Home on a game that can't leave (sysui_overlay_open_quit)
static void quit_enter(void) { quit_focus = 0; }
static void quit_input(unsigned nav, int ch)
{
    (void)ch;
    su_list_nav(nav, &quit_focus, 2);
    // Opened by holding Home: Cancel / Back go straight back to the game.
    int whole = su_quit_hold_note;
    if (nav & SU_BACK) { su_quit_hold_note = 0; if (whole) su_action(SYSUI_ACT_CLOSED); else su_pop(); return; }
    if (nav & SU_OK) {
        su_quit_hold_note = 0;
        if (quit_focus == 1) su_action(SYSUI_ACT_QUIT);
        else if (whole) su_action(SYSUI_ACT_CLOSED);
        else su_pop();
    }
}
static void quit_draw(struct surf *s, long t)
{
    (void)t;
    char line[96];
    snprintf(line, sizeof line, "Quit %s?", su_title()[0] ? su_title() : "this game");
    su_header(s, "QUIT GAME", line);
    int y = su_para(s, &sysui_f_small, SU_MX, SU_TOP, SU_PW - 2 * SU_MX, 26,
                    su_quit_hold_note
                        ? "It can't wait in the background while it runs. Quit it to go to the dashboard; anything it has not saved itself is lost. Cancel keeps it running."
                        : su_caps() & SYSUI_CAN_SUSPEND
                        ? "Its resume point is deleted, so it starts from the beginning next time. The game's own saves are kept."
                        : "Anything the game has not saved itself is lost.", SU_MIST) + 28;
    y = su_row(s, y, "Cancel", 0, quit_focus == 0, 0);
    su_row(s, y, "Quit game", 0, quit_focus == 1, 0);
    su_hints(s, "[A|Enter] Select [B|Esc] Back");
}
const struct su_page su_page_quit = { "Quit game", quit_enter, quit_input, quit_draw, 0, 0, 0 };

// ---- Shut down: the power screen -----------------------------------------------
// One screen for both ways to stop. With a game open it says what happens to
// the game, and choosing is the confirmation; with none it is just the two
// choices. Either way the stop is the save-first one (safestop.h).
static int power_focus;
static void power_enter(void) { power_focus = 0; }
static void power_input(unsigned nav, int ch)
{
    (void)ch;
    su_list_nav(nav, &power_focus, 2);
    if (nav & SU_BACK) { su_pop(); return; }
    if (nav & SU_OK) su_action(power_focus ? SYSUI_ACT_RESTART : SYSUI_ACT_SHUTDOWN);
}
static void power_draw(struct surf *s, long t)
{
    (void)t;
    char line[224];
    const char *game = su_title();
    int open = game[0] && (su_caps() & (SYSUI_CAN_QUIT | SYSUI_CAN_SUSPEND | SYSUI_CAN_DASHBOARD));
    su_header(s, "POWER", "Shut down");
    if (open && (su_caps() & SYSUI_CAN_SUSPEND))
        snprintf(line, sizeof line, "%s is saved to the card first, so you can carry on from where you are.", game);
    else if (open)
        snprintf(line, sizeof line, "%s can't be suspended, so it is closed first. Anything it has not saved itself is lost.", game);
    else
        snprintf(line, sizeof line, "The console finishes writing, then says when it is safe to unplug.");
    int y = su_para(s, &sysui_f_small, SU_MX, SU_TOP, SU_PW - 2 * SU_MX, 26, line, SU_MIST) + 28;
    y = su_row(s, y, "Shut down", 0, power_focus == 0, 0);
    su_row(s, y, "Restart", 0, power_focus == 1, 0);
    su_hints(s, "[A|Enter] Select [B|Esc] Back");
}
const struct su_page su_page_power = { "Shut down", power_enter, power_input, power_draw, 0, 0, 0 };

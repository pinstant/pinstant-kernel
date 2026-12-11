// test_applife.c - host test of src/kernel/applife.c. GPL-2.0-or-later. Agent A.
#include <stdio.h>
#include <string.h>
#include "applife.h"
#include "pin_abi.h"

static int fails, runs;
#define CHECK(expr, want) do { int got_ = (expr); runs++; \
    if (got_ != (want)) { fails++; printf("FAIL %s:%d: %s = %d, want %d\n", __FILE__, __LINE__, #expr, got_, (want)); } } while (0)

static struct applife_susp card(const char *id, int valid, int reason, int64_t t)
{
    struct applife_susp e;
    memset(&e, 0, sizeof e);
    snprintf(e.id, sizeof e.id, "%s", id);
    e.valid = valid; e.reason = reason; e.created_us = t; e.bytes = 1000;
    return e;
}

static void t_suspend_list(void)
{
    struct applife_susp it[5], out[4];
    // nothing suspended
    CHECK(applife_suspend_list(it, 0, 0, 0, out, 4), 0);
    CHECK(applife_suspend_list(it, 0, "", 0, out, 4), 0);
    // held in RAM only (no card copy): one entry, in_ram, valid, no bytes
    CHECK(applife_suspend_list(it, 0, "g.ram", 0, out, 4), 1);
    CHECK(strcmp(out[0].id, "g.ram"), 0); CHECK(out[0].in_ram, 1); CHECK(out[0].valid, 1);
    CHECK((int)out[0].bytes, 0);
    // card only: newest first, invalid ones listed with their reason
    it[0] = card("a", 1, 0, 100); it[1] = card("b", 0, PIN_SUSPEND_BAD_KERNEL, 300); it[2] = card("c", 1, 0, 200);
    CHECK(applife_suspend_list(it, 3, 0, 0, out, 4), 3);
    CHECK(strcmp(out[0].id, "b"), 0); CHECK(strcmp(out[1].id, "c"), 0); CHECK(strcmp(out[2].id, "a"), 0);
    CHECK(out[0].valid, 0); CHECK(out[0].reason, PIN_SUSPEND_BAD_KERNEL); CHECK(out[1].in_ram, 0);
    // RAM game with a card copy too: merged into one entry, first, valid whatever the card says
    it[0] = card("a", 1, 0, 100); it[1] = card("b", 0, PIN_SUSPEND_BAD_KERNEL, 300); it[2] = card("c", 1, 0, 200);
    CHECK(applife_suspend_list(it, 3, "a", 0, out, 4), 3);
    CHECK(strcmp(out[0].id, "a"), 0); CHECK(out[0].in_ram, 1); CHECK((int)out[0].bytes, 1000);
    CHECK(strcmp(out[1].id, "b"), 0); CHECK(strcmp(out[2].id, "c"), 0);
    it[0] = card("a", 1, 0, 100); it[1] = card("b", 0, PIN_SUSPEND_BAD_GAME, 300);
    CHECK(applife_suspend_list(it, 2, "b", 0, out, 4), 2);
    CHECK(strcmp(out[0].id, "b"), 0); CHECK(out[0].valid, 1); CHECK(out[0].reason, 0);
    // RAM only plus card entries: appended, then sorted first
    it[0] = card("a", 1, 0, 100); it[1] = card("c", 1, 0, 200);
    CHECK(applife_suspend_list(it, 2, "z", 0, out, 4), 3);
    CHECK(strcmp(out[0].id, "z"), 0); CHECK(strcmp(out[1].id, "c"), 0); CHECK(strcmp(out[2].id, "a"), 0);
    // paging: first/max, past the end, count only
    it[0] = card("a", 1, 0, 100); it[1] = card("c", 1, 0, 200);
    memset(out, 0, sizeof out);
    CHECK(applife_suspend_list(it, 2, "z", 1, out, 1), 3);
    CHECK(strcmp(out[0].id, "c"), 0); CHECK(out[1].id[0], 0);
    it[0] = card("a", 1, 0, 100); it[1] = card("c", 1, 0, 200);
    memset(out, 0, sizeof out);
    CHECK(applife_suspend_list(it, 2, "z", 5, out, 4), 3);
    CHECK(out[0].id[0], 0);
    it[0] = card("a", 1, 0, 100);
    CHECK(applife_suspend_list(it, 1, "z", 0, 0, 0), 2);
    // the saves-changed flag travels with a card entry
    it[0] = card("a", 1, 0, 100); it[1] = card("c", 1, 0, 200); it[0].saves_changed = 1;
    CHECK(applife_suspend_list(it, 2, 0, 0, out, 4), 2);
    CHECK(strcmp(out[1].id, "a"), 0); CHECK(out[1].saves_changed, 1); CHECK(out[0].saves_changed, 0);
    // ... but not to the game held in RAM: the card's flag compares the saves with
    // the older snapshot it was resumed from (and games write settings as they stop);
    // the RAM copy is the newest state, so no "saves changed" question for it
    it[0] = card("a", 1, 0, 100); it[1] = card("c", 1, 0, 200); it[0].saves_changed = 1; it[1].saves_changed = 1;
    CHECK(applife_suspend_list(it, 2, "a", 0, out, 4), 2);
    CHECK(strcmp(out[0].id, "a"), 0); CHECK(out[0].in_ram, 1); CHECK(out[0].saves_changed, 0);
    CHECK(strcmp(out[1].id, "c"), 0); CHECK(out[1].saves_changed, 1);
    // equal times keep the card's order
    it[0] = card("p", 1, 0, 50); it[1] = card("q", 1, 0, 50);
    CHECK(applife_suspend_list(it, 2, 0, 0, out, 4), 2);
    CHECK(strcmp(out[0].id, "p"), 0);
    CHECK(applife_suspend_list(0, 0, 0, 0, out, 4), -1);
}

static struct applife_state game(void)
{
    struct applife_state s;
    memset(&s, 0, sizeof s);
    s.kind = APPLIFE_GAME;
    s.susp_mode = PIN_SUSPEND_IMAGE;
    s.now_ms = 100000;
    s.last_input_ms = 99000;     // pressed a second ago ("Save & return" chosen)
    s.room = 1;
    return s;
}

int main(void)
{
    struct applife_state s = game();
    // the codes used are the ABI's
    CHECK(PIN_E_ACCES, -6); CHECK(PIN_E_NOSPC, -8); CHECK(PIN_E_BUSY, -11); CHECK(PIN_E_AGAIN, -17);
#ifdef PIN_E_NOTSUP
    CHECK(PIN_E_NOTSUP, -23);
#endif
    // a game: both accepted
    CHECK(applife_quit_check(&s), 0);
    CHECK(applife_suspend_check(&s), 0);
    // full-screen apps are the game slot too: same rules (APPLIFE_GAME)

    // kinds
    static const int kinds[] = { APPLIFE_MODAL, APPLIFE_MICRO, APPLIFE_SAVER };
    for (int i = 0; i < 3; i++) {
        s = game(); s.kind = kinds[i];
        CHECK(applife_quit_check(&s), 0);                 // quit closes them
        CHECK(applife_suspend_check(&s), -23);            // NOT_SUPPORTED
    }
    s = game(); s.kind = APPLIFE_SHELL;
    CHECK(applife_quit_check(&s), -23);
    CHECK(applife_suspend_check(&s), -23);
    s = game(); s.kind = APPLIFE_BACKGROUND;
    CHECK(applife_quit_check(&s), -23);
    CHECK(applife_suspend_check(&s), -23);

    // opt-out: suspend refused, quit fine
    s = game(); s.susp_mode = PIN_SUSPEND_NONE;
    CHECK(applife_suspend_check(&s), PIN_E_ACCES);
    CHECK(applife_quit_check(&s), 0);
    s = game(); s.susp_mode = PIN_SUSPEND_STATE;      // falls back to the image: allowed
    CHECK(applife_suspend_check(&s), 0);

    // no room / no card
    s = game(); s.room = 0;
    CHECK(applife_suspend_check(&s), PIN_E_NOSPC);

    // can't hold the player up
    s = game(); s.quitting = 1;
    CHECK(applife_suspend_check(&s), PIN_E_BUSY);     // a quit can't become a suspend
    CHECK(applife_quit_check(&s), 0);                 // asking again: fine, nothing changes
    s = game(); s.minidash_open = 1;
    CHECK(applife_suspend_check(&s), PIN_E_BUSY);     // the player's own choice wins
    s = game(); s.suspending = 1;
    CHECK(applife_suspend_check(&s), PIN_E_BUSY);
    CHECK(applife_quit_check(&s), PIN_E_BUSY);
    s = game(); s.killing = 1;
    CHECK(applife_quit_check(&s), PIN_E_BUSY);
    CHECK(applife_suspend_check(&s), PIN_E_BUSY);

    // suspend must follow the player's press
    s = game(); s.last_input_ms = 0;
    CHECK(applife_suspend_check(&s), PIN_E_AGAIN);    // no press since start/resume
    s = game(); s.last_input_ms = s.now_ms - APPLIFE_INPUT_WINDOW_MS;
    CHECK(applife_suspend_check(&s), 0);              // edge: exactly the window
    s.last_input_ms--;
    CHECK(applife_suspend_check(&s), PIN_E_AGAIN);
    s = game(); s.last_input_ms = s.now_ms + 5;       // clock oddity: refuse, don't wrap
    CHECK(applife_suspend_check(&s), PIN_E_AGAIN);
    // quit needs no press (a game may always end itself)
    s = game(); s.last_input_ms = 0;
    CHECK(applife_quit_check(&s), 0);

    // the check before a launch: a held game that fits the card is suspended, not asked about
    struct applife_switch k = { .resident = 1 };
    CHECK(applife_switch_would_ask(&k, 0), 0);                  // room: goes ahead (it is written first)
    CHECK(applife_switch_would_ask(&k, -1), 1);                 // no card / no room: ask
    k.persisted = 1;
    CHECK(applife_switch_would_ask(&k, -1), 0);                 // already on the card
    k.persisted = 0; k.same = 1;
    CHECK(applife_switch_would_ask(&k, -1), 0);                 // the same game continues
    k.same = 0; k.susp_mode = 2;
    CHECK(applife_switch_would_ask(&k, 0), 1);                  // opted out of suspending: ask
    k = (struct applife_switch){0};
    CHECK(applife_switch_would_ask(&k, -1), 0);                 // nothing held
    // launching over a resident game
    struct applife_switch w = {0};
    CHECK(applife_switch_plan(&w), SWITCH_GO);                  // nothing resident
    w.resident = 1; w.same = 1;
    CHECK(applife_switch_plan(&w), SWITCH_GO);                  // the same game: it continues
    w.same = 0;
    CHECK(applife_switch_plan(&w), SWITCH_PERSIST);             // RAM only: to the card first
    w.quit_ok = 1;
    CHECK(applife_switch_plan(&w), SWITCH_PERSIST);             // even if agreed: suspend beats quit
    w.quit_ok = 0; w.persisted = 1;
    CHECK(applife_switch_plan(&w), SWITCH_GO);                  // on the card: evict, launch
    w.persisted = 0; w.persist_failed = 1;
    CHECK(applife_switch_plan(&w), SWITCH_ASK);                 // no space / error: ask
    w.quit_ok = 1;
    CHECK(applife_switch_plan(&w), SWITCH_QUIT);
    w = (struct applife_switch){ .resident = 1, .susp_mode = 2 };
    CHECK(applife_switch_plan(&w), SWITCH_ASK);                 // opted out: ask, no snapshot
    w.quit_ok = 1;
    CHECK(applife_switch_plan(&w), SWITCH_QUIT);
    w = (struct applife_switch){ .resident = 1, .susp_mode = 1 };
    CHECK(applife_switch_plan(&w), SWITCH_PERSIST);             // state tier: try (image fallback)
    CHECK(applife_switch_plan(0), -1);

    CHECK(applife_quit_check(0), -1);
    CHECK(applife_suspend_check(0), -1);

    t_suspend_list();
    printf("applife: %d checks, %d failed\n", runs, fails);
    return fails != 0;
}

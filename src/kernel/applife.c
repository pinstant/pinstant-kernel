// applife.c - see applife.h. Pure: the rules only. GPL-2.0-or-later. Agent A.
//
// Neither request can hold the player up: a quit under way can't become a
// suspend, the player's mini-dash choice wins, and a suspend has to follow
// the player's own press (a program can't push them out on every resume).
#include <stdio.h>
#include <string.h>
#include "applife.h"

#define E_INVAL  (-1)
#define E_ACCES  (-6)
#define E_NOSPC  (-8)
#define E_BUSY   (-11)
#define E_AGAIN  (-17)
#define E_NOTSUP (-23)
#define SUSPEND_NONE 2

int applife_quit_check(const struct applife_state *s)
{
    if (!s) return E_INVAL;
    if (s->kind == APPLIFE_SHELL || s->kind == APPLIFE_BACKGROUND) return E_NOTSUP;   // they just sys_exit
    if (s->killing || s->suspending) return E_BUSY;
    return 0;                                        // games, full-screen apps, modal apps, microapps, screensavers
}

int applife_switch_plan(const struct applife_switch *s)
{
    if (!s) return -1;
    if (!s->resident || s->same || s->persisted) return SWITCH_GO;
    if (s->susp_mode != 2 /* PIN_SUSPEND_NONE */ && !s->persist_failed) return SWITCH_PERSIST;
    return s->quit_ok ? SWITCH_QUIT : SWITCH_ASK;
}

int applife_switch_would_ask(const struct applife_switch *s, int room_rc)
{
    if (!s) return 0;
    struct applife_switch c = *s;
    c.quit_ok = 0;
    c.persist_failed = c.resident && !c.same && !c.persisted && c.susp_mode != 2 /* PIN_SUSPEND_NONE */ && room_rc != 0;
    return applife_switch_plan(&c) == SWITCH_ASK;
}

int applife_suspend_list(struct applife_susp *items, int n, const char *ram_key,
                         uint32_t first, struct applife_susp *out, uint32_t max)
{
    if (!items || n < 0) return -1;
    if (ram_key && ram_key[0]) {
        int k = -1;
        for (int i = 0; i < n; i++) if (!strcmp(items[i].id, ram_key)) k = i;
        if (k < 0) {                                  // in RAM only (opted out, no room, or held with Home)
            k = n++;
            memset(&items[k], 0, sizeof items[k]);
            snprintf(items[k].id, sizeof items[k].id, "%s", ram_key);
        }
        items[k].in_ram = 1;
        items[k].valid = 1;                           // it continues from RAM whatever its card copy says
        items[k].reason = 0;
        // Its card entry's flag compares the saves with that older snapshot
        // (the one it was resumed from; games write settings as they stop):
        // the RAM copy is the newest state, nothing to ask about.
        items[k].saves_changed = 0;
    }
    for (int i = 1; i < n; i++) {                     // RAM first, then newest first (stable)
        struct applife_susp t = items[i];
        int j = i - 1;
        while (j >= 0 && (t.in_ram > items[j].in_ram ||
                          (t.in_ram == items[j].in_ram && t.created_us > items[j].created_us))) {
            items[j + 1] = items[j];
            j--;
        }
        items[j + 1] = t;
    }
    for (uint32_t i = 0; out && i < max && first + i < (uint32_t)n; i++) out[i] = items[first + i];
    return n;
}

int applife_suspend_check(const struct applife_state *s)
{
    if (!s) return E_INVAL;
    if (s->kind != APPLIFE_GAME) return E_NOTSUP;
    if (s->susp_mode == SUSPEND_NONE) return E_ACCES;
    if (s->quitting || s->killing || s->suspending || s->minidash_open) return E_BUSY;
    if (!s->last_input_ms || s->now_ms < s->last_input_ms ||
        s->now_ms - s->last_input_ms > APPLIFE_INPUT_WINDOW_MS) return E_AGAIN;
    if (!s->room) return E_NOSPC;
    return 0;
}

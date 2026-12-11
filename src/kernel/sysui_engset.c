// sysui_engset.c - the mini-dash's Engine settings page (Game tab > Engine
// settings, shown when the running game's engine declares settings; engset.h,
// docs/engine-settings.md). A change applies at once: the engine reads it
// through PES1, and while this page is open the game keeps presenting
// (abi.c overlay_live), so the player sees it behind the panel.
// GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "sysui_int.h"
#include "engset.h"

static int focus, top, pick_open, pick_focus;

static void es_enter(void) { focus = 0; top = 0; pick_open = 0; }

static void es_input(unsigned nav, int ch)
{
    (void)ch;
    const struct engset *s = engset_current();
    if (!s) { su_pop(); return; }                    // the engine went away under the panel
    if (focus >= s->n) focus = s->n - 1;
    const struct engset_def *d = &s->d[focus];
    if (pick_open) {
        if (nav & SU_BACK) { pick_open = 0; su_dirty(); return; }
        su_list_nav(nav, &pick_focus, d->nopt);
        if ((nav & SU_OK) && pick_focus < d->nopt) { engset_set(focus, d->opt[pick_focus].value); pick_open = 0; su_dirty(); }
        return;
    }
    if (nav & SU_BACK) { su_pop(); return; }
    su_list_nav(nav, &focus, s->n);
    d = &s->d[focus];
    int dir = (nav & SU_RIGHT) ? 1 : (nav & SU_LEFT) ? -1 : 0;
    if (d->type == ENGSET_TOGGLE && (dir || (nav & SU_OK))) { engset_change(focus, 1); su_dirty(); }
    else if (dir) { if (engset_change(focus, dir)) su_dirty(); }
    else if ((nav & SU_OK) && d->type == ENGSET_CHOICE) { pick_focus = engset_choice_index(s, focus); pick_open = 1; su_dirty(); }
}

// The chooser: the Settings tab's modal (sysui.c home_draw), for one setting.
static void pick_draw(struct surf *s, const struct engset *es)
{
    const struct engset_def *d = &es->d[focus];
    int n = d->nopt, cur = engset_choice_index(es, focus);
    for (int yy = 0; yy < s->h; yy++)
        for (int xx = 0; xx < s->w; xx++) { uint32_t *p = &s->px[yy * s->stride + xx]; *p = su_mix(*p, SU_VOID, 170); }
    int gap = 8, rh = (s->h - 148) / n - gap;
    if (rh > 54) rh = 54;
    if (rh < 32) rh = 32;
    int boxh = 132 + n * (rh + gap), boxy = (s->h - boxh) / 2;
    if (boxy < 16) boxy = 16;
    su_rrect(s, 24, boxy, SU_PW - 48, boxh, 24, SU_LINE);
    su_rrect(s, 27, boxy + 3, SU_PW - 54, boxh - 6, 21, SU_CARBON);
    su_text(s, &sysui_f_body, 48, boxy + 20, d->label, SU_WHITE, SU_PW - 48);
    for (int i = 0; i < n; i++) {
        int y = boxy + 72 + i * (rh + gap), on = i == pick_focus;
        su_rrect(s, 48, y, SU_PW - 96, rh, 12, on ? SU_RASP_LIGHT : SU_GRAPHITE);
        if (on) su_rrect(s, 51, y + 3, SU_PW - 102, rh - 6, 10, SU_SLATE);
        su_text(s, &sysui_f_body, 68, y + (rh - sysui_f_body.line) / 2, d->opt[i].label, SU_WHITE, SU_PW - 155);
        if (i == cur) su_text(s, &sysui_f_small, SU_PW - 145, y + (rh - sysui_f_small.line) / 2, "Current", SU_MIST, SU_PW - 65);
    }
    su_hint_row(s, 48, boxy + boxh - 36, SU_PW - 48, "[A|Enter] Select [B|Esc] Cancel");
}

static void es_draw(struct surf *s, long t)
{
    (void)t;
    const struct engset *es = engset_current();
    su_header(s, su_title()[0] ? su_title() : "GAME", "Engine settings");
    if (!es) { su_hints(s, "[B|Esc] Back"); return; }
    int y = SU_TOP, bottom = s->h - 100 - 60;
    int visible = (bottom - y) / (SU_ROW_H + SU_ROW_GAP);
    if (visible < 1) visible = 1;
    if (focus < top) top = focus;
    if (focus >= top + visible) top = focus - visible + 1;
    for (int i = top; i < es->n && i < top + visible; i++) {
        char v[48];
        engset_value_text(es, i, v, sizeof v);
        const struct engset_def *d = &es->d[i];
        y = su_row(s, y, d->label, v, i == focus, d->type == ENGSET_CHOICE);
    }
    su_para(s, &sysui_f_small, SU_MX, y + 8, SU_PW - 2 * SU_MX, sysui_f_small.line + 4,
            "Changes apply straight away and are kept for every game this engine runs.", SU_MIST);
    int ty = es->d[focus < es->n ? focus : 0].type;
    su_hints(s, ty == ENGSET_TOGGLE ? "[A|Enter] Change [B|Esc] Back"
              : ty == ENGSET_CHOICE ? "[A|Enter] Choose [<>|<>] Change [B|Esc] Back"
              : "[<>|<>] Adjust [B|Esc] Back");
    if (pick_open) pick_draw(s, es);
}

static unsigned es_sig(void) { return engset_generation() * 33u + (engset_current() ? 1u : 0u); }

const struct su_page su_page_engset = { "Engine settings", es_enter, es_input, es_draw, es_sig, 0, 0 };

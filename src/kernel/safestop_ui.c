// safestop_ui.c - the save-first stop's cards (safestop_ui.h), drawn with the
// mini-dash's kit and the dashboard's button glyphs. GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "safestop_ui.h"
#include "sysui_draw.h"
#include "sysui_int.h"
#include "watch.h"

void safestop_card_draw(uint32_t *px, const struct safestop_card *c)
{
    struct surf s = { px, SSC_W, SSC_H, SSC_W };
    char title[96], body[224];
    const char *game = c->game && c->game[0] ? c->game : "The game";
    const char *verb = c->how == SAFESTOP_POWEROFF ? "Shut down" : "Restart";
    const char *doing = c->how == SAFESTOP_POWEROFF ? "Shutting down" : "Restarting";
    const char *btn1 = 0, *hints = 0;
    char b1[48];
    sysui_fonts_init();
    su_fill(&s, 0, 0, SSC_W, SSC_H, SU_CARBON);
    switch (c->kind) {
    case SSC_CLOSING:
        snprintf(title, sizeof title, "Closing %s", game);
        snprintf(body, sizeof body, "It can't be suspended, so it is asked to save and close. Then the console %s.",
                 c->how == SAFESTOP_POWEROFF ? "shuts down" : "restarts");
        break;
    case SSC_ASK:
        if (c->fail == SS_FAIL_NOSNAPSHOT) {
            snprintf(title, sizeof title, "%s can't be suspended", game);
            snprintf(body, sizeof body, "%s the console closes it. Anything the game has not saved itself is lost.",
                     c->how == SAFESTOP_POWEROFF ? "Shutting down" : "Restarting");
            snprintf(b1, sizeof b1, "Close it and %s", c->how == SAFESTOP_POWEROFF ? "shut down" : "restart");
        } else {
            snprintf(title, sizeof title, "%s could not be saved", game);
            snprintf(body, sizeof body, "%s The game's own saves are already written, but it would start from them, not from where you are now.",
                     c->fail == SS_FAIL_FULL ? "There is not enough room on the card for its resume point."
                                             : "Writing its resume point to the card failed.");
            snprintf(b1, sizeof b1, "%s without saving", verb);
        }
        btn1 = b1;
        hints = "[A|Enter] Select [<>|<>] Choose [B|Esc] Go back";
        break;
    case SSC_UNPLUG:
        snprintf(title, sizeof title, "Safe to unplug");
        snprintf(body, sizeof body, "%s You can unplug the power now, or start the console again.",
                 c->unsaved ? "The console has stopped. The open game's resume point was not saved."
                            : "Everything is saved and the console has stopped.");
        hints = "[A|Enter] Start again";
        break;
    default:
        snprintf(title, sizeof title, "%s", doing);
        snprintf(body, sizeof body, "Finishing what is still being written. Do not unplug the console yet.");
        break;
    }
    su_text(&s, &sysui_f_small, 40, 34, c->kind == SSC_UNPLUG ? "POWER" : c->how == SAFESTOP_POWEROFF ? "SHUT DOWN" : "RESTART", SU_RASP_LIGHT, SSC_W - 40);
    su_text(&s, &sysui_f_title, 40, 62, title, SU_WHITE, SSC_W - 40);
    su_para(&s, &sysui_f_small, 40, 110, SSC_W - 80, 26, body, SU_MIST);
    if (btn1) {
        const char *lbl[2] = { "Go back", btn1 };
        int x = 40;
        for (int i = 0; i < 2; i++) {
            int bw = su_text_w(&sysui_f_body, lbl[i]) + 56, y = 196, bh = 56;
            if (i == c->sel) su_focus_ring(&s, x, y, bw, bh, 28, SU_CARBON);
            su_rrect(&s, x, y, bw, bh, 28, i == c->sel ? SU_RASP_CORE : SU_SLATE);
            su_text(&s, &sysui_f_body, x + 28, y + (bh - sysui_f_body.line) / 2, lbl[i], i == c->sel ? SU_ON_ACCENT : SU_WHITE, x + bw);
            x += bw + 20;
        }
    }
    if (hints) su_hint_row(&s, 40, SSC_H - 40, SSC_W - 40, hints);
    watch_round_corners(px, SSC_W, SSC_H, SSC_W, 28);
}

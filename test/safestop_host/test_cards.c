// Renders the save-first stop's cards (src/kernel/safestop_ui.c) for the
// previews and checks their shape. GPL-2.0-or-later.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/kernel/safestop_ui.h"
#include "../../src/kernel/sysui.h"
#include "../../src/kernel/sysui_draw.h"
#include "../../src/kernel/guest.h"
static int f_pad = 1, f_style = SYSUI_PAD_XBOX, fails;
int sysui_input_pad(void) { return f_pad; }
int sysui_pad_style(void) { return f_style; }
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)
static uint32_t px[SSC_W * SSC_H];
static void shot(const char *name, const struct safestop_card *c)
{
    char path[160];
    safestop_card_draw(px, c);
    CHECK(!(px[0] >> 24) && (px[SSC_W * (SSC_H / 2) + SSC_W / 2] >> 24) == 255, "rounded card: clear corners, solid middle");
    snprintf(path, sizeof path, "build/safestop_%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) { fails++; return; }
    fprintf(f, "P6\n%d %d\n255\n", SSC_W, SSC_H);
    for (int i = 0; i < SSC_W * SSC_H; i++) {            // over a mid grey, as a stand-in for the frame behind
        unsigned a = px[i] >> 24;
        unsigned char rgb[3];
        for (int k = 0; k < 3; k++) rgb[k] = (unsigned char)((((px[i] >> (16 - 8 * k)) & 255) * a + 0x30 * (255 - a)) / 255);
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}
int main(void)
{
    for (int light = 0; light < 2; light++) {
        struct guest_theme th;
        guest_theme_derive(light ? GUEST_THEME_LIGHT : GUEST_THEME_DARK, GUEST_ACCENT_DEFAULT, &th);
        su_pal_from_theme(&th);
        const char *t = light ? "light" : "dark";
        char n[64];
        f_pad = 1; f_style = SYSUI_PAD_XBOX;
        snprintf(n, sizeof n, "working_%s", t); shot(n, &(struct safestop_card){ SSC_WORKING, SAFESTOP_POWEROFF, 0, 0, 0, "Doom" });
        snprintf(n, sizeof n, "restarting_%s", t); shot(n, &(struct safestop_card){ SSC_WORKING, SAFESTOP_RESTART, 0, 0, 0, "" });
        snprintf(n, sizeof n, "closing_%s", t); shot(n, &(struct safestop_card){ SSC_CLOSING, SAFESTOP_POWEROFF, 0, 0, 0, "vkQuake" });
        snprintf(n, sizeof n, "ask_write_%s", t); shot(n, &(struct safestop_card){ SSC_ASK, SAFESTOP_POWEROFF, SS_FAIL_WRITE, 0, 0, "Doom" });
        snprintf(n, sizeof n, "ask_full_%s", t); shot(n, &(struct safestop_card){ SSC_ASK, SAFESTOP_RESTART, SS_FAIL_FULL, 1, 0, "Doom" });
        snprintf(n, sizeof n, "ask_nosnapshot_%s", t); shot(n, &(struct safestop_card){ SSC_ASK, SAFESTOP_POWEROFF, SS_FAIL_NOSNAPSHOT, 0, 0, "vkQuake" });
        snprintf(n, sizeof n, "unplug_%s", t); shot(n, &(struct safestop_card){ SSC_UNPLUG, SAFESTOP_POWEROFF, 0, 0, 0, "" });
        f_pad = 0;
        snprintf(n, sizeof n, "unplug_unsaved_keys_%s", t); shot(n, &(struct safestop_card){ SSC_UNPLUG, SAFESTOP_POWEROFF, 0, 0, 1, "Doom" });
        f_pad = 1; f_style = SYSUI_PAD_PLAYSTATION;
        snprintf(n, sizeof n, "ask_write_playstation_%s", t); shot(n, &(struct safestop_card){ SSC_ASK, SAFESTOP_POWEROFF, SS_FAIL_WRITE, 1, 0, "Doom" });
    }
    puts(fails ? "safe stop cards: FAILED" : "safe stop cards: working, closing, three questions, safe to unplug, both themes PASS");
    return fails != 0;
}

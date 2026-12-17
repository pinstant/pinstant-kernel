// test_xfer.c - host test for src/kernel/xfer.c (pure part): the table, the
// smoothed speed, merging, the ended card, Do Not Disturb / muted, the
// number formats; renders the card states to build/xfer_*.ppm (over a
// stand-in game frame, in the top-right toast corner). GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "xfer.h"
#include "sysui_draw.h"
#include "guest.h"

// sysui_draw.c's default palette comes from guest.c; the card takes its colours as arguments
void guest_theme_derive(uint32_t mode, uint32_t accent, struct guest_theme *t) { (void)mode; (void)accent; memset(t, 0, sizeof *t); }

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
#define S 1000000ULL
#define MB (1024ULL * 1024)

static void t_fmt(void)
{
    char b[64];
    xfer_fmt_bytes(b, sizeof b, 512); CHECK(!strcmp(b, "512 B"));
    xfer_fmt_bytes(b, sizeof b, 1536); CHECK(!strcmp(b, "1.5 KB"));
    xfer_fmt_bytes(b, sizeof b, 13 * MB / 10 + 1); CHECK(!strcmp(b, "1.3 MB"));
    xfer_fmt_bytes(b, sizeof b, 480 * MB); CHECK(!strcmp(b, "480 MB"));
    xfer_fmt_bytes(b, sizeof b, MB - 1); CHECK(!strcmp(b, "1.0 MB"));
    xfer_fmt_bytes(b, sizeof b, 999 * 1024); CHECK(!strcmp(b, "999 KB"));
    xfer_fmt_bytes(b, sizeof b, 3ULL * 1024 * MB / 2); CHECK(!strcmp(b, "1.5 GB"));
    xfer_fmt_pair(b, sizeof b, 124 * MB / 10, 48 * MB); CHECK(!strcmp(b, "12.4 of 48.0 MB"));
    xfer_fmt_pair(b, sizeof b, 200 * 1024, 2 * MB); CHECK(!strcmp(b, "0.2 of 2.0 MB"));
    xfer_fmt_pair(b, sizeof b, 0, 0); CHECK(!strcmp(b, "0 B"));
    xfer_fmt_eta(b, sizeof b, 27); CHECK(!strcmp(b, "27 s left"));
    xfer_fmt_eta(b, sizeof b, 0); CHECK(!strcmp(b, "1 s left"));
    xfer_fmt_eta(b, sizeof b, 61); CHECK(!strcmp(b, "2 min left"));
    xfer_fmt_eta(b, sizeof b, 3900); CHECK(!strcmp(b, "1 h 5 min left"));
}

// a download at a steady 1 MB/s, sampled every 100 ms as xfer_frame does
static void run_for(struct xfer_tab *t, const char *owner, uint32_t id, uint64_t *now, uint64_t *done, uint64_t total,
                    uint64_t rate, uint64_t us)
{
    for (uint64_t e = 0; e < us; e += 100000) {
        *now += 100000;
        *done += rate / 10;
        if (*done > total && total) *done = total;
        xfer_tab_report(t, owner, id, PIN_XFER_DOWNLOAD, PIN_XFER_RUNNING, 0, *done, total, "Doom v4", 0, *now);
        xfer_tab_tick(t, *now);
    }
}

static void t_single(void)
{
    struct xfer_tab t;
    memset(&t, 0, sizeof t);
    struct toast_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    struct xfer_view v;
    uint64_t now = 10 * S, done = 0;
    CHECK(!xfer_tab_view(&t, &cfg, now, &v));
    // ended before it was ever seen: nothing
    xfer_tab_report(&t, "org.a", 9, PIN_XFER_DOWNLOAD, PIN_XFER_DONE, 0, 1, 1, "x", 0, now);
    CHECK(!xfer_tab_view(&t, &cfg, now, &v));

    xfer_tab_report(&t, "org.pinstant.dashboard", 1, PIN_XFER_DOWNLOAD, PIN_XFER_RUNNING, 0, 0, 48 * MB, "Doom v4", 0, now);
    xfer_tab_tick(&t, now);
    CHECK(xfer_tab_view(&t, &cfg, now, &v));
    CHECK(!strcmp(v.title, "Downloading Doom v4"));
    CHECK(v.pct == 0 && v.tone == 0 && !strstr(v.line, "/s"));       // no speed before half a second
    run_for(&t, "org.pinstant.dashboard", 1, &now, &done, 48 * MB, 1 * MB, 4 * S);
    xfer_tab_view(&t, &cfg, now, &v);
    printf("  %s | %s\n", v.title, v.line);
    CHECK(!strcmp(v.line, "4.0 of 48.0 MB \xB7 1.0 MB/s \xB7 45 s left"));
    CHECK(v.pct == 83);
    // a burst does not swing the speed much: the window is 3 s
    run_for(&t, "org.pinstant.dashboard", 1, &now, &done, 48 * MB, 4 * MB, 300000);
    uint64_t sp = xfer_ent_speed(&t.e[0], now);
    CHECK(sp > 1 * MB && sp < 2 * MB);
    // install phase: steps, no speed
    xfer_tab_report(&t, "org.pinstant.dashboard", 1, PIN_XFER_INSTALL, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, 250, 1000, 0, 0, now);
    xfer_tab_tick(&t, now);
    xfer_tab_view(&t, &cfg, now, &v);
    CHECK(!strcmp(v.title, "Installing Doom v4") && !strcmp(v.line, "25%") && v.pct == 250);
    // done: "Installed", full bar, gone after 3 s
    xfer_tab_report(&t, "org.pinstant.dashboard", 1, PIN_XFER_INSTALL, PIN_XFER_DONE, PIN_XFER_F_STEPS, 1000, 1000, 0, 0, now);
    xfer_tab_shown(&t, now);                         // on screen at once
    xfer_tab_view(&t, &cfg, now, &v);
    CHECK(!strcmp(v.title, "Installed Doom v4") && v.tone == 1 && v.pct == 1000 && !strcmp(v.line, "Done"));
    xfer_tab_tick(&t, now + 2 * S);
    CHECK(xfer_tab_view(&t, &cfg, now + 2 * S, &v));
    xfer_tab_tick(&t, now + 4 * S);
    CHECK(!xfer_tab_view(&t, &cfg, now + 4 * S, &v));
}

static void t_merge_fail_dnd(void)
{
    struct xfer_tab t;
    memset(&t, 0, sizeof t);
    struct toast_cfg cfg;
    memset(&cfg, 0, sizeof cfg);
    struct xfer_view v;
    uint64_t now = 100 * S, a = 0, b = 0;
    xfer_tab_report(&t, "shell", 1, PIN_XFER_DOWNLOAD, PIN_XFER_RUNNING, 0, 0, 10 * MB, "Doom v4", 0, now);
    xfer_tab_report(&t, "shell", 2, PIN_XFER_DOWNLOAD, PIN_XFER_RUNNING, 0, 0, 30 * MB, "Quake v2", 0, now);
    for (int i = 0; i < 20; i++) {                   // 2 s: 1 MB/s + 2 MB/s
        now += 100000; a += MB / 10; b += MB / 5;
        xfer_tab_report(&t, "shell", 1, PIN_XFER_DOWNLOAD, PIN_XFER_RUNNING, 0, a, 10 * MB, 0, 0, now);
        xfer_tab_report(&t, "shell", 2, PIN_XFER_DOWNLOAD, PIN_XFER_RUNNING, 0, b, 30 * MB, 0, 0, now);
        xfer_tab_tick(&t, now);
    }
    xfer_tab_view(&t, &cfg, now, &v);
    printf("  %s | %s\n", v.title, v.line);
    CHECK(!strcmp(v.title, "2 downloads") && v.n_running == 2);
    CHECK(v.pct >= 149 && v.pct <= 150 && strstr(v.line, "6.0 of 40.0 MB") && strstr(v.line, "3.0 MB/s") && strstr(v.line, "12 s left"));
    // one fails: its error takes the card, the other's numbers say "1 more" only without a reason
    xfer_tab_report(&t, "shell", 2, PIN_XFER_DOWNLOAD, PIN_XFER_FAILED, 0, b, 30 * MB, 0, "The store did not answer", now);
    xfer_tab_shown(&t, now);
    xfer_tab_view(&t, &cfg, now, &v);
    CHECK(!strcmp(v.title, "Download failed: Quake v2") && v.tone == 2 && !strcmp(v.line, "The store did not answer"));
    // an unknown size: indeterminate bar, bytes + speed
    xfer_tab_tick(&t, now + 7 * S);
    xfer_tab_report(&t, "shell", 1, PIN_XFER_DOWNLOAD, PIN_XFER_RUNNING, 0, a, 0, 0, 0, now + 7 * S);
    xfer_tab_view(&t, &cfg, now + 7 * S, &v);
    CHECK(v.pct == -1 && !strstr(v.line, " of ") && !strstr(v.line, "left"));
    // Do Not Disturb, and a muted app
    cfg.dnd = 1;
    CHECK(!xfer_tab_view(&t, &cfg, now + 7 * S, &v));
    cfg.dnd = 0;
    snprintf(cfg.muted[0], sizeof cfg.muted[0], "shell");
    cfg.n_muted = 1;
    CHECK(!xfer_tab_view(&t, &cfg, now + 7 * S, &v));
    // the owner exits: its running ones go
    cfg.n_muted = 0;
    xfer_tab_drop_owner(&t, "shell");
    CHECK(!xfer_tab_view(&t, &cfg, now + 7 * S, &v));
    // stale: nobody reports for 60 s
    xfer_tab_report(&t, "", 7, PIN_XFER_UPLOAD, PIN_XFER_RUNNING, 0, 1, 10, "a.img from PC", 0, now);
    xfer_tab_tick(&t, now + 61 * S);
    CHECK(!xfer_tab_view(&t, &cfg, now + 61 * S, &v));
    // full: an ended one makes room, then XFER_E_FULL
    memset(&t, 0, sizeof t);
    for (uint32_t i = 0; i < XFER_MAX; i++) CHECK(!xfer_tab_report(&t, "x", i, 0, PIN_XFER_RUNNING, 0, 0, 0, "t", 0, now));
    CHECK(xfer_tab_report(&t, "x", 99, 0, PIN_XFER_RUNNING, 0, 0, 0, "t", 0, now) == XFER_E_FULL);
    xfer_tab_report(&t, "x", 3, 0, PIN_XFER_DONE, 0, 0, 0, 0, 0, now);
    CHECK(!xfer_tab_report(&t, "x", 99, 0, PIN_XFER_RUNNING, 0, 0, 0, "t", 0, now));
    // GONE: removed at once
    xfer_tab_report(&t, "x", 99, 0, PIN_XFER_GONE, 0, 0, 0, 0, 0, now);
    int n = 0;
    for (int i = 0; i < XFER_MAX; i++) n += t.e[i].used && t.e[i].id == 99;
    CHECK(n == 0);
}

// ---- pictures ----
#define SW 960
#define SH 300
static void shot(const char *name, const struct xfer_view *v, uint64_t tick)
{
    static uint32_t card[XFER_CW * XFER_CH];
    struct xfer_colors c = { 0x39333F, 0x4A4352, 0xFFFFFF, 0xB8B2C0, 0xA32258, 0x48C78E, 0xF06464 };   // dark theme tokens
    xfer_render(card, v, &c, tick);
    static unsigned char img[SW * SH * 3];
    for (int j = 0; j < SH; j++)                         // stand-in game frame
        for (int i = 0; i < SW; i++) {
            unsigned char *o = img + (j * SW + i) * 3;
            int chk = ((i / 60) ^ (j / 60)) & 1;
            o[0] = (unsigned char)(chk ? 40 : 20); o[1] = (unsigned char)(60 + j * 60 / SH); o[2] = (unsigned char)(90 + i * 60 / SW);
        }
    int x0 = SW - 48 - XFER_CW, y0 = 48;                  // top-right, as on the console (1:2 crop)
    for (int j = 0; j < XFER_CH; j++)
        for (int i = 0; i < XFER_CW; i++) {
            uint32_t p = card[j * XFER_CW + i], a = p >> 24;
            unsigned char *o = img + ((y0 + j) * SW + x0 + i) * 3;
            o[0] = (unsigned char)((((p >> 16) & 255) * a + o[0] * (255 - a)) / 255);
            o[1] = (unsigned char)((((p >> 8) & 255) * a + o[1] * (255 - a)) / 255);
            o[2] = (unsigned char)(((p & 255) * a + o[2] * (255 - a)) / 255);
        }
    char path[128];
    snprintf(path, sizeof path, "build/xfer_%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); fails++; return; }
    fprintf(f, "P6\n%d %d\n255\n", SW, SH);
    fwrite(img, 1, sizeof img, f);
    fclose(f);
    printf("  wrote %s\n", path);
}

static void t_render(void)
{
    sysui_fonts_init();
    struct xfer_view v;
    memset(&v, 0, sizeof v);
    snprintf(v.title, sizeof v.title, "Downloading Doom v4");
    snprintf(v.line, sizeof v.line, "12.4 of 48.0 MB \xB7 1.3 MB/s \xB7 27 s left");
    v.pct = 258;
    shot("download", &v, 0);
    snprintf(v.title, sizeof v.title, "Receiving org.pinstant.engine.scratch-runtime\x1f" "from DevKit01");
    snprintf(v.line, sizeof v.line, "3.1 MB \xB7 2.4 MB/s");
    v.pct = -1;
    shot("upload_unknown", &v, 5);
    snprintf(v.title, sizeof v.title, "2 downloads");
    snprintf(v.line, sizeof v.line, "6.0 of 40.0 MB \xB7 3.0 MB/s \xB7 12 s left");
    v.pct = 150;
    shot("two", &v, 0);
    snprintf(v.title, sizeof v.title, "Installing Scratch\x1f" "from DevKit01");
    snprintf(v.line, sizeof v.line, "40%%");
    v.pct = 400; v.tone = 0;
    shot("installing", &v, 0);
    snprintf(v.title, sizeof v.title, "Installed Doom v4");
    snprintf(v.line, sizeof v.line, "48.0 MB");
    v.pct = 1000; v.tone = 1;
    shot("done", &v, 0);
    snprintf(v.title, sizeof v.title, "Download failed: Quake v2");
    snprintf(v.line, sizeof v.line, "The store did not answer");
    v.pct = 400; v.tone = 2;
    shot("failed", &v, 0);
}

// RC bug: a report from the network core stamped a moment after the frame's
// "now" made the entry look 584,000 years old, so the tick dropped it as stale
// and the next update brought it back with no title ("Installing  | 88%").
// The title and sender must stay from Receiving through Installing to Installed.
static void t_title_kept(void)
{
    struct xfer_tab t;
    memset(&t, 0, sizeof t);
    struct xfer_view v;
    uint64_t now = 100 * S;
    const char *T = "Scratch Everywhere!\x1f" "from dev-pc";
    xfer_tab_report(&t, "", 7, PIN_XFER_UPLOAD, PIN_XFER_RUNNING, 0, 0, 20 * MB, T, 0, now);
    for (int i = 1; i <= 20; i++) {                  // body chunks, each stamped just after the tick's now
        xfer_tab_report(&t, "", 7, PIN_XFER_UPLOAD, PIN_XFER_RUNNING, 0, (uint64_t)i * MB, 20 * MB, 0, 0, now + 1);
        xfer_tab_tick(&t, now);
        CHECK(xfer_tab_view(&t, 0, now, &v) && !strcmp(v.title, "Receiving Scratch Everywhere!\x1f" "from dev-pc"));
        now += S / 10;
    }
    xfer_tab_report(&t, "", 7, PIN_XFER_INSTALL, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, 0, 0, "", 0, now + 1);
    for (int p = 0; p <= 1000; p += 125) {
        xfer_tab_report(&t, "", 7, PIN_XFER_INSTALL, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, (uint64_t)p, 1000, 0, 0, now + 1);
        xfer_tab_tick(&t, now);
        xfer_title_rename(t.e[0].title, sizeof t.e[0].title, "Scratch Everywhere!");   // resolve_titles, each second
        CHECK(xfer_tab_view(&t, 0, now, &v) && !strcmp(v.title, "Installing Scratch Everywhere!\x1f" "from dev-pc"));
        now += S;
    }
    xfer_tab_report(&t, "", 7, PIN_XFER_INSTALL, PIN_XFER_DONE, PIN_XFER_F_STEPS, 1000, 1000, 0, 0, now + 1);
    xfer_tab_tick(&t, now);
    CHECK(xfer_tab_view(&t, 0, now, &v) && !strcmp(v.title, "Installed Scratch Everywhere!\x1f" "from dev-pc"));
    xfer_tab_shown(&t, now);
    xfer_tab_tick(&t, now + 2 * S);
    CHECK(xfer_tab_view(&t, 0, now + 2 * S, &v) && v.tone == 1);
    xfer_tab_tick(&t, now + 4 * S);
    CHECK(!xfer_tab_view(&t, 0, now + 4 * S, &v));
}

// An end counts its seconds from when it was first drawn (hidden meanwhile: kept, up to 30 s);
// the name part of a title is renamed with the source kept; package names -> app ids.
static void t_linger_titles(void)
{
    struct xfer_tab t;
    memset(&t, 0, sizeof t);
    struct xfer_view v;
    uint64_t now = 50 * S;
    xfer_tab_report(&t, "", 1, PIN_XFER_UPLOAD, PIN_XFER_RUNNING, 0, 0, 9 * MB, "org.x.engine.scratch\x1f" "from DevKit01", 0, now);
    xfer_tab_report(&t, "", 1, PIN_XFER_INSTALL, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, 0, 0, "", 0, now);
    xfer_tab_view(&t, 0, now, &v);
    CHECK(!strcmp(v.title, "Installing org.x.engine.scratch\x1f" "from DevKit01") && v.pct == -1);
    xfer_title_rename(t.e[0].title, sizeof t.e[0].title, "Scratch Engine");
    xfer_tab_report(&t, "", 1, PIN_XFER_INSTALL, PIN_XFER_DONE, PIN_XFER_F_STEPS, 1000, 1000, 0, 0, now);
    xfer_tab_view(&t, 0, now, &v);
    CHECK(!strcmp(v.title, "Installed Scratch Engine\x1f" "from DevKit01") && v.tone == 1);
    xfer_tab_tick(&t, now + 10 * S);                 // never drawn (mini-dash open): still there
    CHECK(xfer_tab_view(&t, 0, now + 10 * S, &v));
    xfer_tab_shown(&t, now + 10 * S);                // drawn now: 3 s from here
    xfer_tab_tick(&t, now + 12 * S);
    CHECK(xfer_tab_view(&t, 0, now + 12 * S, &v));
    xfer_tab_tick(&t, now + 14 * S);
    CHECK(!xfer_tab_view(&t, 0, now + 14 * S, &v));
    xfer_tab_report(&t, "", 2, 0, PIN_XFER_RUNNING, 0, 0, 0, "a", 0, now);
    xfer_tab_report(&t, "", 2, 0, PIN_XFER_DONE, 0, 0, 0, 0, 0, now);
    xfer_tab_tick(&t, now + 31 * S);                 // hidden for good: gone after 30 s anyway
    CHECK(!xfer_tab_view(&t, 0, now + 31 * S, &v));
    char b[48] = "x";
    xfer_title_rename(b, sizeof b, "A very long display title that goes on and on");
    CHECK(!strncmp(b, "A very long", 11) && strlen(b) <= 47);
    char c2[24] = "old\x1f" "from DevKit01";
    xfer_title_rename(c2, sizeof c2, "Scratch Engine Runtime");     // the source survives, the name is cut
    CHECK(!strcmp(c2, "Scratch E\x1f" "from DevKit01"));
    char a[65];
    CHECK(xfer_pkg_app("org.pinstant.engine.scratch-3.tar.zst", a, sizeof a) && !strcmp(a, "org.pinstant.engine.scratch"));
    CHECK(xfer_pkg_app("org.x.y-v1.2.0.tar.zst", a, sizeof a) && !strcmp(a, "org.x.y"));
    CHECK(xfer_pkg_app("my-game.tar.zst", a, sizeof a) && !strcmp(a, "my-game"));
    CHECK(!xfer_pkg_app("kernel8.img", a, sizeof a));
}

int main(void)
{
    t_fmt();
    t_linger_titles();
    t_title_kept();
    t_single();
    t_merge_fail_dnd();
    t_render();
    if (fails) { printf("xfer: %d FAILED\n", fails); return 1; }
    printf("xfer: all passed\n");
    return 0;
}

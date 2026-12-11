// sysui_media.c - the mini-dash's Now Playing card (docs/media-session.md,
// "The mini-dash card"): the OS media session's active player, whatever app
// drives it, docked at the bottom of the Home page on every tab. Art (or a
// lettered tile), title, artist, a position bar (Left / Right seek 10 s when
// the player can seek), previous / play-pause / next, and the pad shortcut
// that works without opening the panel. Reads media.h directly (no ABI).
// GPL-2.0-or-later (this project). Agent D.
#include <string.h>
#include <stdio.h>
#include "sysui_int.h"
#include "media.h"

#define MD_PAD   16
#define MD_ART   96
#define MD_BAR_H 44                      // the bar's focus box: bar + times
#define MD_BTN   56                      // control buttons
#define MD_SEEK  10000                   // Left / Right on the bar: 10 s

static struct pin_media_status md;       // the last read
static uint32_t md_serial;               // 0 = no session
static uint32_t md_art[PIN_MEDIA_ART_MAX * PIN_MEDIA_ART_MAX];
static int md_art_ok;                    // md_art holds art_w x art_h
static long md_t;                        // when it was read (ms)
static int md_btn = 1;                   // focused control: 0 previous, 1 play / pause, 2 next
static int64_t md_seek_to = -1;          // a seek we sent, shown until the player reports
static long md_seek_t;
static int hint_len;                     // card height, from the last draw's hint lines

static int can(uint32_t c) { return (md.caps & c) != 0; }
static int can_btn(int b)
{
    return b == 0 ? can(PIN_MEDIA_CAN_PREV) : b == 2 ? can(PIN_MEDIA_CAN_NEXT) : can(PIN_MEDIA_CAN_PAUSE);
}

static void md_read(long now)
{
    struct pin_media_status st;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    st.art_out = md_art;
    st.art_cap = PIN_MEDIA_ART_MAX * PIN_MEDIA_ART_MAX;
    if (media_get(0, &st, (uint64_t)now * 1000) != 0) { md_serial = 0; return; }
    if (st.serial != md.serial) md_seek_to = -1;          // the player reported: show its position
    md = st;
    md_art_ok = st.art_w && st.art_h && st.art_w * st.art_h <= PIN_MEDIA_ART_MAX * PIN_MEDIA_ART_MAX;
    md_t = now;
    if (!can_btn(md_btn)) for (int b = 1; b <= 3; b++) if (can_btn(b % 3)) { md_btn = b % 3; break; }   // play / pause first
}

int su_media_refresh(long now, int force)
{
    uint32_t s = media_serial();
    if (!s) {
        if (!md_serial) return 0;
        md_serial = 0; md_seek_to = -1;
        return 1;
    }
    int playing = md.state == PIN_MEDIA_PLAYING;
    if (!force && s == md_serial && !(playing && now - md_t >= 1000) &&
        !(md_seek_to >= 0 && now - md_seek_t >= 2000)) return 0;
    if (md_seek_to >= 0 && now - md_seek_t >= 2000) md_seek_to = -1;   // never reported: drop it
    md_serial = s;
    md_read(now);
    return 1;
}

int su_media_present(void) { return md_serial != 0; }
int su_media_stops(void) { return !md_serial ? 0 : can(PIN_MEDIA_CAN_SEEK) && md.duration_ms ? 2 : 1; }
int su_media_animating(void) { return md_serial && md.state == PIN_MEDIA_BUFFERING; }

static int64_t md_pos(void)
{
    int64_t p = md_seek_to >= 0 ? md_seek_to : (int64_t)md.position_ms;
    if (md.duration_ms && p > (int64_t)md.duration_ms) p = (int64_t)md.duration_ms;
    return p < 0 ? 0 : p;
}

static void send(uint32_t cmd, int64_t arg) { media_send(0, 1, PIN_MEDIA_SRC_OS, cmd, arg, 0, 0); }

// Stop k: the bar (if the player can seek), then the controls.
unsigned su_media_input(int k, unsigned nav, long now)
{
    if (!md_serial) return nav;
    int bar = su_media_stops() == 2 && k == 0;
    if (bar) {
        int d = (nav & SU_LEFT ? -1 : 0) + (nav & SU_RIGHT ? 1 : 0);
        if (d) {
            int64_t p = md_pos() + d * MD_SEEK;
            if (p < 0) p = 0;
            if (md.duration_ms && p > (int64_t)md.duration_ms) p = (int64_t)md.duration_ms;
            send(PIN_MEDIA_CMD_SEEK, p);
            md_seek_to = p; md_seek_t = now;
            su_dirty();
        }
        return nav & ~(unsigned)(SU_LEFT | SU_RIGHT | SU_OK);
    }
    int d = (nav & SU_LEFT ? -1 : 0) + (nav & SU_RIGHT ? 1 : 0);
    if (d) {
        for (int b = md_btn + d; b >= 0 && b <= 2; b += d)    // the next one that works
            if (can_btn(b)) { md_btn = b; su_dirty(); break; }
    }
    if (!can_btn(md_btn)) for (int b = 0; b <= 2; b++) if (can_btn(b)) { md_btn = b; break; }
    if (nav & SU_OK && can_btn(md_btn)) {
        static const uint32_t c[3] = { PIN_MEDIA_CMD_PREV, PIN_MEDIA_CMD_TOGGLE, PIN_MEDIA_CMD_NEXT };
        send(c[md_btn], 0);
        su_dirty();
    }
    return nav & ~(unsigned)(SU_LEFT | SU_RIGHT | SU_OK);
}

// Left / Right belong to the card here, so the hint names the other ways to change tabs.
const char *su_media_hints(int k)
{
    return su_media_stops() == 2 && k == 0 ? "[<>|<>] Seek 10 s [LR|Q E] Tabs [B|Esc] Resume"
                                           : "[<>|<>] Choose [A|Enter] Press [LR|Q E] Tabs [B|Esc] Resume";
}

// ---- drawing ----------------------------------------------------------------------
static void blend(struct surf *s, int x, int y, uint32_t c, unsigned a255)
{
    if (x < 0 || y < 0 || x >= s->w || y >= s->h || !a255) return;
    uint32_t *p = &s->px[y * s->stride + x];
    *p = a255 >= 255 ? c : su_mix(*p, c, a255);
}

// A filled triangle pointing right (dir 1) or left (-1) in the box, 4x4 samples per pixel.
static void tri(struct surf *s, int x, int y, int w, int h, int dir, uint32_t c)
{
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int in = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float fx = i + (sx + 0.5f) / 4, fy = j + (sy + 0.5f) / 4;
                    float u = dir > 0 ? fx / w : 1 - fx / w;          // 0 at the flat side
                    float half = (1 - u) * h / 2;
                    in += fy >= h / 2.0f - half && fy <= h / 2.0f + half;
                }
            blend(s, x + i, y + j, c, (unsigned)(in * 255 / 16));
        }
}

// Previous / next: a triangle and a bar, 20 x 18 at (x, y).
static void skip_glyph(struct surf *s, int x, int y, int next, uint32_t c)
{
    if (next) { tri(s, x, y, 16, 18, 1, c); su_rrect(s, x + 16, y, 4, 18, 1, c); }
    else { su_rrect(s, x, y, 4, 18, 1, c); tri(s, x + 4, y, 16, 18, -1, c); }
}

// The art, cropped square and scaled (bilinear) to n x n with rounded corners.
static void draw_art(struct surf *s, int x, int y, int n, int r)
{
    int aw = (int)md.art_w, ah = (int)md.art_h, side = aw < ah ? aw : ah;
    int ox = (aw - side) / 2, oy = (ah - side) / 2;
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++) {
            // rounded corners: coverage from the distance to the corner's centre
            int cx = i < r ? r : i >= n - r ? n - r - 1 : i, cy = j < r ? r : j >= n - r ? n - r - 1 : j;
            float dx = i - cx, dy = j - cy, d2 = dx * dx + dy * dy;
            unsigned cov = 255;
            if (d2 > (float)(r - 1) * (r - 1)) {
                if (d2 >= (float)r * r) continue;
                cov = (unsigned)(255 * ((float)r * r - d2) / ((float)r * r - (float)(r - 1) * (r - 1)));
            }
            float sx = ox + (i + 0.5f) * side / n - 0.5f, sy = oy + (j + 0.5f) * side / n - 0.5f;
            int x0 = (int)sx, y0 = (int)sy;
            if (sx < 0) { x0 = 0; sx = 0; }
            if (sy < 0) { y0 = 0; sy = 0; }
            int x1 = x0 + 1 < aw ? x0 + 1 : x0, y1 = y0 + 1 < ah ? y0 + 1 : y0;
            float fx = sx - x0, fy = sy - y0;
            uint32_t q[4] = { md_art[y0 * aw + x0], md_art[y0 * aw + x1], md_art[y1 * aw + x0], md_art[y1 * aw + x1] };
            float w4[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy };
            float ch[4] = { 0, 0, 0, 0 };
            for (int k = 0; k < 4; k++)
                for (int b = 0; b < 4; b++) ch[b] += w4[k] * ((q[k] >> (8 * b)) & 0xFF);
            uint32_t rgb = ((uint32_t)ch[2] << 16) | ((uint32_t)ch[1] << 8) | (uint32_t)ch[0];
            blend(s, x + i, y + j, rgb, cov * (unsigned)ch[3] / 255);
        }
}

// UTF-8 titles to what the panel fonts draw (ASCII and the middle dot):
// accented Latin letters lose their accents, curly quotes and dashes go
// straight, anything else becomes '?'.
static void latin1(char *o, size_t n, const char *in)
{
    static const char fold[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   // U+00C0..U+00FF
    size_t k = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p && k + 1 < n) {
        unsigned c = *p++;
        if (c >= 0x80) {
            int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            unsigned u = c & (more == 3 ? 0x07 : more == 2 ? 0x0F : 0x1F);
            for (int i = 0; i < more && (*p & 0xC0) == 0x80; i++) u = (u << 6) | (*p++ & 0x3F);
            c = !more ? '?' : u == 0x2019 || u == 0x2018 ? '\'' : u == 0x201C || u == 0x201D ? '"' :
                u == 0x2013 || u == 0x2014 ? '-' : u == 0xB7 ? 0xB7 : u >= 0xC0 && u <= 0xFF ? (unsigned char)fold[u - 0xC0] : '?';
        }
        o[k++] = (char)c;
    }
    o[k] = 0;
}

static void fmt_time(char *o, size_t n, uint64_t ms)
{
    unsigned s = (unsigned)(ms / 1000);
    if (s >= 3600) snprintf(o, n, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
    else snprintf(o, n, "%u:%02u", s / 60, s % 60);
}

// The pad shortcut (agent H's, homekey.c): named for the pad in use.
static void shortcut_text(char *o, size_t n)
{
    int st = sysui_pad_style();
    const char *rb = st == SYSUI_PAD_PLAYSTATION ? "R1" : st == SYSUI_PAD_NINTENDO ? "R" : "RB";
    const char *lb = st == SYSUI_PAD_PLAYSTATION ? "L1" : st == SYSUI_PAD_NINTENDO ? "L" : "LB";
    int sw = sysui_pad_swapped && sysui_pad_swapped();   // the button that acts as A (Devices tab layout)
    const char *a = st == SYSUI_PAD_PLAYSTATION ? (sw ? "Circle" : "Cross") : st == SYSUI_PAD_NINTENDO ? (sw ? "A" : "B") : (sw ? "B" : "A");
    const char *tr = st == SYSUI_PAD_PLAYSTATION ? "L2 / R2" : st == SYSUI_PAD_NINTENDO ? "ZL / ZR" : "LT / RT";
    snprintf(o, n, "Without opening this: hold Start + Select, then %s next, %s previous, %s play / pause, %s volume",
             rb, lb, a, tr);
}

#define HINT_LH (sysui_f_small.line + 4)
int su_media_height(void)
{
    if (!md_serial) return 0;
    int lines = hint_len ? hint_len : 2;
    return MD_PAD + MD_ART + 12 + MD_BAR_H + 10 + MD_BTN + 14 + lines * HINT_LH + MD_PAD;
}

// focus: -1 none, else the focused stop (su_media_input's k).
void su_media_draw(struct surf *s, int y, int focus, long t)
{
    if (!md_serial) return;
    int x = SU_MX, w = SU_PW - 2 * SU_MX, h = su_media_height();
    su_rrect(s, x, y, w, h, SU_ROW_R, SU_GRAPHITE);
    int ax = x + MD_PAD, ay = y + MD_PAD;
    if (md_art_ok) draw_art(s, ax, ay, MD_ART, 12);
    else {                                        // a lettered tile from the app id's last part
        const char *id = md.app_id, *dot = strrchr(id, '.');
        char l[2] = { (char)(dot && dot[1] ? dot[1] : id[0] ? id[0] : '?'), 0 };
        if (l[0] >= 'a' && l[0] <= 'z') l[0] = (char)(l[0] - 32);
        su_rrect_grad(s, ax, ay, MD_ART, MD_ART, 12, SU_RASP_DEEP, SU_RASP_LIGHT);
        su_text(s, &sysui_f_title, ax + (MD_ART - su_text_w(&sysui_f_title, l)) / 2, ay + (MD_ART - sysui_f_title.line) / 2, l, SU_ON_ACCENT, 0);
    }
    // text beside the art: state, title, artist (and album), queue
    int tx = ax + MD_ART + 16, right = x + w - MD_PAD, ty = ay + 2;
    const char *stt = md.state == PIN_MEDIA_PLAYING ? "NOW PLAYING" : md.state == PIN_MEDIA_PAUSED ? "PAUSED" :
                      md.state == PIN_MEDIA_BUFFERING ? "LOADING" : "STOPPED";
    int ex = su_text(s, &sysui_f_small, tx, ty, stt, SU_RASP_LIGHT, right);
    if (md.state == PIN_MEDIA_BUFFERING) su_spinner(s, ex + 14, ty + sysui_f_small.line / 2, 7, t, SU_RASP_LIGHT);
    if (md.queue_len) {
        char q[32];
        snprintf(q, sizeof q, "%u of %u", md.queue_pos, md.queue_len);
        su_text(s, &sysui_f_small, right - su_text_w(&sysui_f_small, q), ty, q, SU_MIST, 0);
    }
    char a[160], b[160];
    ty += sysui_f_small.line + 4;
    latin1(a, sizeof a, md.title[0] ? md.title : "Untitled");
    su_text(s, &sysui_f_body, tx, ty, a, SU_WHITE, right);
    ty += sysui_f_body.line + 2;
    if (md.artist[0] || md.album[0]) {
        char ar[80], al[80];
        latin1(ar, sizeof ar, md.artist);
        latin1(al, sizeof al, md.album);
        snprintf(b, sizeof b, "%s%s%s", ar, ar[0] && al[0] ? " \xB7 " : "", al);
        su_text(s, &sysui_f_small, tx, ty, b, SU_MIST, right);
    }
    // position bar + times (Left / Right seek when focused)
    int by = ay + MD_ART + 12, bx = x + MD_PAD, bw = w - 2 * MD_PAD;
    int stops = su_media_stops(), fbar = focus == 0 && stops == 2, fbtn = focus == stops - 1 && focus >= 0;
    if (fbar) su_focus_ring(s, bx - 8, by - 4, bw + 16, MD_BAR_H + 4, 10, SU_GRAPHITE);
    int64_t pos = md_pos();
    int lineY = by + 8;
    su_rrect(s, bx, lineY, bw, 6, 3, SU_SLATE);
    if (md.duration_ms) {
        int fw = (int)(bw * pos / (int64_t)md.duration_ms);
        if (fw > 0) su_rrect_grad(s, bx, lineY, fw < 6 ? 6 : fw, 6, 3, SU_RASP_DEEP, SU_RASP_LIGHT);
        if (fbar) { int kx = bx + fw; su_rrect(s, kx - 8, lineY - 5, 16, 16, 8, SU_WHITE); }
    }
    char t1[16], t2[16];
    fmt_time(t1, sizeof t1, (uint64_t)pos);
    su_text(s, &sysui_f_small, bx, lineY + 12, t1, SU_MIST, 0);
    if (md.duration_ms) {
        fmt_time(t2, sizeof t2, md.duration_ms);
        su_text(s, &sysui_f_small, bx + bw - su_text_w(&sysui_f_small, t2), lineY + 12, t2, SU_MIST, 0);
    } else su_text(s, &sysui_f_small, bx + bw - su_text_w(&sysui_f_small, "Live"), lineY + 12, "Live", SU_MIST, 0);
    // controls: previous, play / pause, next (greyed when the player can't)
    int cy = by + MD_BAR_H + 10, gap = 24, cx0 = x + (w - (3 * MD_BTN + 2 * gap)) / 2;
    for (int k = 0; k < 3; k++) {
        int cx = cx0 + k * (MD_BTN + gap), on = can_btn(k), f = fbtn && md_btn == k && on;
        if (f) su_focus_ring(s, cx, cy, MD_BTN, MD_BTN, MD_BTN / 2, SU_GRAPHITE);
        uint32_t bg = k == 1 && on ? SU_RASP_CORE : f ? SU_SLATE : su_mix(SU_GRAPHITE, SU_SLATE, 128);
        su_rrect(s, cx, cy, MD_BTN, MD_BTN, MD_BTN / 2, on ? bg : SU_GRAPHITE);
        uint32_t fg = !on ? su_mix(SU_GRAPHITE, SU_MIST, 90) : k == 1 ? SU_ON_ACCENT : SU_WHITE;
        if (k == 1 && (md.state == PIN_MEDIA_PLAYING || md.state == PIN_MEDIA_BUFFERING)) {   // pause: two bars
            su_rrect(s, cx + MD_BTN / 2 - 8, cy + (MD_BTN - 20) / 2, 6, 20, 2, fg);
            su_rrect(s, cx + MD_BTN / 2 + 2, cy + (MD_BTN - 20) / 2, 6, 20, 2, fg);
        } else if (k == 1) tri(s, cx + (MD_BTN - 18) / 2 + 2, cy + (MD_BTN - 22) / 2, 18, 22, 1, fg);   // play
        else skip_glyph(s, cx + (MD_BTN - 20) / 2, cy + (MD_BTN - 18) / 2, k == 2, fg);
    }
    // the pad shortcut
    char sc[200];
    shortcut_text(sc, sizeof sc);
    int hy = cy + MD_BTN + 14;
    int end = su_para(s, &sysui_f_small, x + MD_PAD, hy, w - 2 * MD_PAD, HINT_LH, sc, SU_MIST);
    int lines = (end - hy + HINT_LH - 1) / HINT_LH;
    if (lines != hint_len && lines > 0) { hint_len = lines; su_dirty(); }   // the next draw sizes the card to it
}

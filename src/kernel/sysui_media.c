// sysui_media.c - the mini-dash's Now Playing card (docs/media-session.md,
// "The mini-dash card"): the OS media session's active player, whatever app
// drives it, docked at the bottom of the Home page on every tab. Art (or a
// lettered tile), title, artist, a position bar (Left / Right seek 10 s when
// the player can seek), previous / volume / play-pause / visualiser / next.
// Hints live in the footer. Reads media.h directly (no ABI).
// GPL-2.0-or-later (this project). Agent D.
#include <string.h>
#include <stdio.h>
#include "sysui_int.h"
#include "media.h"
#include "../ui/ui_atlas.h"

#define MD_PAD   14
#define MD_ART   64
#define MD_BAR_H 36
#define MD_BTN   60
#define MD_GAP   9
#define MD_STEP  4096                    // same step as the full music apps
#define MD_SEEK  10000                   // Left / Right on the bar: 10 s

static struct pin_media_status md;       // the last read
static uint32_t md_serial;               // 0 = no session
static uint32_t md_art[PIN_MEDIA_ART_MAX * PIN_MEDIA_ART_MAX];
static int md_art_ok;                    // md_art holds art_w x art_h
static long md_t;                        // when it was read (ms)
enum { MD_PREV, MD_VOLUME, MD_PLAY, MD_VIZ, MD_NEXT, MD_COUNT };
static int md_volume_edit;
static int md_btn = MD_PLAY;
static int64_t md_seek_to = -1;          // a seek we sent, shown until the player reports
static long md_seek_t;

static int can(uint32_t c) { return (md.caps & c) != 0; }
static int can_btn(int b)
{
    if (b == MD_VOLUME) return 1;
    return b == MD_VIZ || can(b == MD_PREV ? PIN_MEDIA_CAN_PREV :
                              b == MD_NEXT ? PIN_MEDIA_CAN_NEXT : PIN_MEDIA_CAN_PAUSE);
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
    if (strcmp(md.app_id, st.app_id)) md_volume_edit = 0;
    md = st;
    md_art_ok = st.art_w && st.art_h && st.art_w * st.art_h <= PIN_MEDIA_ART_MAX * PIN_MEDIA_ART_MAX;
    md_t = now;
    if (!can_btn(md_btn)) {
        md_btn = can_btn(MD_PLAY) ? MD_PLAY : can_btn(MD_NEXT) ? MD_NEXT : can_btn(MD_PREV) ? MD_PREV : MD_VIZ;
    }
}

int su_media_refresh(long now, int force)
{
    uint32_t s = media_serial();
    if (force || !s) md_volume_edit = 0;
    if (!s) {
        if (!md_serial) return 0;
        md_serial = 0; md_seek_to = -1; md_btn = MD_PLAY;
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
    if (bar || (nav & (SU_TAB_PREV | SU_TAB_NEXT))) md_volume_edit = 0;
    if (md_volume_edit) {
        if (nav & (SU_BACK | SU_OK)) md_volume_edit = 0;
        else if (nav & (SU_UP | SU_DOWN))
            media_step_volume(nav & SU_UP ? MD_STEP : -MD_STEP);
        if (nav) su_dirty();
        return 0;
    }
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
        for (int b = md_btn + d; b >= 0 && b < MD_COUNT; b += d)    // the next one that works
            if (can_btn(b)) { md_btn = b; su_dirty(); break; }
    }
    if (nav & SU_OK && can_btn(md_btn)) {
        static const uint32_t c[MD_COUNT] = {
            [MD_PREV] = PIN_MEDIA_CMD_PREV, [MD_PLAY] = PIN_MEDIA_CMD_TOGGLE, [MD_NEXT] = PIN_MEDIA_CMD_NEXT
        };
        if (md_btn == MD_VIZ) su_action(SYSUI_ACT_VISUALISER);
        else if (md_btn == MD_VOLUME) md_volume_edit = 1;
        else send(c[md_btn], 0);
        su_dirty();
    }
    return nav & ~(unsigned)(SU_LEFT | SU_RIGHT | SU_OK);
}

// Left / Right belong to the card here, so the hint names the other ways to change tabs.
const char *su_media_hints(int k)
{
    if (su_media_stops() == 2 && k == 0)
        return "[<>|<>] Seek 10 s [LR|Q E] Tabs [B|Esc] Resume";
    static char hints[96];
    if (md_btn == MD_VOLUME) {
        snprintf(hints, sizeof hints, md_volume_edit ?
            "[^v|^v] Media %d%% [A|Enter] Done [B|Esc] Back" :
            "[A|Enter] Adjust volume (%d%%) [LR|Q E] Tabs [B|Esc] Resume",
            (md.volume * 100 + 32768) / 65536);
    } else {
        const char *action = md_btn == MD_PREV ? "Previous track" :
                             md_btn == MD_NEXT ? "Next track" :
                             md_btn == MD_VIZ ? "Visualiser" :
                             md.state == PIN_MEDIA_PLAYING ? "Pause" : "Play";
        snprintf(hints, sizeof hints, "[A|Enter] %s [LR|Q E] Tabs [B|Esc] Resume", action);
    }
    return hints;
}

// ---- drawing ----------------------------------------------------------------------
// A filled triangle pointing right (dir 1) or left (-1) in the box, 4x4 samples per pixel.
static void tri(struct surf *s, int x, int y, int w, int h, int dir, uint32_t c)
{
    struct su_cov k;
    su_cov_begin(&k, s, x, y, w, h, c);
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
            su_cov_put(&k, i, j, (unsigned)(in * 255 / 16));
        }
    su_cov_end(&k);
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
    struct su_img k;
    su_img_begin(&k, s, x, y, n, n);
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
            su_img_put(&k, i, j, rgb | (cov * (unsigned)ch[3] / 255) << 24);
        }
    su_img_end(&k);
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

// The saver owns the foreground while the mini-dash is closed. Share
// the media snapshot, square crop, text conversion and input-follow glyphs.
// Return 0 to hide, 1 to keep the existing plane, 2 for a new image.
int su_saver_card(struct surf *s, long now, int force)
{
    static int hint;
    int device = sysui_input_pad() ? 1 + sysui_pad_style() : 0;
    if (!force && device == hint && media_serial() == md_serial)
        return md_serial && md.state == PIN_MEDIA_PLAYING ? 1 : 0;
    hint = device;
    su_media_refresh(now, 1);
    if (!md_serial || md.state != PIN_MEDIA_PLAYING) return 0;
    int side = s->h - 32, x = side + 36;
    su_fill(s, 0, 0, s->w, s->h, SU_GRAPHITE);
    if (md_art_ok) draw_art(s, 16, 16, side, 12);
    else {
        su_rrect(s, 16, 16, side, side, 12, SU_SLATE);
        su_icon(s, UI_ICON_VOLUME, 16 + (side - SU_ICON) / 2, 16 + (side - SU_ICON) / 2, SU_MIST);
    }
    char text[160];
    latin1(text, sizeof text, md.title[0] ? md.title : "Untitled");
    su_text(s, &sysui_f_body, x, 14, text, SU_WHITE, s->w - 20);
    latin1(text, sizeof text, md.artist[0] ? md.artist : md.album);
    su_text(s, &sysui_f_small, x, 50, text, SU_MIST, s->w - 20);
    su_hint_row(s, x, s->h - 34, s->w - 16, "[LR|<>] Tracks [^v|^v] Shaders");
    return 2;
}

int su_media_editing(void) { return md_volume_edit; }

int su_media_height(void)
{
    return md_serial ? MD_PAD + MD_ART + MD_GAP + MD_BAR_H + MD_GAP + MD_BTN : 0;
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
    int tx = ax + MD_ART + 16, right = x + w - MD_PAD;
    int ty = ay + (MD_ART - sysui_f_body.line - sysui_f_small.line - 2) / 2;
    int limit = right;
    if (md.queue_len) {
        char q[32];
        snprintf(q, sizeof q, "%u of %u", md.queue_pos, md.queue_len);
        int qx = right - su_text_w(&sysui_f_small, q);
        su_text(s, &sysui_f_small, qx, ty + (sysui_f_body.line - sysui_f_small.line) / 2, q, SU_MIST, 0);
        limit = qx - 14;
    }
    char title[160], ar[80], al[80], detail[164];
    latin1(title, sizeof title, md.title[0] ? md.title : "Untitled");
    su_text(s, &sysui_f_body, tx, ty, title, SU_WHITE, limit);
    latin1(ar, sizeof ar, md.artist);
    latin1(al, sizeof al, md.album);
    snprintf(detail, sizeof detail, "%s%s%s", ar, ar[0] && al[0] ? " \xB7 " : "", al);
    su_text(s, &sysui_f_small, tx, ty + sysui_f_body.line + 2, detail, SU_MIST, right);

    int stops = su_media_stops(), fbar = focus == 0 && stops == 2, fbtn = focus == stops - 1 && focus >= 0;
    int by = ay + MD_ART + MD_GAP, mid = by + MD_BAR_H / 2;
    if (!fbtn) md_volume_edit = 0;
    int64_t pos = md_pos(), total = (int64_t)md.duration_ms;
    char left[20], end[20];
    fmt_time(left, sizeof left, (uint64_t)pos);
    if (md.duration_ms) fmt_time(end, sizeof end, md.duration_ms);
    else strcpy(end, "Live");
    if (fbar) su_focus_ring(s, ax - 4, by, right - ax + 8, MD_BAR_H, 10, SU_GRAPHITE);
    int ey = mid - sysui_f_small.line / 2, ex = right - su_text_w(&sysui_f_small, end);
    int bx = su_text(s, &sysui_f_small, ax, ey, left, SU_MIST, ex) + 16;
    su_text(s, &sysui_f_small, ex, ey, end, SU_MIST, 0);
    int bw = ex - 16 - bx;
    if (bw > 0) {
        su_rrect(s, bx, mid - 3, bw, 6, 3, su_mix(SU_SLATE, SU_MIST, 82));
        if (total > 0) {
            int fw = (int)(bw * pos / total);
            if (fw > 0) su_rrect_grad(s, bx, mid - 3, fw < 6 ? 6 : fw, 6, 3, SU_RASP_DEEP, SU_RASP_LIGHT);
            if (fbar) su_rrect(s, bx + fw - 7, mid - 7, 14, 14, 7, SU_WHITE);
        }
    }

    // The segments share the card edge. Only the two outer bottom
    // corners are rounded. Keep a wider central target for play/pause.
    int strip = y + h - MD_BTN, cy = strip + MD_BTN / 2, side = (w - 24) / MD_COUNT;
    uint32_t divider = su_mix(SU_GRAPHITE, SU_MIST, 72);
    su_fill(s, x, strip, w, 2, divider);
    int x0 = x;
    for (int k = 0; k < MD_COUNT; k++) {
        int x1 = k < MD_PLAY ? x0 + side : x + w - (MD_COUNT - 1 - k) * side;
        int cx = (x0 + x1) / 2, on = can_btn(k), f = fbtn && md_btn == k && on;
        int playing = k == MD_PLAY && md.state == PIN_MEDIA_PLAYING;
        // Tint the segment itself so focus follows the card corners and
        // dividers. Preserve the accent on Pause and both parts of Volume.
        // Editing uses the unmodified scale and its one-pixel marker.
        int highlight = f && !md_volume_edit;
        uint32_t accent = highlight ? su_mix(SU_RASP_CORE, SU_WHITE, 144) : SU_RASP_CORE;
        uint32_t bg = playing ? accent : highlight ? su_mix(SU_SLATE, SU_WHITE, 220)
                                                        : su_mix(SU_GRAPHITE, SU_SLATE, k == MD_PLAY ? 212 : 105);
        uint32_t fg = !on ? su_mix(bg, SU_MIST, 90) : highlight ? SU_GRAPHITE : playing ? SU_ON_ACCENT : SU_WHITE;
        int l = x0, r = x1, top = strip + 2, ht = MD_BTN - 2;
        if (k == MD_PREV || k == MD_NEXT) {
            su_rrect(s, l, top, r - l, ht, SU_ROW_R, bg);
            su_fill(s, l, top, r - l, SU_ROW_R, bg);
            if (k == MD_PREV) l += SU_ROW_R;
            else r -= SU_ROW_R;
        }
        su_fill(s, l, top, r - l, ht, bg);
        if (k != MD_PREV) su_fill(s, x0, top, 2, ht, divider);
        if (k == MD_VOLUME) {
            int level = (md.volume * ht + 32768) / 65536;
            int edge = top + ht - level;
            if (level) su_fill(s, x0 + 2, edge, x1 - x0 - 2, level, accent);
            if (md_volume_edit) {
                // At zero, keep the one-pixel marker inside the button.
                int line = level ? edge : edge - 1;
                su_fill(s, x0 + 2, line + (line == top ? 1 : -1), x1 - x0 - 2, 1, 0x222222);
                su_fill(s, x0 + 2, line, x1 - x0 - 2, 1, 0xFFFFFF);
            } else {
                int iy = cy - SU_ICON / 2;
                su_icon_split(s, UI_ICON_VOLUME, cx - SU_ICON / 2, iy, edge - iy, fg, highlight ? fg : SU_ON_ACCENT);
            }
        } else if (k == MD_PLAY && md.state == PIN_MEDIA_BUFFERING)
            su_spinner(s, cx, cy, 12, t, fg);
        else if (playing) {
            su_rrect(s, cx - 10, cy - 12, 7, 24, 2, fg);
            su_rrect(s, cx + 3, cy - 12, 7, 24, 2, fg);
        } else if (k == MD_PLAY) tri(s, cx - 8, cy - 13, 21, 26, 1, fg);
        else if (k == MD_VIZ) {
            static const int height[] = { 10, 20, 28, 16, 8 };
            for (int j = 0; j < 5; j++)
                su_rrect(s, cx - 14 + 6 * j, cy - height[j] / 2, 4, height[j], 2, fg);
        } else skip_glyph(s, cx - 10, cy - 9, k == MD_NEXT, fg);
        x0 = x1;
    }
}

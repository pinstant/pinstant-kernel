// toast.c - OS-drawn notification cards. See toast.h and docs/modal-apps.md
// ("Toasts"). GPL-2.0-or-later.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "toast.h"
#include "../lib/json.h"

// ======================================================= pure part ======

static const char *const route_names[TT_COUNT] = {
    "", "", "library", "app", "updates", "downloads", "store", "settings",
};
const char *toast_route_name(int t) { return t > TT_SELF && t < TT_COUNT ? route_names[t] : ""; }
int toast_route_from_name(const char *n)
{
    if (!n || !n[0]) return TT_NONE;
    if (!strcmp(n, "self")) return TT_SELF;
    for (int t = TT_LIBRARY; t < TT_COUNT; t++) if (!strcmp(n, route_names[t])) return t;
    return TT_NONE;
}

void toast_cfg_parse(const char *js, size_t n, struct toast_cfg *c)
{
    memset(c, 0, sizeof *c);
    if (!js || !n) return;
    json_tok_t t[64];
    int nt = json_parse(js, n, t, 64);
    if (nt <= 0 || t[0].type != JSON_OBJ) return;
    int k = json_obj_get(js, t, nt, 0, "dnd"), on = 0;
    if (k >= 0 && json_bool(js, &t[k], &on) == 0) c->dnd = on;
    char pos[24];
    if (json_get_str(js, t, nt, 0, "position", pos, sizeof pos) >= 0) {
        if (!strcmp(pos, "top-left")) c->position = TOAST_TOP_LEFT;
        else if (!strcmp(pos, "bottom-right")) c->position = TOAST_BOTTOM_RIGHT;
        else if (!strcmp(pos, "bottom-left")) c->position = TOAST_BOTTOM_LEFT;
    }
    int m = json_obj_get(js, t, nt, 0, "muted");
    if (m >= 0 && t[m].type == JSON_ARR)
        for (int i = 0; i < t[m].size && c->n_muted < TOAST_MUTED_MAX; i++) {
            int e = json_arr_get(t, nt, m, i);
            if (e >= 0 && json_str(js, &t[e], c->muted[c->n_muted], sizeof c->muted[0]) > 0) c->n_muted++;
        }
}

static int muted(const struct toast_cfg *c, const char *id)
{
    for (int i = 0; i < c->n_muted; i++) if (!strcmp(c->muted[i], id)) return 1;
    return 0;
}

static int enqueue(struct toast_state *s, const struct toast_item *t)
{
    if (s->qn >= TOAST_QMAX) return TOAST_DROPPED;
    s->q[s->qn++] = *t;
    return TOAST_QUEUED;
}

int toast_admit(struct toast_state *s, const struct toast_cfg *c, const struct toast_item *t, uint64_t now)
{
    if (c->dnd) return TOAST_DROPPED;
    if (!t->app_id[0]) return enqueue(s, t);                     // the system: no rate limit
    if (muted(c, t->app_id)) return TOAST_DROPPED;
    int slot = -1, oldest = 0;
    for (int i = 0; i < TOAST_RATE_APPS; i++) {
        if (s->rate[i].id[0] && !strcmp(s->rate[i].id, t->app_id)) { slot = i; break; }
        if (s->rate[i].last_us < s->rate[oldest].last_us) oldest = i;
    }
    if (slot < 0) {                                              // new app (or reuse the stalest entry)
        slot = oldest;
        for (int i = 0; i < TOAST_RATE_APPS; i++) if (!s->rate[i].id[0]) { slot = i; break; }
        memset(&s->rate[slot], 0, sizeof s->rate[slot]);
        snprintf(s->rate[slot].id, sizeof s->rate[slot].id, "%s", t->app_id);
    } else if (s->rate[slot].last_us && now - s->rate[slot].last_us < TOAST_RATE_US) {
        s->rate[slot].held_n++;                                  // inside the window: merge
        s->rate[slot].held = *t;
        return TOAST_MERGED;
    }
    int r = enqueue(s, t);
    if (r == TOAST_QUEUED) s->rate[slot].last_us = now;
    return r;
}

int toast_release(struct toast_state *s, uint64_t now)
{
    int n = 0;
    for (int i = 0; i < TOAST_RATE_APPS; i++) {
        if (!s->rate[i].held_n || now - s->rate[i].last_us < TOAST_RATE_US) continue;
        struct toast_item t = s->rate[i].held;
        t.merged = s->rate[i].held_n;
        if (t.merged > 1) {
            char b[sizeof t.body];
            snprintf(b, sizeof b, "%d new: %s", t.merged, t.body);
            memcpy(t.body, b, sizeof t.body);
        }
        if (enqueue(s, &t) != TOAST_QUEUED) break;
        s->rate[i].held_n = 0;
        s->rate[i].last_us = now;
        n++;
    }
    return n;
}

int toast_pop(struct toast_state *s, struct toast_item *out)
{
    if (!s->qn) return 0;
    *out = s->q[0];
    memmove(&s->q[0], &s->q[1], sizeof s->q[0] * (size_t)(s->qn - 1));
    s->qn--;
    return 1;
}

int toast_slide_x(uint64_t t, uint64_t dur, int x_rest, int w, int sw, int *x)
{
    if (t >= dur) return 0;
    int off = sw - x_rest;                                       // fully off to the right
    if (off < w) off = w;
    uint64_t in = t < TOAST_SLIDE_US ? TOAST_SLIDE_US - t : 0;
    uint64_t out = dur - t < TOAST_SLIDE_US ? TOAST_SLIDE_US - (dur - t) : 0;
    uint64_t k = in > out ? in : out;                            // 0 resting .. SLIDE fully out
    // ease: quadratic, fast near rest
    uint64_t q = k * k / TOAST_SLIDE_US;
    *x = x_rest + (int)((uint64_t)off * q / TOAST_SLIDE_US);
    return 1;
}

int toast_home_decide(const struct toast_item *t, int shown, int dash)
{
    if (!t || !shown || (t->flags & TOAST_NO_OPEN) || t->target == TT_NONE) return TH_NONE;
    if (t->target == TT_SELF) return t->app_id[0] ? TH_OPEN_MICRO : TH_NONE;
    return dash ? TH_ROUTE_NOW : TH_ROUTE_OFFER;
}

// ===================================================== kernel part ======
#ifndef TOAST_HOST
#include <stdlib.h>
#include "pin_abi.h"
#include "loader.h"
#include "loader_int.h"
#include "kernel.h"
#include "storage.h"
#include "storage_int.h"
#include "games.h"
#include "hvs.h"
#include "scene.h"
#include "sysui.h"
#include "sysui_draw.h"
#include "sysui_int.h"
#include "scrsave.h"
#include "guest.h"
#include "sysdrive.h"
#include "appthreads.h"
#include "xfer.h"
#define NOTIF_CFG SYS_DRV "/system/config/notifications.json"
void dcache_clean_range(const void *p, unsigned long n);

#define SLOT_TOAST 4                    // hvs.c overlay slot
#define CW 440
#define CH 116
#define MARGIN 48
#define ICON 64
#define ICONS 8
#define CFG_EVERY_US 10000000ULL

static uint32_t __attribute__((aligned(64))) cards[2][CW * CH];
static int card_index, loading_shown;
static struct guest_theme card_theme;
static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }

static struct {
    struct toast_state st;
    struct toast_cfg cfg;
    uint64_t cfg_at;
    int cfg_read;
    int showing;
    struct toast_item cur;
    uint64_t t0, dur, render_us;
    int x_last, x_rest, y;
    struct { char id[65]; uint32_t px[ICON * ICON]; } icon[ICONS];
    int icon_next;
    int fonts;
    // Home on a toast
    int micro_pending; char micro_id[65]; char micro_arg[64];
    int route_pending; char route[32]; char route_arg[64];
    int offer; char offer_title[48]; char offer_route[32]; char offer_arg[64];
    // the volume card (toast_volume): replaces itself in place while keys are pressed
    int vol_pending, vol_level, cur_vol, cur_level;
    struct toast_item vol_item;
} T;

static void cfg_load(void)
{
    size_t n = 0;
    char *js = st_read_file(NOTIF_CFG, 8192, &n);
    toast_cfg_parse(js, js ? n : 0, &T.cfg);
    free(js);
    T.cfg_read = 1;
    T.cfg_at = us_now();
}

int toast_post(const char *app_id, const char *title, const char *body, uint32_t flags, int target, const char *arg)
{
    if (!T.cfg_read) cfg_load();
    struct toast_item t;
    memset(&t, 0, sizeof t);
    snprintf(t.app_id, sizeof t.app_id, "%s", app_id ? app_id : "");
    snprintf(t.title, sizeof t.title, "%s", title ? title : "");
    snprintf(t.body, sizeof t.body, "%s", body ? body : "");
    t.flags = flags;
    t.target = target;
    snprintf(t.arg, sizeof t.arg, "%s", arg ? arg : "");
    t.merged = 1;
    if (!t.title[0] && t.app_id[0]) {                            // the app's title by default
        int gi = games_find(t.app_id);
        game_info_t gi_;
        if (gi >= 0 && !games_internal(gi, &gi_, 0, 0, 0)) snprintf(t.title, sizeof t.title, "%s", gi_.title);
    }
    int r = toast_admit(&T.st, &T.cfg, &t, us_now());
    return r == TOAST_QUEUED ? 0 : r == TOAST_MERGED ? 1 : PIN_E_BUSY;
}

// struct pin_toast as proposed (docs/modal-apps-abi.patch)
struct toast_abi_desc {
    uint32_t size, flags;
    const char *title, *body;
    const uint32_t *icon;
    uint32_t icon_w, icon_h;
    const char *action_target;          // "self", "library", ... or NULL
    const char *action_arg;
};

int toast_abi(struct prog *p, const void *v)
{
    const struct toast_abi_desc *d = v;
    if (!p || !d || d->size < offsetof(struct toast_abi_desc, icon)) return PIN_E_INVAL;
    int gi = games_find(p->id), type = 0;
    game_info_t info;
    if (p->app_type != PIN_APP_SHELL) {                          // microapps (UI or tick) and the shell only
        if (gi < 0 || games_internal(gi, &info, 0, &type, 0) || guest_presentation(type, info.presentation) != GUEST_MICRO)
            return PIN_E_ACCES;
    }
    int target = TT_NONE;
    const char *arg = 0;
    if (d->size >= sizeof *d) {
        target = toast_route_from_name(d->action_target);
        arg = d->action_arg;
    }
    if (target != TT_SELF && target != TT_NONE && p->app_type != PIN_APP_SHELL) target = TT_SELF;   // apps open themselves
    return toast_post(p->app_type == PIN_APP_SHELL ? "" : p->id, d->title, d->body, d->flags & (TOAST_HIGH | TOAST_NO_OPEN),
                      target, arg);
}

void toast_warm_icon(const char *id)
{
    for (int i = 0; i < ICONS; i++) if (!strcmp(T.icon[i].id, id)) return;
    int gi = games_find(id);
    if (gi < 0) return;
    game_image_t im = games_get_icon(gi);                        // decodes: dashboard idle time only
    if (!im.pixels || im.w <= 0 || im.h <= 0) return;
    int k = T.icon_next++ % ICONS;
    snprintf(T.icon[k].id, sizeof T.icon[k].id, "%s", id);
    for (int y = 0; y < ICON; y++)                               // box-filter down to 64x64
        for (int x = 0; x < ICON; x++) {
            int x0 = x * im.w / ICON, x1 = (x + 1) * im.w / ICON, y0 = y * im.h / ICON, y1 = (y + 1) * im.h / ICON;
            uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    uint32_t p = im.pixels[yy * im.w + xx];
                    a += p >> 24; r += (p >> 16) & 255; g += (p >> 8) & 255; b += p & 255; n++;
                }
            if (!n) n = 1;
            T.icon[k].px[y * ICON + x] = (a / n) << 24 | (r / n) << 16 | (g / n) << 8 | (b / n);
        }
}

static const uint32_t *icon_of(const char *id)
{
    for (int i = 0; i < ICONS; i++) if (id[0] && !strcmp(T.icon[i].id, id)) return T.icon[i].px;
    return 0;
}

static uint32_t blend(uint32_t d, uint32_t s, uint32_t a)
{
    uint32_t o = 0;
    for (int sh = 0; sh < 24; sh += 8)
        o |= ((((s >> sh) & 255) * a + ((d >> sh) & 255) * (255 - a)) / 255) << sh;
    return o;
}

static void finish_panel(uint32_t *pixels,int w,int h,uint32_t line)
{
    // 1 px outline, then rounded corners as per-pixel alpha (radius 18)
    for (int x = 0; x < w; x++) { pixels[x] = line; pixels[(h - 1) * w + x] = line; }
    for (int y = 0; y < h; y++) { pixels[y * w] = line; pixels[y * w + w - 1] = line; }
    const int R = 18;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t a = 255;
            int cx = x < R ? R : x >= w - R ? w - R - 1 : x, cy = y < R ? R : y >= h - R ? h - R - 1 : y;
            if (cx != x && cy != y) {
                int dx = x - cx, dy = y - cy;
                int d2 = dx * dx + dy * dy;                     // coverage from the distance, 1 px ramp
                if (d2 >= (R + 1) * (R + 1)) a = 0;
                else if (d2 > (R - 1) * (R - 1)) {
                    int d16 = 0;                                  // integer sqrt * 16
                    while ((d16 + 1) * (d16 + 1) <= d2 * 256) d16++;
                    int cov = (R * 16 + 8 - d16) * 255 / 16;
                    a = cov < 0 ? 0 : cov > 255 ? 255 : (uint32_t)cov;
                }
            }
            pixels[y * w + x] = (pixels[y * w + x] & 0xFFFFFF) | a << 24;
        }
}

// The mini-dash is closed while a saver runs. Reuse its plane, keeping
// the volume and notification planes independent. Repaint only on change.
void su_saver_media(int active)
{
    enum { SWIDTH = 564, SHEIGHT = 144, PANEL = 3 };
    static uint32_t __attribute__((aligned(64))) pixels[2][SWIDTH * SHEIGHT];
    static int visible, index;
    if (active && !T.fonts) { sysui_fonts_init(); T.fonts = 1; }
    struct surf s = {pixels[index ^ 1], SWIDTH, SHEIGHT, SWIDTH};
    int result = active ? su_saver_card(&s, (long)st_ms(), !visible) : 0;
    if (result == 1) return;
    if (result == 0) {
        if (visible) {
            hvs_set_overlay(PANEL, 0, 0, 0, 0, 0, 0);
            hvs_set_overlay_argb(PANEL, 0);
            visible = 0;
            hvs_refresh();
        }
        return;
    }
    unsigned w = 1920, h = 1080;
    hvs_screen_size(&w, &h);
    finish_panel(s.px, SWIDTH, SHEIGHT, SU_SLATE);
    dcache_clean_range(s.px, sizeof pixels[0]);
    hvs_set_overlay_argb(PANEL, 1);
    hvs_set_overlay(PANEL, s.px, SWIDTH, SHEIGHT, SWIDTH * 4, 36, (int)h - SHEIGHT - 36);
    visible = 1;
    index ^= 1;
    hvs_refresh();
}

static void render(const struct toast_item *t, int x_pos)
{
    uint64_t t0 = us_now();
    if (!T.fonts) { sysui_fonts_init(); T.fonts = 1; }
    struct guest_theme th = card_theme;
    uint32_t *card = cards[card_index ^= 1];
    uint32_t line = th.color[GTC_LINE] & 0xFFFFFF;
    uint32_t text = th.color[GTC_TEXT] & 0xFFFFFF, dim = th.color[GTC_TEXT_DIM] & 0xFFFFFF;
    uint32_t accent = th.color[GTC_ACCENT] & 0xFFFFFF;
    struct surf s = { card, CW, CH, CW };
    scene_card(&th, x_pos, T.y, CW, CH, card);
    if (t->flags & TOAST_HIGH) su_fill(&s, 0, 0, 6, CH, th.color[GTC_ACCENT_HI] & 0xFFFFFF);
    // icon (the app's, cached at the dashboard) or a lettered accent tile
    int ix = 22, iy = (CH - ICON) / 2;
    const uint32_t *ic = icon_of(t->app_id);
    if (ic) {
        for (int y = 0; y < ICON; y++)
            for (int x = 0; x < ICON; x++) {
                uint32_t p = ic[y * ICON + x];
                // round the icon's corners (radius 14)
                int dx = x < 14 ? 14 - x : x > ICON - 15 ? x - (ICON - 15) : 0;
                int dy = y < 14 ? 14 - y : y > ICON - 15 ? y - (ICON - 15) : 0;
                if (dx * dx + dy * dy > 14 * 14) continue;
                uint32_t *d = &card[(iy + y) * CW + ix + x];
                *d = blend(*d, p & 0xFFFFFF, p >> 24);
            }
    } else {
        su_rrect(&s, ix, iy, ICON, ICON, 14, t->app_id[0] ? accent : th.color[GTC_INFO] & 0xFFFFFF);
        char l[2] = { t->title[0] ? t->title[0] : '!', 0 };
        if (l[0] >= 'a' && l[0] <= 'z') l[0] = (char)(l[0] - 32);
        su_text(&s, &sysui_f_title, ix + (ICON - su_text_w(&sysui_f_title, l)) / 2, iy + 44, l, 0xFFFFFF, 0);
    }
    int tx = ix + ICON + 18, tw = CW - tx - 20;
    int vol = T.cur_vol && t == &T.cur, np = vol && t->body[0];   // np: the volume card says what plays (volkeys.c)
    su_text(&s, &sysui_f_body, tx, np ? 20 : 42, t->title, text, tx + tw);
    if (vol) {                                                   // the volume card: a level bar under the title
        int lv = T.cur_level < 0 ? 0 : T.cur_level > 100 ? 100 : T.cur_level, by = np ? 54 : 70;
        su_rrect(&s, tx, by, tw, 10, 5, line);
        if (lv) su_rrect(&s, tx, by, tw * lv / 100 < 10 ? 10 : tw * lv / 100, 10, 5, T.cur_level < 0 ? dim : accent);
        if (np) su_text(&s, &sysui_f_small, tx, 76, t->body, dim, tx + tw);   // "Artist - Title", cut with "..."
    } else
    su_para(&s, &sysui_f_small, tx, 70, tw, 22, t->body, dim);
    if (t->target != TT_NONE && !(t->flags & TOAST_NO_OPEN)) {
        const char *hint = "Home  Open";
        su_text(&s, &sysui_f_small, CW - 20 - su_text_w(&sysui_f_small, hint), CH - 12, hint, accent, 0);
    }
    finish_panel(card,CW,CH,line);
    dcache_clean_range(card, sizeof cards[0]);
    hvs_set_overlay(SLOT_TOAST, card, CW, CH, CW * 4, x_pos, T.y);
    T.render_us = us_now() - t0;
}

static void hide(void)
{
    hvs_set_overlay(SLOT_TOAST, 0, 0, 0, 0, 0, 0);
    T.showing = 0;
}

#define LW 600
#define LH 220
static uint32_t __attribute__((aligned(64))) loading_card[LW*LH];
int toast_loading_frame(struct prog *front)
{
    static int shown,drawn_progress;
    static uint64_t at,revision,phase;
    struct pin_loading_status job;
    int active=appthreads_loading_snapshot(front,&job);
    if(!active || sysui_active() || scrsave_running()) {
        if(shown) {
            hvs_set_overlay(SLOT_TOAST,0,0,0,0,0,0);shown=0;T.x_last=-1;
            loading_shown = 0;
            hvs_refresh();
        }
        return active;
    }
    uint64_t now=us_now(),tick=now/50000;
    if(shown && now-at<50000)return 1; // coalesce worker updates; at most 20 redraws/s
    if(shown && revision==job.revision && drawn_progress==job.progress && (job.progress!= -1 || phase==tick))return 1;
    at=now;revision=job.revision;phase=tick;drawn_progress=job.progress;
    if(!T.fonts){sysui_fonts_init();T.fonts=1;}
    struct guest_theme th={.size=sizeof(th)};guest_abi_theme_get(&th);
    struct surf s={loading_card,LW,LH,LW};
    uint32_t accent=th.color[GTC_ACCENT]&0xffffff;
    unsigned sw=1920,sh=1080;hvs_screen_size(&sw,&sh);
    scene_card(&th, (int)sw-MARGIN-LW, (int)sh-MARGIN-LH, LW, LH, loading_card);
    su_text(&s,&sysui_f_body,24,24,job.title,th.color[GTC_TEXT]&0xffffff,LW-24);
    su_para(&s,&sysui_f_small,24,72,LW-48,26,job.cancel_requested?"Finishing current stage...":job.stage,th.color[GTC_TEXT_DIM]&0xffffff);
    const char *hint=(job.flags&PIN_LOADING_CANCELABLE)?"B / Esc: cancel after this stage":"";
    su_text(&s,&sysui_f_small,24,140,hint,th.color[GTC_TEXT_DIM]&0xffffff,LW-24);
    su_rrect(&s,24,184,LW-48,10,5,th.color[GTC_LINE]&0xffffff);
    if(job.progress>=0)su_rrect(&s,24,184,(LW-48)*job.progress/1000,10,5,accent);
    else if(job.progress== -1) {
        unsigned step=(unsigned)(tick%64);if(step>=32)step=63-step;
        int x=24+(int)step*(LW-48-100)/31;
        su_rrect(&s,x,184,100,10,5,accent);
    }
    finish_panel(loading_card,LW,LH,th.color[GTC_LINE]&0xffffff);
    dcache_clean_range(loading_card,sizeof(loading_card));
    loading_shown = 1;
    hvs_set_overlay_argb(SLOT_TOAST,1);
    hvs_set_overlay(SLOT_TOAST,loading_card,LW,LH,LW*4,(int)sw-MARGIN-LW,(int)sh-MARGIN-LH);
    if(!shown)st_log("loading: %s: %s",front->id,job.title);
    shown=1;hvs_refresh();return 1;
}

const struct toast_cfg *toast_config(void)
{
    if (!T.cfg_read) cfg_load();
    return &T.cfg;
}
int toast_card_height(void) { return T.showing ? CH : 0; }

void toast_frame(struct prog *front)
{
    xfer_frame(front);                                           // the transfer card (xfer.c), stacked with toasts
    if(toast_loading_frame(front))return;
    uint64_t now = us_now();
    if (front && front->slot == SLOT_SHELL && (!T.cfg_read || now - T.cfg_at > CFG_EVERY_US)) cfg_load();
    if (T.route_pending == 1 && front && front->slot == SLOT_SHELL) {
        abi_event_push(front, TOAST_EV_OPEN_ROUTE, 0, 0);       // the dashboard reads it with shell_route()
        T.route_pending = 2;                                     // delivered; taken by toast_take_route
    }
    if (scrsave_running() || sysui_active()) {                   // never over a screensaver or the mini-dash
        if (T.showing) hide();
        T.vol_pending = 0;                                       // (a volume card is only worth showing now)
        if (T.cur_vol) T.cur_vol = 0;
        return;
    }
    T.offer = 0;                                                 // an "Open in dashboard" offer lives while the mini-dash is open
    toast_release(&T.st, now);
    if (T.vol_pending) {                                         // the volume card: at once, over any other toast
        T.vol_pending = 0;
        int was = T.showing && T.cur_vol;
        if (T.showing && !T.cur_vol && T.st.qn < TOAST_QMAX) {   // the toast it covers shows again after it
            memmove(&T.st.q[1], &T.st.q[0], sizeof T.st.q[0] * (size_t)T.st.qn);
            T.st.q[0] = T.cur; T.st.qn++;
        }
        T.cur = T.vol_item; T.cur_vol = 1; T.cur_level = T.vol_level;
        if (!was) {
            unsigned vw = 1920, vh = 1080;
            hvs_screen_size(&vw, &vh);
            int right = T.cfg.position == TOAST_TOP_RIGHT || T.cfg.position == TOAST_BOTTOM_RIGHT;
            T.x_rest = right ? (int)vw - MARGIN - CW : MARGIN;
            T.y = T.cfg.position <= TOAST_TOP_LEFT ? MARGIN : (int)vh - MARGIN - CH;
            T.t0 = now;
            hvs_set_overlay_argb(SLOT_TOAST, 1);
        } else if (now - T.t0 > TOAST_SLIDE_US) T.t0 = now - TOAST_SLIDE_US;   // at rest (or back from sliding out)
        T.dur = 2000000ULL;
        T.x_last = -1;                                           // place the plane again: the card changed
        T.showing = 1;
    }
    if (!T.showing) {
        if (!toast_pop(&T.st, &T.cur)) return;
        T.cur_vol = 0;
        unsigned sw = 1920, sh = 1080;
        hvs_screen_size(&sw, &sh);
        int right = T.cfg.position == TOAST_TOP_RIGHT || T.cfg.position == TOAST_BOTTOM_RIGHT;
        T.x_rest = right ? (int)sw - MARGIN - CW : MARGIN;
        T.y = T.cfg.position <= TOAST_TOP_LEFT ? MARGIN : (int)sh - MARGIN - CH;
        T.t0 = now;
        T.dur = (T.cur.flags & TOAST_HIGH) ? 6000000ULL : 4000000ULL;
        T.x_last = -1;
        T.showing = 1;
        hvs_set_overlay_argb(SLOT_TOAST, 1);
    }
    int x;
    unsigned sw = 1920, sh = 1080;
    hvs_screen_size(&sw, &sh);
    if (!toast_slide_x(now - T.t0, T.dur, T.x_rest, CW, (int)sw, &x)) { hide(); return; }
    if (T.x_rest == MARGIN) x = MARGIN;                          // left side: no slide (planes can't start off-screen)
    if (T.x_last < 0) {
        card_theme.size = sizeof card_theme;
        guest_abi_theme_get(&card_theme);
        render(&T.cur, x);
    } else if (x != T.x_last) {
        hvs_set_overlay(SLOT_TOAST, cards[card_index], CW, CH, CW * 4, x, T.y);
    }
    T.x_last = x;
}

void toast_prepare_frame(void)
{
    if (!T.showing || loading_shown || T.x_last < 0 || sysui_active() || scrsave_running()) return;
    if (card_theme.flags & GUEST_THEME_GLASS) render(&T.cur, T.x_last);
}

int toast_volume(const char *app_id, const char *title, const char *body, int level)
{
    if (!T.cfg_read) cfg_load();
    memset(&T.vol_item, 0, sizeof T.vol_item);
    snprintf(T.vol_item.app_id, sizeof T.vol_item.app_id, "%s", app_id ? app_id : "");
    snprintf(T.vol_item.title, sizeof T.vol_item.title, "%s", title ? title : "");
    snprintf(T.vol_item.body, sizeof T.vol_item.body, "%s", body ? body : "");
    T.vol_item.flags = TOAST_NO_OPEN;
    T.vol_item.target = TT_NONE;
    T.vol_item.merged = 1;
    T.vol_level = level;
    T.vol_pending = 1;
    return 0;
}

int toast_home(void)
{
    struct prog *front = cur;
    int dash = front && front->slot == SLOT_SHELL;
    int d = toast_home_decide(&T.cur, T.showing, dash);
    if (d == TH_NONE) return 0;
    hide();
    if (d == TH_OPEN_MICRO) {
        snprintf(T.micro_id, sizeof T.micro_id, "%s", T.cur.app_id);
        snprintf(T.micro_arg, sizeof T.micro_arg, "%s", T.cur.arg);
        T.micro_pending = 1;                                     // guest_frame opens it at this pause point
        return 1;
    }
    if (d == TH_ROUTE_NOW) {
        snprintf(T.route, sizeof T.route, "%s", toast_route_name(T.cur.target));
        snprintf(T.route_arg, sizeof T.route_arg, "%s", T.cur.arg);
        T.route_pending = 1;
        return 1;
    }
    // a game runs: the mini-dash opens (normal Home) with an offer to go there
    T.offer = 1;
    snprintf(T.offer_title, sizeof T.offer_title, "%s", T.cur.title);
    snprintf(T.offer_route, sizeof T.offer_route, "%s", toast_route_name(T.cur.target));
    snprintf(T.offer_arg, sizeof T.offer_arg, "%s", T.cur.arg);
    return 0;
}

int toast_take_micro(char id[65], char arg[64])
{
    if (!T.micro_pending) return 0;
    T.micro_pending = 0;
    memcpy(id, T.micro_id, 65);
    memcpy(arg, T.micro_arg, 64);
    return 1;
}

int toast_take_route(char route[32], char arg[64])
{
    if (!T.route_pending) return 0;
    T.route_pending = 0;
    memcpy(route, T.route, 32);
    memcpy(arg, T.route_arg, 64);
    return 1;
}

int toast_abi_route_take(char *route, uint32_t rn, char *arg, uint32_t an)
{
    if (!cur || cur->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (!T.route_pending || !route || !arg || rn < 2 || an < 2) return 0;
    T.route_pending = 0;
    snprintf(route, rn, "%s", T.route);
    snprintf(arg, an, "%s", T.route_arg);
    return 1;
}

int toast_route_offer(char title[48], char route[32], char arg[64])
{
    if (!T.offer) return 0;
    memcpy(title, T.offer_title, 48);
    memcpy(route, T.offer_route, 32);
    memcpy(arg, T.offer_arg, 64);
    return 1;
}

void toast_route_accept(void)
{
    if (!T.offer) return;
    T.offer = 0;
    memcpy(T.route, T.offer_route, 32);
    memcpy(T.route_arg, T.offer_arg, 64);
    T.route_pending = 1;                                         // delivered when the dashboard is back
    loader_request_suspend();                                    // the existing suspend flow
}

#endif // TOAST_HOST

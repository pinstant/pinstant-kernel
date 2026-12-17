// sysui.c - the mini-dash core (sysui.h): page stack, input (pad / keys with
// auto-repeat, physical typing), the side panel's buffer, the Home page and
// the kernel glue to the HVS plane and the loader. GPL-2.0-or-later. Agent G.
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "sysui_int.h"
#include "sysui_glass.h"
#include "mdg.h"
#include "kbd.h"
#include "inputdev.h"
#include "guest.h"
#include "social.h"
#include "context_tab.h"
#include "engset.h"
#ifndef HOST
#include "dbg.h"
#include "duo.h"
#endif

// ---- panel buffer ---------------------------------------------------------
#define SU_HMAX 1440                         // tallest supported screen
// Two buffers: a redraw goes into the one that is NOT on screen and the plane
// is then pointed at it (sysui_panel), so the picture being scanned out is
// never cleared or half drawn. Drawing in place flashed, most at the top,
// whenever a page redrew often.
//
// The two buffers are 3.7 MB each. The kernel image has no room for them
// when the dashboard is built in as the fallback UI (link.ld's 288 MB
// limit), so on the console they live in a fixed range claimed in
// PLATFORM_PLAN.md 1a: 0x1360_0000..0x13DF_FFFF (8 MB, 4 MB each), ordinary
// cached RAM like .fbmem and the live view's range below it. It is not
// cleared at boot and a warm reset keeps what was there, so both buffers
// are cleared before the first use (panel_ready). Nothing else may use it.
// The buffers are redrawn from state: they are in no snapshot and need not be.
#define PANEL_BYTES ((size_t)SU_PW * SU_HMAX * 4)
#ifdef HOST
static uint32_t __attribute__((aligned(64))) panel_mem[2][SU_PW * SU_HMAX];
#define panel_at(i) (panel_mem[i])
#else
#ifndef SYSUI_PANEL_MEM_ADDR
#define SYSUI_PANEL_MEM_ADDR 0x13600000UL
#endif
#define SYSUI_PANEL_MEM_BYTES 0x00800000UL
#define panel_at(i) ((uint32_t *)(SYSUI_PANEL_MEM_ADDR + (unsigned long)(i) * (SYSUI_PANEL_MEM_BYTES / 2)))
_Static_assert(PANEL_BYTES <= SYSUI_PANEL_MEM_BYTES / 2, "the mini-dash panel range holds both buffers");
#endif
static int panel_front, panel_cleared;
static void panel_clear(void) { memset(panel_at(0), 0, PANEL_BYTES); memset(panel_at(1), 0, PANEL_BYTES); panel_cleared = 1; }
static void panel_ready(void) { if (!panel_cleared) panel_clear(); }
#define panel (panel_at(panel_front))
static int ph = 1080;                        // panel height = screen height
static const uint32_t *panel_shown;          // what the plane shows: a CPU buffer or a GPU frame (mdg.h)

// ---- state ----------------------------------------------------------------
#define DEPTH 6
static const struct su_page *stack[DEPTH];
static int depth;
static int open_, dirty, changed, pending_act;
static unsigned last_sig;
static int last_hint_style = -1;
static long last_anim, now;
static void sys_refresh(int force);           // Home page status (below)

// ---- glass (Settings > Theme > Glass; sysui_glass.c) ------------------------
// The panel owns a filtered backdrop. A live producer refreshes it at
// commit time. Static panels reuse the previous pixels until they change.
static int glass_strength;                   // the theme's Glass blur at open, 0..100 (0 = off / Simple)
static uint32_t *glass_px;                   // SU_PW x glass_h, malloc'd
static int glass_h;
static uint32_t *glass_spare;
static uint32_t *glass_lo;                   // the same, small (before the scale-up): the GPU scales it
static int glass_gpu, glass_changed, panel_retained;
#ifndef HOST
static struct sg_pacer glass_pacer;
static int surface_updated;
static unsigned glass_keep;
static unsigned glass_updates, glass_hits, glass_replays;
#endif
static int glass_lw, glass_lh, glass_cx, glass_cw;
int sysui_glass_strength(void) { return open_ ? glass_strength : 0; }
void sysui_glass_take_small(uint32_t *lo, int lw, int lh, int cx, int cw)
{
    free(glass_lo);
    glass_lo = lo; glass_lw = lw; glass_lh = lh; glass_cx = cx; glass_cw = cw;
    dirty = 1;
}
void sysui_glass_take(uint32_t *px, int h)
{
    free(glass_px);
    glass_px = px; glass_h = px ? h : 0;
    dirty = 1;
}
static void glass_drop(void)
{
    glass_gpu = glass_changed = panel_retained = 0;
#ifndef HOST
    glass_pacer = (struct sg_pacer){0};
    surface_updated = 0;
#endif
    free(glass_spare); glass_spare = 0;
    free(glass_px); glass_px = 0; glass_h = 0;
    free(glass_lo); glass_lo = 0;
}

static unsigned held;                        // repeat state
static long next_rep;
static unsigned char prev_hid[8];
static int first_hid;                        // next report only sets prev_hid
static char title_[64];
static unsigned caps_;
static int fonts_ready;
#define NOTICE_W 960
#define NOTICE_H 112
static uint32_t __attribute__((aligned(64))) card_notice[NOTICE_W * NOTICE_H];
const uint32_t *sysui_card_notice_panel(int state, int *w, int *h)
{
    if (w) *w = NOTICE_W;
    if (h) *h = NOTICE_H;
    if (!state) return 0;
    if (!fonts_ready) { sysui_fonts_init(); su_pal_from_theme(0); fonts_ready = 1; }
    struct surf s = { card_notice, NOTICE_W, NOTICE_H, NOTICE_W };
    su_fill(&s, 0, 0, NOTICE_W, NOTICE_H, SU_VOID);
    su_fill(&s, 0, 0, 8, NOTICE_H, SU_WARNING);
    su_text(&s, &sysui_f_title, 32, 20,
            state == 2 ? "This is a different system SD card" : "Reinsert your system SD card", SU_WHITE, NOTICE_W - 64);
    su_text(&s, &sysui_f_small, 32, 62,
            "Use the same card to continue. Your games and saves will stay in place.", SU_MIST, NOTICE_W - 64);
    return card_notice;
}
static char micro_requested[65];
const char *sysui_micro_requested(void) { return micro_requested; }

const char *su_title(void) { return title_; }
unsigned su_caps(void) { return caps_; }
void su_dirty(void) { dirty = 1; }
void su_action(int act) { pending_act = act; }

void su_push(const struct su_page *p)
{
    if (depth == DEPTH) return;
    stack[depth++] = p;
    if (p->enter) p->enter();
    last_sig = p->sig ? p->sig() : 0;
    dirty = 1;
}

void su_pop(void)
{
    if (depth > 0) depth--;
    if (!depth) { su_action(SYSUI_ACT_CLOSED); return; }
    last_sig = stack[depth - 1]->sig ? stack[depth - 1]->sig() : 0;
    dirty = 1;
}

static void home_tab_on_open(void);
static void mtab_auto(void);
static char mtab_attempt[65];    // one automatic launch per visible selection, even after a failed start
static int tab_bar_focus;
static int mtab_focus_down;
static int mtab_focus;           // input belongs to the body, not the strip
static void home_tab_direct(int page);
static int open_root;                        // sysui_open_root: the page alone on the stack
void sysui_open(int page, const char *title, unsigned caps)
{
    su_text_abort();
    inputdev_clear_taps();
    if (!fonts_ready) { sysui_fonts_init(); fonts_ready = 1; }
    depth = 0;
    pending_act = 0;
    caps_ = caps;
    size_t n = 0;
    if (title) for (; title[n] && n < sizeof title_ - 1; n++) title_[n] = title[n];
    title_[n] = 0;
    held = ~0u;                              // ignore keys still down from the opening press
    first_hid = 1;
    int reopen = open_;                      // already open (a page jump: pinctl ui overlay.*, a toast's route)
    open_ = 1;
    {                                        // the dashboard's theme (Settings > Theme)
        struct guest_theme th;
#ifdef HOST
        int ok = sysui_theme_info(&th) == 0;
#else
        th.size = sizeof th;
        int ok = guest_abi_theme_get(&th) == 0;
#endif
        su_pal_from_theme(ok ? &th : 0);
        // Glass: as the dashboard's default when there is no theme file (on, its most blur; dim 75%)
        glass_strength = !ok ? GUEST_THEME_GLASS_BLUR_DEFAULT : th.flags & GUEST_THEME_GLASS ? (int)th.glass_blur : 0;
#ifndef HOST
        glass_strength = ok ? guest_blur_pct(&th) : 100;
        glass_keep = sg_keep(su_pal.light, ok ? (int)th.glass_dim : GUEST_THEME_GLASS_DIM_DEFAULT);
#endif
        sg_set_dim(ok ? (int)th.glass_dim : GUEST_THEME_GLASS_DIM_DEFAULT);
        // (the glue builds a new opening's glass; a page jump keeps this one: the glue's
        // "was open" skips the capture, which left the panel plain, 2026-12-13 on the Pi)
        if (!reopen) glass_drop();
    }
    sys_refresh(1);
    su_media_refresh(now, 1);
    mtab_attempt[0] = 0; mtab_focus = 0; tab_bar_focus = 0;
    home_tab_on_open();
    if (open_root && page == SYSUI_PAGE_WIFI) { su_push(&su_page_wifi); return; }   // Back closes: to the program
    su_push(&su_page_home);
    if (page == SYSUI_PAGE_WIFI) su_push(&su_page_wifi);
    else home_tab_direct(page);
}

void sysui_open_root(int page, const char *title, unsigned caps)
{
    open_root = 1;
    sysui_open(page, title, caps);
    open_root = 0;
}

static unsigned nav_from_keys(unsigned keys);
void sysui_open_unpressed(int page, const char *title, unsigned caps, unsigned keys_down)
{
    sysui_open(page, title, caps);
    held = nav_from_keys(keys_down);         // (nav_edges: only these wait for their release)
    next_rep = (long)(~0UL >> 1);                     // a direction held since before does not repeat
}

void sysui_close(void) { su_text_abort(); panel_clear(); panel_shown = 0; inputdev_clear_taps(); glass_drop(); open_ = 0; depth = 0; }
int  sysui_active(void) { return open_; }

void sysui_visualiser_return(long t)
{
    inputdev_clear_taps();
    held = ~0u;                         // consume wake and repeats through release
    first_hid = dirty = 1;
    now = t;
    su_media_refresh(t, 1);
    open_ = 1;
}
int  sysui_engset_open(void) { return open_ && depth > 0 && stack[depth - 1] == &su_page_engset; }

// ---- input ------------------------------------------------------------------

static int was_down(unsigned char u)
{
    for (int i = 2; i < 8; i++) if (prev_hid[i] == u) return 1;
    return 0;
}

// The first newly pressed printable key (or backspace) of this report.
static int typed_char(const unsigned char *hid)
{
    if (!hid) return 0;
    int ch = 0;
    // the layout of the keyboard typed on last (Devices tab; UK by default)
    int layout = inputdev_text_layout();
    for (int i = 2; i < 8 && !ch; i++) {
        unsigned char u = hid[i];
        if (u < 0x04 || was_down(u)) continue;
        int c = keylayout_char(layout, u, hid[0]);
        if (c == '\b') ch = SU_CH_BS;
        else if (c == '\r') ch = SU_CH_ENTER;
        else if (c >= 32 && c < 127) ch = c;
    }
    return ch;
}

// kbd.c maps W/S/A/D, E and Space to K_* too; on a typing page those are
// letters. Bits to drop: a letter is held and its arrow/Enter twin isn't.
static int hid_has(const unsigned char *hid, unsigned char u)
{
    for (int i = 2; i < 8; i++) if (hid[i] == u) return 1;
    return 0;
}
static unsigned typing_keys(const unsigned char *hid)
{
    static const struct { unsigned char letter, twin, twin2; unsigned bit; } t[] = {
        { 0x1A, 0x52, 0, K_UP }, { 0x16, 0x51, 0, K_DOWN }, { 0x04, 0x50, 0, K_LEFT },
        { 0x07, 0x4F, 0, K_RIGHT }, { 0x08, 0x28, 0x58, K_USE }, { 0x2C, 0, 0, K_FIRE },
    };
    unsigned drop = 0;
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (hid_has(hid, t[i].letter) && !(t[i].twin && hid_has(hid, t[i].twin)) &&
            !(t[i].twin2 && hid_has(hid, t[i].twin2)))
            drop |= t[i].bit;
    return drop;
}

static unsigned nav_from_keys(unsigned keys)
{
    unsigned n = 0;
    if (keys & K_UP) n |= SU_UP;
    if (keys & K_DOWN) n |= SU_DOWN;
    if (keys & K_LEFT) n |= SU_LEFT;
    if (keys & K_RIGHT) n |= SU_RIGHT;
    if (keys & (K_USE | K_FIRE)) n |= SU_OK;
    if (keys & K_ESC) n |= SU_BACK;
    if (keys & K_MENU) n |= SU_ALT;
    if (keys & K_TAB_PREV) n |= SU_TAB_PREV;
    if (keys & K_TAB_NEXT) n |= SU_TAB_NEXT;
    if (keys & K_NORTH) n |= SU_NORTH;
    return n;
}

#define REP_DELAY 380
#define REP_RATE  70
static unsigned nav_edges(unsigned keys)
{
    unsigned cur = nav_from_keys(keys);
    if (held == ~0u) {                       // just opened: wait for a full release
        if (cur) return 0;
        held = 0;
    }
    unsigned press = cur & ~held;
    unsigned dirs = cur & (SU_UP | SU_DOWN | SU_LEFT | SU_RIGHT);
    if (press & dirs) next_rep = now + REP_DELAY;
    else if (dirs && now >= next_rep) { press |= dirs; next_rep = now + REP_RATE; }
    held = cur;
    return press;
}

int sysui_frame(long t, unsigned keys, const unsigned char *hid)
{
    if (!open_) return SYSUI_ACT_NONE;
    now = t;
    const struct su_page *p = stack[depth - 1];
    int ch = 0;
    if (hid && first_hid) { memcpy(prev_hid, hid, 8); first_hid = 0; }
    if (p->takes_text && hid) {
        ch = typed_char(hid);
        keys &= ~typing_keys(hid);           // W/A/S/D/E/Space type, they don't navigate
    }
    if (hid && (p == &su_page_home || p == &su_page_country)) {  // Q/E switch tabs or page the country list
        if (hid_has(hid, 0x14)) keys |= K_TAB_PREV;
        if (hid_has(hid, 0x0C)) keys |= K_NORTH;   // I, the dashboard's key for the north button
        if (hid_has(hid, 0x08) && !hid_has(hid, 0x28) && !hid_has(hid, 0x58)) { keys &= ~(unsigned)K_USE; keys |= K_TAB_NEXT; }
    }
    unsigned nav = nav_edges(keys);
    if (ch) nav &= ~(SU_OK | SU_ALT);        // Enter typed (SU_CH_ENTER), not pressed
    if (hid) memcpy(prev_hid, hid, 8);
    if (nav || ch) p->input(nav, ch);

    if (!pending_act && depth == 1 && stack[0] == &su_page_home) mtab_auto();
    if (pending_act) {
        int a = pending_act;
        if (a == SYSUI_ACT_VISUALISER) {
            // Leave the page stack, tab and player focus intact. The nested
            // saver owns input until it returns, including shader changes.
            pending_act = 0;
            open_ = 0;
            return a;
        }
        if (a == SYSUI_ACT_MICRO) {
            pending_act = 0;
            held = ~0u;                     // a nested guest restores the launch HID report
            return a;                       // require release before accepting another action
        }
        sysui_close();
        return a;
    }
    p = stack[depth - 1];
    if (p == &su_page_home) { sys_refresh(0); if (su_media_refresh(t, 0)) dirty = 1; }
    unsigned sg = p->sig ? p->sig() : 0;
    if (sg != last_sig) { last_sig = sg; dirty = 1; }
    int hs = sysui_input_pad() ? 1 + sysui_pad_style() + 8 * (sysui_pad_swapped && sysui_pad_swapped()) : 0;   // the hints follow the input used last
    if (hs != last_hint_style) { last_hint_style = hs; dirty = 1; }
    if (p->animating && p->animating() && t - last_anim >= 100) { last_anim = t; dirty = 1; }
    return SYSUI_ACT_NONE;
}

// ---- shared drawing pieces ----------------------------------------------------
void su_header(struct surf *s, const char *eyebrow, const char *title)
{
    su_text(s, &sysui_f_small, SU_MX, 52, eyebrow, SU_RASP_LIGHT, SU_PW - SU_MX);
    su_text(s, &sysui_f_title, SU_MX, 82, title, SU_WHITE, SU_PW - SU_MX);
}

int su_row(struct surf *s, int y, const char *label, const char *value, int focused, int more)
{
    int x = SU_MX, w = SU_PW - 2 * SU_MX;
    if (focused) su_focus_ring(s, x, y, w, SU_ROW_H, SU_ROW_R, SU_CARBON);
    su_rrect(s, x, y, w, SU_ROW_H, SU_ROW_R, focused ? SU_SLATE : SU_GRAPHITE);
    int ty = y + (SU_ROW_H - sysui_f_body.line) / 2;
    int right = x + w - 24;
    if (more) { right -= 12; su_chevron(s, right, y + (SU_ROW_H - 14) / 2, SU_MIST); right -= 16; }
    int vx = right;
    if (value && value[0]) {
        vx = right - su_text_w(&sysui_f_body, value);
        if (vx < x + w / 2) vx = x + w / 2;
        su_text(s, &sysui_f_body, vx, ty, value, SU_MIST, right);
        vx -= 16;
    }
    su_text(s, &sysui_f_body, x + 24, ty, label, SU_WHITE, vx);
    return y + SU_ROW_H + SU_ROW_GAP;
}

static void footer(struct surf *s, const char *hints, int rule)
{
    if (rule) su_fill(s, SU_MX, ph - 84, SU_PW - 2 * SU_MX, 1, SU_LINE);
    su_hint_row(s, SU_MX, ph - 43, SU_PW - SU_MX, hints);
}

void su_hints(struct surf *s, const char *hints) { footer(s, hints, 1); }

void su_list_outline(struct surf *s, int y, int rows)
{
    if (rows > 0) {
        int h = rows * (SU_ROW_H + SU_ROW_GAP) - SU_ROW_GAP;
        su_focus_ring(s, SU_MX, y, SU_PW - 2 * SU_MX, h, SU_ROW_R, SU_CARBON);
    }
}

// Returns 1 when the list consumed the event. A second Confirm is the
// caller's row action. Back leaves the row in view without leaving the page.
int su_list_input(struct su_list *list, unsigned nav, int *focus, int first, int count, int total)
{
    int end = first + count;
    if (*focus < first || *focus >= end) {
        // Down into a bottom list enters the rows without stepping past row one.
        list->active = count > 0 && end == total && *focus == first - 1 && (nav & SU_DOWN);
        if (list->active) list->selected = 0;
        return 0;
    }
    list->selected = *focus - first;
    if (list->active && ((nav & (SU_LEFT | SU_RIGHT)) ||
        ((nav & SU_UP) && *focus == first) || ((nav & SU_DOWN) && *focus == end - 1))) {
        list->active = 0;
        su_dirty();
        if (nav & (SU_LEFT | SU_RIGHT)) return 1;
        // Fall through so the same press moves to the adjacent control.
    }
    if (list->active) {
        if (nav & SU_BACK) list->active = 0;
        else if (nav & SU_OK) return 0;
        else {
            su_list_nav(nav, &list->selected, count);
            *focus = first + list->selected;
            return 1;
        }
    } else if (nav & SU_OK) list->active = 1;
    else if (nav & SU_UP) { if (first > 0) *focus = first - 1; }
    else if (nav & SU_DOWN) { if (end < total) *focus = end; }
    else return !(nav & SU_BACK);
    su_dirty();
    return 1;
}

void su_list_nav(unsigned nav, int *focus, int n)
{
    if (n <= 0) { *focus = 0; return; }
    if (nav & SU_UP && *focus > 0) { (*focus)--; su_dirty(); }
    if (nav & SU_DOWN && *focus < n - 1) { (*focus)++; su_dirty(); }
    if (*focus >= n) *focus = n - 1;
}

// ---- Home page: three tabs (Game, Apps, Status), LB / RB or Q / E ---------------
// No Resume / Close row: B, Home and Guide already close the panel (user feedback).
// TAB_MICRO: the microapps' own tabs (docs/minidash-tabs.md), icons after Apps;
// which one is mtab_cur.
enum { TAB_GAME, TAB_CONTEXT, TAB_APPS, TAB_MICRO, TAB_STATUS, TAB_DEVICES, TAB_SETTINGS, TAB_N };
static const char *const tab_name[TAB_N] = { "Game", "", "Apps", "", "Status", "Devices", "Settings" };
static int tab;                                  // the open tab; kept while the same program runs
static char tab_title[sizeof title_];
enum { H_DASH, H_WIFI, H_SUSPEND, H_DUO_LAYOUT, H_QUIT, H_POWER, H_ENGSET, H_MEDIA0, H_MEDIA1, H_TAB_CHIPS,
       H_APP0 = 100, H_CONTEXT0 = 200, H_SETTING0 = 300 };
#define HOME_APPS 32
static struct guest_micro_info micro_all[HOME_APPS];   // every installed microapp
static int micro_all_n;
static struct guest_micro_info home_apps[HOME_APPS];   // the Apps tab: those not hidden by their own tab
static int home_app_n, home_app_top;

static int h_ids[HOME_APPS + 5], h_n, h_focus;
static struct pin_context_tab home_context;
static int context_present,context_top,context_reveal,context_lost;

// ---- app tabs: a microapp's "minidash_tab"; apps with the same id share one --------
#define MTAB_MAX 4
#define MTAB_APPS 4
struct mtab {
    char id[24], title[24], icon[16];
    int n, app[MTAB_APPS];                       // indices into micro_all
    int pick;                                    // the app the tab runs (0..n-1)
};
static struct mtab mtabs[MTAB_MAX];
static int mtab_n, mtab_cur;
static char mtab_open_id[24];                    // tab == TAB_MICRO: which one, by id (survives a rebuild)
static struct { char tab[24], app[65]; } mtab_mem[MTAB_MAX];   // the last app chosen in a shared tab
static char mtab_req_tab[24];                    // SYSUI_ACT_MICRO from a tab: its id ("" = from Apps)
static int mtab_req_compact;

static const char *mtab_mem_get(const char *id)
{
    for (int k = 0; k < MTAB_MAX; k++) if (mtab_mem[k].tab[0] && !strcmp(mtab_mem[k].tab, id)) return mtab_mem[k].app;
    return 0;
}
static void mtab_mem_put(const char *id, const char *app)
{
    int slot = MTAB_MAX - 1;
    for (int k = 0; k < MTAB_MAX; k++) if (!mtab_mem[k].tab[0] || !strcmp(mtab_mem[k].tab, id)) { slot = k; break; }
    snprintf(mtab_mem[slot].tab, sizeof mtab_mem[slot].tab, "%s", id);
    snprintf(mtab_mem[slot].app, sizeof mtab_mem[slot].app, "%s", app);
}
// Read the installed microapps; build the Apps list and the app tabs.
// An open app tab that has gone (its app removed) falls back to Apps.
const char *media_active_app(void) __attribute__((weak));
static void micro_refresh(void)
{
    micro_all_n = guest_micro_list(micro_all, HOME_APPS);
    if (micro_all_n < 0) micro_all_n = 0;
    if (micro_all_n > HOME_APPS) micro_all_n = HOME_APPS;
    home_app_n = mtab_n = 0;
    for (int k = 0; k < micro_all_n; k++) {
        const struct guest_micro_info *m = &micro_all[k];
        if (!m->tab_id[0] || !m->hide_from_apps) home_apps[home_app_n++] = *m;
        if (!m->tab_id[0]) continue;
        int t = 0;
        while (t < mtab_n && strcmp(mtabs[t].id, m->tab_id)) t++;
        if (t == mtab_n) {
            if (mtab_n == MTAB_MAX) continue;
            struct mtab *n = &mtabs[mtab_n++];
            memset(n, 0, sizeof *n);
            snprintf(n->id, sizeof n->id, "%s", m->tab_id);
        }
        struct mtab *b = &mtabs[t];
        if (b->n == MTAB_APPS) continue;
        b->app[b->n++] = k;
        if (!b->title[0] && m->tab_title[0]) snprintf(b->title, sizeof b->title, "%s", m->tab_title);
        if (!b->icon[0] && m->tab_icon[0]) snprintf(b->icon, sizeof b->icon, "%s", m->tab_icon);
    }
    const char *playing = media_active_app ? media_active_app() : 0;
    for (int t = 0; t < mtab_n; t++) {
        struct mtab *b = &mtabs[t];
        // built-in names win for the tabs the OS knows
        if (!strcmp(b->id, "media")) snprintf(b->title, sizeof b->title, "Media");
        else if (!strcmp(b->id, "social")) snprintf(b->title, sizeof b->title, "Social");
        else if (!b->title[0]) snprintf(b->title, sizeof b->title, "%s", micro_all[b->app[0]].title);
        // the app chosen last time, else the one that is playing, else the first
        const char *want = mtab_mem_get(b->id);
        b->pick = 0;
        for (int k = 0; k < b->n; k++) if (playing && !strcmp(micro_all[b->app[k]].id, playing)) b->pick = k;
        for (int k = 0; want && k < b->n; k++) if (!strcmp(micro_all[b->app[k]].id, want)) b->pick = k;
    }
    mtab_cur = -1;
    for (int t = 0; t < mtab_n; t++) if (!strcmp(mtabs[t].id, mtab_open_id)) mtab_cur = t;
    if (tab == TAB_MICRO && mtab_cur < 0) { tab = TAB_APPS; h_focus = 0; }
}
static void mtab_select(int t) { mtab_cur = t; snprintf(mtab_open_id, sizeof mtab_open_id, "%s", t >= 0 ? mtabs[t].id : ""); }
static const struct guest_micro_info *mtab_app(void)
{
    return tab == TAB_MICRO && mtab_cur >= 0 ? &micro_all[mtabs[mtab_cur].app[mtabs[mtab_cur].pick]] : 0;
}
const char *sysui_micro_tab(int *compact) { if (compact) *compact = mtab_req_compact; return mtab_req_tab; }

// The tab app the kernel is running (parked or not), "" = none; and the
// cold start, until its first frame covers the body.
static char mtab_hosted[65];
static int mtab_loading;
void sysui_tab_hosted(const char *app, int loading)
{
    if (strcmp(mtab_hosted, app ? app : "") || mtab_loading != loading) su_dirty();
    if (app != mtab_hosted) snprintf(mtab_hosted, sizeof mtab_hosted, "%s", app ? app : "");
    mtab_loading = loading;
}
static void mtab_request(const struct guest_micro_info *m, int focus)
{
    mtab_mem_put(mtabs[mtab_cur].id, m->id);
    snprintf(mtab_attempt, sizeof mtab_attempt, "%s", m->id);
    snprintf(micro_requested, sizeof micro_requested, "%s", m->id);
    snprintf(mtab_req_tab, sizeof mtab_req_tab, "%s", mtabs[mtab_cur].id);
    mtab_req_compact = m->tab_compact;
    mtab_focus = focus;
    mtab_focus_down = 0;
    su_dirty();
    su_action(SYSUI_ACT_MICRO);
}

static void mtab_auto(void)
{
    const struct guest_micro_info *m = mtab_app();
    if (!m) { mtab_attempt[0] = 0; return; }
    if (!strcmp(mtab_attempt, m->id)) return;
    // Keep a shared selector active while its app paints the body. A
    // single-app tab can give input straight to its content.
    if (!strcmp(mtab_hosted, m->id) && (tab_bar_focus || h_focus || mtabs[mtab_cur].n > 1)) {
        snprintf(mtab_attempt, sizeof mtab_attempt, "%s", m->id);
        return;
    }
    mtab_request(m, !tab_bar_focus && !h_focus && mtabs[mtab_cur].n == 1);
}
// The open tab shows the hosted app (its window belongs on screen).
int sysui_tab_shows(const char *app)
{
    const struct guest_micro_info *m = mtab_app();
    return m && app && app[0] && !strcmp(m->id, app) && open_ && depth == 1 && stack[0] == &su_page_home;
}
// Keep the guest plane and the panel's hit targets on the same grid.
enum { TAB_Y = 88, BODY_Y = TAB_Y + 68 + 24, CHIPS_H = 48, CHIP_GAP = 16 };
static int media_tab(void) { return tab == TAB_MICRO && mtab_cur >= 0 && !strcmp(mtabs[mtab_cur].id, "media"); }
static int mtab_body_top(void)
{
    return BODY_Y + (mtab_cur >= 0 && mtabs[mtab_cur].n > 1 ? CHIPS_H + CHIP_GAP : 0);
}
// The player replaces the footer rule. Give the saved height to both
// the panel and the hosted browser's visible area.
enum { HOME_FOOTER = 100, PLAYER_FOOTER = 76 };
static int home_inset(int player_h)
{
    return player_h ? player_h + PLAYER_FOOTER : HOME_FOOTER;
}
// The body an app runs in, in panel pixels (sysui_panel's x, y add on).
int sysui_tab_body(int *x, int *y, int *w, int *h)
{
    if (tab != TAB_MICRO || mtab_cur < 0) return -1;
    *x = SU_MX / 2; *w = SU_PW - SU_MX;
    *y = mtab_body_top(); *h = ph - HOME_FOOTER - 8 - *y;
    return *h > 64 ? 0 : -1;
}

// The strip's order: Game, the app's own tab, Apps, the app tabs, Status, Devices, Settings.
// A position is tab * 16 + the app tab.
static int tab_positions(int *pos)
{
    int n = 0;
    for (int i = 0; i < TAB_N; i++) {
        if (i == TAB_CONTEXT && !context_present) continue;
        if (i == TAB_MICRO) { for (int t = 0; t < mtab_n; t++) pos[n++] = TAB_MICRO * 16 + t; continue; }
        pos[n++] = i * 16;
    }
    return n;
}
static void tab_step(int dt)
{
    int pos[TAB_N + MTAB_MAX], n = tab_positions(pos), at = 0;
    int here = tab * 16 + (tab == TAB_MICRO ? mtab_cur : 0);
    for (int k = 0; k < n; k++) if (pos[k] == here) at = k;
    at = ((at + dt) % n + n) % n;
    tab = pos[at] / 16;
    mtab_select(tab == TAB_MICRO ? pos[at] % 16 : -1);
}
static uint32_t context_focus_id;
static int choice_open,choice_focus;
static int choice_setting=-1;                    // >= 0: the picker edits this OS setting (Settings tab), not an app row
static struct pin_context_row choice_row;
static int choice_still_valid(void){
    if(choice_setting>=0)return tab==TAB_SETTINGS&&su_settings_at(choice_setting);
    if(!context_present)return 0;
    for(unsigned n=0;n<home_context.count;n++){
        const struct pin_context_row *r=&home_context.rows[n];
        if(r->id==choice_row.id&&r->type==PIN_CONTEXT_CHOICE&&!(r->flags&PIN_CONTEXT_ROW_F_DISABLED)&&!strcmp(r->value,choice_row.value))return 1;
    }
    return 0;
}
static void context_refresh(void)
{
    const struct pin_context_tab *p=context_tab_visible();
    context_present=p && p->count<=PIN_CONTEXT_TAB_MAX_ROWS;
    if(context_present) {
        home_context=*p;home_context.title[sizeof home_context.title-1]=0;
        for(unsigned n=0;n<home_context.count;n++) {
            home_context.rows[n].label[63]=0;home_context.rows[n].value[63]=0;
        }
    } else if(tab==TAB_CONTEXT) {tab=TAB_GAME;h_focus=0;context_top=0;context_focus_id=0;context_lost=1;}
    if(choice_open&&!choice_still_valid()){choice_open=0;context_lost=1;su_dirty();}
}
static int context_selectable(const struct pin_context_row *r)
{
    return r->id && (r->type==PIN_CONTEXT_ACTION||r->type==PIN_CONTEXT_TOGGLE||r->type==PIN_CONTEXT_CHOICE) &&
        !(r->flags&PIN_CONTEXT_ROW_F_DISABLED);
}
static void context_remember(void)
{
    context_focus_id=0;
    if(tab==TAB_CONTEXT && h_n && h_ids[h_focus]>=H_CONTEXT0) {
        unsigned n=(unsigned)(h_ids[h_focus]-H_CONTEXT0);
        if(n<home_context.count)context_focus_id=home_context.rows[n].id;
    }
}


static void home_items(void)
{
    int previous=h_n&&h_focus<h_n?h_ids[h_focus]:-1;
    context_refresh();
    micro_refresh();
    h_n = 0;
    if (tab == TAB_GAME) {
        if (caps_ & SYSUI_CAN_DASHBOARD) h_ids[h_n++] = H_DASH;
        if (caps_ & SYSUI_CAN_ENGSET) h_ids[h_n++] = H_ENGSET;   // the engine declares settings (sysui_engset.c)
        if (caps_ & SYSUI_DUO) h_ids[h_n++] = H_DUO_LAYOUT;
        if (caps_ & SYSUI_CAN_QUIT) h_ids[h_n++] = H_QUIT;
        h_ids[h_n++] = H_POWER;                      // always, also with no game running
    } else if(tab==TAB_CONTEXT) {
        for(unsigned n=0;n<home_context.count;n++)
            if(context_selectable(&home_context.rows[n]))h_ids[h_n++]=H_CONTEXT0+(int)n;
    } else if (tab == TAB_STATUS) h_ids[h_n++] = H_WIFI;
    else if (tab == TAB_SETTINGS) {
        for (int k = 0; k < su_settings_count(); k++) h_ids[h_n++] = H_SETTING0 + k;
    } else if (tab == TAB_APPS) {
        for (int k = 0; k < home_app_n; k++) h_ids[h_n++] = H_APP0 + k;
    } else if (tab == TAB_MICRO) {
        h_ids[h_n++] = H_TAB_CHIPS;   // shared selector, or the main strip for a single app
    }
    // The Media browser shares the system card with the standard tabs.
    for (int k = 0; tab!=TAB_DEVICES && tab!=TAB_CONTEXT && (tab!=TAB_MICRO || media_tab()) && k < su_media_stops() && h_n < (int)(sizeof h_ids / sizeof *h_ids); k++) h_ids[h_n++] = H_MEDIA0 + k;   // Now Playing, on every tab
    if(tab==TAB_CONTEXT) {
        int found=-1;
        for(int n=0;n<h_n;n++) {
            int row=h_ids[n]-H_CONTEXT0;
            if(row>=0 && (unsigned)row<home_context.count &&
               home_context.rows[row].id==context_focus_id)found=n;
            if(!context_focus_id && h_ids[n]==previous && previous>=H_MEDIA0 && previous<=H_MEDIA1)found=n;
        }
        if(found<0 && context_focus_id){h_focus=0;context_reveal=1;}
        else if(found>=0)h_focus=found;
    }
    if (h_focus >= h_n) h_focus = h_n ? h_n - 1 : 0;
    context_remember();
}
// The focused Now Playing stop, -1 = none.
static int media_focus(void) { return !tab_bar_focus && h_n && h_ids[h_focus] >= H_MEDIA0 && h_ids[h_focus] <= H_MEDIA1 ? h_ids[h_focus] - H_MEDIA0 : -1; }

static struct su_list app_list;
static void home_enter(void) { app_list = (struct su_list){0}; choice_open=0; h_focus = 0; context_focus_id=0; context_top=0; context_reveal=1; home_items(); context_lost=0; }

// A parked tab app gave the input back: LB / RB (dt) change tab, or it
// unfocused itself at its root (dt 0): the strip has the input.
void sysui_tab_from_app(int dt)
{
    if (!open_) return;
    while (depth > 1) su_pop();
    if (dt) {
        app_list = (struct su_list){0};
        tab_step(dt);
        if (tab == TAB_DEVICES) su_devices_enter();
        h_focus = 0; context_focus_id = 0; context_top = 0; context_reveal = 1;
    }
    home_items();
    // A shared tab has an app selector above the body. A single app
    // hands Up straight to the tab bar. Preserve focus on cold starts.
    if (dt) tab_bar_focus = 0;
    else if (tab == TAB_MICRO && mtab_cur >= 0 && mtabs[mtab_cur].n == 1) tab_bar_focus = 1;
    mtab_focus = 0;
    held = ~0u;     // don't repeat the key that returned focus or changed tabs
    first_hid = 1;
    h_focus = 0;
    su_dirty();
}

// Down at the end of a Media browser goes to the first available
// player control. Up returns to the same running browser and selection.
void sysui_tab_player(void)
{
    if (!media_tab()) return;
    home_items();
    if (h_n > 1) { tab_bar_focus = mtab_focus = 0; h_focus = 1; su_dirty(); }
}

// Opening: Game, unless the same program had another tab open last time.
static void home_tab_on_open(void)
{
    if (strcmp(tab_title, title_)) { tab = TAB_GAME; memcpy(tab_title, title_, sizeof tab_title); }
}

static void home_tab_direct(int page)
{
    switch(page){
    case SYSUI_PAGE_GAME:tab=TAB_GAME;break;
    case SYSUI_PAGE_APPS:tab=TAB_APPS;home_app_top=0;break;
    case SYSUI_PAGE_STATUS:tab=TAB_STATUS;break;
    case SYSUI_PAGE_DEVICES:tab=TAB_DEVICES;su_devices_enter();break;
    case SYSUI_PAGE_SETTINGS:tab=TAB_SETTINGS;break;
    default:return;
    }
    h_focus=0;home_items();su_dirty();
}

static void home_input(unsigned nav, int ch)
{
    (void)ch;
    home_items();
    // An owner can clear/exit during a LIVE overlay. Never reinterpret the
    // next activation of its removed control as Game/Quit or another tab.
    if(context_lost){context_lost=0;if(nav&SU_BACK)su_pop();su_dirty();return;}
    if(choice_open){
        int n=(int)pin_context_choice_count(choice_row.value);
        if(nav&SU_BACK){choice_open=0;su_dirty();return;}
        su_list_nav(nav,&choice_focus,n);
        if(nav&SU_OK){
            // An OS setting applies at once and the panel stays open, so the
            // change can be seen behind it and tried again.
            if(choice_setting>=0){const struct su_setting *st=su_settings_at(choice_setting);if(st&&choice_focus<n)st->set(choice_focus);}
            else if(context_tab_select_choice(choice_row.id,(uint32_t)choice_focus))su_action(SYSUI_ACT_CLOSED);
            choice_open=0;su_dirty();
        }
        return;
    }

    // Y (keyboard I): to the dashboard, from any tab. Today that is what the
    // Dashboard row and holding Home do (loader_home_hold: the game is frozen
    // in memory, not written to the card, and the dashboard starts).
    if ((nav & SU_NORTH) && (caps_ & SYSUI_CAN_DASHBOARD)) { su_action(SYSUI_ACT_DASHBOARD); return; }
    if (media_tab() && media_focus() == 0 && (nav & SU_UP) && !su_media_editing()) {
        h_focus = 0;
        mtab_request(mtab_app(), 1);
        return;
    }
    if (media_focus() >= 0) nav = su_media_input(media_focus(), nav, now);   // Left / Right / A act on the card
    if (!tab_bar_focus && tab == TAB_MICRO && media_focus() < 0 && !(nav & (SU_TAB_PREV | SU_TAB_NEXT)) && (nav & (SU_LEFT | SU_RIGHT))) {
        struct mtab *b = &mtabs[mtab_cur];
        int to = b->pick + (nav & SU_LEFT ? -1 : 1);
        if (to >= 0 && to < b->n) {                // a shared tab: which app runs in it
            b->pick = to;
            mtab_mem_put(b->id, micro_all[b->app[to]].id);
            nav &= ~(unsigned)(SU_LEFT | SU_RIGHT);
            su_dirty();
        }
    }
    unsigned prev = SU_TAB_PREV, next = SU_TAB_NEXT;
    if (tab_bar_focus) { prev |= SU_LEFT; next |= SU_RIGHT; }
    int dt = !!(nav & next) - !!(nav & prev);
    if (dt) {                                    // a new tab: its first row, or the same Now Playing stop
        int mf = media_focus();
        app_list = (struct su_list){0};
        tab_step(dt);
        if(tab==TAB_DEVICES)su_devices_enter();
        h_focus = 0;context_focus_id=0;context_top=0;context_reveal=1;
        home_items();
        if (mf >= 0) for (int i = 0; i < h_n; i++) if (h_ids[i] == H_MEDIA0 + mf) h_focus = i;
        su_dirty();
    }
    if (dt) return;
    if (tab_bar_focus) {
        if (nav & SU_BACK) { su_pop(); return; }
        if (nav & (SU_DOWN | SU_OK)) {
            tab_bar_focus = 0;
            if (tab == TAB_MICRO && mtabs[mtab_cur].n == 1) {
                mtab_request(mtab_app(), 1);
                mtab_focus_down = !!(nav & SU_DOWN);
            }
            if (tab == TAB_APPS && (nav & SU_DOWN) && home_app_n && home_app_n == h_n) {
                h_focus = app_list.selected = 0;
                app_list.active = 1;
            }
            su_dirty();
        }
        return;
    }
    if (tab == TAB_APPS && h_focus < home_app_n) {
        if ((nav & SU_UP) && (!app_list.active || !h_focus)) {
            app_list.active = 0; tab_bar_focus = 1; su_dirty(); return;
        }
        if (su_list_input(&app_list, nav, &h_focus, 0, home_app_n, h_n)) return;
    }
    if ((nav & SU_UP) && (tab == TAB_DEVICES ? su_devices_at_top() :
        h_focus == 0 && (tab != TAB_CONTEXT || context_top == 0))) {
        tab_bar_focus = 1;
        su_dirty();
        return;
    }
    if (tab == TAB_DEVICES) { su_devices_input(nav); return; }
    int before=h_focus;
    if (tab == TAB_MICRO && media_focus() < 0 && !dt && !(nav & SU_BACK) && (nav & (SU_DOWN | SU_OK))) {
        const struct guest_micro_info *m = mtab_app();
        if (m) {
            mtab_request(m, 1);
            mtab_focus_down = !!(nav & SU_DOWN);
        }
        return;
    }
    su_list_nav(nav, &h_focus, h_n);
    if (tab == TAB_APPS && before >= home_app_n && h_focus < home_app_n && app_list.selected < home_app_n)
        h_focus = app_list.selected;
    if(tab==TAB_CONTEXT) {
        if(h_focus!=before)context_reveal=1;
        else if(nav&SU_UP && context_top>0){context_top--;context_reveal=0;su_dirty();}
        else if(nav&SU_DOWN && context_top+1<(int)home_context.count){context_top++;context_reveal=0;su_dirty();}
        context_remember();
    }
    if (nav & SU_BACK) { su_pop(); return; }
    if (!(nav & SU_OK) || !h_n) return;
    if(tab==TAB_CONTEXT && h_ids[h_focus]>=H_CONTEXT0) {
        unsigned n=(unsigned)(h_ids[h_focus]-H_CONTEXT0);
        if(n<home_context.count && context_selectable(&home_context.rows[n])){
            const struct pin_context_row *r=&home_context.rows[n];
            if(r->type==PIN_CONTEXT_CHOICE && pin_context_choice_count(r->value)){
                choice_setting=-1;choice_row=*r;choice_focus=(int)PIN_CONTEXT_CHOICE_SELECTED(r->flags);choice_open=1;su_dirty();
            }else if(context_tab_select(r->id))su_action(SYSUI_ACT_CLOSED);
        }
        return;
    }
    if (h_ids[h_focus] >= H_SETTING0) {
        const struct su_setting *st = su_settings_at(h_ids[h_focus] - H_SETTING0);
        if (st && st->page) { su_push(st->page); return; }
        if (st && pin_context_choice_count(st->choices)) {
            memset(&choice_row, 0, sizeof choice_row);
            choice_row.type = PIN_CONTEXT_CHOICE;
            int cur = st->get();
            choice_row.flags = PIN_CONTEXT_CHOICE_INDEX(cur);
            snprintf(choice_row.label, sizeof choice_row.label, "%s", st->label);
            snprintf(choice_row.value, sizeof choice_row.value, "%s", st->choices);
            choice_setting = h_ids[h_focus] - H_SETTING0; choice_focus = cur; choice_open = 1; su_dirty();
        }
        return;
    }
    if (h_ids[h_focus] >= H_APP0 && h_ids[h_focus] < H_CONTEXT0) {
        int k = h_ids[h_focus] - H_APP0;
        if (k < home_app_n) {
            snprintf(micro_requested, sizeof micro_requested, "%s", home_apps[k].id);
            mtab_req_tab[0] = 0; mtab_req_compact = 0;
            su_action(SYSUI_ACT_MICRO);
        }
        return;
    }
    switch (h_ids[h_focus]) {
    case H_DASH: su_action(SYSUI_ACT_DASHBOARD); break;
    case H_WIFI: su_push(&su_page_wifi); break;
    case H_SUSPEND: su_action(SYSUI_ACT_SUSPEND); break;
    case H_DUO_LAYOUT:
        caps_ ^= SYSUI_DUO_STACKED;
#ifndef HOST
        duo_set_stacked(!!(caps_ & SYSUI_DUO_STACKED));
#endif
        su_dirty();
        break;
    case H_QUIT: su_push(&su_page_quit); break;
    case H_ENGSET: su_push(&su_page_engset); break;
    case H_POWER: su_push(&su_page_power); break;     // asks first: it deletes the resume point
    }
}

#include "wifi.h"
static unsigned home_sig(void)
{
    struct wifi_status st;
    wifi_status(&st);
    home_items();
    unsigned sig = (unsigned)st.state ^ (context_present?0x51c7u:0);
    if(context_present) {
        const unsigned char *p=(const unsigned char *)&home_context;
        size_t bytes=sizeof home_context-sizeof home_context.rows+
            home_context.count*sizeof home_context.rows[0];
        for(size_t n=0;n<bytes;n++)sig=(sig*33)^p[n];
    }
    if (tab == TAB_APPS) {
        sig ^= (unsigned)home_app_n << 8;
        for (int k = 0; k < home_app_n; k++) sig = sig * 33 + home_apps[k].badge;
    }
    sig ^= (unsigned)mtab_n << 20;                // app tabs come and go with installs
    for (int t = 0; t < mtab_n; t++) sig = sig * 33 + (unsigned)mtabs[t].n * 7 + (unsigned)mtabs[t].pick;
    if(tab==TAB_DEVICES)sig^=su_devices_sig();
    if(tab==TAB_SETTINGS)sig^=su_settings_sig();
    return sig;
}

// ---- system status (sysui.h struct sysui_sys) -----------------------------------
static struct sysui_sys sys_;
static long sys_t;

// Refresh at most once a second while open; dirty only on a visible change.
static void sys_refresh(int force)
{
    if (!force && now - sys_t < 1000) return;
    sys_t = now;
    struct sysui_sys n;
    memset(&n, 0, sizeof n);
    sysui_sys_info(&n);
    if (memcmp(&n, &sys_, sizeof n)) { sys_ = n; dirty = 1; }
#ifndef HOST
    if (force) {                                 // one line per open: checkable from the remote log
        char l[96];                              // dbg lines keep 72 chars
        snprintf(l, sizeof l, "sysui: card %d %lluM free, key %d, net %d %s, acct %d, utc %s",
                 n.card, (unsigned long long)(n.card_free >> 20), n.sys_ok, n.net, n.ip, n.n_acct,
                 n.utc_min >= 0 ? "set" : "-");
        dbg_log(l);
    }
#endif
}

static void fmt_bytes(char *o, size_t n, uint64_t b)
{
    static const char *u[] = { "B", "KB", "MB", "GB", "TB" };
    int i = 0;
    uint64_t x10 = b * 10;
    while (x10 >= 10240 && i < 4) { x10 /= 1024; i++; }
    if (x10 >= 1000 || i == 0) snprintf(o, n, "%u %s", (unsigned)((x10 + 5) / 10), u[i]);
    else snprintf(o, n, "%u.%u %s", (unsigned)(x10 / 10), (unsigned)(x10 % 10), u[i]);
}

// ---- the status section: rows in the dashboard's style (ui.c row() /
// summary(): a rounded card, a tinted icon box, a title with a muted line
// under it, the value on the right) -----------------------------------------
#include "../ui/ui_atlas.h"
#include "safestop_ui.h"                         // safestop_wait_text
#define ST_H    80                               // one info row
#define ST_BAR  14                               // extra for the card's usage bar
#define ST_BOX  48                               // icon box

struct st_row {
    int icon;                                    // UI_ICON_*, or -2 = Wi-Fi bars
    uint32_t ic;
    char title[64], sub[64], value[32];
    int bar;                                     // per mille used, -1 none
};

static int st_draw(struct surf *s, int y, const struct st_row *r)
{
    int x = SU_MX, w = SU_PW - 2 * SU_MX, h = ST_H + (r->bar >= 0 ? ST_BAR : 0);
    su_rrect(s, x, y, w, h, SU_ROW_R, SU_GRAPHITE);
    int bx = x + 16, by = y + (ST_H - ST_BOX) / 2;
    su_rrect(s, bx, by, ST_BOX, ST_BOX, 10, su_mix(SU_GRAPHITE, r->ic, 41));   // the colour at 16 %
    if (r->icon == -2) su_signal(s, bx + 12, by + 14, sys_.rssi ? sys_.rssi : -60, r->ic, SU_LINE);
    else su_icon(s, r->icon, bx + (ST_BOX - SU_ICON) / 2, by + (ST_BOX - SU_ICON) / 2, r->ic);
    int tx = bx + ST_BOX + 16, right = x + w - 20;
    int two = r->sub[0] != 0;
    int ty = y + (ST_H - (two ? sysui_f_body.line + 2 + sysui_f_small.line : sysui_f_body.line)) / 2;
    int vx = right;
    if (r->value[0]) {
        vx = right - su_text_w(&sysui_f_small, r->value);
        su_text(s, &sysui_f_small, vx, ty + (sysui_f_body.ascent - sysui_f_small.ascent), r->value, SU_MIST, 0);
        vx -= 16;
    }
    su_text(s, &sysui_f_body, tx, ty, r->title, SU_WHITE, vx);
    if (two) su_text(s, &sysui_f_small, tx, ty + sysui_f_body.line + 2, r->sub, SU_MIST, right);
    if (r->bar >= 0) {
        int yb = y + ST_H - 6, bw = right - tx, fw = bw * r->bar / 1000;
        su_rrect(s, tx, yb, bw, 6, 3, SU_SLATE);
        if (r->bar > 0) su_rrect_grad(s, tx, yb, fw < 6 ? 6 : fw, 6, 3, SU_RASP_DEEP, SU_RASP_LIGHT);
    }
    return y + h + SU_ROW_GAP;
}

static void status_block(struct surf *s, int y, int bottom)
{
    const struct sysui_sys *q = &sys_;
    struct st_row r[5 + SYSUI_ACCTS];
    int n = 0;
    char a[32], b[32];
    memset(r, 0, sizeof r);
    for (int i = 0; i < 5 + SYSUI_ACCTS; i++) r[i].bar = -1;
    // A system update's restart is waiting for a game (safestop.h): first, it is the news
    if (q->stop_wait) {
        r[n].icon = UI_ICON_ALERT; r[n].ic = SU_WARNING;
        snprintf(r[n].title, sizeof r[n].title, "Update waiting");
        safestop_wait_text(q->stop_wait, q->stop_title, r[n].sub, (int)sizeof r[n].sub);
        n++;
    }
    // An OS update that did not start here is parked until the store has a newer one (sysupdate.c)
    if (q->os_parked[0]) {
        r[n].icon = UI_ICON_ALERT; r[n].ic = SU_WARNING;
        snprintf(r[n].title, sizeof r[n].title, "System update not installed");
        snprintf(r[n].sub, sizeof r[n].sub, "Version %s did not start here \xB7 waiting for a newer one", q->os_parked);
        n++;
    }
    // Game card
    if (q->card == SYSUI_CARD_READY) {
        r[n].icon = UI_ICON_CARD; r[n].ic = SU_RASP_LIGHT;
        snprintf(r[n].title, sizeof r[n].title, "%s", q->card_name[0] ? q->card_name : "Game card");
        fmt_bytes(a, sizeof a, q->card_size - q->card_free);
        fmt_bytes(b, sizeof b, q->card_size);
        snprintf(r[n].sub, sizeof r[n].sub, "%s used of %s", a, b);
        fmt_bytes(a, sizeof a, q->card_free);
        snprintf(r[n].value, sizeof r[n].value, "%s free", a);
        r[n].bar = q->card_size ? (int)((q->card_size - q->card_free) * 1000 / q->card_size) : 0;
    } else {
        r[n].icon = q->card == SYSUI_CARD_PROBLEM ? UI_ICON_ALERT : q->card == SYSUI_CARD_NONE ? UI_ICON_CARD_MISSING : UI_ICON_CARD;
        r[n].ic = q->card == SYSUI_CARD_PROBLEM ? SU_ERROR : q->card == SYSUI_CARD_NOT_SET_UP ? SU_WARNING : SU_MIST;
        snprintf(r[n].title, sizeof r[n].title, "%s", q->card == SYSUI_CARD_NONE ? "No game card" : q->card == SYSUI_CARD_BUSY ? "Reading the game card" :
                 q->card == SYSUI_CARD_PROBLEM ? "Game card problem" : "Game card not set up");
        snprintf(r[n].sub, sizeof r[n].sub, "%s", q->card_detail);
    }
    n++;
    // System key
    r[n].icon = q->sys_ok ? UI_ICON_GEAR : UI_ICON_ALERT;
    r[n].ic = q->sys_ok ? SU_MIST : SU_WARNING;
    snprintf(r[n].title, sizeof r[n].title, "System key");
    if (q->sys_ok) {
        fmt_bytes(a, sizeof a, q->sys_free);
        snprintf(r[n].value, sizeof r[n].value, "%s free", a);
        if (q->sys_size) { fmt_bytes(b, sizeof b, q->sys_size); snprintf(r[n].sub, sizeof r[n].sub, "Settings and saves \xB7 %s", b); }
    } else snprintf(r[n].sub, sizeof r[n].sub, "Not found");
    n++;
    // Network
    if (q->net == SYSUI_NET_WIFI) {
        r[n].icon = -2; r[n].ic = SU_SUCCESS;
        snprintf(r[n].title, sizeof r[n].title, "%s", q->ssid[0] ? q->ssid : "Wi-Fi");
        snprintf(r[n].sub, sizeof r[n].sub, "Wi-Fi \xB7 %s", q->ip[0] ? q->ip : "no address yet");
    } else if (q->net == SYSUI_NET_ETHERNET) {
        r[n].icon = UI_ICON_WIRED; r[n].ic = SU_SUCCESS;
        snprintf(r[n].title, sizeof r[n].title, "Ethernet");
        snprintf(r[n].sub, sizeof r[n].sub, "Connected \xB7 %s", q->ip);
    } else {
        int conn = q->net == SYSUI_NET_CONNECTING;
        r[n].icon = conn ? UI_ICON_WIRED : UI_ICON_OFFLINE; r[n].ic = conn ? SU_WARNING : SU_MIST;
        snprintf(r[n].title, sizeof r[n].title, "%s", conn ? "Connecting" : q->net == SYSUI_NET_NO_CABLE ? "No network cable" : "Offline");
    }
    n++;
    // Signed in: one row per store; merged into one when the panel is short
    int used = 0;
    for (int i = 0; i < n; i++) used += ST_H + (r[i].bar >= 0 ? ST_BAR : 0) + SU_ROW_GAP;
    int room = bottom - y - used, na = q->n_acct;
    if (!na) {
        r[n].icon = UI_ICON_USER; r[n].ic = SU_MIST;
        snprintf(r[n].title, sizeof r[n].title, "Not signed in");
        n++;
    } else if (na * (ST_H + SU_ROW_GAP) <= room) {
        for (int i = 0; i < na && i < SYSUI_ACCTS; i++, n++) {
            r[n].icon = UI_ICON_USER; r[n].ic = SU_SUCCESS;
            snprintf(r[n].title, sizeof r[n].title, "%s", q->acct[i].user);
            snprintf(r[n].sub, sizeof r[n].sub, "Signed in \xB7 %s", q->acct[i].store);
        }
    } else {
        r[n].icon = UI_ICON_USERS; r[n].ic = SU_SUCCESS;
        snprintf(r[n].title, sizeof r[n].title, "Signed in to %d stores", na);
        size_t k = 0;
        for (int i = 0; i < na && i < SYSUI_ACCTS && k < sizeof r[n].sub; i++)
            k += (size_t)snprintf(r[n].sub + k, sizeof r[n].sub - k, "%s%s", i ? ", " : "", q->acct[i].user);
        n++;
    }
    for (int i = 0; i < n; i++) {
        int h = ST_H + (r[i].bar >= 0 ? ST_BAR : 0);
        if (y + h > bottom) break;                   // never on a 1080-line panel
        y = st_draw(s, y, &r[i]);
    }
}

// An app tab's manifest "icon" -> the atlas; anything else is the sparkle.
static int mtab_icon_id(const char *name)
{
    static const struct { const char *n; int i; } m[] = {
        { "play", UI_ICON_PLAY }, { "media", UI_ICON_PLAY }, { "music", UI_ICON_VOLUME }, { "tv", UI_ICON_TV }, { "video", UI_ICON_TV },
        { "users", UI_ICON_USERS }, { "social", UI_ICON_USERS }, { "people", UI_ICON_USERS }, { "user", UI_ICON_USER }, { "message", UI_ICON_MESSAGE },
        { "chat", UI_ICON_MESSAGE }, { "globe", UI_ICON_GLOBE }, { "star", UI_ICON_STAR }, { "clock", UI_ICON_CLOCK },
        { "camera", UI_ICON_CAMERA }, { "gamepad", UI_ICON_GAMEPAD }, { "home", UI_ICON_HOME }, { "code", UI_ICON_CODE },
        { "history", UI_ICON_HISTORY }, { "sliders", UI_ICON_SLIDERS }, { "cloud", UI_ICON_CLOUD }, { "info", UI_ICON_INFO },
    };
    for (size_t k = 0; k < sizeof m / sizeof *m; k++) if (!strcmp(m[k].n, name)) return m[k].i;
    return UI_ICON_SPARKLE;
}
// Every tab reserves room for its icon. Share remaining space evenly
// after reserving the active label, clipping long app names first.
static void tab_strip(struct surf *s, int y)
{
    static const int glyph[TAB_N] = {
        UI_ICON_GAMEPAD, UI_ICON_SLIDERS, UI_ICON_FOLDER_PLUS, UI_ICON_SPARKLE,
        UI_ICON_INFO, UI_ICON_KEYBOARD, UI_ICON_GEAR
    };
    int pos[TAB_N + MTAB_MAX], n = tab_positions(pos);
    const struct sfont *font = &sysui_f_small;
    int width = SU_PW - 2 * SU_MX, room = width - (n + 1) * 6;
    const char *active = tab == TAB_MICRO ? mtabs[mtab_cur].title :
        tab == TAB_CONTEXT ? (home_context.title[0] ? home_context.title : "App") : tab_name[tab];
    int label = 8 + su_text_w(font, active), limit = room - n * (SU_ICON + 10);
    if (label > limit) label = limit;
    su_rrect(s, SU_MX, y, width, 68, 34, SU_VOID);
    int tx = SU_MX + 6;
    for (int k = 0; k < n; k++) {
        int i = pos[k] / 16, m = pos[k] % 16, on = i == tab && (i != TAB_MICRO || m == mtab_cur);
        int icon = i == TAB_MICRO ? mtab_icon_id(mtabs[m].icon) : glyph[i];
        int content = on ? label : 0;
        int w = content + (room - label) * (k + 1) / n - (room - label) * k / n;
        int ix = tx + (w - SU_ICON - content) / 2, iy = y + (68 - SU_ICON) / 2;
        uint32_t fg = on ? SU_WHITE : SU_MIST;
        if (on && tab_bar_focus) su_focus_ring(s, tx, y + 6, w, 56, 28, SU_VOID);
        if (on) su_rrect(s, tx, y + 6, w, 56, 28, su_mix(SU_VOID, SU_RASP_LIGHT, 46));
        if (su_icon(s, icon, ix, iy, fg)) {
            const char *name = i == TAB_MICRO ? mtabs[m].title : i == TAB_CONTEXT ? "App" : tab_name[i];
            char letter[2] = {name[0], 0};
            su_text(s, font, ix + (SU_ICON - su_text_w(font, letter)) / 2, y + (68 - font->line) / 2, letter, fg, ix + SU_ICON);
        }
        if (on) su_text(s, font, ix + SU_ICON + 8, y + (68 - font->line) / 2, active, fg, tx + w - 5);
        tx += w + 6;
    }
}

// A shared app selector meets the content along its flat bottom edge.
static void app_tab_shape(struct surf *s, int x, int y, int w, int pad, uint32_t colour)
{
    int r = 14 + pad;
    su_rrect(s, x - pad, y - pad, w + 2*pad, 48 + 2*pad, r, colour);
    su_fill(s, x - pad, y + 48 + pad - r, w + 2*pad, r, colour);
}

// The selected app renders into the body below the selector.
static void mtab_draw(struct surf *s, int y, int bottom)
{
    const struct mtab *b = &mtabs[mtab_cur];
    const struct guest_micro_info *m = mtab_app();
    if (b->n > 1) {
        int focused = !tab_bar_focus && !mtab_focus && media_focus() < 0, x = SU_MX;
        for (int k = 0; k < b->n; k++) {
            char name[sizeof micro_all[0].title];
            snprintf(name, sizeof name, "%s", micro_all[b->app[k]].title);
            size_t len = strlen(name);
            if (media_tab() && len > 6 && !strcmp(name + len - 6, " Music")) name[len - 6] = 0;
            int w = (SU_PW - SU_MX - x - (b->n - k - 1) * 10) / (b->n - k);
            int inset = (w - su_text_w(&sysui_f_small, name)) / 2;
            if (inset < 10) inset = 10;
            int on = k == b->pick;
            if (on && focused) {
                app_tab_shape(s, x, y, w, 5, SU_WHITE);
                app_tab_shape(s, x, y, w, 3, SU_CARBON);
            }
            app_tab_shape(s, x, y, w, 0, on ? SU_RASP_CORE : SU_GRAPHITE);
            su_text(s, &sysui_f_small, x + inset, y + (48 - sysui_f_small.line) / 2, name, on ? SU_ON_ACCENT : SU_MIST, x + w - 10);
            x += w + 10;
        }
        y += CHIPS_H + CHIP_GAP;
    }
    if (!m) return;
    if (mtab_loading || strcmp(mtab_attempt, m->id)) {   // cold start: until its first frame covers this
        int cx = SU_PW / 2;
        su_rrect(s, cx - 48, y + 60, 96, 96, 28, SU_GRAPHITE);
        su_icon(s, mtab_icon_id(b->icon), cx - SU_ICON / 2, y + 60 + (96 - SU_ICON) / 2, SU_MIST);
        y += 60 + 96 + 24;
        su_text(s, &sysui_f_body, cx - su_text_w(&sysui_f_body, m->title) / 2, y, m->title, SU_WHITE, SU_PW - SU_MX);
        y += sysui_f_body.line + 8;
        su_text(s, &sysui_f_small, cx - su_text_w(&sysui_f_small, "Starting...") / 2, y, "Starting...", SU_MIST, SU_PW - SU_MX);
        return;
    }
    // its window covers the body (docs/modal-apps.md "Window glass": clear where the panel's glass shows through): nothing under it
    if (!strcmp(mtab_hosted, m->id)) return;
    if (y + SU_ROW_H <= bottom) su_row(s, y, m->title, "Retry", 0, 1);
}

// Empty state (ui.c empty_state, at the panel's scale): icon box, title, a line.
static void empty_state(struct surf *s, int y, int icon, const char *title, const char *body)
{
    int x = SU_MX;
    su_rrect(s, x, y, 72, 72, 20, SU_GRAPHITE);
    su_icon(s, icon, x + (72 - SU_ICON) / 2, y + (72 - SU_ICON) / 2, SU_MIST);
    y += 72 + 24;
    su_text(s, &sysui_f_body, x, y, title, SU_WHITE, SU_PW - SU_MX);
    y += sysui_f_body.line + 6;
    su_para(s, &sysui_f_small, x, y, SU_PW - 2 * SU_MX, sysui_f_small.line + 4, body, SU_MIST);
}

// Identity belongs to the system overlay, available over every game/app.
static void profile_header(struct surf *s)
{
    int signed_in = sys_.n_acct > 0 && sys_.acct[0].user[0];
    const char *name = signed_in ? sys_.acct[0].user : "Not signed in";
    const int x = SU_MX, y = 22, size = 48, text_x = x + size + 16;
    char initials[3] = { 0 };
    int n = 0, word = 1;
    for (const unsigned char *p = (const unsigned char *)name; *p && n < 2; p++) {
        if (*p == ' ' || *p == '-' || *p == '_') { word = 1; continue; }
        if (word && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')))
            initials[n++] = (char)(*p >= 'a' && *p <= 'z' ? *p - 'a' + 'A' : *p);
        word = 0;
    }
    if (signed_in) {
        su_rrect_grad(s, x, y, size, size, size / 2, SU_RASP_LIGHT, SU_RASP_DEEP);
        if (initials[0]) su_text(s, &sysui_f_small, x + (size - su_text_w(&sysui_f_small, initials)) / 2,
                                 y + (size - sysui_f_small.line) / 2, initials, SU_ON_ACCENT, x + size);
        else su_icon(s, UI_ICON_USER, x + 10, y + 10, SU_ON_ACCENT);
    } else {
        su_rrect(s, x, y, size, size, size / 2, SU_GRAPHITE);
        su_icon(s, UI_ICON_USER, x + 10, y + 10, SU_MIST);
    }
    int right = SU_PW - SU_MX;
    if (sys_.utc_min >= 0) {
        char tm[16];
        long m = (long)(sys_.utc_min % 1440);
        snprintf(tm, sizeof tm, "%02ld:%02ld UTC", m / 60, m % 60);
        int w = su_text_w(&sysui_f_small, tm);
        su_text(s, &sysui_f_small, right - w, y + (size - sysui_f_small.line) / 2, tm, SU_MIST, right);
        right -= w + 24;
    }
    su_text(s, &sysui_f_title, text_x, y + (size - sysui_f_title.line) / 2, name, signed_in ? SU_WHITE : SU_MIST, right);
}

static const char *home_hints(void)
{
    if (tab_bar_focus) return "[<>|<>] Tabs [A|Down] Open [B|Esc] Close";
    if (tab == TAB_DEVICES) return su_devices_hints();
    if (tab == TAB_APPS && h_focus < home_app_n) return app_list.active ?
        "[A|Enter] Open [B|Esc] Leave list [LR|Q E] Tabs" : "[A|Enter] Browse list [B|Esc] Close [LR|Q E] Tabs";
    if (media_focus() >= 0) return su_media_hints(media_focus());
    if (tab == TAB_CONTEXT) return "[A|Enter] Select [B|Esc] Close [LR|Q E] Tabs";
    if (tab == TAB_MICRO && mtab_loading) return "[B|Esc] Close [LR|Q E] Tabs";
    if (tab == TAB_MICRO) return mtab_focus ? "[A|Enter] Select [B|Esc] Back [LR|Q E] Tabs" :
        sysui_tab_shows(mtab_hosted) ? "[A|Down] Focus app [B|Esc] Close [LR|Q E] Tabs" :
        "[A|Enter] Retry [B|Esc] Close [LR|Q E] Tabs";
    if (tab == TAB_SETTINGS) return "[A|Enter] Change [B|Esc] Close [LR|Q E] Tabs";
    if (tab == TAB_GAME && h_n && h_ids[h_focus] == H_DUO_LAYOUT)
        return "[A|Enter] Switch layout [B|Esc] Resume [LR|Q E] Tabs";
    if (tab == TAB_GAME && (caps_ & SYSUI_CAN_DASHBOARD)) return "[A|Enter] Select [Y|I] Dashboard [B|Esc] Resume [LR|Q E] Tabs";
    return title_[0] ? "[A|Enter] Select [B|Esc] Resume [LR|Q E] Tabs" : "[A|Enter] Select [B|Esc] Close [LR|Q E] Tabs";
}

static void home_draw(struct surf *s, long t)
{
    home_items();
    profile_header(s);
    tab_strip(s, TAB_Y);
    int y = BODY_Y;
    int mh = tab == TAB_CONTEXT || (tab == TAB_MICRO && !media_tab()) ? 0 : su_media_height();
    int my = s->h - home_inset(mh);
    if (mh) su_media_draw(s, my, media_focus(), t);
    int bottom = mh ? my - SU_ROW_GAP : my;
    if (tab == TAB_GAME) {
        for (int i = 0; i < h_n; i++) {
            int f = !tab_bar_focus && i == h_focus;
            switch (h_ids[i]) {
            case H_DASH: y = su_row(s, y, "Dashboard", "Hold Home", f, 0); break;
            case H_ENGSET: y = su_row(s, y, "Engine settings", 0, f, 1); break;
            case H_DUO_LAYOUT:
                y = su_row(s, y, "Duo layout", (caps_ & SYSUI_DUO_STACKED) ? "Over and under" : "Side by side", f, 0);
                break;
            case H_QUIT: y = su_row(s, y, (caps_ & SYSUI_DUO) ? "Quit Duo" : "Quit game", 0, f, 0); break;
            case H_POWER: y = su_row(s, y, "Shut down", 0, f, 1); break;
            }
        }
        if (!(caps_ & (SYSUI_CAN_QUIT | SYSUI_CAN_DASHBOARD)) && !su_media_stops()) empty_state(s, y, UI_ICON_GAMEPAD, "No game running", "Games you start from the dashboard show here.");
    } else if(tab==TAB_CONTEXT) {
        int visible=(bottom-y-28)/(SU_ROW_H+SU_ROW_GAP);
        if(visible<1)visible=1;
        if(context_reveal && h_n && h_ids[h_focus]>=H_CONTEXT0) {
            int row=h_ids[h_focus]-H_CONTEXT0;
            if(row<context_top)context_top=row;
            if(row>=context_top+visible)context_top=row-visible+1;
        }
        context_reveal=0;
        int max_top=(int)home_context.count-visible;if(max_top<0)max_top=0;
        if(context_top>max_top)context_top=max_top;
        struct surf list=*s;list.h=bottom;
        for(int n=context_top;n<(int)home_context.count && n<context_top+visible;n++) {
            const struct pin_context_row *r=&home_context.rows[n];
            int focused=!tab_bar_focus&&h_n&&h_ids[h_focus]==H_CONTEXT0+n;
            uint32_t text=su_pal.text;
            if(!context_selectable(r))su_pal.text=SU_MIST;
            else if(r->flags&PIN_CONTEXT_ROW_F_DANGER)su_pal.text=SU_ERROR;
            char state[80];const char *value=r->value;
            if(r->type==PIN_CONTEXT_TOGGLE) {
                snprintf(state,sizeof state,"%s%s%s",r->flags&PIN_CONTEXT_ROW_F_ON?"On":"Off",r->value[0]?" - ":"",r->value);
                value=state;
            }
            if(r->type==PIN_CONTEXT_CHOICE){pin_context_choice_label(r->value,PIN_CONTEXT_CHOICE_SELECTED(r->flags),state);value=state;}
            y=su_row(&list,y,r->label,value,focused,(r->type==PIN_CONTEXT_ACTION||r->type==PIN_CONTEXT_CHOICE)&&context_selectable(r));
            su_pal.text=text;
        }
        if(!home_context.count)empty_state(&list,y,UI_ICON_GAMEPAD,"No app controls","The running app has no controls to show here.");
        if(context_top || context_top+visible<(int)home_context.count) {
            char more[40];snprintf(more,sizeof more,"%d-%d of %u",context_top+1,
                context_top+visible<(int)home_context.count?context_top+visible:(int)home_context.count,home_context.count);
            su_text(s,&sysui_f_small,SU_MX,bottom-27,more,SU_MIST,SU_PW-SU_MX);
        }
    } else if (tab == TAB_APPS) {
        if (!home_app_n) empty_state(s, y, UI_ICON_SPARKLE, "No mini apps installed", "Mini apps run over your game without closing it. Install one from the Store to open it here.");
        else {
            int visible = (bottom - y) / (SU_ROW_H + SU_ROW_GAP);
            if (visible < 1) visible = 1;
            if (h_focus < home_app_n) {
                if (h_focus < home_app_top) home_app_top = h_focus;
                if (h_focus >= home_app_top + visible) home_app_top = h_focus - visible + 1;
            }
            if (home_app_top >= home_app_n) home_app_top = home_app_n - 1;
            if (!tab_bar_focus && !app_list.active && h_focus < home_app_n)
                su_list_outline(s, y, home_app_n - home_app_top < visible ? home_app_n - home_app_top : visible);
            for (int k = home_app_top; k < home_app_n && k < home_app_top + visible; k++) {
                char badge[24];
                snprintf(badge, sizeof badge, "%u", home_apps[k].badge);
                const char *value = home_apps[k].badge_text[0] ? home_apps[k].badge_text : home_apps[k].badge ? badge : 0;
                y = su_row(s, y, home_apps[k].title, value, !tab_bar_focus && app_list.active && h_focus == k, 1);
            }
        }
    } else if (tab == TAB_MICRO) {
        mtab_draw(s, y, bottom);
    } else if(tab==TAB_DEVICES) {
        su_devices_draw(s,y,bottom,t,!tab_bar_focus);
    } else if(tab==TAB_SETTINGS) {
        int count = su_settings_count(), visible = (bottom - y + SU_ROW_GAP) / (SU_ROW_H + SU_ROW_GAP);
        int focus = h_focus < count ? h_focus : count - 1;
        int top = focus >= visible ? focus - visible + 1 : 0;
        if (visible > 0 && visible < count) {
            int track = visible * (SU_ROW_H + SU_ROW_GAP) - SU_ROW_GAP;
            su_rrect(s, SU_PW - 20, y, 4, track, 2, SU_SLATE);
            su_rrect(s, SU_PW - 20, y + track * top / count, 4, track * visible / count, 2, SU_MIST);
        }
        for (int k = top; k < count && k < top + visible; k++) {
            const struct su_setting *st = su_settings_at(k);
            char value[64];
            pin_context_choice_label(st->choices, (unsigned)st->get(), value);
            y = su_row(s, y, st->label, value, !tab_bar_focus && h_n && h_ids[h_focus] == H_SETTING0 + k, 1);
        }
        if (y + 8 + 2 * (sysui_f_small.line + 4) <= bottom)
            su_para(s, &sysui_f_small, SU_MX, y + 8, SU_PW - 2 * SU_MX, sysui_f_small.line + 4,
                "These settings apply to every game and app, and take effect straight away.", SU_MIST);
    } else {
        struct wifi_status st;
        wifi_status(&st);
        static const char *const wname[] = { "Off", "Not available", "No firmware", "Starting",
                                             "Not connected", "Not connected", "Connecting", "", "Stopped" };
        const char *wv = st.state == WIFI_CONNECTED ? wifi_joined_ssid()
                       : st.state >= 0 && st.state <= WIFI_ERROR ? wname[st.state] : "";
        y = su_row(s, y, "Wi-Fi", wv, !tab_bar_focus && h_focus == 0, 1);
        status_block(s, y + 8, bottom);
    }
    footer(s, home_hints(), !mh);
    if(choice_open){
        unsigned n=pin_context_choice_count(choice_row.value);
        if(n){
            su_dim(s,SU_VOID,170);
            int gap=8,rh=(s->h-148)/(int)n-gap;if(rh>54)rh=54;if(rh<32)rh=32;
            int boxh=132+(int)n*(rh+gap),boxy=(s->h-boxh)/2;
            if(boxy<16)boxy=16;
            su_rrect(s,24,boxy,SU_PW-48,boxh,24,SU_LINE);
            su_rrect(s,27,boxy+3,SU_PW-54,boxh-6,21,SU_CARBON);
            su_text(s,&sysui_f_body,48,boxy+20,choice_row.label,SU_WHITE,SU_PW-48);
            for(unsigned i=0;i<n;i++){
                int y=boxy+72+(int)i*(rh+gap),on=(int)i==choice_focus;
                su_rrect(s,48,y,SU_PW-96,rh,12,on?SU_RASP_LIGHT:SU_GRAPHITE);
                if(on)su_rrect(s,51,y+3,SU_PW-102,rh-6,10,SU_SLATE);
                char label[64];pin_context_choice_label(choice_row.value,i,label);
                su_text(s,&sysui_f_body,68,y+(rh-sysui_f_body.line)/2,label,SU_WHITE,SU_PW-155);
                if(i==PIN_CONTEXT_CHOICE_SELECTED(choice_row.flags))su_text(s,&sysui_f_small,SU_PW-145,y+(rh-sysui_f_small.line)/2,"Current",SU_MIST,SU_PW-65);
            }
            su_hint_row(s,48,boxy+boxh-36,SU_PW-48,"[A|Enter] Select [B|Esc] Cancel");
        }
    }
}

// The Devices tab redraws when what it shows changes (su_devices_sig), not
// on a timer, except while a Bluetooth scan turns its spinner.
static int home_anim(void) { return tab==TAB_DEVICES ? su_devices_animating() : tab!=TAB_CONTEXT && su_media_animating(); }
const struct su_page su_page_home = { "Home", home_enter, home_input, home_draw, home_sig, home_anim, 0 };

// ---- the panel's pixels --------------------------------------------------------------
static int panel_last_status = MDG_OFF;
static uint32_t panel_last_us;
static unsigned panel_frames;
uint64_t (*sysui_panel_clock)(void);                 // timing for the log (the glue sets it)

static void panel_draw(struct surf *s)
{
    if (glass_gpu && su_gpu_rec) mdg_glass_quad(su_gpu_rec);
#ifndef HOST
    else if (glass_gpu) {
        static uint32_t fallback[MDG_GLASS_W * MDG_GLASS_H];
        mdgb_glass_read(fallback);
        sg_upscale(fallback, MDG_GLASS_W, MDG_GLASS_H, SG_MARGIN, SU_PW/SG_SCALE,
                   s->px, s->w, s->h, s->stride);
    }
#endif
    else if (glass_lo && !su_gpu_rec)
        sg_upscale(glass_lo, glass_lw, glass_lh, glass_cx, glass_cw, s->px, s->w, s->h, s->stride);
    else if (glass_lo || (glass_px && glass_h == ph))
        su_backdrop(s, glass_px, glass_lo, glass_lw, glass_lh, glass_cx, glass_cw);
    else su_fill(s, 0, 0, SU_PW, ph, SU_CARBON);
    su_fill(s, 0, 0, 2, ph, SU_LINE);            // left edge
    stack[depth - 1]->draw(s, now);
}
const uint32_t *sysui_panel(int scr_w, int scr_h, int *x, int *y, int *w, int *h, int *pitch, int *dirty_out)
{
    int hh = scr_h > SU_HMAX ? SU_HMAX : scr_h;
    panel_ready();
    if (hh != ph) { ph = hh; dirty = 1; }
    if ((dirty || glass_changed) && open_ && depth) {
        // pgl mini (mdg.h): the GPU draws the frame when it can give it in
        // time; otherwise (busy behind the game, hung, off) the CPU does.
        const uint32_t *gpu_px = 0;
        static struct mdg_rec rec;
        uint64_t t0 = sysui_panel_clock ? sysui_panel_clock() : 0;
        panel_last_status = MDG_OFF;
        // The glass passes have separate targets, shader state and vertices.
        // Reuse the panel's atlas references and batches until the UI changes.
        if (!dirty && glass_gpu && panel_retained && mdg_available && mdg_available()) {
            rec.status = MDG_OK;
            gpu_px = mdg_end(&rec, &panel_last_status);
#ifndef HOST
            glass_replays++;
#endif
        } else if (mdg_begin && (panel_last_status = mdg_begin(&rec, SU_PW, ph)) == MDG_OK) {
            struct surf s = { su_gpu_px, SU_PW, ph, SU_PW };
            su_gpu_rec = &rec;
            panel_draw(&s);
            su_gpu_rec = 0;
            gpu_px = mdg_end(&rec, &panel_last_status);
        }
        panel_retained = glass_gpu && gpu_px;
        glass_changed = 0;
        if (gpu_px) panel_shown = gpu_px;
        else {
            uint32_t *back = panel_at(panel_front ^ 1);          // off screen until the caller shows it
            struct surf s = { back, SU_PW, ph, SU_PW };
            panel_draw(&s);
            panel_front ^= 1;
            panel_shown = panel;
        }
        panel_last_us = sysui_panel_clock ? (uint32_t)(sysui_panel_clock() - t0) : 0;
        panel_frames++;
        changed = 1;
    }
    dirty = 0;
    *x = scr_w - SU_PW; *y = 0; *w = SU_PW; *h = ph; *pitch = SU_PW * 4;
    *dirty_out = changed;
    changed = 0;
    return panel_shown ? panel_shown : panel;
}

int sysui_panel_mode(uint32_t *us, unsigned *frames)
{
    if (us) *us = panel_last_us;
    if (frames) *frames = panel_frames;
    return panel_last_status;
}

// ---- kernel glue -----------------------------------------------------------------------
#ifndef HOST
#include "kernel.h"
#include "fb.h"
#include "loader.h"
#include "loader_int.h"
#include "scrsave.h"
#include "toast.h"
#include "os_settings.h"
#include "scene.h"
#include "hvs.h"
#include "homekey.h"
#include "volkeys.h"
#include "safestop.h"
#include "storage_int.h"             // st_log

#ifndef SYSUI_SLOT
#define SYSUI_SLOT 3             // hvs.c overlay slot (PLATFORM_PLAN.md: NOV 4)
#endif
// Hooks loader.c may define (weak defaults here): what is running (title,
// SYSUI_CAN_* caps) and open/close edges (to pause / resume the program).
__attribute__((weak)) const char *sysui_program_title(void) { return ""; }
__attribute__((weak)) unsigned sysui_program_caps(void) { return 0; }
__attribute__((weak)) void sysui_on_change(int open) { (void)open; }

static long ms_now(void) { return (long)(read_cntpct() * 1000ULL / read_cntfrq()); }

static void plane_off(void) { hvs_game_inset(0); hvs_set_overlay(SYSUI_SLOT, 0, 0, 0, 0, 0, 0); }
// sysdrive calls only on removal / wrong-card / restored state changes.
// This plane stays above guest windows and does not take input or pause apps.
void sysdrive_card_notice(int state)
{
    int w, h;
    const uint32_t *px = sysui_card_notice_panel(state, &w, &h);
    if (px) dcache_clean_range(px, (unsigned long)w * h * 4);
    hvs_set_overlay(6, px, px ? (unsigned)w : 0, px ? (unsigned)h : 0, px ? (unsigned)w * 4 : 0,
                    ((int)width - w) / 2, 24);
    hvs_refresh();
}

static uint64_t us_clock(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }
static int beside;
static void glass_capture(void)
{
    beside = loader_live_game(cur) && os_settings_game_beside();
    hvs_game_inset(beside ? SU_PW : 0);
    if (beside || glass_strength <= 0) {
        glass_drop();
        dirty = 1;
        return;
    }
    struct sg_plane sp[SCENE_MAX];
    int n = scene_below(SCENE_PANEL, sp);
    if (!n) { glass_drop(); dirty = 1; return; }
    int hh = (int)height > SU_HMAX ? SU_HMAX : (int)height;
    if (hh == MDG_GLASS_H*SG_SCALE && mdgb_glass && mdg_available && mdg_available()) {
        int rc = mdgb_glass(sp,n,(int)width-MDG_GLASS_W*SG_SCALE,glass_strength,SU_CARBON,glass_keep,su_pal.light,glass_gpu);
        if (rc >= 0) {
            if (!glass_gpu) {
                glass_drop();
                glass_gpu = dirty = 1;
                dbg_log("sysui: V3D dual-filter glass");
            }
            if (rc) { glass_changed = 1; glass_updates++; }
            else glass_hits++;
            return;
        }
    }
    if (glass_gpu) { glass_drop(); dirty = 1; }
    int lw, lh, cx;
    int recycle = glass_spare && glass_lh == (hh+SG_SCALE-1)/SG_SCALE && glass_lw == SU_PW/SG_SCALE+SG_MARGIN;
    uint32_t *lo = sg_build_small_into(sp, n, (int)width - SU_PW, SU_PW, hh, glass_strength,
                         SU_CARBON, su_pal.light, &lw, &lh, &cx, 0, 0, recycle ? glass_spare : 0);
    if (!lo) return;
    if (glass_lo && glass_lw == lw && glass_lh == lh && !memcmp(lo, glass_lo, (size_t)lw * lh * 4)) {
        if (!recycle) free(lo);
        return;
    }
    if (!recycle) free(glass_spare);
    glass_spare = glass_lo && glass_lh == lh && glass_lw == lw ? glass_lo : 0;
    if (glass_spare) glass_lo = 0;
    sysui_glass_take_small(lo, lw, lh, cx, SU_PW / SG_SCALE);
}

// The log says how the panel is drawn: the first frame of each opening, then
// whenever the GPU / CPU choice or its reason changes (not every frame).
static int log_mode = -99;
static void panel_log(void)
{
    uint32_t us;
    unsigned frames;
    int mode = sysui_panel_mode(&us, &frames);
    (void)frames;
    if (mode == log_mode) return;
    struct mdg_stats ms;
    mdg_get_stats(&ms);
    st_log("sysui: panel %s %s %uus (gpu %u cpu %u busy %u timeout %u fail %u full %u max %uus)",
           mode == MDG_OK ? "GPU" : "CPU", mode == MDG_OK ? "" : mdg_status_name(mode), (unsigned)us,
           ms.frames, ms.cpu_frames, ms.busy, ms.timeouts, ms.failures, ms.full, ms.max_us);
    log_mode = mode;
}

void sysui_overlay_open(int page)
{
    int was = open_;
    sysui_open(page, sysui_program_title(), sysui_program_caps());
    if (!was) { log_mode = -99; glass_capture(); sysui_on_change(1); }
}

// sys_open_page: a program asked for this page (the dashboard's Settings >
// Network). Back on it closes the panel, back to that program.
void sysui_overlay_open_page(int page)
{
    int was = open_;
    sysui_open_root(page, sysui_program_title(), sysui_program_caps());
    if (!was) { log_mode = -99; glass_capture(); sysui_on_change(1); }
}

// A text field of the panel has the keyboard: the editing Home key is a
// typing key there, not the console's Home (homekey.c).
int sysui_text_entry(void) { return open_ && depth > 0 && stack[depth - 1]->takes_text; }

void sysui_overlay_open_remote(int page)
{
    int was = open_;
    sysui_open_unpressed(page, sysui_program_title(), sysui_program_caps(), kbd_held());
    if (!was) { glass_capture(); sysui_on_change(1); }
}

void sysui_overlay_close(void)
{
    guest_panel_close();
    guest_tab_quit();                        // a tab app goes with the panel (docs/minidash-tabs.md)
    if (open_) {
        if (glass_updates) st_log("sysui: glass GPU updates %u unchanged %u retained %u",
                                  glass_updates,glass_hits,glass_replays);
        glass_updates = glass_hits = glass_replays = 0;
        sysui_close(); plane_off(); hvs_refresh(); sysui_on_change(0);
    }
}

// Home held on a game that can't go to the dashboard (worker threads): the
// mini-dash opens straight on its Quit question, Cancel first.
void sysui_overlay_open_quit(void)
{
    if (!open_) sysui_overlay_open(SYSUI_PAGE_HOME);
    su_quit_hold_note = 1;
    su_push(&su_page_quit);
}

void sysui_overlay_toggle(void)
{
    if (open_) { sysui_overlay_close(); return; }
    sysui_overlay_open(SYSUI_PAGE_HOME);
}

// While open, the overlay owns the keyboard: the paused loop calls this
// instead of the program's input polling (both would drain usbhid_poll).
void abi_kbd_report_seen(const unsigned char *r);
// docs/minidash-tabs.md: tab apps. micro_after: open micro_requested once
// the parked app has quit; act_after: a panel action waiting for that too.
static int micro_after, act_after, show_parked = -1;
static int pan_x, pan_y;                     // where the panel is on screen
static void panel_stage(int refresh)
{
    int x, y, w, h, p, d;
    if (loader_live_game(cur) && beside != os_settings_game_beside()) glass_capture();
    if (!sysui_panel_clock) sysui_panel_clock = us_clock;
    const uint32_t *px = sysui_panel((int)width, (int)height, &x, &y, &w, &h, &p, &d);
    pan_x = x; pan_y = y;
    if (d) panel_log();
    if (d) {
        // V3D writes its output in the non-cacheable GPU pool.
        if (panel_last_status != MDG_OK) dcache_clean_range(px, (unsigned long)p * (unsigned long)h);
        hvs_set_overlay(SYSUI_SLOT, px, (unsigned)w, (unsigned)h, (unsigned)p, x, y);
        if (refresh) hvs_refresh();
    }
}
static void panel_present(void) { panel_stage(1); }

void sysui_surface_updated(void) { surface_updated = 1; }

void sysui_prepare_frame(void)
{
    int uploaded = surface_updated;
    surface_updated = 0;
    if (!open_ || !loader_live_panel(cur) || !glass_strength || beside) return;
    // Only the backdrop is paced. Control changes are staged on every commit.
    if (sg_due(&glass_pacer, us_clock(), uploaded)) glass_capture();
    panel_stage(0);
}
// While the browser has input there is no sysui_frame poll. Keep the
// shared session and progress in sync without rebuilding a static panel.
int sysui_tab_dock(void)
{
    if (!open_ || !media_tab()) return 0;
    long t = ms_now();
    if (su_media_refresh(t, 0) || (su_media_animating() && t - last_anim >= 100)) {
        now = t; last_anim = t;
        su_dirty();
        panel_present();
    }
    return home_inset(su_media_height()) - HOME_FOOTER;
}
// guest.c: a tab app's first frame is up; the panel round it drops the loading card.
void sysui_tab_first_frame(void)
{
    if (!open_ || !mtab_loading) return;
    sysui_tab_hosted(mtab_hosted, 0);
    if (!mtab_focus && sysui_tab_shows(mtab_hosted)) guest_tab_unfocus(cur);
    panel_present();
}
// An embedded program can return at each cooperative checkpoint. Preserve
// the tab, focus and deferred action until it actually exits.
static int after_micro(int result, int *act)
{
    if (guest_panel_pending()) return 0;
    sysui_tab_hosted("", 0);
    if (!micro_after) mtab_focus = 0;
    if (result < 0) dbg_logdec("sysui: mini app failed ", result);
    first_hid = 1; dirty = 1; last_sig = 0;
    abi_social_after_micro();
    if (guest_tab_close_after()) { sysui_overlay_close(); return 0; }
    if (guest_tab_full_after()) { mtab_attempt[0] = 0; mtab_req_tab[0] = 0; mtab_req_compact = 0; micro_after = 1; }
    if (act_after) { *act = act_after; act_after = 0; micro_after = 0; }
    return 1;
}
void sysui_overlay_frame(void)
{
    if (!open_) return;
    int act = SYSUI_ACT_NONE;
    if (guest_panel_pending()) {
        if (!after_micro(guest_panel_resume(), &act)) return;
        if (micro_after) act = SYSUI_ACT_MICRO;
        goto dispatch;
    }
    unsigned keys = 0;
    kbd_poll(&keys);
    const unsigned char *hid = kbd_report();
    abi_kbd_report_seen(hid);                // abi.c: the program underneath is brought up to date when it has the keyboard again
    // Home (HID 0x4A) / pad Guide: homekey.c decides (release = close,
    // hold = dashboard); either closes the panel.
    homekey_key(HOMEKEY_KBD, hid_has(hid, 0x4A));
    homekey_frame();
    if (hid) volkeys_kbd_report(hid);        // volume keys work with the panel open too (volkeys.c)
    volkeys_frame();
    if (!open_) return;
    act = sysui_frame(ms_now(), keys, hid);
    if (act == SYSUI_ACT_VISUALISER) {
        // SLOT_SAVER and SLOT_MICRO are independent. Leave the browser
        // parked on this call stack, with its list, scroll and selection.
        int parked = guest_tab_parked();
        struct prog *owner = parked ? guest_tab_owner() : cur;
        plane_off();
        if (parked) guest_tab_show(0);
        else hvs_refresh();
        int result = scrsave_visualiser(owner);
        if (open_) return;              // an explicit remote page jump won
        if (owner) kbd_rebase_report(owner->hid_prev);
        sysui_visualiser_return(ms_now());
        glass_capture();
        panel_present();
        if (parked) guest_tab_show(show_parked = sysui_tab_shows(guest_tab_app()));
        if (result < 0)
            toast_post(0, "Visualiser unavailable", "Add a shader to the audio rotation in Settings.", 0, TT_NONE, 0);
        return;
    }
    if (guest_tab_parked()) {                // in a parked tab app's pump (docs/minidash-tabs.md)
        if (act == SYSUI_ACT_MICRO) {
            int compact;
            if (sysui_micro_tab(&compact)[0] && !strcmp(guest_tab_app(), micro_requested)) {
                inputdev_clear_taps();
                guest_tab_focus(mtab_focus_down);           // its tab again: back into the warm app
                show_parked = -1;
                panel_present();
                return;
            }
            micro_after = 1;                 // one micro slot: the outer frame opens it once this one quit
            guest_tab_quit();
            return;
        }
        if (act != SYSUI_ACT_NONE) {         // the rest are for the paused program: after the app has quit
            act_after = act;
            guest_tab_quit();
            return;
        }
        sysui_tab_hosted(guest_tab_app(), 0);
        int show = sysui_tab_shows(guest_tab_app());
        if (show != show_parked) { show_parked = show; guest_tab_show(show); }
    }
dispatch:
    if (act == SYSUI_ACT_MICRO) {
        do {
            micro_after = 0;
            int compact = 0, x, y, w, h, r;
            const char *tid = sysui_micro_tab(&compact);
            if (tid[0]) {
                // A remembered tab can open before the first panel draw.
                // Establish actual screen geometry before positioning it.
                sysui_tab_hosted(micro_requested, 1);
                panel_present();
                if (sysui_tab_body(&x, &y, &w, &h)) {
                    sysui_tab_hosted("", 0);
                    mtab_focus = 0;
                    return;
                }
                struct guest_tab gt;
                memset(&gt, 0, sizeof gt);
                snprintf(gt.id, sizeof gt.id, "%s", tid);
                gt.x = pan_x + x; gt.y = pan_y + y; gt.w = (unsigned)w; gt.h = (unsigned)h; gt.compact = compact;
                show_parked = -1;
                r = guest_micro_open_tab(micro_requested, kbd_report(), &gt);
            } else {
                dbg_log("sysui: opening mini app");
                r = guest_micro_open(micro_requested, kbd_report());
            }
            if (!after_micro(r, &act)) return;
        } while (micro_after && open_);
        if (act == SYSUI_ACT_MICRO) return;
    }
    if (act != SYSUI_ACT_NONE) {
        guest_tab_quit();
        plane_off();
        hvs_refresh();                       // take the panel off now
        sysui_on_change(0);
        if (act == SYSUI_ACT_QUIT) loader_request_quit();
        else if (act == SYSUI_ACT_SUSPEND) loader_request_suspend();
        else if (act == SYSUI_ACT_DASHBOARD) loader_home_hold();
        else if (act == SYSUI_ACT_SHUTDOWN || act == SYSUI_ACT_RESTART)     // the power screen said what happens to the game
            safestop_request_stop(act == SYSUI_ACT_SHUTDOWN ? SAFESTOP_POWEROFF : SAFESTOP_RESTART, SAFESTOP_F_TOLD);
        return;
    }
    panel_present();
}
#endif

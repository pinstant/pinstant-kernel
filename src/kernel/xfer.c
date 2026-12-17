// xfer.c - the transfer card. See xfer.h. GPL-2.0-or-later.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "xfer.h"
#include "sysui_draw.h"

// ======================================================= pure part ======

// How long ago t was. Reports come from other cores, each with the time it
// read before it got the lock, so t can be a little after the tick's own
// "now": that is no time at all, never 584,000 years (which dropped a running
// card as stale and brought it back blank on the next report).
static inline uint64_t ago(uint64_t now, uint64_t t) { return now > t ? now - t : 0; }

static struct xfer_ent *find(struct xfer_tab *t, const char *owner, uint32_t id)
{
    for (int i = 0; i < XFER_MAX; i++)
        if (t->e[i].used && t->e[i].id == id && !strcmp(t->e[i].owner, owner)) return &t->e[i];
    return 0;
}

int xfer_tab_report(struct xfer_tab *t, const char *owner, uint32_t id, uint32_t kind, uint32_t state,
                    uint32_t flags, uint64_t done, uint64_t total, const char *title, const char *detail,
                    uint64_t now)
{
    if (!owner) owner = "";
    struct xfer_ent *e = find(t, owner, id);
    if (state == PIN_XFER_GONE) { if (e) e->used = 0; return 0; }
    if (!e) {
        if (state != PIN_XFER_RUNNING) return 0;                  // ended before we ever saw it: nothing to say
        for (int i = 0; i < XFER_MAX && !e; i++) if (!t->e[i].used) e = &t->e[i];
        if (!e) {                                                 // full: an ended one makes room
            for (int i = 0; i < XFER_MAX; i++)
                if (t->e[i].state != PIN_XFER_RUNNING && (!e || t->e[i].t_end < e->t_end)) e = &t->e[i];
            if (!e) return XFER_E_FULL;
        }
        memset(e, 0, sizeof *e);
        e->used = 1;
        snprintf(e->owner, sizeof e->owner, "%s", owner);
        e->id = id;
    }
    if (kind != e->kind || (flags & PIN_XFER_F_STEPS) != (e->flags & PIN_XFER_F_STEPS) || done < e->done)
        e->sn = e->sh = 0;                                        // a new phase (or a restart): speed afresh
    if (state != PIN_XFER_RUNNING && e->state == PIN_XFER_RUNNING) { e->t_end = now; e->t_shown = 0; }
    if (state == PIN_XFER_RUNNING) e->t_end = e->t_shown = 0;
    e->kind = kind > PIN_XFER_TASK ? PIN_XFER_TASK : kind;
    e->state = state > PIN_XFER_FAILED ? PIN_XFER_FAILED : state;
    e->flags = flags;
    e->done = done;
    e->total = total;
    if (title && title[0]) snprintf(e->title, sizeof e->title, "%s", title);   // (NULL or "": keep it)
    if (detail) snprintf(e->detail, sizeof e->detail, "%s", detail);
    e->t_touch = now;
    return 0;
}

void xfer_tab_tick(struct xfer_tab *t, uint64_t now)
{
    for (int i = 0; i < XFER_MAX; i++) {
        struct xfer_ent *e = &t->e[i];
        if (!e->used) continue;
        if (e->state == PIN_XFER_RUNNING) {
            if (ago(now, e->t_touch) > XFER_STALE_US) { e->used = 0; continue; }
            int last = (e->sh + XFER_SAMPLES - 1) % XFER_SAMPLES;
            if (!e->sn || ago(now, e->s[last].t) >= XFER_SAMPLE_US) {
                e->s[e->sh].t = now; e->s[e->sh].d = e->done;
                e->sh = (e->sh + 1) % XFER_SAMPLES;
                if (e->sn < XFER_SAMPLES) e->sn++;
            }
        } else {                                                  // its time counts from when it was first drawn
            uint64_t keep = e->state == PIN_XFER_FAILED ? XFER_FAIL_US : XFER_DONE_US;
            if (e->t_shown ? ago(now, e->t_shown) > keep : ago(now, e->t_end) > XFER_LINGER_MAX_US) e->used = 0;
        }
    }
}

void xfer_tab_shown(struct xfer_tab *t, uint64_t now)
{
    for (int i = 0; i < XFER_MAX; i++)
        if (t->e[i].used && t->e[i].state != PIN_XFER_RUNNING && !t->e[i].t_shown) t->e[i].t_shown = now;
}

void xfer_title_rename(char *title, size_t n, const char *name)
{
    char src[48] = "";
    const char *p = strchr(title, XFER_SRC_SEP);
    if (p) snprintf(src, sizeof src, "%s", p);
    snprintf(title, n, "%.*s%s", (int)(n - 1 - strlen(src)), name, src);
}

int xfer_pkg_app(const char *file, char *app, size_t n)
{
    size_t l = strlen(file);
    if (l <= 8 || strcmp(file + l - 8, ".tar.zst") || l - 8 >= n) return 0;
    memcpy(app, file, l - 8);
    app[l - 8] = 0;
    char *d = strrchr(app, '-');                                 // "-3", "-v3", "-1.2.0": the version
    if (d && ((d[1] >= '0' && d[1] <= '9') || (d[1] == 'v' && d[2] >= '0' && d[2] <= '9'))) *d = 0;
    return app[0] != 0;
}

void xfer_tab_drop_owner(struct xfer_tab *t, const char *owner)
{
    for (int i = 0; i < XFER_MAX; i++)
        if (t->e[i].used && t->e[i].state == PIN_XFER_RUNNING && !strcmp(t->e[i].owner, owner)) t->e[i].used = 0;
}

uint64_t xfer_ent_speed(const struct xfer_ent *e, uint64_t now)
{
    if (e->sn < 2 || (e->flags & PIN_XFER_F_STEPS)) return 0;
    int last = (e->sh + XFER_SAMPLES - 1) % XFER_SAMPLES, first = last;
    for (int k = 1; k < e->sn; k++) {                            // the oldest sample inside the window
        int j = (last + XFER_SAMPLES - k) % XFER_SAMPLES;
        if (ago(now, e->s[j].t) > XFER_WINDOW_US) break;
        first = j;
    }
    uint64_t dt = e->s[last].t - e->s[first].t;
    if (dt < 500000ULL) return 0;                                // under half a second: no honest number yet
    uint64_t dd = e->s[last].d - e->s[first].d;
    return dd * 1000000ULL / dt;
}

void xfer_fmt_bytes(char *out, size_t n, uint64_t b)
{
    static const char *const u[] = { "KB", "MB", "GB" };
    if (b < 1024) { snprintf(out, n, "%llu B", (unsigned long long)b); return; }
    uint64_t div = 1024;
    int k = 0;
    while (k < 2 && (b * 10 + div / 2) / div >= 10000) { div *= 1024; k++; }   // under 1000 of a unit
    uint64_t t = (b * 10 + div / 2) / div;                       // tenths, rounded
    if (t >= 1000) snprintf(out, n, "%llu %s", (unsigned long long)((t + 5) / 10), u[k]);
    else snprintf(out, n, "%llu.%llu %s", (unsigned long long)(t / 10), (unsigned long long)(t % 10), u[k]);
}

void xfer_fmt_pair(char *out, size_t n, uint64_t done, uint64_t total)
{
    if (!total) { xfer_fmt_bytes(out, n, done); return; }
    char tt[24];
    xfer_fmt_bytes(tt, sizeof tt, total);
    const char *unit = strchr(tt, ' ');
    if (!unit || total < 1024) { snprintf(out, n, "%llu of %s", (unsigned long long)done, tt); return; }
    uint64_t div = !strcmp(unit, " KB") ? 1024 : !strcmp(unit, " MB") ? 1024 * 1024 : 1024ULL * 1024 * 1024;
    uint64_t d = done > total ? total : done;
    uint64_t t = (d * 10 + div / 2) / div;
    if (t >= 1000 || !strchr(tt, '.')) snprintf(out, n, "%llu of %s", (unsigned long long)((t + 5) / 10), tt);
    else snprintf(out, n, "%llu.%llu of %s", (unsigned long long)(t / 10), (unsigned long long)(t % 10), tt);
}

void xfer_fmt_eta(char *out, size_t n, uint64_t s)
{
    if (s < 60) snprintf(out, n, "%llu s left", (unsigned long long)(s < 1 ? 1 : s));
    else if (s < 3600) snprintf(out, n, "%llu min left", (unsigned long long)((s + 59) / 60));
    else snprintf(out, n, "%llu h %llu min left", (unsigned long long)(s / 3600), (unsigned long long)((s % 3600 + 59) / 60));
}

static const char *verb_run(uint32_t k) { return k == PIN_XFER_UPLOAD ? "Receiving" : k == PIN_XFER_INSTALL ? "Installing" : "Downloading"; }
static const char *verb_done(uint32_t k) { return k == PIN_XFER_UPLOAD ? "Received" : k == PIN_XFER_INSTALL ? "Installed" : "Downloaded"; }
static const char *noun_fail(uint32_t k) { return k == PIN_XFER_UPLOAD ? "Upload" : k == PIN_XFER_INSTALL ? "Install" : "Download"; }
static const char *plural(uint32_t k) { return k == PIN_XFER_UPLOAD ? "uploads" : k == PIN_XFER_INSTALL ? "installs" : k == PIN_XFER_TASK ? "tasks" : "downloads"; }

static int muted_owner(const struct toast_cfg *c, const char *owner)
{
    if (!c || !owner[0]) return 0;
    for (int i = 0; i < c->n_muted; i++) if (!strcmp(c->muted[i], owner)) return 1;
    return 0;
}

#define SEP " \xB7 "                    // the sysui font's middle dot (sysui_draw.c glyph 0xB7)

int xfer_tab_view(const struct xfer_tab *t, const struct toast_cfg *cfg, uint64_t now, struct xfer_view *v)
{
    memset(v, 0, sizeof *v);
    v->pct = -1;
    if (cfg && cfg->dnd) return 0;
    const struct xfer_ent *run[XFER_MAX], *ended = 0;
    int nr = 0;
    for (int i = 0; i < XFER_MAX; i++) {
        const struct xfer_ent *e = &t->e[i];
        if (!e->used || muted_owner(cfg, e->owner)) continue;
        if (e->state == PIN_XFER_RUNNING) run[nr++] = e;
        else if (!ended || e->t_end > ended->t_end) ended = e;
    }
    if (!nr && !ended) return 0;
    v->n_running = nr;

    // the running ones, together: bar + "12.4 of 48.0 MB · 1.3 MB/s · 27 s left"
    char stats[96] = "";
    if (nr) {
        uint64_t done = 0, total = 0, speed = 0;
        int all_bytes = 1, all_known = 1, kind_same = 1;
        uint64_t frac = 0;                                       // sum of 0..1000 fractions
        for (int i = 0; i < nr; i++) {
            const struct xfer_ent *e = run[i];
            if (e->kind != run[0]->kind) kind_same = 0;
            if (e->flags & PIN_XFER_F_STEPS) all_bytes = 0;
            if (!e->total) { all_known = 0; } else frac += (e->done >= e->total ? 1000 : e->done * 1000 / e->total);
            if (!(e->flags & PIN_XFER_F_STEPS)) { done += e->done; total += e->total; speed += xfer_ent_speed(e, now); }
        }
        if (all_known) v->pct = all_bytes && total ? (int)(done >= total ? 1000 : done * 1000 / total) : (int)(frac / (uint64_t)nr);
        char a[40] = "", b[24] = "", c[32] = "";
        if (all_bytes) {
            if (all_known) xfer_fmt_pair(a, sizeof a, done, total); else xfer_fmt_bytes(a, sizeof a, done);
            if (speed) { char sp[20]; xfer_fmt_bytes(sp, sizeof sp, speed); snprintf(b, sizeof b, "%s/s", sp); }
            if (speed && all_known && total > done) xfer_fmt_eta(c, sizeof c, (total - done + speed - 1) / speed);
        } else if (v->pct >= 0) snprintf(a, sizeof a, "%d%%", v->pct / 10);
        snprintf(stats, sizeof stats, "%s%s%s%s%s", a, b[0] ? SEP : "", b, c[0] ? SEP : "", c);
        if (nr == 1) {
            const struct xfer_ent *e = run[0];
            if (e->kind == PIN_XFER_TASK) snprintf(v->title, sizeof v->title, "%s", e->title);
            else snprintf(v->title, sizeof v->title, "%s %s", verb_run(e->kind), e->title);
            // preparing (nothing yet) or finishing (all there): what it is doing instead of the numbers
            if (e->detail[0] && (!e->done || (e->total && e->done >= e->total))) snprintf(stats, sizeof stats, "%s", e->detail);
        } else snprintf(v->title, sizeof v->title, "%d %s", nr, kind_same ? plural(run[0]->kind) : "transfers");
        if (!stats[0]) snprintf(stats, sizeof stats, "%s", "Starting...");
        snprintf(v->line, sizeof v->line, "%s", stats);
    }

    // one that just ended takes the title for a moment; the others' numbers stay under it
    if (ended) {
        const struct xfer_ent *e = ended;
        if (e->state == PIN_XFER_FAILED) {
            if (e->kind == PIN_XFER_TASK) snprintf(v->title, sizeof v->title, "%s failed", e->title);
            else snprintf(v->title, sizeof v->title, "%s failed: %s", noun_fail(e->kind), e->title);
            snprintf(v->line, sizeof v->line, "%s", e->detail[0] ? e->detail : "Something went wrong");
            v->tone = 2;
            if (!nr) v->pct = e->total ? (int)(e->done >= e->total ? 1000 : e->done * 1000 / e->total) : 0;
        } else {
            if (e->kind == PIN_XFER_TASK) snprintf(v->title, sizeof v->title, "%s" SEP "done", e->title);
            else snprintf(v->title, sizeof v->title, "%s %s", verb_done(e->kind), e->title);
            if (!nr) {
                if (e->detail[0]) snprintf(v->line, sizeof v->line, "%s", e->detail);
                else if (e->total && !(e->flags & PIN_XFER_F_STEPS)) xfer_fmt_bytes(v->line, sizeof v->line, e->total);
                else snprintf(v->line, sizeof v->line, "Done");
            }
            v->tone = 1;
            if (!nr) v->pct = 1000;
        }
        if (nr) {                                                 // "Installed Doom · 1 more: 3.1 of 9.0 MB ..."
            char more[96];
            snprintf(more, sizeof more, "%d more: %s", nr, stats);
            if (e->state != PIN_XFER_FAILED || !e->detail[0]) snprintf(v->line, sizeof v->line, "%s", more);
        }
    }
    return 1;
}

// The card: title, a bar, the numbers.
static void xfer_content(uint32_t *px, const struct xfer_view *v, const struct xfer_colors *c, uint64_t tick)
{
    struct surf s = { px, XFER_CW, XFER_CH, XFER_CW };
    const int L = 22, BW = XFER_CW - 2 * L, BY = 52, BH = 8;
    uint32_t fill = v->tone == 1 ? c->ok : v->tone == 2 ? c->err : c->accent;
    // "Receiving <name> from <PC>" on one line when it fits; else the source
    // leads the second line ("From DevKit01 · 3.1 of 9.0 MB ...") and the
    // name has the whole first line: the sender always stays visible
    char name[96], src[48] = "", line[160];
    snprintf(name, sizeof name, "%s", v->title);
    snprintf(line, sizeof line, "%s", v->line);
    char *sep = strchr(name, XFER_SRC_SEP);
    if (sep) { snprintf(src, sizeof src, " %s", sep + 1); *sep = 0; }
    int avail = XFER_CW - 2 * L;
    if (src[0] && su_text_w(&sysui_f_body, name) + su_text_w(&sysui_f_body, src) > avail) {
        char from[48];
        snprintf(from, sizeof from, "%s", src + 1);
        if (from[0] >= 'a' && from[0] <= 'z') from[0] = (char)(from[0] - 32);
        snprintf(line, sizeof line, "%s%s%s", from, v->line[0] ? SEP : "", v->line);
        src[0] = 0;
    }
    const struct sfont *tf = su_text_w(&sysui_f_body, name) + su_text_w(&sysui_f_body, src) > avail ? &sysui_f_title : &sysui_f_body;   // a size smaller first
    int xe = su_text(&s, tf, L, 14, name, c->text, XFER_CW - L);
    if (src[0]) su_text(&s, tf, xe, 14, src, c->text, XFER_CW - L);
    su_rrect(&s, L, BY, BW, BH, BH / 2, c->line);
    if (v->pct >= 0) {
        int w = BW * (v->pct > 1000 ? 1000 : v->pct) / 1000;
        if (w > 0) su_rrect(&s, L, BY, w < BH ? BH : w, BH, BH / 2, fill);
    } else {                                                    // indeterminate: a segment sweeping back and forth
        int seg = BW / 4;
        unsigned step = (unsigned)(tick % 32);
        if (step >= 16) step = 31 - step;
        su_rrect(&s, L + (int)step * (BW - seg) / 15, BY, seg, BH, BH / 2, fill);
    }
    su_text(&s, &sysui_f_small, L, 66, line, c->dim, XFER_CW - L);
    // 1 px outline, rounded corners (radius 16) as per-pixel alpha
    for (int x = 0; x < XFER_CW; x++) { px[x] = c->line; px[(XFER_CH - 1) * XFER_CW + x] = c->line; }
    for (int y = 0; y < XFER_CH; y++) { px[y * XFER_CW] = c->line; px[y * XFER_CW + XFER_CW - 1] = c->line; }
    const int R = 16;
    for (int y = 0; y < XFER_CH; y++)
        for (int x = 0; x < XFER_CW; x++) {
            uint32_t a = 255;
            int cx = x < R ? R : x >= XFER_CW - R ? XFER_CW - R - 1 : x, cy = y < R ? R : y >= XFER_CH - R ? XFER_CH - R - 1 : y;
            if (cx != x && cy != y) {
                int dx = x - cx, dy = y - cy, d2 = dx * dx + dy * dy;
                if (d2 >= (R + 1) * (R + 1)) a = 0;
                else if (d2 > (R - 1) * (R - 1)) {
                    int d16 = 0;
                    while ((d16 + 1) * (d16 + 1) <= d2 * 256) d16++;
                    int cov = (R * 16 + 8 - d16) * 255 / 16;
                    a = cov < 0 ? 0 : cov > 255 ? 255 : (uint32_t)cov;
                }
            }
            px[y * XFER_CW + x] = (px[y * XFER_CW + x] & 0xFFFFFF) | a << 24;
        }
}

// ===================================================== kernel part ======
void xfer_render(uint32_t *px, const struct xfer_view *v, const struct xfer_colors *c, uint64_t tick)
{
    for (int i = 0; i < XFER_CW * XFER_CH; i++) px[i] = c->bg;
    xfer_content(px, v, c, tick);
}

#ifndef XFER_HOST
#include "scene.h"
#include "pin_abi.h"
#include "kernel.h"
#include "loader.h"
#include "loader_int.h"
#include "hvs.h"
#include "sysui.h"
#include "scrsave.h"
#include "guest.h"
#include "spin.h"
#include "storage.h"
#include "storage_int.h"          // st_log
void dcache_clean_range(const void *p, unsigned long n);

#define SLOT_XFER   11                   // hvs.c OV_XFER
#define MARGIN      48
#define GAP         12
#define REDRAW_US   250000ULL            // at most 4 redraws a second
#define TICK_US     100000ULL

static struct xfer_tab tab;
static volatile uint32_t lk;             // reporters on any core (remote.c runs on the network core)
static uint32_t next_id = 0x80000000u;
static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }

static uint64_t lock(void)
{
    uint64_t daif = spin_irq_save();    // a microapp tick (IRQ) may report too
    while (__atomic_exchange_n(&lk, 1, __ATOMIC_ACQUIRE)) __asm__ volatile("yield");
    return daif;
}
static void unlock(uint64_t daif)
{
    __atomic_store_n(&lk, 0, __ATOMIC_RELEASE);
    spin_irq_restore(daif);
}

uint32_t xfer_new_id(void) { return __atomic_add_fetch(&next_id, 1, __ATOMIC_RELAXED); }

int xfer_report(const char *owner, uint32_t id, uint32_t kind, uint32_t state, uint32_t flags,
                uint64_t done, uint64_t total, const char *title, const char *detail)
{
    uint64_t f = lock(), now = us_now();
    int r = xfer_tab_report(&tab, owner, id, kind, state, flags, done, total, title, detail, now);
    unlock(f);
    return r;
}

void xfer_owner_gone(const char *owner)
{
    if (!owner || !owner[0]) return;
    uint64_t f = lock();
    xfer_tab_drop_owner(&tab, owner);
    unlock(f);
}

void xfer_set_app(const char *owner, uint32_t id, const char *app_id)
{
    uint64_t f = lock();
    for (int i = 0; i < XFER_MAX; i++) {
        struct xfer_ent *e = &tab.e[i];
        if (e->used && e->id == id && !strcmp(e->owner, owner ? owner : "")) snprintf(e->app, sizeof e->app, "%s", app_id ? app_id : "");
    }
    unlock(f);
}

// Display titles for app ids (games.c registry, foreground only), once a second:
// a package already installed is named at once; a new one once it is installed.
#include "games.h"
static void resolve_titles(uint64_t now)
{
    static uint64_t at;
    if (now - at < 1000000ULL) return;
    at = now;
    for (int i = 0; i < XFER_MAX; i++) {
        char app[65];
        uint64_t f = lock();
        snprintf(app, sizeof app, "%s", tab.e[i].used ? tab.e[i].app : "");
        unlock(f);
        if (!app[0]) continue;
        static game_info_t gi;                                   // (large: not on the stack)
        int g = games_find(app);
        if (g < 0 || games_internal(g, &gi, 0, 0, 0) || !gi.title[0]) continue;
        f = lock();
        struct xfer_ent *e = &tab.e[i];
        if (e->used && !strcmp(e->app, app)) xfer_title_rename(e->title, sizeof e->title, gi.title);
        unlock(f);
    }
}

// An uploaded package's install (games_install_inbox_async) on the same card,
// on the foreground: its progress from storage_progress(), its end from the
// storage job's install count (seen even when it was too quick to sample).
// F is set on the network core and read here: always under the lock. Every
// report carries the card's title, sender and app as last seen, so the card
// keeps them even if the entry had to be made again; and it is touched every
// tick while followed, so a slow start never makes it stale.
static struct { int on, seen; char owner[65], title[48], app[65]; uint32_t id, n0; uint64_t t0; } F;
void xfer_follow_install(const char *owner, uint32_t id, const char *title)
{
    uint64_t f = lock(), now = us_now();
    F.on = 1; F.seen = 0; F.id = id; F.t0 = now;
    storage_install_last(&F.n0);
    snprintf(F.owner, sizeof F.owner, "%s", owner ? owner : "");
    snprintf(F.title, sizeof F.title, "%s", title ? title : "");
    F.app[0] = 0;
    struct xfer_ent *e = find(&tab, F.owner, id);
    if (e) {                                                     // the upload's own: "<name>\x1ffrom <PC>", its app
        if (!F.title[0]) snprintf(F.title, sizeof F.title, "%s", e->title);
        snprintf(F.app, sizeof F.app, "%s", e->app);
    }
    xfer_tab_report(&tab, F.owner, id, PIN_XFER_INSTALL, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, 0, 0, F.title, 0, now);
    unlock(f);
}
// One follow report, under the lock, with the title / app the card had last.
static void follow_report(uint32_t kind, uint32_t state, uint32_t flags, uint64_t done, uint64_t total, const char *detail)
{
    uint64_t f = lock(), now = us_now();
    struct xfer_ent *e = find(&tab, F.owner, F.id);
    if (e && e->title[0]) snprintf(F.title, sizeof F.title, "%s", e->title);   // (renamed meanwhile: keep that)
    if (e && e->app[0]) snprintf(F.app, sizeof F.app, "%s", e->app);
    xfer_tab_report(&tab, F.owner, F.id, kind, state, flags, done, total, F.title, detail, now);
    e = find(&tab, F.owner, F.id);
    if (e && !e->app[0]) snprintf(e->app, sizeof e->app, "%s", F.app);
    if (!e && state == PIN_XFER_RUNNING) st_log("xfer: follow %08x: no room on the card", (unsigned)F.id);
    unlock(f);
}
static void follow_step(uint64_t now)
{
    uint64_t f = lock();
    int on = F.on, seen = F.seen;
    uint32_t n0 = F.n0;
    uint64_t t0 = F.t0;
    unlock(f);
    if (!on) return;
    uint32_t n;
    int r = storage_install_last(&n), p = storage_progress();
    if (n != n0) {                                               // an install ended since the upload did
        storage_info_t si;
        storage_info(&si);
        if (r) follow_report(PIN_XFER_INSTALL, PIN_XFER_FAILED, PIN_XFER_F_STEPS, 0, 0, si.error[0] ? si.error : "The package did not install");
        else follow_report(PIN_XFER_INSTALL, PIN_XFER_DONE, PIN_XFER_F_STEPS, 1000, 1000, 0);
        st_log("xfer: install %s (%d)", r ? "failed" : "done", r);
        f = lock(); F.on = 0; unlock(f);
        return;
    }
    if (p >= 0) {
        f = lock(); F.seen = 1; unlock(f);
        follow_report(PIN_XFER_INSTALL, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, (uint64_t)p, 1000, 0);
        return;
    }
    if (seen || ago(now, t0) < 30000000ULL) {                    // not started yet (the foreground picks it up)
        follow_report(PIN_XFER_INSTALL, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, 0, 0, 0);
        return;
    }
    follow_report(PIN_XFER_UPLOAD, PIN_XFER_DONE, 0, 1, 1, "Saved to the inbox; installs later");
    f = lock(); F.on = 0; unlock(f);
}

static uint32_t __attribute__((aligned(64))) card[2][XFER_CW * XFER_CH];   // drawn into the one not on screen
static struct {
    int shown, buf, fonts;
    uint64_t t_tick, t_draw;
    struct xfer_view last;
    int x, y;
} X;

static void hide(void)
{
    if (!X.shown) return;
    hvs_set_overlay(SLOT_XFER, 0, 0, 0, 0, 0, 0);
    X.shown = 0;
    memset(&X.last, 0, sizeof X.last);
}

void xfer_frame(struct prog *front)
{
    (void)front;
    uint64_t now = us_now();
    if (now - X.t_tick < TICK_US) return;
    X.t_tick = now;
    follow_step(now);
    resolve_titles(now);
    struct xfer_view v;
    uint64_t f = lock();
    now = us_now();                                              // (after the reports above, and any from the network core)
    xfer_tab_tick(&tab, now);
    int any = xfer_tab_view(&tab, toast_config(), now, &v);
    int up = any && !sysui_active() && !scrsave_running();
    if (up) xfer_tab_shown(&tab, now);                          // (an end hidden meanwhile keeps its seconds)
    unlock(f);
    if (!up) { hide(); return; }
    // the toast corner; under (or over, at the bottom) a toast that shows
    unsigned sw = 1920, sh = 1080;
    hvs_screen_size(&sw, &sh);
    const struct toast_cfg *c = toast_config();
    int pos = c ? c->position : TOAST_TOP_RIGHT;
    int right = pos == TOAST_TOP_RIGHT || pos == TOAST_BOTTOM_RIGHT, top = pos == TOAST_TOP_RIGHT || pos == TOAST_TOP_LEFT;
    int th = toast_card_height();
    int x = right ? (int)sw - MARGIN - XFER_CW : MARGIN;
    int y = top ? MARGIN + (th ? th + GAP : 0) : (int)sh - MARGIN - XFER_CH - (th ? th + GAP : 0);
    int same = X.shown && v.pct == X.last.pct && v.tone == X.last.tone && !strcmp(v.title, X.last.title) &&
               !strcmp(v.line, X.last.line);
    int moved = !X.shown || x != X.x || y != X.y;
    if (same && v.pct >= 0 && !moved) return;                    // nothing new (an indeterminate bar still moves)
    if (X.shown && !moved && now - X.t_draw < REDRAW_US) return;
    if (!X.fonts) { sysui_fonts_init(); X.fonts = 1; }
    struct guest_theme th_;
    th_.size = sizeof th_;
    guest_abi_theme_get(&th_);
    struct xfer_colors col = {
        th_.color[GTC_RAISED] & 0xFFFFFF, th_.color[GTC_LINE] & 0xFFFFFF, th_.color[GTC_TEXT] & 0xFFFFFF,
        th_.color[GTC_TEXT_DIM] & 0xFFFFFF, th_.color[GTC_ACCENT] & 0xFFFFFF, th_.color[GTC_SUCCESS] & 0xFFFFFF,
        th_.color[GTC_ERROR] & 0xFFFFFF };
    X.buf ^= 1;
    scene_card(&th_, x, y, XFER_CW, XFER_CH, card[X.buf]);
    xfer_content(card[X.buf], &v, &col, now / REDRAW_US);
    dcache_clean_range(card[X.buf], sizeof card[0]);
    hvs_set_overlay_argb(SLOT_XFER, 1);
    hvs_set_overlay(SLOT_XFER, card[X.buf], XFER_CW, XFER_CH, XFER_CW * 4, x, y);
    if (!X.shown || strcmp(v.title, X.last.title)) {           // each new state in the log
        char t[96];
        snprintf(t, sizeof t, "%s", v.title);
        for (char *q = t; *q; q++) if (*q == XFER_SRC_SEP) *q = ' ';
        st_log("xfer: %s | %s", t, v.line);
    }
    X.shown = 1; X.x = x; X.y = y; X.t_draw = now; X.last = v;
}

#endif // XFER_HOST

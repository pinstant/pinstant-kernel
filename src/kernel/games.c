// games.c - installed-games registry, art, card install path (inbox), launch.
// See games.h (UI API) and PLATFORM_PLAN.md sections 3-5. GPL-2.0-or-later.


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "games.h"
#include "pin_engine_choice.h"
#include "storage.h"
#include "storage_int.h"
#include "loader.h"
#include "../lib/json.h"
#include "../lib/sha256.h"
#include "../lib/tar.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "../lib/zstd.h"

// stb_image (src/lib/stb_image_impl.c)
extern unsigned char *stbi_load_from_memory(const unsigned char *buf, int len, int *x, int *y, int *comp, int req);
extern int stbi_info_from_memory(const unsigned char *,int,int *,int *,int *);

#define MANIFEST_MAX  (256 * 1024)
#define ART_MAX       (16 * 1024 * 1024)

typedef struct {
    game_info_t info;
    char entry[64];
    char art_path[GAME_ART_COUNT][96];
    int  art_tried[GAME_ART_COUNT];
    uint32_t *art_px[GAME_ART_COUNT];
    int  type;                 // GT_* (manifest "type")
    uint64_t perms;            // manifest "permissions" (PIN_PERM_* bits)
    // engine-run game (6d), or engine-run screensaver app (docs/screensavers.md): requires.format + content[]
    char format[33];
    uint32_t min_api;
    int  n_content;
    char content[16][96];
    // engine (6d): provides[]
    int  n_prov;
    struct { char format[33]; char name[48]; uint32_t api; } prov[16];
    int  engine;               // engine-run game: index of the engine that runs it, else -1
} game_t;

enum { GT_GAME = 0, GT_SHELL = 1, GT_ENGINE = 2, GT_APP = 3, GT_BRIDGE = 4 };   // GT_APP: "type": "app" (not a game; screensavers are apps)
// GT_BRIDGE: "type": "bridge", a store bridge (SDK docs/store-bridge.md): a
// script the shell's bridge host reads, a manifest and art. Data only: it is
// installed, listed and removed like any package, never started, and gets
// no permissions. g->entry holds its script's name (so an install checks
// that the script is in the package).

static game_t *games;
static int n_games;
// Public (UI) view: games the player can see. vis[] = type game AND (native
// or an installed engine provides its format). needs[] = engine-run games
// whose format no installed engine provides ("Needs an engine").
static int *vis, n_vis;
static int *needs, n_needs;
static int game_cap;
static uint32_t gen = 1;
static char last_err[96];
static int writable;

int games_count(void) { return n_vis; }
int games_all_count(void) { return n_games; }
uint32_t games_generation(void) { return gen; }
const char *games_last_error(void) { return last_err; }

int games_get(int i, game_info_t *out)
{
    if (i < 0 || i >= n_vis) return -1;
    *out = games[vis[i]].info;
    return 0;
}

int games_needs_engine_count(void) { return n_needs; }
int games_needs_engine_get(int i, game_info_t *out, char *format, size_t fsz)
{
    if (i < 0 || i >= n_needs) return -1;
    if (out) *out = games[needs[i]].info;
    if (format && fsz) snprintf(format, fsz, "%s", games[needs[i]].format);
    return 0;
}

static void free_all(void)
{
    for (int i = 0; i < n_games; i++) for (int k = 0; k < GAME_ART_COUNT; k++) free(games[i].art_px[k]);
    free(games); free(vis); free(needs);
    games = 0; vis = needs = 0; game_cap = 0;
    n_games = n_vis = n_needs = 0;
}

// ------------------------------------------------------------ validation ---
static int valid_id(const char *id)
{
    size_t n = strlen(id);
    if (n < 3 || n > 64 || id[0] == '.' || id[0] == '-' || id[n - 1] == '.') return 0;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return 0;
        if (c == '.' && id[i + 1] == '.') return 0;
    }
    return 1;
}

// Relative path inside a package/game folder: no "..", no absolute, no
// backslashes or drive letters, no empty components.
static int safe_relpath(const char *p)
{
    if (!p[0] || p[0] == '/' || strlen(p) > 200) return 0;
    const char *s = p;
    while (*s) {
        const char *e = s;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - s);
        if (n == 0) return 0;
        if (n == 1 && s[0] == '.') return 0;
        if (n == 2 && s[0] == '.' && s[1] == '.') return 0;
        for (const char *q = s; q < e; q++)
            if (*q == '\\' || *q == ':' || (unsigned char)*q < 32) return 0;
        s = *e ? e + 1 : e;
    }
    return 1;
}

static int valid_format(const char *f)          // [a-z0-9-]{1,32}
{
    size_t n = strlen(f);
    if (n < 1 || n > 32) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((f[i] >= 'a' && f[i] <= 'z') || (f[i] >= '0' && f[i] <= '9') || f[i] == '-')) return 0;
    return 1;
}

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcasecmp(s + a - b, suf);
}

// ---------------------------------------------------------- manifest ---
typedef struct {
    char *js;
    json_tok_t *t;
    int n;
} doc_t;

static int doc_load(doc_t *d, const char *path)
{
    size_t len;
    d->js = st_read_file(path, MANIFEST_MAX, &len);
    d->t = 0;
    if (!d->js) return -1;
    int max = (int)(len / 2) + 64;
    d->t = malloc(sizeof(json_tok_t) * (size_t)max);
    if (!d->t) { free(d->js); d->js = 0; return -1; }
    d->n = json_parse(d->js, len, d->t, max);
    if (d->n <= 0 || d->t[0].type != JSON_OBJ) { free(d->js); free(d->t); d->js = 0; d->t = 0; return -1; }
    return 0;
}
static void doc_free(doc_t *d) { free(d->js); free(d->t); d->js = 0; d->t = 0; }

// Fill g from a parsed manifest. Returns 0 or -1 (with last_err).
static int parse_manifest(doc_t *d, game_t *g)
{
    const char *js = d->js;
    json_tok_t *t = d->t;
    int n = d->n;
    memset(g, 0, sizeof *g);
    game_info_t *i = &g->info;
    int64_t v;
    if (json_get_str(js, t, n, 0, "id", i->id, sizeof i->id) || !valid_id(i->id)) {
        snprintf(last_err, sizeof last_err, "manifest: bad id"); return -1;
    }
    if (json_get_str(js, t, n, 0, "title", i->title, sizeof i->title) || !i->title[0]) strcpy(i->title, i->id);
    if (json_get_int(js, t, n, 0, "version", &v) || v < 0) { snprintf(last_err, sizeof last_err, "manifest: bad version"); return -1; }
    i->version = (int)v;
    json_get_str(js, t, n, 0, "version_name", i->version_name, sizeof i->version_name);
    i->sdk_api = json_get_int(js, t, n, 0, "sdk_api", &v) ? 1 : (int)v;
    g->engine = -1;
    char ty[16];
    if (json_get_str(js, t, n, 0, "type", ty, sizeof ty) == 0) {
        if (!strcmp(ty, "shell")) g->type = GT_SHELL;
        else if (!strcmp(ty, "engine")) g->type = GT_ENGINE;
        else if (!strcmp(ty, "app")) g->type = GT_APP;
        else if (!strcmp(ty, "bridge")) g->type = GT_BRIDGE;
        else if (strcmp(ty, "game")) { snprintf(last_err, sizeof last_err, "manifest: unknown type %s", ty); return -1; }
    }
    if (g->type == GT_BRIDGE) {
        // the same rules as the shell's installer (libpinsys pinsys_bridge_package_check)
        static const char *const never[] = { "entry", "permissions", "provides", "requires", "sdk_api", "abi", "presentation", "background" };
        for (size_t k = 0; k < sizeof never / sizeof never[0]; k++)
            if (json_obj_get(js, t, n, 0, never[k]) >= 0) { snprintf(last_err, sizeof last_err, "manifest: \"%s\" is not allowed in a bridge", never[k]); return -1; }
        int b = json_obj_get(js, t, n, 0, "bridge");
        if (b < 0 || t[b].type != JSON_OBJ) { snprintf(last_err, sizeof last_err, "manifest: a bridge needs a \"bridge\" object"); return -1; }
        strcpy(g->entry, "bridge.lua");
        if (json_obj_get(js, t, n, b, "script") >= 0 && json_get_str(js, t, n, b, "script", g->entry, sizeof g->entry)) g->entry[0] = 0;
        size_t el = strlen(g->entry);
        if (el < 5 || strcmp(g->entry + el - 4, ".lua") || strchr(g->entry, '/') || !safe_relpath(g->entry)) {
            snprintf(last_err, sizeof last_err, "manifest: a bridge's script must be a .lua file at the top of the package"); return -1;
        }
    }
    int rq = json_obj_get(js, t, n, 0, "requires");
    if ((g->type == GT_GAME || g->type == GT_APP) && rq >= 0 && t[rq].type == JSON_OBJ &&
        json_get_str(js, t, n, rq, "format", g->format, sizeof g->format) == 0) {
        if (!valid_format(g->format)) { snprintf(last_err, sizeof last_err, "manifest: bad format"); return -1; }
        g->min_api = 1;
        if (json_obj_get(js, t, n, rq, "format_api") >= 0) {
            if (json_get_int(js,t,n,rq,"format_api",&v) || v<1 || v>0x7fffffff) {
                snprintf(last_err,sizeof last_err,"manifest: bad minimum format_api"); return -1;
            }
            g->min_api = (uint32_t)v;
        }
        int ct = json_obj_get(js, t, n, 0, "content");
        if (ct >= 0 && t[ct].type == JSON_ARR)
            for (int k = 0; k < t[ct].size && g->n_content < 16; k++) {
                int e = json_arr_get(t, n, ct, k);
                if (e < 0 || json_str(js, &t[e], g->content[g->n_content], sizeof g->content[0]) < 0) continue;
                if (safe_relpath(g->content[g->n_content])) g->n_content++;
            }
        if (!g->n_content) { snprintf(last_err, sizeof last_err, "manifest: engine game without content"); return -1; }
    } else if (g->type != GT_BRIDGE) {
        if (json_get_str(js, t, n, 0, "entry", g->entry, sizeof g->entry)) strcpy(g->entry, "game.elf");
        if (!safe_relpath(g->entry)) { snprintf(last_err, sizeof last_err, "manifest: bad entry"); return -1; }
    }
    int pv = json_obj_get(js, t, n, 0, "provides");
    if (g->type == GT_ENGINE && pv >= 0 && t[pv].type == JSON_ARR)
        for (int k = 0; k < t[pv].size && g->n_prov < 16; k++) {
            int e = json_arr_get(t, n, pv, k);
            if (e < 0 || t[e].type != JSON_OBJ) continue;
            if (json_get_str(js, t, n, e, "format", g->prov[g->n_prov].format, sizeof g->prov[0].format) ||
                !valid_format(g->prov[g->n_prov].format)) continue;
            json_get_str(js, t, n, e, "name", g->prov[g->n_prov].name, sizeof g->prov[0].name);
            v = 1;
            if (json_obj_get(js,t,n,e,"format_api") >= 0 &&
                (json_get_int(js,t,n,e,"format_api",&v) || v<1 || v>0x7fffffff)) {
                snprintf(last_err,sizeof last_err,"manifest: bad provider format_api"); return -1;
            }
            g->prov[g->n_prov].api = (uint32_t)v;
            g->n_prov++;
        }
    int pm = json_obj_get(js, t, n, 0, "permissions");
    if (pm >= 0 && t[pm].type == JSON_ARR && g->type != GT_BRIDGE) {
        static const char *names[] = { "storage.all", "apps.manage", "net", "saves.all", "system", "input.inject",   // input.inject: agent F
                                       "multiplayer" };                                                            // social phase 3
        for (int k = 0; k < t[pm].size; k++) {
            int e = json_arr_get(t, n, pm, k);
            for (int b = 0; b < 7; b++) if (e >= 0 && json_streq(js, &t[e], names[b])) g->perms |= 1ULL << b;
        }
    }
    // An item a store bridge delivered ("bridged.<bridge>...", libpinsys
    // pinsys_bridged_item_check) is files an installed engine plays: never a
    // program, never with permissions, however it reached the card.
    if (!strncmp(i->id, "bridged.", 8) && (g->type != GT_GAME || !g->format[0] || g->perms)) {
        snprintf(last_err, sizeof last_err, "manifest: a bridged item must be engine-run data without permissions"); return -1;
    }
    int cr = json_obj_get(js, t, n, 0, "creator");
    if (cr >= 0) {
        json_get_str(js, t, n, cr, "id", i->creator_id, sizeof i->creator_id);
        json_get_str(js, t, n, cr, "name", i->creator_name, sizeof i->creator_name);
    }
    json_get_str(js, t, n, 0, "category", i->category, sizeof i->category);
    json_get_str(js, t, n, 0, "presentation", i->presentation, sizeof i->presentation);   // agent F: modal / micro apps
    json_get_str(js, t, n, 0, "suspend", i->suspend, sizeof i->suspend);   // agent A: "none" = RAM-only suspend
    json_get_str(js, t, n, 0, "touchpad", i->touchpad, sizeof i->touchpad);   // agent G: "app" = no DS4 touchpad mouse
    {
        int bgk = json_obj_get(js, t, n, 0, "background"), on = 0;
        i->background = bgk >= 0 && json_bool(js, &t[bgk], &on) == 0 && on;   // agent F: background ticks
        if (!json_get_int(js, t, n, 0, "background_memory_mb", &v) && v > 0) i->background_mb = (int)v;   // bgsched.c rounds / caps
    }
    {   // docs/minidash-tabs.md: the mini-dash tab of a microapp (a bad id = no tab, not a bad package)
        int mt = json_obj_get(js, t, n, 0, "minidash_tab"), on = 0;
        if (mt >= 0 && t[mt].type == JSON_OBJ && json_get_str(js, t, n, mt, "id", i->mtab_id, sizeof i->mtab_id) == 0) {
            int okid = i->mtab_id[0] != 0;
            for (const char *c = i->mtab_id; *c; c++)
                if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) okid = 0;
            if (!okid) i->mtab_id[0] = 0;
            else {
                json_get_str(js, t, n, mt, "title", i->mtab_title, sizeof i->mtab_title);
                json_get_str(js, t, n, mt, "icon", i->mtab_icon, sizeof i->mtab_icon);
                int ck = json_obj_get(js, t, n, mt, "compact");
                i->mtab_compact = ck >= 0 && json_bool(js, &t[ck], &on) == 0 && on;
                if (!i->mtab_compact) i->mtab_id[0] = 0;   // only an app with a compact layout gets a tab (the project owner, 2026-12-12)
            }
        }
        int wg = json_obj_get(js, t, n, 0, "window_glass");   // docs/modal-apps.md "Window glass": on unless false
        on = 1;
        i->no_window_glass = wg >= 0 && json_bool(js, &t[wg], &on) == 0 && !on;
        int hk = json_obj_get(js, t, n, 0, "hide_from_apps");
        on = 0;
        i->hide_from_apps = hk >= 0 && json_bool(js, &t[hk], &on) == 0 && on && i->mtab_id[0];

        int dk = json_obj_get(js, t, n, 0, "duo"), duo = 0;
        i->duo = (g->type == GT_GAME || g->type == GT_ENGINE) && !g->format[0] && dk >= 0 &&
                 json_bool(js, &t[dk], &duo) == 0 && duo;
        int mvk = json_obj_get(js, t, n, 0, "music_visualiser"), mv = 0;
        i->music_viz = mvk >= 0 && json_bool(js, &t[mvk], &mv) == 0 && mv;
        // Accept the same capability that libpinsys exposes to Settings.
        int tags = json_obj_get(js, t, n, 0, "tags");
        if (tags >= 0 && t[tags].type == JSON_ARR)
            for (int j = 0; j < t[tags].size && !i->music_viz; j++) {
                int tag = json_arr_get(t, n, tags, j);
                if (tag >= 0 && json_streq(js, &t[tag], "visualiser")) i->music_viz = 1;
            }
    }
    int ar = json_obj_get(js, t, n, 0, "age_rating");
    if (ar >= 0) {
        json_get_str(js, t, n, ar, "system", i->age_system, sizeof i->age_system);
        if (!json_get_int(js, t, n, ar, "value", &v)) i->age_value = (int)v;
    }
    json_get_str(js, t, n, 0, "description", i->description, sizeof i->description);
    int lk = json_obj_get(js, t, n, 0, "links");
    if (lk >= 0 && t[lk].type == JSON_ARR) {
        for (int k = 0; k < t[lk].size && i->n_links < GAMES_MAX_LINKS; k++) {
            int e = json_arr_get(t, n, lk, k);
            if (e < 0 || t[e].type != JSON_OBJ) continue;
            game_link_t *L = &i->links[i->n_links];
            json_get_str(js, t, n, e, "type", L->type, sizeof L->type);
            if (json_get_str(js, t, n, e, "url", L->url, sizeof L->url) == 0) i->n_links++;
        }
    }
    int md = json_obj_get(js, t, n, 0, "media");
    if (md >= 0) {
        static const char *keys[GAME_ART_COUNT] = { "icon", "hero", "logo", "card", "cover" };
        for (int k = 0; k < GAME_ART_COUNT; k++) {
            json_get_str(js, t, n, md, keys[k], g->art_path[k], sizeof g->art_path[k]);
            if (k == GAME_ART_CARD && !g->art_path[k][0])
                json_get_str(js, t, n, md, "banner", g->art_path[k], sizeof g->art_path[k]);
            if (g->art_path[k][0] && !safe_relpath(g->art_path[k])) g->art_path[k][0] = 0;
        }
    }
    int fl = json_obj_get(js, t, n, 0, "files");
    if (fl >= 0 && t[fl].type == JSON_ARR) {
        for (int k = 0; k < t[fl].size; k++) {
            int e = json_arr_get(t, n, fl, k);
            if (e >= 0 && !json_get_int(js, t, n, e, "size", &v) && v > 0) i->size_bytes += (uint64_t)v;
        }
    }
    return 0;
}

// ---------------------------------------------------------- state.json ---
static void load_last_played(void)
{
    doc_t d;
    if (doc_load(&d, PIN_STATE)) return;
    int lp = json_obj_get(d.js, d.t, d.n, 0, "last_played");
    if (lp >= 0)
        for (int i = 0; i < n_games; i++) {
            int64_t v;
            if (!json_get_int(d.js, d.t, d.n, lp, games[i].info.id, &v)) games[i].info.last_played = v;
        }
    doc_free(&d);
}

// Rewrite state.json: keep every other top-level member as-is, replace
// "last_played" with ours (merged with ids of games not on this scan).
static void save_last_played(const char *id, int64_t when)
{
    doc_t d;
    int have = doc_load(&d, PIN_STATE) == 0;
    size_t cap = 4096 + (have ? strlen(d.js) : 0) + (size_t)n_games * 96;
    char *o = malloc(cap);
    if (!o) { if (have) doc_free(&d); return; }
    size_t k = 0;
    k += (size_t)snprintf(o + k, cap - k, "{");
    int first = 1;
    int lp = -1;
    if (have) {
        int i = 1;
        for (int m = 0; m < d.t[0].size; m++) {
            int key = i, val = i + 1;
            int next = json_next(d.t, d.n, val);
            if (json_streq(d.js, &d.t[key], "last_played")) lp = val;
            else {
                // raw copy of "key": value
                int ks = d.t[key].start - 1, ve = d.t[val].end + (d.t[val].type == JSON_STR ? 1 : 0);
                k += (size_t)snprintf(o + k, cap - k, "%s%.*s", first ? "" : ",", ve - ks, d.js + ks);
                first = 0;
            }
            i = next;
        }
    }
    k += (size_t)snprintf(o + k, cap - k, "%s\"last_played\":{", first ? "" : ",");
    int f2 = 1;
    char esc[160];
    if (lp >= 0) {                                       // old entries except id
        int i = lp + 1;
        for (int m = 0; m < d.t[lp].size; m++) {
            int key = i, val = i + 1;
            int64_t v;
            char kid[72];
            json_str(d.js, &d.t[key], kid, sizeof kid);
            if (strcmp(kid, id) && !json_int(d.js, &d.t[val], &v) && valid_id(kid)) {
                json_escape(esc, sizeof esc, kid);
                k += (size_t)snprintf(o + k, cap - k, "%s%s:%lld", f2 ? "" : ",", esc, (long long)v);
                f2 = 0;
            }
            i = json_next(d.t, d.n, val);
        }
    }
    json_escape(esc, sizeof esc, id);
    k += (size_t)snprintf(o + k, cap - k, "%s%s:%lld}}\n", f2 ? "" : ",", esc, (long long)when);
    if (k < cap) st_write_atomic(PIN_STATE, o, k);
    free(o);
    if (have) doc_free(&d);
}

// ------------------------------------------------------- recovery + scan ---
static int has_verified(const char *dir)
{
    char p[160];
    snprintf(p, sizeof p, "%s/.verified", dir);
    return st_exists(p);
}

// Finish or roll back installs interrupted by a crash / card removal.
static void recover(void)
{
    DIR dd;
    FILINFO fi;
    char names[64][72];
    int nn = 0;
    if (f_opendir(&dd, PIN_GAMES) != FR_OK) return;
    while (nn < 64 && f_readdir(&dd, &fi) == FR_OK && fi.fname[0]) {
        if ((fi.fattrib & AM_DIR) && (ends_with(fi.fname, ".new") || ends_with(fi.fname, ".old")) && strlen(fi.fname) < 72)
            strcpy(names[nn++], fi.fname);
    }
    f_closedir(&dd);
    for (int i = 0; i < nn; i++) {
        char base[72], p[160], b[160], other[160];
        strcpy(base, names[i]);
        base[strlen(base) - 4] = 0;
        snprintf(p, sizeof p, PIN_GAMES "/%s", names[i]);
        snprintf(b, sizeof b, PIN_GAMES "/%s", base);
        if (!st_exists(p)) continue;                       // handled with its sibling
        if (ends_with(names[i], ".new")) {
            if (has_verified(p) && !st_exists(b)) {
                st_log("games: finishing install of %s", base);
                if (f_rename(p, b) == FR_OK) {
                    snprintf(other, sizeof other, "%s/.verified", b);
                    f_unlink(other);
                    snprintf(other, sizeof other, "%s.old", b);
                    st_rm_rf(other);
                }
            } else if (!has_verified(p)) {
                st_log("games: removing incomplete %s", names[i]);
                st_rm_rf(p);
            }
        } else {                                           // .old
            if (st_exists(b)) st_rm_rf(p);
            else {
                snprintf(other, sizeof other, "%s.new", b);
                if (st_exists(other) && has_verified(other)) {
                    if (f_rename(other, b) == FR_OK) {
                        snprintf(other, sizeof other, "%s/.verified", b);
                        f_unlink(other);
                        st_rm_rf(p);
                    }
                } else {
                    st_log("games: rolling back %s", base);
                    f_rename(p, b);
                }
            }
        }
    }
    st_rm_rf(PIN_CACHE "/inst");
}

// Read the card once for a whole scan and again at launch. The dashboard
// may have changed a cart override or format default since the last scan.
static int resolve_engine(const game_t *game, const doc_t *d)
{
    const char *format = game->format;
    char def[72] = "", cart[72] = "";
    if (d->js) {
        int df = json_obj_get(d->js, d->t, d->n, 0, "defaults");
        int cg = json_obj_get(d->js, d->t, d->n, 0, "games");
        if (df >= 0) json_get_str(d->js, d->t, d->n, df, format, def, sizeof def);
        if (cg >= 0) json_get_str(d->js, d->t, d->n, cg, game->info.id, cart, sizeof cart);
    }
    int best = -1;
    for (int i = 0; i < n_games; i++) {
        game_t *e = &games[i];
        if (e->type != GT_ENGINE || !e->info.playable) continue;
        int ok = 0;
        for (int k = 0; k < e->n_prov; k++)
            if (!strcmp(e->prov[k].format, format) && e->prov[k].api >= game->min_api) ok = 1;
        if (!ok) continue;
        if (pin_engine_prefer(e->info.id, best < 0 ? 0 : games[best].info.id, cart, def)) best = i;
    }
    return best;
}

static int engine_for(const game_t *g)
{
    doc_t d;
    doc_load(&d, PIN_DIR "/system/engines.json");
    int ei = resolve_engine(g, &d);
    doc_free(&d);
    return ei;
}

static uint32_t choice_epoch, resolved_epoch;
static void resolve_engines(void)
{
    resolved_epoch = __atomic_load_n(&choice_epoch, __ATOMIC_ACQUIRE);
    doc_t d;
    doc_load(&d, PIN_DIR "/system/engines.json");
    n_vis = n_needs = 0;
    for (int i = 0; i < n_games; i++) {
        game_t *g = &games[i];
        if (g->type == GT_APP && g->format[0]) {    // a data-only screensaver: usable when its engine is here
            g->engine = resolve_engine(g, &d);
            g->info.playable = g->engine >= 0;
        }
        if (g->type != GT_GAME) continue;
        if (g->format[0]) {
            g->engine = resolve_engine(g, &d);
            g->info.playable = g->engine >= 0;
            g->info.duo = g->engine >= 0 && games[g->engine].info.duo;
            if (g->engine < 0) { needs[n_needs++] = i; continue; }
        }
        vis[n_vis++] = i;
    }
    doc_free(&d);
}

// Grow all registry arrays together; leave the successfully scanned prefix
// usable on allocation failure rather than imposing a fixed title limit.
static int grow_registry(void)
{
    if (n_games < game_cap) return 1;
    if (game_cap > 100000000) return 0;
    int cap = game_cap ? game_cap * 2 : 64;
    game_t *next = calloc((size_t)cap, sizeof *next);
    int *nv = malloc((size_t)cap * sizeof *nv), *nn = malloc((size_t)cap * sizeof *nn);
    if (!next || !nv || !nn) { free(next); free(nv); free(nn); return 0; }
    if (n_games) memcpy(next, games, (size_t)n_games * sizeof *next);
    free(games); free(vis); free(needs);
    games = next; vis = nv; needs = nn; game_cap = cap;
    return 1;
}
// games/<name>/manifest.json into *g, checked as a listed game. 0 = listed.
// Reads the card only; touches no registry state (sd-stall: the install's
// end runs it on core 0, games_install_publish).
static int load_entry(const char *name, game_t *g)
{
    char p[200];
    snprintf(p, sizeof p, PIN_GAMES "/%s/manifest.json", name);
    doc_t d;
    if (doc_load(&d, p)) { st_log("games: %s: no/bad manifest", name); return -1; }
    memset(g, 0, sizeof *g);
    int r = parse_manifest(&d, g);
    doc_free(&d);
    if (r) { st_log("games: %s: %s", name, last_err); return -1; }
    if (strcmp(g->info.id, name)) { st_log("games: %s: id mismatch", name); return -1; }
    if (g->type == GT_BRIDGE) {                // listed, never started; without its script it is not a bridge
        snprintf(p, sizeof p, PIN_GAMES "/%s/%s", name, g->entry);
        if (!st_exists(p)) { st_log("games: %s: bridge script %s missing", name, g->entry); return -1; }
    } else if (!g->format[0]) {
        snprintf(p, sizeof p, PIN_GAMES "/%s/%s", name, g->entry);
        g->info.playable = st_exists(p) && loader_abi_supported(g->info.sdk_api);
    }
    return 0;
}

// Mount, install publication and uninstall already maintain the registry.
// A direct card edit can bypass them. Writers can run on another core.
// Only a completed scan may consume the epoch it observed at the start.
static uint32_t edit_epoch, scan_epoch;
static uint64_t apps_revision = 1;

uint64_t games_apps_revision(void)
{
    return __atomic_load_n(&apps_revision, __ATOMIC_ACQUIRE);
}

static void library_changed(void)
{
    __atomic_add_fetch(&apps_revision, 1, __ATOMIC_RELEASE);
}
static int scan_complete;

void games_path_changed(const char *path)
{
    if (!path) return;
    if (path[0] && path[1] == ':') {
        if (*path != '0') return;
        path += 2;
    }
    while (*path == '/') path++;
    const char *root = PIN_DIR + 1;
    size_t n = strlen(root);
    if (strncasecmp(path, root, n) || (path[n] && path[n] != '/')) return;
    path += n;
    while (*path == '/') path++;
    if (!strcasecmp(path, "system/engines.json")) {
        __atomic_add_fetch(&choice_epoch, 1, __ATOMIC_RELEASE);
        library_changed();
        return;
    }
    if (*path && (strncasecmp(path, "games", 5) || (path[5] && path[5] != '/'))) return;
    if (*path) {
        path += 5;
        while (*path == '/') path++;
        const char *end = strchr(path, '/');
        if (!end) end = path + strlen(path);
        // The installer writes <id>.new/.verified before publishing.
        // Neither staging nor rollback directories appear in scan().
        // A rename to an active id notifies us of the destination too.
        if (path[0] == '.' || (end - path >= 4 &&
            (!strncasecmp(end - 4, ".new", 4) || !strncasecmp(end - 4, ".old", 4)))) return;
    }
    __atomic_add_fetch(&edit_epoch, 1, __ATOMIC_RELEASE);
    library_changed();
}

static void scan(void)
{
    scan_complete = 0;
    scan_epoch = __atomic_load_n(&edit_epoch, __ATOMIC_ACQUIRE);
    free_all();
    DIR dd;
    FILINFO fi;
    if (f_opendir(&dd, PIN_GAMES) != FR_OK) { gen++; return; }
    int complete = 1;
    FRESULT result;
    while ((result = f_readdir(&dd, &fi)) == FR_OK && fi.fname[0]) {
        if (!(fi.fattrib & AM_DIR) || ends_with(fi.fname, ".new") || ends_with(fi.fname, ".old") || fi.fname[0] == '.')
            continue;
        if (!grow_registry()) { st_log("games: registry allocation failed"); complete = 0; break; }
        if (load_entry(fi.fname, &games[n_games])) { complete = 0; continue; }
        n_games++;
        st_busy_tick();
    }
    f_closedir(&dd);
    resolve_engines();
    load_last_played();
    scan_complete = complete && result == FR_OK;
    gen++;
    st_log("games: %d installed", n_games);
}

void games_on_mount(int w)
{
    writable = w;
    if (w) recover();
    scan();
    games_inbox_scan();
    library_changed();
}

// Re-read /pinstant/games (an install by another path, or the shell asking
// for the app list). Image pointers from before are invalid after this
// (games_generation() changes).
int games_rescan(void)
{
    if (!storage_mounted()) return -1;
    scan();
    games_inbox_scan();
    return n_games;
}

int games_refresh(void)
{
    if (!storage_mounted()) return -1;
    if (!scan_complete || scan_epoch != __atomic_load_n(&edit_epoch, __ATOMIC_ACQUIRE))
        return games_rescan();
    // Changing an engine pin can change Duo and playability. The
    // manifests and decoded artwork are still valid.
    if (resolved_epoch != __atomic_load_n(&choice_epoch, __ATOMIC_ACQUIRE)) {
        resolve_engines();
        gen++;
    }
    games_inbox_scan();
    return n_games;
}

void games_on_unmount(void)
{
    scan_complete = 0;
    free_all();
    writable = 0;
    gen++;
}

// ---------------------------------------------------------------- art ---
static void set_info_image(game_t *g, int k, game_image_t im)
{
    switch (k) {
    case GAME_ART_ICON: g->info.icon = im; break;
    case GAME_ART_HERO: g->info.hero = im; break;
    case GAME_ART_LOGO: g->info.logo = im; break;
    case GAME_ART_CARD: g->info.card = im; g->info.banner = im; break;
    case GAME_ART_COVER: g->info.cover = im; break;
    }
}

static game_image_t media(int i, game_art_t k);
game_image_t games_get_media(int i, game_art_t k)
{
    game_image_t im = { 0, 0, 0 };
    if (i < 0 || i >= n_vis) return im;
    return media(vis[i], k);
}

static game_image_t media(int i, game_art_t k)
{
    game_image_t im = { 0, 0, 0 };
    if (i < 0 || i >= n_games || (unsigned)k >= GAME_ART_COUNT) return im;
    game_t *g = &games[i];
    if (g->art_px[k]) {
        switch (k) {
        case GAME_ART_ICON: return g->info.icon;
        case GAME_ART_HERO: return g->info.hero;
        case GAME_ART_LOGO: return g->info.logo;
        case GAME_ART_CARD: return g->info.card;
        default: return g->info.cover;
        }
    }
    if (g->art_tried[k] || !g->art_path[k][0] || !storage_mounted()) return im;
    g->art_tried[k] = 1;
    char p[200];
    snprintf(p, sizeof p, PIN_GAMES "/%s/%s", g->info.id, g->art_path[k]);
    size_t n;
    unsigned char *f = st_read_file(p, ART_MAX, &n);
    if (!f) return im;
    int w, h, comp;
    unsigned char *px = stbi_load_from_memory(f, (int)n, &w, &h, &comp, 4);
    free(f);
    if (!px) return im;
    uint32_t *o = (uint32_t *)px;                         // RGBA bytes -> ARGB words in place
    for (long j = 0; j < (long)w * h; j++) {
        unsigned char *q = px + 4 * j;
        o[j] = (uint32_t)q[3] << 24 | (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2];
    }
    g->art_px[k] = o;
    im.pixels = o; im.w = w; im.h = h;
    set_info_image(g, k, im);
    gen++;
    return im;
}

game_image_t games_get_icon(int i) { return games_get_media(i, GAME_ART_ICON); }
game_image_t games_load_launch_art(const char *id,game_art_t which)
{
    game_image_t image={0};
    if(!id || (unsigned)which>=GAME_ART_COUNT || !storage_mounted())return image;
    game_t *g=NULL;for(int i=0;i<n_games;i++)if(!strcmp(games[i].info.id,id)){g=&games[i];break;}
    if(!g || !g->art_path[which][0])return image;
    char path[200];snprintf(path,sizeof(path),PIN_GAMES "/%s/%s",g->info.id,g->art_path[which]);
    size_t n;unsigned char *file=st_read_file(path,ART_MAX,&n);if(!file)return image;
    int w,h,components;
    if(!stbi_info_from_memory(file,(int)n,&w,&h,&components) || w<=0 || h<=0 || w>4096 || h>4096){free(file);return image;}
    unsigned char *data=stbi_load_from_memory(file,(int)n,&w,&h,&components,4);free(file);
    if(!data)return image;
    if(w<=0 || h<=0 || w>4096 || h>4096){free(data);return image;}
    uint32_t *pixels=(void *)data;
    for(int i=0;i<w*h;i++){unsigned char *p=data+4*i;pixels[i]=(uint32_t)p[3]<<24|(uint32_t)p[0]<<16|(uint32_t)p[1]<<8|p[2];}
    return (game_image_t){pixels,w,h};
}
game_image_t games_get_banner(int i) { return games_get_media(i, GAME_ART_CARD); }

// Kernel-internal view (loader/abi): entry, type, requested permissions.
int games_internal(int i, game_info_t *info, const char **entry, int *type, uint64_t *perms)
{
    if (i < 0 || i >= n_games) return -1;
    if (info) *info = games[i].info;
    if (entry) *entry = games[i].entry;
    if (type) *type = games[i].type;
    if (perms) *perms = games[i].perms;
    return 0;
}
int games_find(const char *id)
{
    for (int i = 0; i < n_games; i++) if (!strcmp(games[i].info.id, id)) return i;
    return -1;
}
// artcache.h: does the manifest name art the dashboard shows on a card?
int games_has_own_art(const char *id)
{
    int i = id ? games_find(id) : -1;
    if (i < 0) return 1;                             // not a game we know: never captured
    return games[i].art_path[GAME_ART_CARD][0] || games[i].art_path[GAME_ART_COVER][0] || games[i].art_path[GAME_ART_HERO][0];
}

// (agent E, appmgr.c) How many installed games engine `engine_id` runs now;
// the first one's title in title. An engine in use is not uninstalled.
int games_engine_users(const char *engine_id, char *title, int tsz)
{
    int e = games_find(engine_id), n = 0;
    if (title && tsz > 0) title[0] = 0;
    if (e < 0) return 0;
    doc_t d;
    doc_load(&d, PIN_DIR "/system/engines.json");
    for (int i = 0; i < n_games; i++)
        if (games[i].format[0] && resolve_engine(&games[i], &d) == e) {      // engine-run games and screensavers
            if (!n && title && tsz > 0) snprintf(title, (size_t)tsz, "%s", games[i].info.title);
            n++;
        }
    doc_free(&d);
    return n;
}

// -------------------------------------------------------------- launch ---
// Engine-run entry g: point engine_req (consumed by the loader's next start)
// at the engine for its format. Returns the engine, or 0 if none is installed.
static game_t *arm_engine(game_t *g)
{
    int ei = engine_for(g);
    if (ei < 0) return 0;
    game_t *e = &games[ei];
    static struct loader_engine_req rq;
    static char edir[128], esdir[128];
    snprintf(edir, sizeof edir, PIN_GAMES "/%s", e->info.id);
    snprintf(esdir, sizeof esdir, PIN_SAVES "/%s", e->info.id);
    memset(&rq, 0, sizeof rq);
    rq.engine_dir = edir;
    rq.engine_save_dir = esdir;
    rq.duo = e->info.duo;  // recheck the selected engine at launch, even after a default change
    rq.format = g->format;
    for (int k = 0; k < e->n_prov; k++)
        if (!strcmp(e->prov[k].format, g->format) && e->prov[k].api > rq.format_api) rq.format_api = e->prov[k].api;
    rq.game_id = g->info.id;
    rq.game_version = (uint32_t)g->info.version;
    rq.n_content = g->n_content;
    for (int k = 0; k < g->n_content; k++) rq.content[k] = g->content[k];
    engine_req = &rq;
    return e;
}

// Screensavers (scrsave.c): entry i may be a data-only package run by an
// engine (a shader screensaver). 0: a plain program, nothing changed.
// 1: the engine request is armed for the next start; *run_id / *entry are the
// engine's (the folders stay the package's own). -1: its engine is missing.
int games_saver_engine(int i, const char **run_id, const char **entry)
{
    if (i < 0 || i >= n_games || !games[i].format[0]) return 0;
    game_t *e = arm_engine(&games[i]);
    if (!e) return -1;
    *run_id = e->info.id;
    *entry = e->entry;
    st_log("games: screensaver %s runs with engine %s (%s)", games[i].info.id, e->info.id, games[i].format);
    return 1;
}

// PIN_LAUNCH_F_CHECK (agent A): games_launch's checks and the ELF it would
// load (the engine's for a format game), without starting anything. 0 ok;
// -1 not found / no card / busy, -4 needs a newer system, -2/-3/-5 the ELF
// (bad / too big / unreadable); the reason in games_last_error().
int games_launch_check(const char *id)
{
    last_err[0] = 0;
    if (!storage_mounted()) { snprintf(last_err, sizeof last_err, "no card"); return -1; }
    if (storage_installing()) { snprintf(last_err, sizeof last_err, "an install is running: try again when it is done"); return -1; }
    game_t *g = 0;
    for (int i = 0; i < n_games; i++) if (!strcmp(games[i].info.id, id)) g = &games[i];
    if (!g) { snprintf(last_err, sizeof last_err, "game not found: %s", id); return -1; }
    if (g->type == GT_BRIDGE) { snprintf(last_err, sizeof last_err, "%s is a store bridge: there is nothing to start", id); return -1; }
    if (!g->format[0] && !loader_abi_supported(g->info.sdk_api)) {
        snprintf(last_err, sizeof last_err, "needs a newer system (SDK API %d)", g->info.sdk_api);
        return -4;
    }
    char path[200];
    if (g->format[0]) {
        int ei = engine_for(g);
        if (ei < 0) { snprintf(last_err, sizeof last_err, "needs an engine for %s API %u", g->format,g->min_api); return -1; }
        snprintf(path, sizeof path, PIN_GAMES "/%s/%s", games[ei].info.id, games[ei].entry);
    } else {
        snprintf(path, sizeof path, PIN_GAMES "/%s/%s", id, g->entry);
    }
    return loader_check_elf(path, last_err, sizeof last_err);
}

int games_launch(const char *id)
{
    last_err[0] = 0;
    if (!storage_mounted()) { snprintf(last_err, sizeof last_err, "no card"); return -1; }
    // (agent E) an install runs in slices now: its swap must not happen under
    // a game that just started from the folder being replaced
    if (storage_installing()) { snprintf(last_err, sizeof last_err, "an install is running: try again when it is done"); return -1; }
    game_t *g = 0;
    for (int i = 0; i < n_games; i++) if (!strcmp(games[i].info.id, id)) g = &games[i];
    if (!g && games_rescan() > 0)              // installed since the last scan?
        for (int i = 0; i < n_games; i++) if (!strcmp(games[i].info.id, id)) g = &games[i];
    if (!g) { snprintf(last_err, sizeof last_err, "game not found: %s", id); return -1; }
    if (g->type == GT_BRIDGE) { snprintf(last_err, sizeof last_err, "%s is a store bridge: there is nothing to start", id); return -1; }
    if (!g->format[0] && !loader_abi_supported(g->info.sdk_api)) {
        snprintf(last_err, sizeof last_err, "needs a newer system (SDK API %d)", g->info.sdk_api);
        return -4;
    }
    char gdir[128], sdir[128];
    snprintf(gdir, sizeof gdir, PIN_GAMES "/%s", id);
    snprintf(sdir, sizeof sdir, PIN_SAVES "/%s", id);
    if (writable) {
        st_mkdir_p(sdir);
        int64_t now = st_wall_time();
        if (!now) now = 1;                     // unknown clock: still mark as played
        g->info.last_played = now;
        save_last_played(id, now);
        gen++;
    }
    char err[96] = "";
    int r;
    if (g->format[0]) {
        // 6d: run it with the engine for its format
        game_t *e = arm_engine(g);
        if (!e) { snprintf(last_err, sizeof last_err, "needs an engine for %s API %u", g->format,g->min_api); return -1; }
        st_log("games: launching %s with engine %s (%s)", id, e->info.id, g->format);
        r = loader_run(e->info.id, gdir, sdir, e->entry, e->info.sdk_api, err, sizeof err);
        engine_req = 0;
    } else {
        st_log("games: launching %s", id);
        r = loader_run(id, gdir, sdir, g->entry, g->info.sdk_api, err, sizeof err);
    }
    if (r < 0) { snprintf(last_err, sizeof last_err, "%s", err); st_log("games: launch failed: %s", err); }
    else st_log("games: %s exited (%d)", id, r);
    return r;
}

// ------------------------------------------------------------- inbox ---
static int inbox_n;
int games_inbox_count(void) { return inbox_n; }

static int is_pkg(const char *n) { return ends_with(n, ".tar.zst") || ends_with(n, ".tar"); }

static int inbox_count(void)
{
    DIR dd;
    FILINFO fi;
    int n = 0;
    if (f_opendir(&dd, PIN_INBOX) == FR_OK) {
        while (f_readdir(&dd, &fi) == FR_OK && fi.fname[0])
            if (!(fi.fattrib & AM_DIR) && is_pkg(fi.fname)) n++;
        f_closedir(&dd);
    }
    return n;
}

int games_inbox_scan(void)
{
    int n = inbox_count();
    if (n != inbox_n) { inbox_n = n; gen++; }
    return n;
}

#define INST_DIR PIN_CACHE "/inst"
#define MAX_ENTRIES 4096

typedef struct {
    char path[TAR_PATH_MAX];
    uint64_t size;
    char sha[65];
} ent_t;

typedef struct {
    ent_t *e;
    int n;
    FIL f;
    int open;
    sha256_ctx sha;
    uint64_t got;
    int err;
    char msg[96];
} inst_t;

static int on_entry(void *u, const char *path, uint64_t size, int type)
{
    inst_t *s = u;
    while (path[0] == '.' && path[1] == '/') path += 2;
    char rel[TAR_PATH_MAX];
    snprintf(rel, sizeof rel, "%s", path);
    size_t L = strlen(rel);
    while (L && rel[L - 1] == '/') rel[--L] = 0;
    if (!L || !strcmp(rel, ".")) return 0;              // the root entry
    if (!safe_relpath(rel)) { snprintf(s->msg, sizeof s->msg, "unsafe path in package: %.40s", rel); return -1; }
    char full[TAR_PATH_MAX + 32];
    snprintf(full, sizeof full, INST_DIR "/%s", rel);
    if (type == TAR_DIR) return st_mkdir_p(full) == FR_OK ? 0 : -1;
    if (type != TAR_FILE) return 0;                      // links etc.: ignored
    if (s->n >= MAX_ENTRIES) { snprintf(s->msg, sizeof s->msg, "too many files"); return -1; }
    char *slash = strrchr(full, '/');
    *slash = 0;
    if (st_mkdir_p(full) != FR_OK) { snprintf(s->msg, sizeof s->msg, "mkdir failed"); return -1; }
    *slash = '/';
    FRESULT r = f_open(&s->f, full, FA_CREATE_ALWAYS | FA_WRITE);
    if (r != FR_OK) { snprintf(s->msg, sizeof s->msg, "create %.40s failed (%d)", rel, r); return -1; }
    s->open = 1;
    if (size) f_expand(&s->f, size, 0);                  // contiguous if possible (no-op if disabled)
    ent_t *e = &s->e[s->n++];
    snprintf(e->path, sizeof e->path, "%s", rel);
    e->size = size;
    sha256_init(&s->sha);
    s->got = 0;
    return 0;
}

static int on_data(void *u, const void *p, size_t n)
{
    inst_t *s = u;
    if (!s->open) return 0;
    UINT bw;
    if (f_write(&s->f, p, (UINT)n, &bw) != FR_OK || bw != n) { snprintf(s->msg, sizeof s->msg, "write failed (card full?)"); return -1; }
    sha256_update(&s->sha, p, n);
    s->got += n;
    return 0;
}

static int on_end(void *u)
{
    inst_t *s = u;
    if (!s->open) return 0;
    s->open = 0;
    if (f_close(&s->f) != FR_OK) { snprintf(s->msg, sizeof s->msg, "close failed"); return -1; }
    uint8_t d[32];
    sha256_final(&s->sha, d);
    sha256_hex(d, s->e[s->n - 1].sha);
    return 0;
}

static ent_t *find_ent(inst_t *s, const char *path)
{
    for (int i = 0; i < s->n; i++) if (!strcmp(s->e[i].path, path)) return &s->e[i];
    return 0;
}

// ---- the install job, a slice per frame ----------------------------------
// (agent E) An install used to run whole inside one storage_poll(): a 7.6 MB
// package held every frame for seconds (and starved the watchdog). It is a
// state machine now: storage_poll() calls games_install_step(deadline) once
// a frame and it does small units of work (a 16 KB read, <= 16 KB
// decompressed, <= 16 KB through tar into the files, one file removed, ...)
// until the deadline passes (at least one unit per call). The card writes
// happen in the same order as before, so the crash recovery (recover():
// .new + .verified, .old) is unchanged and the new copy still appears only
// complete and verified. Messages go to ij.err (last_err belongs to the
// callers running between slices) and reach last_err at the end.
#define IJ_IN    (16 * 1024)
#define IJ_OUT   (16 * 1024)
#define IJ_FEED  (16 * 1024)

enum { IJ_LIST, IJ_BEGIN, IJ_RM, IJ_OPEN, IJ_STREAM, IJ_VERIFY, IJ_PREOLD, IJ_SWAP, IJ_SAVES, IJ_END, IJ_NEXT };

static struct {
    int ph;
    char rm_path[160];
    int rm_then;                     // IJ_RM: remove rm_path one item per unit, then this phase
    char (*list)[128];
    int n, i, fails;
    uint64_t total, done;
    char firsterr[96], err[96];
    // the package being installed
    inst_t s;
    FIL in;
    int in_open, zst, eof, tar_end, ok, listed;
    ZSTD_DCtx *z;
    uint8_t *ib, *ob;
    size_t ib_len, ib_pos, ob_len, ob_pos, zr;
    int zframe_done;                 // (agent E) the last zstd frame ended (zr was 0)
    tar_reader tr;
    char id[72];
    int version;
    char cur[160], nw[160], old[160];
    uint32_t slow_us, units;           // the slowest single unit (the floor of a slice) and its phase
    int slow_ph;
    char ok_ids[32][72];               // ids installed by this job (games_install_publish)
    int n_done;
} ij;

// sd-stall: what the finished install changed, read from the card by
// whichever core ran its last unit (core 0 since the install moved off the
// frame), so the foreground's games_install_publish() updates the registry
// with no card I/O instead of rescanning every game (~0.5 s on 78 games, all
// of it inside the dashboard's present). Only the storage job touches it,
// always under L_FS (core 0's slice, or the foreground's storage_poll).
static struct {
    int ready;                         // g[0..n) and inbox_n describe the card now
    int n;
    game_t *g;
    int inbox_n;
} pub;

static void pub_prepare(void)
{
    free(pub.g);
    memset(&pub, 0, sizeof pub);
    if (ij.n_done && !(pub.g = calloc((size_t)ij.n_done, sizeof *pub.g))) return;
    doc_t st;
    int have_st = doc_load(&st, PIN_STATE) == 0;
    int lp = have_st ? json_obj_get(st.js, st.t, st.n, 0, "last_played") : -1;
    for (int i = 0; i < ij.n_done; i++) {
        game_t *g = &pub.g[pub.n];
        if (load_entry(ij.ok_ids[i], g)) { if (have_st) doc_free(&st); free(pub.g); pub.g = 0; pub.n = 0; return; }   // rescan instead
        int64_t v;
        if (lp >= 0 && !json_get_int(st.js, st.t, st.n, lp, g->info.id, &v)) g->info.last_played = v;
        pub.n++;
    }
    if (have_st) doc_free(&st);
    pub.inbox_n = inbox_count();
    pub.ready = 1;
}

int games_install_publish(void)
{
    if (!pub.ready) { free(pub.g); memset(&pub, 0, sizeof pub); return -1; }
    int ok = 1;
    for (int k = 0; k < pub.n && ok; k++) {
        int i = 0;
        while (i < n_games && strcmp(games[i].info.id, pub.g[k].info.id)) i++;
        if (i < n_games) for (int a = 0; a < GAME_ART_COUNT; a++) free(games[i].art_px[a]);   // the old copy's art
        else if (grow_registry()) n_games++;
        else { ok = 0; break; }
        games[i] = pub.g[k];
    }
    free(pub.g);
    memset(&pub, 0, sizeof pub);
    if (!ok) return -1;                                  // (the caller rescans)
    resolve_engines();
    inbox_n = pub.inbox_n;
    library_changed();
    gen++;
    st_log("games: %d installed", n_games);
    return 0;
}

#define IJ_ERR(...) snprintf(ij.err, sizeof ij.err, __VA_ARGS__)

// Remove one file or empty directory at or under path (deepest first).
// 1 = removed one, more to do; 0 = path is gone; < 0 FatFs error.
static int rm_one(const char *path)
{
    char p[TAR_PATH_MAX + 64];
    FILINFO fi;
    snprintf(p, sizeof p, "%s", path);
    for (;;) {
        FRESULT r = f_stat(p, &fi);
        if (r == FR_NO_FILE || r == FR_NO_PATH) return strcmp(p, path) ? 1 : 0;
        if (r != FR_OK) return -(int)r;
        BYTE attr = fi.fattrib;
        if (attr & AM_DIR) {
            DIR d;
            if ((r = f_opendir(&d, p)) != FR_OK) return -(int)r;
            r = f_readdir(&d, &fi);
            f_closedir(&d);
            if (r != FR_OK) return -(int)r;
            if (fi.fname[0]) {                               // go down to the first child
                size_t L = strlen(p);
                if (L + 1 + strlen(fi.fname) >= sizeof p) return -(int)FR_INVALID_NAME;
                p[L] = '/';
                strcpy(p + L + 1, fi.fname);
                continue;
            }
        }
        if (attr & AM_RDO) f_chmod(p, 0, AM_RDO);
        if ((r = f_unlink(p)) != FR_OK) return -(int)r;
        return strcmp(p, path) ? 1 : 0;
    }
}

static void ij_rm(const char *path, int then)
{
    snprintf(ij.rm_path, sizeof ij.rm_path, "%s", path);
    ij.rm_then = then;
    ij.ph = IJ_RM;
}

static void ij_free_pkg(void)
{
    if (ij.in_open) { f_close(&ij.in); ij.in_open = 0; }
    if (ij.s.open) { f_close(&ij.s.f); ij.s.open = 0; }
    if (ij.z) { ZSTD_freeDCtx(ij.z); ij.z = 0; }
    free(ij.ib); free(ij.ob);
    ij.ib = ij.ob = 0;
    free(ij.s.e);
    ij.s.e = 0;
}

static void ij_fail(void) { if (!ij.err[0]) IJ_ERR("install failed"); ij.ok = 0; ij.ph = IJ_END; }

// Feed up to IJ_FEED bytes of p to tar (nothing once the archive ended).
static size_t ij_feed(const uint8_t *p, size_t n)
{
    if (n > IJ_FEED) n = IJ_FEED;
    if (ij.tar_end) return n;                            // padding after the end: dropped
    // sd-stall: one file boundary per unit (a create, or a close), so a 16 KB
    // run of small files (seen: 216 single-sector writes, 0.9 s) is many short
    // units, each with the card lock free in between.
    size_t span = tar_span(&ij.tr);
    if (span && n > span) n = span;
    int r = tar_feed(&ij.tr, p, n);
    if (r < 0) { IJ_ERR("%s", ij.s.msg[0] ? ij.s.msg : "bad tar"); ij_fail(); }
    else if (r > 0) ij.tar_end = 1;
    return n;
}

// One unit of the decompress / unpack stream.
static void ij_stream_unit(void)
{
    if (ij.ob_pos < ij.ob_len) { ij.ob_pos += ij_feed(ij.ob + ij.ob_pos, ij.ob_len - ij.ob_pos); return; }
    if (!ij.zst && ij.ib_pos < ij.ib_len) { ij.ib_pos += ij_feed(ij.ib + ij.ib_pos, ij.ib_len - ij.ib_pos); return; }
    // zstd: more input to decode, or the last call filled the output (it may hold more)
    if (ij.zst && (ij.ib_pos < ij.ib_len || ij.ob_len == IJ_OUT)) {
        ZSTD_inBuffer zi = { ij.ib, ij.ib_len, ij.ib_pos };
        ZSTD_outBuffer zo = { ij.ob, IJ_OUT, 0 };
        size_t before = zi.pos;
        ij.zr = ZSTD_decompressStream(ij.z, &zo, &zi);
        if (ZSTD_isError(ij.zr)) { IJ_ERR("zstd: %s", ZSTD_getErrorName(ij.zr)); ij_fail(); return; }
        // (agent E) Remember that the frame ended. When it ends exactly as the
        // output fills, the "output was full" call that follows (no input)
        // returns the hint for a next frame's header (9), not 0: judging the
        // end by that call called a good package truncated (store
        // engine.megadrive-2, 2026-12-06). New input starts a next frame.
        if (ij.zr == 0) ij.zframe_done = 1;
        else if (zi.pos > before) ij.zframe_done = 0;
        ij.ib_pos = zi.pos;
        ij.ob_len = zo.pos;
        ij.ob_pos = 0;
        if (zo.pos || zi.pos < zi.size) return;
        // nothing came out and all input is used: read more
    }
    if (ij.tar_end && !ij.zst) ij.eof = 1;               // plain tar: done at its end marker
    if (!ij.eof) {
        UINT br = 0;
        if (f_read(&ij.in, ij.ib, IJ_IN, &br) != FR_OK) { IJ_ERR("read error"); ij_fail(); return; }
        ij.ib_len = br;
        ij.ib_pos = 0;
        ij.ob_len = 0;                                   // (the "output was full" hint applied to old input)
        if (!br) ij.eof = 1;
        ij.done += br;
        if (ij.total) st_set_progress((int)(ij.done * 900 / ij.total));
        return;
    }
    // end of the package file
    f_close(&ij.in);
    ij.in_open = 0;
    if (ij.s.open) { f_close(&ij.s.f); ij.s.open = 0; }
    if (ij.zst && !ij.zframe_done) { IJ_ERR("zstd: truncated package"); ij_fail(); return; }
    ij.ph = IJ_VERIFY;
}

// media/<name>.png|jpg|jpeg, one level (libpinsys art_path_ok)
static int bridge_art_ok(const char *p)
{
    if (strncmp(p, "media/", 6) || strchr(p + 6, '/') || !p[6]) return 0;
    return ends_with(p, ".png") || ends_with(p, ".jpg");
}

// Check the unpacked files against the manifest. 0 ok (ij.id/version set).
static int ij_verify(void)
{
    inst_t *s = &ij.s;
    doc_t d;
    game_t g;
    if (doc_load(&d, INST_DIR "/manifest.json")) { IJ_ERR("package has no valid manifest.json"); return -1; }
    last_err[0] = 0;
    if (parse_manifest(&d, &g)) { doc_free(&d); IJ_ERR("%s", last_err[0] ? last_err : "bad manifest"); return -1; }
    int fl = json_obj_get(d.js, d.t, d.n, 0, "files");
    if (fl < 0 || d.t[fl].type != JSON_ARR || d.t[fl].size == 0) { doc_free(&d); IJ_ERR("manifest has no files list"); return -1; }
    int listed = 0, ok = 1;
    for (int k = 0; k < d.t[fl].size && ok; k++) {
        int e = json_arr_get(d.t, d.n, fl, k);
        char path[TAR_PATH_MAX], sha[72];
        int64_t sz;
        if (e < 0 || json_get_str(d.js, d.t, d.n, e, "path", path, sizeof path) ||
            json_get_str(d.js, d.t, d.n, e, "sha256", sha, sizeof sha) ||
            json_get_int(d.js, d.t, d.n, e, "size", &sz)) {
            IJ_ERR("manifest: bad files[%d]", k); ok = 0; break;
        }
        for (char *q = sha; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q - 'A' + 'a');
        ent_t *en = find_ent(s, path);
        if (!en) { IJ_ERR("missing file %.50s", path); ok = 0; break; }
        if ((int64_t)en->size != sz || strcmp(en->sha, sha)) { IJ_ERR("checksum mismatch: %.48s", path); ok = 0; break; }
        listed++;
    }
    if (ok) {
        for (int i = 0; i < s->n; i++) {
            if (!strcmp(s->e[i].path, "manifest.json")) continue;
            int found = 0;
            for (int k = 0; k < d.t[fl].size && !found; k++) {
                int e = json_arr_get(d.t, d.n, fl, k);
                int pv = json_obj_get(d.js, d.t, d.n, e, "path");
                if (pv >= 0 && json_streq(d.js, &d.t[pv], s->e[i].path)) found = 1;
            }
            if (!found) { IJ_ERR("unlisted file %.48s", s->e[i].path); ok = 0; break; }
        }
    }
    if (ok && !g.format[0] && !find_ent(s, g.entry)) { IJ_ERR("entry %s missing", g.entry); ok = 0; }
    for (int i = 0; ok && g.type == GT_BRIDGE && i < s->n; i++) {     // a bridge: its script, art under media/, a licence text
        const char *f = s->e[i].path;
        if (!strcmp(f, "manifest.json") || !strcmp(f, g.entry) || !strcmp(f, "LICENSE") || !strcmp(f, "LICENSE.txt") || bridge_art_ok(f)) continue;
        IJ_ERR("%.40s is not allowed in a bridge", f); ok = 0;
    }
    for (int k = 0; ok && k < g.n_content; k++)          // engine-run game: its content must be in the package
        if (!find_ent(s, g.content[k])) { IJ_ERR("content %.48s missing", g.content[k]); ok = 0; }
    doc_free(&d);
    if (!ok) return -1;
    snprintf(ij.id, sizeof ij.id, "%s", g.info.id);
    ij.version = g.info.version;
    ij.listed = listed;
    // ---- an installed copy must not be newer ----
    snprintf(ij.cur, sizeof ij.cur, PIN_GAMES "/%s", ij.id);
    snprintf(ij.nw, sizeof ij.nw, PIN_GAMES "/%s.new", ij.id);
    snprintf(ij.old, sizeof ij.old, PIN_GAMES "/%s.old", ij.id);
    char mk[180];
    snprintf(mk, sizeof mk, "%s/manifest.json", ij.cur);
    doc_t od;
    if (doc_load(&od, mk) == 0) {
        int64_t ov = 0;
        json_get_int(od.js, od.t, od.n, 0, "version", &ov);
        doc_free(&od);
        if (ov > ij.version) { IJ_ERR("installed version %lld is newer", (long long)ov); return -1; }
    }
    return 0;
}

// Stage as <id>.new, mark verified, swap (a few directory updates).
static int ij_swap(void)
{
    char mk[180];
    if (f_rename(INST_DIR, ij.nw) != FR_OK) { IJ_ERR("rename to .new failed"); return -1; }
    snprintf(mk, sizeof mk, "%s/.verified", ij.nw);
    if (st_write_atomic(mk, "1\n", 2) != FR_OK) { IJ_ERR("marker write failed"); return -1; }
    if (st_exists(ij.cur) && f_rename(ij.cur, ij.old) != FR_OK) { IJ_ERR("rename old failed"); return -1; }
    if (f_rename(ij.nw, ij.cur) != FR_OK) { f_rename(ij.old, ij.cur); IJ_ERR("swap failed"); return -1; }
    snprintf(mk, sizeof mk, "%s/.verified", ij.cur);
    f_unlink(mk);
    return 0;
}

static void ij_unit(void)
{
    switch (ij.ph) {
    case IJ_LIST: {
        st_set_busy_text("Installing games...");
        ij.list = malloc(32 * 128);
        if (!ij.list) { ij.fails = -1; return; }
        DIR dd;
        FILINFO fi;
        if (f_opendir(&dd, PIN_INBOX) == FR_OK) {
            while (ij.n < 32 && f_readdir(&dd, &fi) == FR_OK && fi.fname[0])
                if (!(fi.fattrib & AM_DIR) && is_pkg(fi.fname) && strlen(fi.fname) < 100) {
                    snprintf(ij.list[ij.n++], 128, PIN_INBOX "/%s", fi.fname);
                    ij.total += fi.fsize;
                }
            f_closedir(&dd);
        }
        ij.i = 0;
        ij.ph = ij.n ? IJ_BEGIN : IJ_NEXT;
        return;
    }
    case IJ_BEGIN: {
        const char *pkg = ij.list[ij.i];
        st_log("games: installing %s", pkg + sizeof(PIN_INBOX));
        memset(&ij.s, 0, sizeof ij.s);
        ij.err[0] = 0;
        ij.in_open = ij.eof = ij.tar_end = ij.ok = 0;
        ij.ib_len = ij.ib_pos = ij.ob_len = ij.ob_pos = 0;
        ij.zr = 1;
        ij.zframe_done = 0;
        ij.zst = ends_with(pkg, ".zst");
        ij.s.e = calloc(MAX_ENTRIES, sizeof(ent_t));
        ij.ib = malloc(IJ_IN);
        ij.ob = malloc(IJ_OUT);
        if (!ij.s.e || !ij.ib || !ij.ob) { IJ_ERR("out of memory"); ij_fail(); return; }
        ij_rm(INST_DIR, IJ_OPEN);                        // leftovers of an interrupted install
        return;
    }
    case IJ_RM: {
        int r = rm_one(ij.rm_path);
        if (r <= 0) ij.ph = ij.rm_then;                  // (an error: the next step reports what matters)
        return;
    }
    case IJ_OPEN: {
        const char *pkg = ij.list[ij.i];
        if (st_mkdir_p(INST_DIR) != FR_OK) { IJ_ERR("setup failed"); ij_fail(); return; }
        if (f_open(&ij.in, pkg, FA_READ) != FR_OK) { IJ_ERR("can't open package"); ij_fail(); return; }
        ij.in_open = 1;
        if (ij.zst) {
            ij.z = ZSTD_createDCtx();
            if (!ij.z) { IJ_ERR("zstd: no memory"); ij_fail(); return; }
            ZSTD_DCtx_setParameter(ij.z, ZSTD_d_windowLogMax, 28);
        }
        memset(&ij.tr, 0, sizeof ij.tr);
        ij.tr.on_entry = on_entry; ij.tr.on_data = on_data; ij.tr.on_end = on_end; ij.tr.u = &ij.s;
        tar_init(&ij.tr);
        ij.ph = IJ_STREAM;
        return;
    }
    case IJ_STREAM:
        ij_stream_unit();
        return;
    case IJ_VERIFY:
        if (ij_verify()) { ij_fail(); return; }
        st_set_progress(920);
        ij_rm(ij.nw, IJ_PREOLD);
        return;
    case IJ_PREOLD:
        ij_rm(ij.old, IJ_SWAP);
        return;
    case IJ_SWAP:
        if (ij_swap()) { ij_fail(); return; }
        ij_rm(ij.old, IJ_SAVES);                         // the previous version, a file per unit
        return;
    case IJ_SAVES: {
        char sv[180];
        snprintf(sv, sizeof sv, PIN_SAVES "/%s", ij.id);
        st_mkdir_p(sv);
        st_log("games: installed %s v%d (%d files)", ij.id, ij.version, ij.listed);
        if (ij.n_done < 32) snprintf(ij.ok_ids[ij.n_done++], sizeof ij.ok_ids[0], "%s", ij.id);
        ij.ok = 1;
        ij.ph = IJ_END;
        return;
    }
    case IJ_END:
        ij_free_pkg();
        ij_rm(INST_DIR, IJ_NEXT);
        return;
    case IJ_NEXT:
        if (ij.i < ij.n) {
            const char *pkg = ij.list[ij.i];
            if (ij.ok) f_unlink(pkg);
            else {
                ij.fails++;
                st_log("games: install failed: %s", ij.err);
                if (!ij.firsterr[0]) snprintf(ij.firsterr, sizeof ij.firsterr, "%s", ij.err);
                char bad[140];
                snprintf(bad, sizeof bad, "%s.failed", pkg);
                f_unlink(bad);
                f_rename(pkg, bad);
                // (agent E) the reason, kept beside it (the log doesn't survive reboots)
                char why[150];
                snprintf(why, sizeof why, "%s.txt", bad);
                char msg[120];
                int ml = snprintf(msg, sizeof msg, "%s\n", ij.err[0] ? ij.err : "install failed (no reason recorded)");
                st_write_atomic(why, msg, (size_t)(ml < (int)sizeof msg ? ml : (int)sizeof msg - 1));
            }
            ij.i++;
        }
        if (ij.i < ij.n) { ij.ph = IJ_BEGIN; return; }
        ij.ph = -1;                                      // finished
        return;
    }
}

// The inbox install job, a slice at a time (storage.c's job runner). Runs
// units of work until st_us() reaches deadline_us (at least one). 1 = more
// to do; otherwise FR_OK, or an error with the first failure in last_err.
int games_install_step(uint64_t deadline_us)
{
    do {
        uint64_t t0 = st_us();
        int ph = ij.ph == IJ_RM ? 100 + ij.rm_then : ij.ph;   // (100+: removing files before that phase)
        ij_unit();
        uint32_t us = (uint32_t)(st_us() - t0);
        ij.units++;
        if (us > ij.slow_us) { ij.slow_us = us; ij.slow_ph = ph; }
        if (ij.fails < 0) { ij.fails = 0; free(ij.list); memset(&ij, 0, sizeof ij); return FR_NOT_ENOUGH_CORE; }
        if (ij.ph < 0) {
            int fails = ij.fails;
            st_log("games: install: %u units, slowest %u us (phase %d)", ij.units, ij.slow_us, ij.slow_ph);
            pub_prepare();
            snprintf(last_err, sizeof last_err, "%s", ij.firsterr);
            free(ij.list);
            memset(&ij, 0, sizeof ij);                   // (ph = IJ_LIST for the next job)
            return fails ? FR_INT_ERR : FR_OK;
        }
    } while (st_us() < deadline_us && !st_install_yield());
    return 1;
}


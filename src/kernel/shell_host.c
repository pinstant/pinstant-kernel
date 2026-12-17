// shell_host.c - the shell service interface (src/ui/pin_shell.h) for the
// dashboard while it still runs inside the kernel (USE_UI2). A thin adapter
// over storage.h / games.h (agent A) and src/net (agent B); the store and
// download parts report "offline" until libpinsys (or an in-kernel
// integration) provides them. Accounts are read-only: the stores and
// sign-ins libpinsys keeps in stores.json (system drive, else card; agent E).
//
// storage/games/net are weak references: a build without them (or with
// storage) shows "no card" instead of failing to link.
//
// Built only for USE_UI2 without UI_STUB_DATA (the mock shell in
// src/ui/ui_mock_shell.c replaces it then).
//
// GPL-2.0-or-later (this project).

#ifndef USE_UI2
#define USE_UI2 0
#endif
#ifndef UI_STUB_DATA
#define UI_STUB_DATA 0
#endif

#if USE_UI2 && !UI_STUB_DATA

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "../ui/pin_shell.h"
#include "../lib/json.h"
#include "../net/remote.h"
#include "storage.h"
#include "sdmigrate.h"
#include "games.h"
#include "sysupdate.h"
#include "../net/net.h"
#include "kernel.h"
#include "kbd.h"
#if USE_AUDIO
#include "audio.h"
#endif

#define WREF __attribute__((weak))
WREF int sdmigrate_plan(uint32_t options, struct pin_storage_migration *out);
WREF int sdmigrate_start(uint64_t token, uint32_t flags);
WREF int sdmigrate_status(struct pin_storage_migration *out);
int pin_shell_migration_plan(uint32_t options, struct pin_storage_migration *out)
{ return sdmigrate_plan ? sdmigrate_plan(options, out) : -2; }
int pin_shell_migration_start(uint64_t token, uint32_t flags)
{ return sdmigrate_start ? sdmigrate_start(token, flags) : -2; }
int pin_shell_migration_status(struct pin_storage_migration *out)
{ return sdmigrate_status ? sdmigrate_status(out) : -2; }
WREF void storage_init(void);
WREF void storage_poll(void);
WREF void storage_info(storage_info_t *out);
WREF uint32_t storage_generation(void);
WREF int storage_format_async(void);
WREF int storage_adopt_async(void);
WREF int storage_progress(void);
WREF void storage_set_busy_hook(void (*hook)(void));
WREF int games_count(void);
WREF int games_get(int i, game_info_t *out);
WREF game_image_t games_get_icon(int i);
WREF game_image_t games_get_banner(int i);
WREF game_image_t games_get_media(int i, game_art_t which);
WREF uint32_t games_generation(void);
WREF int games_launch(const char *id);
WREF const char *games_last_error(void);
WREF int games_inbox_count(void);
WREF int games_install_inbox_async(void);
WREF void net_status(struct net_status *st);
WREF char *net_ip_str(uint32_t ip, char *buf);
WREF void *st_read_file(const char *path, size_t max, size_t *n);
WREF int sysdrive_mounted(void);

static int inited;
static char last_id[65], launch_err[96];
static int last_status, have_last;

// The kernel's main loop already runs storage_kernel_frame() (storage_poll)
// and net_kernel_frame() every frame, so there is nothing to do here.
void pin_shell_poll(void) { (void)inited; }

int64_t st_wall_time(void) __attribute__((weak));
int64_t pin_shell_time(void) { return st_wall_time ? st_wall_time() : 0; }
// Long card jobs call this; keep the watchdog fed and the UI drawing at
// ~20 fps (it also replaces storage_dev.c's CPU-dashboard busy frame).
static void (*ui_busy)(void);
static uint64_t busy_last;
static void busy_hook(void)
{
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
    uint64_t now = read_cntpct();
    if (now - busy_last < read_cntfrq() / 20) return;
    busy_last = now;
    unsigned int k;
    kbd_poll(&k);
    if (ui_busy) ui_busy();
}
void pin_shell_set_busy_hook(void (*hook)(void))
{
    ui_busy = hook;
    if (storage_set_busy_hook) storage_set_busy_hook(busy_hook);
}

// ---- card
int pin_shell_card_system(void) { return storage_system_card() == 1; }
uint32_t pin_shell_card_generation(void) { return storage_generation ? storage_generation() : 0; }
void pin_shell_card_info(struct pin_shell_card_info *o)
{
    memset(o, 0, sizeof *o);
    if (!storage_info) return;
    storage_info_t si;
    storage_info(&si);
    o->state = (int)si.state;              // same numbering (storage.h v1)
    o->fs = (int)si.fs;
    o->size_bytes = si.size_bytes;
    o->free_bytes = si.free_bytes;
    memcpy(o->label, si.label, sizeof o->label);
    memcpy(o->volume_id, si.volume_id, sizeof o->volume_id);
    o->format = si.format;
    o->read_only = si.read_only;
    memcpy(o->error, si.error, sizeof o->error);
    memcpy(o->busy_text, si.busy_text, sizeof o->busy_text);
    o->inbox_count = games_inbox_count && si.state == CARD_READY ? games_inbox_count() : 0;
}
int pin_shell_card_format(void) { return storage_format_async ? storage_format_async() : -1; }
int pin_shell_card_adopt(void) { return storage_adopt_async ? storage_adopt_async() : -1; }
int pin_shell_install_inbox(void) { return games_install_inbox_async ? games_install_inbox_async() : -1; }
int pin_shell_job_progress(void) { return storage_progress ? storage_progress() : -1; }

// ---- apps
uint32_t pin_shell_apps_generation(void) { return games_generation ? games_generation() : 0; }
int pin_shell_app_count(void) { return games_count ? games_count() : 0; }
int pin_shell_app_get(int i, struct pin_app_info *o)
{
    if (!games_get) return -1;
    game_info_t g;
    if (games_get(i, &g)) return -1;
    memset(o, 0, sizeof *o);
    snprintf(o->id, sizeof o->id, "%s", g.id);
    snprintf(o->title, sizeof o->title, "%s", g.title);
    snprintf(o->type, sizeof o->type, "game");
    o->version = g.version;
    snprintf(o->version_name, sizeof o->version_name, "%s", g.version_name);
    snprintf(o->creator_id, sizeof o->creator_id, "%s", g.creator_id);
    snprintf(o->creator_name, sizeof o->creator_name, "%s", g.creator_name);
    snprintf(o->category, sizeof o->category, "%s", g.category);
    snprintf(o->age_system, sizeof o->age_system, "%s", g.age_system);
    o->age_value = g.age_value;
    snprintf(o->description, sizeof o->description, "%s", g.description);
    o->n_links = g.n_links < PIN_SHELL_MAX_LINKS ? g.n_links : PIN_SHELL_MAX_LINKS;
    for (int k = 0; k < o->n_links; k++) {
        snprintf(o->links[k].type, sizeof o->links[k].type, "%s", g.links[k].type);
        snprintf(o->links[k].url, sizeof o->links[k].url, "%s", g.links[k].url);
    }
    o->size_bytes = g.size_bytes;
    o->last_played = g.last_played;
    o->sdk_api = g.sdk_api;
    o->playable = g.playable;
    return 0;
}
static struct pin_image img(game_image_t g) { struct pin_image r = { g.pixels, g.w, g.h }; return r; }
// PLATFORM_PLAN 4a art from the package's media/ (enum pin_art has the
// same numbering as game_art_t).
uint64_t pin_shell_app_art_revision(int i, int kind)
{
    struct pin_app_info a;
    if (pin_shell_app_get(i,&a)) return 0;
    return ((uint64_t)(uint32_t)a.version << 32) | (uint32_t)(kind + 1);
}
struct pin_image pin_shell_app_art(int i, int kind)
{
    struct pin_image r = { 0, 0, 0 };
    if (kind < 0 || kind >= PIN_ART_KINDS) return r;
    if (games_get_media) return img(games_get_media(i, (game_art_t)kind));
    if (kind == PIN_ART_ICON && games_get_icon) return img(games_get_icon(i));
    if (kind == PIN_ART_CARD && games_get_banner) return img(games_get_banner(i));
    return r;
}
int pin_shell_launch(const char *id)
{
    if (!games_launch) { snprintf(launch_err, sizeof launch_err, "This build has no game loader yet"); return -1; }
    int r = games_launch(id);
    if (r < 0) snprintf(launch_err, sizeof launch_err, "%s", games_last_error ? games_last_error() : "Launch failed");
    else { snprintf(last_id, sizeof last_id, "%s", id); last_status = r; have_last = 1; }
    return r;
}
const char *pin_shell_launch_error(void) { return launch_err; }
int pin_shell_last_run(char *id, int n, int *st)
{
    if (!have_last) return -1;
    snprintf(id, (size_t)n, "%s", last_id);
    if (st) *st = last_status;
    return 0;
}

// ---- suspend (6c): not implemented by the kernel yet
void pin_shell_suspended(struct pin_suspended *o) { memset(o, 0, sizeof *o); }
int pin_shell_resume(void) { return -1; }
int pin_shell_quit_suspended(void) { return -1; }

// ---- network
void pin_shell_net(struct pin_shell_net_info *o)
{
    memset(o, 0, sizeof *o);
    if (!net_status) return;
    struct net_status st;
    memset(&st, 0, sizeof st);
    net_status(&st);
    if (!st.inited) o->state = PIN_NET_NONE;
    else if (!st.link) o->state = PIN_NET_NO_LINK;
    else if (!st.has_ip) o->state = PIN_NET_CONNECTING;
    else {
        o->state = PIN_NET_ONLINE;
        if (net_ip_str) net_ip_str(st.ip, o->ip);
    }
    o->speed_mbps = st.link ? st.speed_mbps : 0;
}

// ---- accounts (agent E): read-only view of libpinsys' stores.json -
// "1:/system/stores.json" on the system drive, else the card's
// /pinstant/system/stores.json (each also as the <file>.pin-tmp an
// interrupted atomic write leaves). Format: PinstantSDK pinsys_stores.c.
#define KST_MAX 16
static struct kst { char name[64], url[128], user[64]; int enabled, signed_in; } kst[KST_MAX];
static int n_kst;
static uint64_t kst_t;
static uint32_t kst_gen = 1;

static char *kst_read(const char *path, size_t *n)
{
    char *js = st_read_file(path, 256 * 1024, n);
    if (!js) {
        char tmp[96];
        snprintf(tmp, sizeof tmp, "%s.pin-tmp", path);
        js = st_read_file(tmp, 256 * 1024, n);
    }
    return js;
}

static void kst_load(void)
{
    uint64_t now = read_cntpct(), f = read_cntfrq();
    if (kst_t && now - kst_t < 2 * f) return;
    kst_t = now ? now : 1;
    if (!st_read_file) return;
    size_t n = 0;
    char *js = 0;
    if (sysdrive_mounted && sysdrive_mounted()) js = kst_read("1:/system/stores.json", &n);
    if (!js) js = kst_read("/pinstant/system/stores.json", &n);
    struct kst k[KST_MAX];
    int nk = 0;
    if (js) {
        int max = (int)(n / 2) + 64;
        json_tok_t *t = malloc(sizeof *t * (size_t)max);
        int nt = t ? json_parse(js, n, t, max) : -1;
        if (nt > 0 && t[0].type == JSON_ARR)
            for (int i = 0; i < t[0].size && nk < KST_MAX; i++) {
                int o = json_arr_get(t, nt, 0, i);
                if (o < 0 || t[o].type != JSON_OBJ) continue;
                struct kst *s = &k[nk];
                memset(s, 0, sizeof *s);
                json_get_str(js, t, nt, o, "name", s->name, sizeof s->name);
                json_get_str(js, t, nt, o, "url", s->url, sizeof s->url);
                if (strncmp(s->url, "http://", 7) && strncmp(s->url, "https://", 8)) continue;
                int en = json_obj_get(js, t, nt, o, "enabled"), b = 1;
                s->enabled = en < 0 || json_bool(js, &t[en], &b) ? 1 : b;
                int a = json_obj_get(js, t, nt, o, "account");
                char tok[160] = "";
                if (a >= 0 && t[a].type == JSON_OBJ && json_get_str(js, t, nt, a, "token", tok, sizeof tok) == 0 && tok[0]) {
                    s->signed_in = 1;
                    if (json_get_str(js, t, nt, a, "display", s->user, sizeof s->user) || !s->user[0])
                        json_get_str(js, t, nt, a, "username", s->user, sizeof s->user);
                }
                nk++;
            }
        free(t);
        free(js);
    }
    if (nk != n_kst || memcmp(k, kst, sizeof k[0] * (size_t)nk)) {
        memcpy(kst, k, sizeof k[0] * (size_t)nk);
        n_kst = nk;
        kst_gen++;
    }
}

void pin_shell_store_account(int s, struct pin_account *o)
{
    memset(o, 0, sizeof *o);
    kst_load();
    if (s >= 0 && s < n_kst && kst[s].signed_in) {
        o->state = PIN_ACCT_SIGNED_IN;
        snprintf(o->user_name, sizeof o->user_name, "%s", kst[s].user);
    }
}

// ---- account / store / library / downloads: offline until libpinsys
void pin_shell_account(struct pin_account *o) { pin_shell_store_account(0, o); }
int pin_shell_sign_in(void) { return -1; }
void pin_shell_sign_in_cancel(void) {}
int pin_shell_sign_out(void) { return -1; }
int pin_shell_store_state(void) { return PIN_STORE_OFFLINE; }
struct pin_image pin_shell_store_art(const char *id, int kind) { struct pin_image r = { 0, 0, 0 }; (void)id; (void)kind; return r; }
const char *pin_shell_store_error(void) { return ""; }
uint32_t pin_shell_store_generation(void) { kst_load(); return kst_gen; }
void pin_shell_store_browse(const char *q, const char *c, const char *cr) { (void)q; (void)c; (void)cr; }
int pin_shell_store_result_count(void) { return 0; }
int pin_shell_store_result(int i, struct pin_store_game *o) { (void)i; (void)o; return -1; }
int pin_shell_store_category_count(void) { return 0; }
const char *pin_shell_store_category(int i) { (void)i; return ""; }
int pin_shell_store_creator_name(const char *id, char *n, int sz) { (void)id; if (sz > 0) n[0] = 0; return -1; }
int pin_shell_store_detail(const char *id, struct pin_store_detail *o) { (void)id; (void)o; return -1; }
int pin_shell_library_state(void) { return 0; }
int pin_shell_library_count(void) { return 0; }
int pin_shell_library_get(int i, struct pin_store_game *o) { (void)i; (void)o; return -1; }
int pin_shell_library_owns(const char *id) { (void)id; return 0; }
int pin_shell_store_get(const char *id) { (void)id; return -1; }
int pin_shell_store_update(const char *id) { (void)id; return -1; }
// Built-in recovery dashboard has no libpinsys store installer.
int pin_shell_store_adopt_update(int s,const char *store_id,const char *id,int from,int to)
{ (void)s; (void)store_id; (void)id; (void)from; (void)to; return -1; }
void pin_shell_download_status(const char *id, struct pin_dl_status *o) { (void)id; memset(o, 0, sizeof *o); }

// Engines (6d): the loader has no engines yet, so there are no formats and
// every installed app is native (format "").
int pin_shell_format_count(void) { return 0; }
int pin_shell_format_get(int i, struct pin_format_info *o) { (void)i; (void)o; return -1; }
int pin_shell_game_set_engine(const char *id, const char *e) { (void)id; (void)e; return -1; }
int pin_shell_format_set_default(const char *f, const char *e) { (void)f; (void)e; return -1; }
int pin_shell_store_engine_for(const char *f, char *id, int n) { (void)f; if (id && n > 0) id[0] = 0; return -1; }
// Systems and tags (6e, pin_shell.h 0.5): no engines yet, so no systems;
// every installed game is native.
int pin_shell_system_count(void) { return 0; }
int pin_shell_system_get(int i, struct pin_system_info *o) { (void)i; (void)o; return -1; }
struct pin_image pin_shell_provider_art(const char *format, const char *engine, int kind)
{
    (void)format; (void)engine; (void)kind;
    return (struct pin_image){ 0, 0, 0 };
}
struct pin_image pin_shell_system_art(int i, int kind) { struct pin_image g = { 0, 0, 0 }; (void)i; (void)kind; return g; }
int pin_shell_app_tags(int i, char (*t)[33], int max)
{
    if (i < 0 || i >= pin_shell_app_count()) return 0;
    if (max > 0) strcpy(t[0], "native");
    return 1;
}
int pin_shell_app_has_tag(int i, const char *tag) { return i >= 0 && i < pin_shell_app_count() && !strcmp(tag, "native"); }
int pin_shell_tag_count(void) { return pin_shell_app_count() > 0; }
int pin_shell_tag_get(int i, char *tag, int n) { if (i != 0 || !pin_shell_tag_count()) return -1; snprintf(tag, (size_t)n, "native"); return 0; }
int pin_shell_apps_filter(const char *sf, const char *tag, int *idx, int max)
{
    if ((sf && sf[0]) || (tag && tag[0] && strcmp(tag, "native"))) return 0;
    int n = pin_shell_app_count();
    for (int i = 0; i < n && i < max; i++) idx[i] = i;
    return n;
}

// Stores (7a, pin_shell.h 0.6): the kernel host has no marketplace client:
// the list from stores.json (else one default store), offline; adding
// stores is refused.
int pin_shell_store_count(void) { kst_load(); return n_kst ? n_kst : 1; }
int pin_shell_store_info(int i, struct pin_store_info *o)
{
    kst_load();
    if (i < 0 || i >= (n_kst ? n_kst : 1)) return -1;
    memset(o, 0, sizeof *o);
    if (n_kst) {
        snprintf(o->name, sizeof o->name, "%s", kst[i].name[0] ? kst[i].name : "Pinstant Store");
        snprintf(o->url, sizeof o->url, "%s", kst[i].url);
        o->enabled = kst[i].enabled;
        o->signed_in = kst[i].signed_in;
        snprintf(o->user_name, sizeof o->user_name, "%s", kst[i].user);
    } else {
        strcpy(o->name, "pinstant");
        strcpy(o->url, SYSUPDATE_DEFAULT_STORE);
        o->enabled = 1;
    }
    o->is_default = i == 0;
    o->state = pin_shell_store_state();
    return 0;
}
int pin_shell_store_identity(const char *url, struct pin_store_identity *o) { (void)url; memset(o, 0, sizeof *o); return -1; }
int pin_shell_store_add(const char *url, const char *name) { (void)url; (void)name; return -1; }
int pin_shell_store_remove(int i) { (void)i; return -1; }
int pin_shell_store_set_enabled(int i, int on) { (void)i; (void)on; return -1; }
int pin_shell_store_rename(int i, const char *name) { (void)i; (void)name; return -1; }
void pin_shell_store_browse_in(int s, const char *q, const char *c, const char *cr) { (void)s; pin_shell_store_browse(q, c, cr); }
int pin_shell_store_result_store(int i) { (void)i; return 0; }
int pin_shell_library_store(int i) { (void)i; return 0; }
int pin_shell_store_detail_at(int s, const char *id, struct pin_store_detail *o) { (void)s; return pin_shell_store_detail(id, o); }
struct pin_image pin_shell_store_art_at(int s, const char *id, int kind) { (void)s; return pin_shell_store_art(id, kind); }
int pin_shell_store_get_from(int s, const char *id) { (void)s; return pin_shell_store_get(id); }
int pin_shell_store_sign_in(int s) { (void)s; return pin_shell_sign_in(); }
int pin_shell_store_sign_out(int s) { (void)s; return pin_shell_sign_out(); }
int pin_shell_app_origin(int i) { (void)i; return 0; }
int pin_shell_app_set_origin(int i, int s) { (void)i; (void)s; return -1; }

// Dashboard versions (3a, 0.7 proposed): not in the kernel host yet -
// the built-in dashboard only.
uint32_t pin_shell_versions_generation(void) { return 1; }
int pin_shell_versions_state(void) { return PIN_STORE_OFFLINE; }
int pin_shell_version_count(void) { return 0; }
int pin_shell_version_get(int i, struct pin_shell_version *o) { (void)i; (void)o; return -1; }
int pin_shell_version_follow_latest(void) { return 1; }
int pin_shell_version_set_follow_latest(int on) { return on ? 0 : -1; }
int pin_shell_version_pin(const char *v) { (void)v; return -1; }
int pin_shell_version_progress(void) { return -1; }
void pin_shell_restart_shell(void) { }
void pin_shell_remote(struct pin_remote_info *o) { remote_shell_info(o); }
int pin_shell_devmode_forced(void) { return remote_devmode_forced(); }
int pin_shell_remote_set_enabled(int on) { return remote_set_enabled(on) == 0 ? 0 : -1; }
int pin_shell_remote_pc(int i, struct pin_remote_pc *o) { return remote_shell_pc(i, o); }
int pin_shell_remote_revoke(const char *id) { return remote_revoke(id); }

// UI sounds (F): the kernel mixer's set (audio.c audio_ui_sound, uisnd.c).
static int ui_snd_level = 100;
void pin_shell_ui_sound_level(int p) { ui_snd_level = p < 0 ? 0 : p > 100 ? 100 : p; }
#if USE_AUDIO
void pin_shell_ui_sound(int id) { if (ui_snd_level > 0) audio_ui_sound(id, AUDIO_VOL_MAX * ui_snd_level / 100); }
#else
void pin_shell_ui_sound(int id) { (void)id; }
#endif

#endif

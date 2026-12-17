// games.h - installed games on the SD card, for the UI (API v1, stable;
// append-only).
//
// Owner: storage + loader (agent A). The registry is rebuilt when a pinstant
// card is mounted (CARD_READY) and emptied when it goes away; watch
// games_generation() to know when to refresh. Indices are only valid for one
// generation.
//
// GPL-2.0-or-later (this project).
#ifndef GAMES_H
#define GAMES_H

#include <stdint.h>
#include <stddef.h>

#define GAMES_API_VERSION 1
#define GAMES_MAX_LINKS   4

typedef struct {
    char type[16];             // "source", "website", ...
    char url[128];
} game_link_t;

typedef struct {
    const uint32_t *pixels;    // ARGB8888 (0xAARRGGBB), w*h, row-major; NULL if
    int w, h;                  //   not loaded / missing / failed to decode
} game_image_t;

typedef struct {
    char id[65];               // reverse-DNS id, e.g. "com.idsoftware.quake"
    char title[64];
    int  version;              // manifest "version" (integer build number)
    char version_name[32];
    char creator_id[48];
    char creator_name[64];
    char category[32];
    char age_system[8];        // "PEGI"
    int  age_value;            // 3/7/12/16/18; 0 = unrated
    char description[512];     // UTF-8, may be truncated
    int  n_links;
    game_link_t links[GAMES_MAX_LINKS];
    uint64_t size_bytes;       // sum of the manifest's file sizes
    int64_t  last_played;      // unix seconds (from /pinstant/state.json), 0 = never
    int  sdk_api;              // manifest "sdk_api"
    int  playable;             // 1 if this console can run it (sdk_api supported, entry present)
    // Art: decoded lazily on the first games_get() that asks for it (see
    // games_get_icon/banner); NULL pixels until then.
    game_image_t icon;         // 512x512 (PLATFORM_PLAN.md 4a)
    game_image_t banner;       // = card, 1280x720 (kept for API v1 users)
    // --- appended (v1.5 art set, 4a); filled once decoded ---
    game_image_t hero;         // 1920x620, no text
    game_image_t logo;         // <= 1280x400, transparent
    game_image_t card;         // 1280x720 (same pixels as banner)
    game_image_t cover;        // 600x900, optional
    // --- appended (agent F, docs/modal-apps.md) ---
    char presentation[8];      // type app: "" / "full", "modal", "micro"
    int  background;           // microapp with a background tick (bgsched.c)
    int  background_mb;        // its background instance's memory, "background_memory_mb" (0 = default 32)
    // --- appended (agent A): manifest "suspend": "" / "image", "state", "none" ---
    char suspend[8];
    // --- appended (agent G): manifest "touchpad": "" / "mouse" (default), "app" = the program reads it ---
    char touchpad[8];
    // --- appended (docs/minidash-tabs.md): a microapp's own mini-dash tab ---
    // manifest "minidash_tab": { "id", "title", "icon", "compact" }; id "" = none.
    // Apps with the same id share one tab. "hide_from_apps": off the Apps tab
    // (only when it has a tab).
    char mtab_id[24];
    char mtab_title[24];
    char mtab_icon[16];
    int  mtab_compact;         // lays itself out in the tab body (pin_micro_tab); required: no tab without it
    int  hide_from_apps;
    int  no_window_glass;      // "window_glass": false: no OS glass under its window (docs/modal-apps.md "Window glass")

    // --- appended (music viz, MUSIC-VIZ-PLAN.md 5): manifest "music_visualiser": true = a screensaver
    // that draws what is playing (the "When music plays" saver setting picks among these) ---
    int  duo;                    // native or engine capability, inherited by a game from its selected engine
    int  music_viz;
} game_info_t;

// Art keys for games_get_media (manifest "media" keys; "banner" = card).
typedef enum { GAME_ART_ICON = 0, GAME_ART_HERO, GAME_ART_LOGO, GAME_ART_CARD, GAME_ART_COVER, GAME_ART_COUNT } game_art_t;

int      games_count(void);
// Copy entry i (0..count-1) into *out. Returns 0, or -1 if i is out of range.
// Does not decode art (fast; call every frame if you like).
int      games_get(int i, game_info_t *out);
// Decode (once, cached until the card changes) and return the icon/banner of
// entry i. May take tens of ms the first time (PNG decode from the card);
// call it when the tile first becomes visible. NULL pixels on failure.
game_image_t games_get_icon(int i);
game_image_t games_get_banner(int i);    // = games_get_media(i, GAME_ART_CARD)
game_image_t games_get_media(int i, game_art_t which);
// A one-shot decoded image owned by the caller (free its pixels). Does not
// retain launch artwork in the registry's lazy display cache.
game_image_t games_load_launch_art(const char *id,game_art_t which);
int games_rescan(void);
uint64_t games_apps_revision(void);
int games_refresh(void);              // reuse a complete, up-to-date registry
void games_path_changed(const char *path);  // card writes outside the installer
// Screensaver entry i (index as games_internal): arm its engine for the next start if it is a
// data-only package ("requires"). 0 plain program; 1 armed, *run_id / *entry = the engine's;
// -1 engine missing.
int games_saver_engine(int i, const char **run_id, const char **entry);
// 6d: engine-run games whose format no installed engine provides (shown by
// Library/Store as "Needs an engine for <format>"; not in games_count()).
int games_needs_engine_count(void);
int games_needs_engine_get(int i, game_info_t *out, char *format, size_t fsz);                  // re-read the card's games (count, or -1 no card)
// Changes whenever the list (or any entry) changes.
uint32_t games_generation(void);

// Launch a game by id. Loads it and runs it; returns when the game exits
// (the dashboard then redraws: the kernel has reset the display/GPU state it
// owns). Returns the game's exit code (>= 0), or < 0 if it could not start:
//   -1 not found / card not ready, -2 bad ELF/manifest, -3 out of memory,
//   -4 needs a newer SDK API, -5 I/O error.
int      games_launch(const char *id);
int      games_launch_check(const char *id);   // the same checks, nothing started (PIN_LAUNCH_F_CHECK)
// Human-readable text for the last games_launch() failure ("" if none).
const char *games_last_error(void);

// Packages waiting in /pinstant/inbox/*.tar.zst (card install path, no
// network needed). install_async installs them all (verify sha256 of every
// file, then swap games/<id>.new -> games/<id>); progress via
// storage_progress(), state CARD_BUSY while it runs.
int      games_inbox_count(void);
int      games_install_inbox_async(void);

#endif

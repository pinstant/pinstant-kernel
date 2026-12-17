/*
 * pin_shell.h - DRAFT 0.7 - the shell service interface (PLATFORM_PLAN.md
 * section 6b/6c): everything a dashboard ("shell" app) needs beyond the
 * normal game surface (pgl drawing, input events, time).
 *
 * Canonical copy: PinstantSDK/include/pinstant/pin_shell.h (proposed by the
 * dashboard agent D; owner of the SDK: E). Copy in the console project:
 * src/ui/pin_shell.h - keep them identical.
 *
 * Who implements it:
 *   - today: src/kernel/shell_host.c in the console kernel (the dashboard
 *     runs inside the kernel for now), on top of storage.h/games.h, and
 *     src/ui/ui_mock_shell.c (mock data for UI work, -DUI_STUB_DATA=1);
 *   - later: libpin (card/apps/launch/suspend over the privileged ABI calls
 *     that need the storage.all / apps.manage / system permissions) and
 *     libpinsys (net, account, store, library, downloads, save sync).
 *
 * Rules: called from the shell's main loop only; nothing blocks (network
 * work reports "loading" until done; poll every frame and watch the
 * *_generation() counters). Strings are UTF-8. Images are ARGB8888
 * (0xAARRGGBB), row-major; pixels == NULL means "not available (yet)".
 * Append-only within PIN_SHELL_API 1. Can be included together with
 * pin_abi.h (0.3: card/net structs renamed pin_shell_*, PIN_CARD_* shared).
 * 0.4: engines (PLATFORM_PLAN 6d): format fields at the end of
 * pin_app_info / pin_store_game, pin_shell_format_*, store_engine_for.
 * 0.5: systems and tags (6e), block proposed by E (libpinshell):
 * pin_shell_system_*, app tags + filter; engines report what they
 * provide; store games carry kind, tags and ABI compatibility.
 * 0.6: several stores (7a), block proposed by E (libpinshell).
 * 0.7 (PROPOSED by D, for E and B to implement or amend): dashboard
 * versions and remote tools (3a).
 * 0.8: send to console (7c: a theme background from a phone) and a public
 * image decoder, block proposed by E (libpinshell, shell_send.c).
 * 0.9 (PROPOSED by E, for D to review): web store commands (7b), shell_web.c.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_SHELL_H
#define PINSTANT_PIN_SHELL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PIN_SHELL_API 1

/* Call once per frame: card detection, running jobs, network, downloads. */
void pin_shell_poll(void);
/* Long non-splittable work (format) calls this every ~30 ms so the shell
 * can draw a progress frame. Must not start another job. NULL = none. */
void pin_shell_set_busy_hook(void (*hook)(void));
/* Wall clock, unix seconds UTC; 0 = not known yet (no RTC: set from the
 * network). The shell shows the top-bar clock only when it is known. */
int64_t pin_shell_time(void);

/* ------------------------------------------------------------- images */
struct pin_image {
    const uint32_t *pixels;            /* ARGB8888, w*h; NULL = not loaded */
    int w, h;
};

/* Game art (PLATFORM_PLAN.md 4a), one set for the dashboard and the store.
 * Sizes as the package ships them: icon 512x512, hero 1920x1080 (16:9, the
 * full-screen background, filled and anchored top right; no text; focus top
 * right; older packages may have a 1920x620 hero), logo up to 1280x400 with alpha (drawn
 * over the hero), card 1280x720, cover 600x900 (optional: the shell falls
 * back to card). Smaller store variants keep the aspect ratio. */
enum pin_art {
    PIN_ART_ICON = 0,
    PIN_ART_HERO,
    PIN_ART_LOGO,
    PIN_ART_CARD,                      /* "banner" in older manifests */
    PIN_ART_COVER,
    PIN_ART_KINDS
};

/* ------------------------------------------------------------- card */
/* Card states: the same values as pin_abi.h (which defines them too). */
#ifndef PIN_CARD_NONE
#define PIN_CARD_NONE       0          /* no card */
#define PIN_CARD_BUSY       1          /* probing / mounting / formatting / installing */
#define PIN_CARD_UNREADABLE 2          /* no FAT32/exFAT volume: offer Format */
#define PIN_CARD_FOREIGN    3          /* FAT/exFAT without /pinstant: offer Use this card / Format */
#define PIN_CARD_READY      4
#define PIN_CARD_NEWER      5          /* set up by a newer system: read-only */
#define PIN_CARD_ERROR      6
#endif
enum pin_card_fs { PIN_FS_NONE = 0, PIN_FS_FAT12, PIN_FS_FAT16, PIN_FS_FAT32, PIN_FS_EXFAT };

struct pin_shell_card_info {
    int      state;                    /* PIN_CARD_* */
    int      fs;                       /* enum pin_card_fs */
    uint64_t size_bytes, free_bytes;
    char     label[24];
    char     volume_id[40];
    int      format;                   /* /pinstant/volume.json "format" */
    int      read_only;
    char     error[64];
    char     busy_text[48];            /* what BUSY is doing, e.g. "Formatting..." */
    int      inbox_count;              /* packages waiting in /pinstant/inbox */
};
uint32_t pin_shell_card_generation(void);  /* bumps on any change */
void     pin_shell_card_info(struct pin_shell_card_info *out);
/* Jobs: 0 = started, <0 = not allowed now. Format needs an explicit
 * two-step confirmation in the UI before it is called. */
int      pin_shell_card_format(void);
int      pin_shell_card_adopt(void);
int      pin_shell_install_inbox(void);
int      pin_shell_job_progress(void);  /* 0..1000, -1 = no job */

/* ------------------------------------------------------------- installed apps */
#define PIN_SHELL_MAX_LINKS 4
struct pin_link { char type[16]; char url[128]; };

struct pin_app_info {
    char     id[65];
    char     title[64];
    char     type[8];                  /* "game" or "shell" */
    int      version;
    char     version_name[32];
    char     creator_id[48];
    char     creator_name[64];
    char     category[32];
    char     age_system[8];            /* "PEGI" */
    int      age_value;                /* 0 = unrated */
    char     description[512];
    int      n_links;
    struct pin_link links[PIN_SHELL_MAX_LINKS];
    uint64_t size_bytes;
    int64_t  last_played;              /* unix seconds, 0 = never */
    int      sdk_api;
    int      playable;                 /* this console can run it */
    /* 0.4, engines (6d). type is also "engine" for installed engines: they
     * are listed so a shell can show them in settings, never as games. */
    char     format[33];               /* "" native; else requires.format ("nes") */
    char     format_name[32];          /* display name of the format ("NES") */
    char     engine_name[64];          /* selected engine that runs it; "" = none installed */
    /* 0.5. An engine's own entry (type "engine") is never a game: shells list
     * it only in their engine settings / the Library's engines section. */
    int      duo;                      /* native game, engine or game using a Duo engine */
    char     engine_id[65];             /* resolved provider of this cart, "" when unavailable */
    int      engine_pinned;             /* cart override active instead of format default */
    char     provides[128];            /* engine: its format ids, comma-separated ("nes,fds") */
};
#ifndef PINSTANT_KERNEL_FALLBACK  /* supplied by libpinshell only */
/* Licence and links: what a package (its manifest.json) or a store entry says
 * about its licence. Everything is optional: an old package fills in what it
 * has (often just `license` and a link or two) and leaves the rest empty.
 *   license    SPDX expression ("MIT", "GPL-2.0-only"), "" = not stated
 *   note       a sentence in plain words (manifest/store license_note)
 *   copyright  one line: who holds the copyright
 *   links      typed web links; label is filled in from the type when the
 *              entry has none ("Source code", "Website", "Licence text", ...)
 *   parts      third-party components inside, each under its own licence
 *              (parts_total may be more than fit in parts[])
 *   text_size  bytes of full licence text there are to read (0 = none)
 * The text itself comes from pin_shell_*_licence_text(): up to cap - 1 bytes
 * into buf (NUL-terminated); returns the length copied, 0 none, -1 not ready. */
#define PIN_SHELL_HAS_LICENCE 1
#define PIN_LICENCE_MAX_LINKS 8
#define PIN_LICENCE_MAX_PARTS 24
struct pin_licence_link { char type[16]; char label[48]; char url[256]; };
struct pin_licence_part { char name[48]; char version[24]; char license[48]; char copyright[96]; char url[160]; };
struct pin_licence {
    char license[64];
    char note[320];
    char copyright[160];
    int  n_links;
    struct pin_licence_link links[PIN_LICENCE_MAX_LINKS];
    int  n_parts, parts_total;
    struct pin_licence_part parts[PIN_LICENCE_MAX_PARTS];
    int  text_size;
};
const char *pin_shell_link_label(const char *type);       /* "source" -> "Source code"; unknown: "Link" */
int  pin_shell_app_licence(int i, struct pin_licence *out);            /* installed app i: 0 ok */
int  pin_shell_app_licence_text(int i, char *buf, int cap);            /* its licenses/ files, one after another */
int  pin_shell_store_licence(int s, const char *id, struct pin_licence *out);   /* 0 ready, 1 loading, -1 error */
int  pin_shell_store_licence_text(int s, const char *id, char *buf, int cap);
#endif

uint32_t pin_shell_apps_generation(void);
int      pin_shell_app_count(void);
int      pin_shell_app_get(int i, struct pin_app_info *out);   /* 0 ok */
/* Art of installed app i from its package's media/ (works offline).
 * Decoded on first call (may take tens of ms), retained within a bounded
 * LRU. Borrow pixels only until the next artwork request or catalog refresh.
 * pixels == NULL: unavailable. */
struct pin_image pin_shell_app_art(int i, int kind);      /* enum pin_art */
/* Stable identity of installed artwork; zero means unavailable. Independently
 * versioned by package file hash where present. Pixel data is borrowed. */
uint64_t pin_shell_app_art_revision(int i, int kind);

/* Launch an installed app. In-kernel shell (today): runs it and returns
 * when it exits (>= 0 exit code). SDK shell: does not return on success -
 * the shell is unloaded and started again afterwards; pin_shell_last_run()
 * then tells what happened. < 0 = could not start (see launch_error).
 * A shell that asked to stay loaded (PIN_LAUNCH_F_STAY) gets 1 back when
 * the game is done (exited, or suspended under it). */
int         pin_shell_launch(const char *id);
int         pin_shell_launch_duo(const char *id, int alternate);
const char *pin_shell_launch_error(void);
/* After a (re)start: the last app run, its exit status. 0 = there was one. */
int         pin_shell_last_run(char *id, int idsz, int *status);

/* ------------------------------------------------------------- suspended game (6c) */
struct pin_suspended {
    int  present;                      /* a game is frozen in memory */
    char id[65];
    char title[64];
};
void pin_shell_suspended(struct pin_suspended *out);
int  pin_shell_resume(void);           /* back into the frozen game; 1 for a staying shell when it is done */
int  pin_shell_quit_suspended(void);   /* ask it to quit (it may save first) */

/* ------------------------------------------------------------- network (libpinsys) */
enum pin_net_state { PIN_NET_NONE = 0, PIN_NET_NO_LINK, PIN_NET_CONNECTING, PIN_NET_ONLINE };
struct pin_shell_net_info {
    int  state;                        /* enum pin_net_state */
    char ip[16];
    int  speed_mbps;
    char server[64];                   /* marketplace host:port */
    int  server_ok;
};
void pin_shell_net(struct pin_shell_net_info *out);

/* ------------------------------------------------------------- account (libpinsys) */
enum pin_acct_state { PIN_ACCT_SIGNED_OUT = 0, PIN_ACCT_STARTING, PIN_ACCT_DEVICE_CODE,
                      PIN_ACCT_SIGNED_IN, PIN_ACCT_ERROR };
struct pin_account {
    int  state;                        /* enum pin_acct_state */
    char user_name[64];
    char user_code[16];                /* DEVICE_CODE: what the user types on the web page */
    char verify_url[96];
    int  expires_s;
    char error[64];
};
void pin_shell_account(struct pin_account *out);
int  pin_shell_sign_in(void);          /* start the device-code flow */
void pin_shell_sign_in_cancel(void);
int  pin_shell_sign_out(void);

/* ------------------------------------------------------------- store (libpinsys) */
enum pin_store_state { PIN_STORE_OFFLINE = 0, PIN_STORE_LOADING, PIN_STORE_READY, PIN_STORE_ERROR };
struct pin_store_game {
    char     id[65];
    char     title[64];
    int      latest_version;
    char     version_name[32];
    char     category[32];
    char     age_system[8];
    int      age_value;
    char     creator_id[48];
    char     creator_name[64];
    int      rating_x10;               /* average stars x10, 0 = none */
    int      rating_count;
    uint64_t size_bytes;
    /* 0.4, engines (6d) */
    char     type[8];                  /* "game" or "engine" */
    char     format[33];               /* game: requires.format, "" native; engine: first format it provides */
    char     format_name[32];
    /* 0.5 (6e) */
    int      format_kind;              /* enum pin_format_kind: SYSTEM = an emulated game */
    char     tags[160];                /* manifest tags, comma-separated */
    int      compatible;               /* 1 runs on this console's ABI, 0 no, -1 unknown */
    int      needs_console_update;     /* made for a newer console ABI: get/update refused */
    int      abi_major, abi_minor;     /* ABI the game was built for */
    /* 1.0 (agent C): developer mode and the publisher's own versions */
    int      pending;                  /* 1: this version awaits approval (only its publisher sees it) */
    int      dev;                      /* 1: a dev-channel build (shown in developer mode only) */
};
#define PIN_STORE_MAX_SHOTS 6
struct pin_store_detail {
    struct pin_store_game s;
    char     description[1024];
    int      n_links;
    struct pin_link links[PIN_SHELL_MAX_LINKS];
    int      n_shots;
    struct pin_image shots[PIN_STORE_MAX_SHOTS];
    char     video_url[128];
};
int         pin_shell_store_state(void);            /* enum pin_store_state */
const char *pin_shell_store_error(void);
uint32_t    pin_shell_store_generation(void);
/* Store art for a game id (enum pin_art); downloads in the background:
 * pixels == NULL until it arrives (or if the game has none). Cheap to call
 * every frame. */
struct pin_image pin_shell_store_art(const char *id, int kind);
void        pin_shell_store_browse(const char *query, const char *category, const char *creator_id);
int         pin_shell_store_result_count(void);     /* -1 while loading */
int         pin_shell_store_result(int i, struct pin_store_game *out);
int         pin_shell_store_category_count(void);
const char *pin_shell_store_category(int i);
int         pin_shell_store_creator_name(const char *creator_id, char *name, int n);
int         pin_shell_store_detail(const char *id, struct pin_store_detail *out); /* 0 ready, 1 loading, -1 error */

/* ------------------------------------------------------------- library + downloads (libpinsys) */
int  pin_shell_library_state(void);    /* 0 signed out, 1 loading, 2 ready */
int  pin_shell_library_count(void);
int  pin_shell_library_get(int i, struct pin_store_game *out);
int  pin_shell_library_owns(const char *id);

enum pin_dl_state { PIN_DL_NONE = 0, PIN_DL_QUEUED, PIN_DL_DOWNLOADING, PIN_DL_INSTALLING,
                    PIN_DL_DONE, PIN_DL_FAILED };
struct pin_dl_status {
    int      state;                    /* enum pin_dl_state */
    int      progress;                 /* 0..1000 */
    uint64_t done_bytes, total_bytes;
    char     error[64];
};
int  pin_shell_store_get(const char *id);     /* add to library (+ install if a card is ready) */
int  pin_shell_store_update(const char *id);
void pin_shell_download_status(const char *id, struct pin_dl_status *out);

/* ------------------------------------------------------------- engines (6d, 0.4) */
/* Formats provided by the installed engines, each with its engines and the
 * default one. A cart with its own choice uses pin_app_info.engine_id.
 * Games whose format is not listed here have engine_name "" and should not
 * be shown as playable. Changes bump pin_shell_apps_generation(). */
#define PIN_SHELL_MAX_ENGINES 8
struct pin_engine_info {
    char id[65];
    char name[64];
    char version_name[32];
};
struct pin_format_info {
    char format[33];
    char name[32];
    int  n_engines;
    struct pin_engine_info engines[PIN_SHELL_MAX_ENGINES];
    int  default_engine;               /* index into engines */
};
int pin_shell_format_count(void);
int pin_shell_format_get(int i, struct pin_format_info *out);           /* 0 ok */
int pin_shell_format_set_default(const char *format, const char *engine_id);
int pin_shell_game_set_engine(const char *id, const char *engine_id); /* "" follows format default */
/* Marketplace: the engine to offer for a format ("Needs an engine for NES"
 * -> Install). 0 = found (id filled), 1 = loading, -1 = none / offline. */
int pin_shell_store_engine_for(const char *format, char *engine_id, int n);

/* ------------------------------------------------------------- systems + tags (6e, 0.5) */
#define PIN_SHELL_HAS_SYSTEMS 1
enum pin_format_kind { PIN_FORMAT_NATIVE = 0, PIN_FORMAT_SYSTEM, PIN_FORMAT_RUNTIME };
struct pin_system_info {
    char format[33];                   /* "nes" */
    char name[48];                     /* "Nintendo Entertainment System" */
    char short_name[32];               /* the format's display name, "NES" */
    char maker[48];
    int  year, generation;             /* 0 = unknown */
    char description[512];
    char engine_name[64];              /* default engine */
    int  n_games;                      /* installed games of this system */
};
/* Systems (formats of kind "system" with an installed engine), by format id.
 * Indices are valid until pin_shell_apps_generation() changes. */
int  pin_shell_system_count(void);
int  pin_shell_system_get(int i, struct pin_system_info *out);           /* 0 ok */
/* kind: PIN_ART_ICON, _HERO, _LOGO or _CARD (from the default engine's package) */
struct pin_image pin_shell_system_art(int i, int kind);
/* Optional system-specific media published by an alternate provider. */
struct pin_image pin_shell_provider_art(const char *format, const char *engine, int kind);
/* Tags of installed app i: manifest tags, then derived "emulated" (system
 * format) / "native" (own ELF). Returns the count (only max written). */
int  pin_shell_app_tags(int i, char (*tags)[33], int max);
int  pin_shell_app_has_tag(int i, const char *tag);
/* Every tag of the installed games (derived ones included), sorted. */
int  pin_shell_tag_count(void);
int  pin_shell_tag_get(int i, char *tag, int n);                         /* 0 ok */
/* Installed games (never engines) of a system (format id) and/or with a tag
 * (NULL/"" = any): fills app indices, returns the count. */
int  pin_shell_apps_filter(const char *system_format, const char *tag, int *idx, int max);

/* ------------------------------------------------------------- stores (7a, 0.6) */
/* The older calls keep working: browse / results / library cover all
 * enabled stores, detail / art / get use the first enabled store that lists
 * the game (else the default), the account calls the default store, update
 * the game's origin store. */
#define PIN_SHELL_HAS_STORES 1
struct pin_store_info {
    char id[40];                       /* store_id, "" until the store has answered */
    char name[64];
    char url[128];
    int  enabled, is_default, signed_in;
    char user_name[64];
    int  state;                        /* enum pin_store_state of this store's browse */
    char error[96];                    /* why it failed ("" if fine) */
    int  n_results;                    /* its part of the merged results */
};
struct pin_store_identity {            /* GET <url>/api/v1/store */
    char store_id[40], name[64], description[256], url[128];
    char operator_name[64], terms_url[160];
    int  api_version;
    int  already_added;                /* that URL or store_id is in the list */
};
/* The list (index 0 = the default store). Indices change on add/remove:
 * pin_shell_store_generation() changes then. */
int  pin_shell_store_count(void);
int  pin_shell_store_info(int s, struct pin_store_info *out);            /* 0 ok */
/* Ask a URL who it is, without adding it (show it to the player first).
 * 0 = out filled, 1 = asking, -1 = failed (pin_shell_store_error()). */
int  pin_shell_store_identity(const char *url, struct pin_store_identity *out);
/* Add (asks its identity first: 1 = call again, 0 = added, -1 = refused:
 * duplicate URL / store_id, not a store, no card). name NULL = its own. */
int  pin_shell_store_add(const char *url, const char *name);
int  pin_shell_store_remove(int s);                    /* not the default; -1 while busy */
int  pin_shell_store_set_enabled(int s, int on);
int  pin_shell_store_rename(int s, const char *name);
/* Browse one store (s >= 0) or all enabled stores (s = -1); the store
 * switcher. pin_shell_store_browse() keeps the last choice. */
void pin_shell_store_browse_in(int s, const char *query, const char *category, const char *creator_id);
/* The store of merged result i / library entry i (badge, detail page). */
int  pin_shell_store_result_store(int i);
#ifndef PINSTANT_KERNEL_FALLBACK  /* supplied by libpinshell only */
/* os7: "New and updated": the default store's newest games, most recently
 * published or updated first (the store's sort=updated), apart from the
 * browse list and its filters. Fetched in the background once online and
 * again after pin_shell_store_newest_refresh(); count -1 while loading. */
#define PIN_SHELL_HAS_NEWEST 1
int  pin_shell_store_newest_count(void);
int  pin_shell_store_newest(int i, struct pin_store_game *out);
void pin_shell_store_newest_refresh(void);

/* os7: the shell's decode worker (shell_work.c). Pure computation on memory
 * the job owns (decoding pictures, baking a background): no kernel calls,
 * no stdio, nothing the frame loop touches meanwhile. submit returns 0 when
 * queued for the worker, 1 when it already ran here (no worker on this
 * console or a full queue); either way poll pin_shell_work_done and keep
 * the job and its memory alive until it is 1. The worker runs only while
 * the shell is in front: launching or resuming a game through libpinshell
 * stops it first; call pin_shell_work_stop yourself before anything else
 * that puts another program in front (a screensaver). */
#define PIN_SHELL_HAS_WORK 1
struct pin_shell_work {
    void (*fn)(void *arg);
    void *arg;
    volatile uint32_t done;
    /* os7.1 (PIN_SHELL_HAS_WORK2): set by submit; the caller leaves them */
    volatile uint32_t cancel;
    int prio;
    struct pin_shell_work *next_;
};
int  pin_shell_work_submit(struct pin_shell_work *w);
int  pin_shell_work_done(const struct pin_shell_work *w);
void pin_shell_work_stop(void);
void pin_shell_work_stats(int *on_worker, int *on_main);
/* os7.1: a pool of workers (2) and priorities. VISIBLE (what is on screen)
 * runs before PREFETCH (what is next) before IDLE; F_IO marks a job that
 * reads files, which it must do with the helpers below (or libpinshell's
 * own): on a kernel with worker requests (WRQ1) it runs on a worker, else
 * on the main context from pin_shell_poll within a few ms a frame (returns
 * 2). cancel: a job not started yet finishes without running (done is set);
 * one already running finishes as usual. pin_shell_work_io: 1 when file
 * jobs run on workers. */
#define PIN_SHELL_HAS_WORK2 1
#define PIN_SHELL_WORK_VISIBLE  0
#define PIN_SHELL_WORK_PREFETCH 1
#define PIN_SHELL_WORK_IDLE     2
#define PIN_SHELL_WORK_F_IO     0x10
int  pin_shell_work_submit2(struct pin_shell_work *w, int prio_flags);
void pin_shell_work_cancel(struct pin_shell_work *w);
int  pin_shell_work_io(void);
/* Files from the main context or from an F_IO job: a whole file, malloc'd
 * and NUL-terminated (free it), or NULL; a file's modification time. */
void *pin_shell_file_read(uint32_t pin_root, const char *path, size_t *len);
int  pin_shell_file_mtime(uint32_t pin_root, const char *path, int64_t *mtime_us);
/* Whole file, not atomic (give it a check of its own): 0 or < 0. */
int  pin_shell_file_write(uint32_t pin_root, const char *path, const void *data, size_t len);
/* From an F_IO job on a worker only: app_suspend_list (first 0) through a
 * worker request. The total count, or PIN_E_NOSYS (not on a worker, or a
 * kernel without PIN_REQ_SUSPEND_LIST: call app_suspend_list on main). */
#define PIN_SHELL_HAS_SUSPEND_LIST_REQ 1
struct pin_suspend_entry;
int  pin_shell_suspend_list(struct pin_suspend_entry *out, int max);
/* A lazy shell: the installed-apps list is read ahead on a worker (WRQ1)
 * and swapped in when complete, so pin_shell_app_count may be 0 (the old
 * list, after the first) for a moment; pin_shell_apps_loading is 1 then. */
void pin_shell_lazy_apps(int on);
int  pin_shell_apps_loading(void);
/* Installed-app and system art (pin_shell_app_art, pin_shell_system_art)
 * is decoded on the worker: no pixels yet while this is > 0 means it is on
 * its way (ask again next frame), not that there is none. */
int  pin_shell_art_pending(void);
int  pin_shell_art_waiting(void); /* last app/system/provider image is still decoding */
#endif

int  pin_shell_library_store(int i);
/* A game of a given store (two stores may list the same id). */
int  pin_shell_store_detail_at(int s, const char *id, struct pin_store_detail *out);   /* 0 / 1 loading / -1 */
struct pin_image pin_shell_store_art_at(int s, const char *id, int kind);
int  pin_shell_store_get_from(int s, const char *id);  /* installs it with s as its origin */
/* Explicit confirmation accepts possible disk resume-state incompatibility,
 * preserves snapshot files/saves, and always blocks RAM-paused apps.
 * Full replacement of a sideload only; exact store identity and
 * installed/target versions. Queues after confirmation, attaches only on success. */
int pin_shell_store_adopt_update(int s,const char *store_id,const char *id,int from,int to);
/* Accounts per store (sign-in, library); signing out keeps games playable. */
void pin_shell_store_account(int s, struct pin_account *out);
int  pin_shell_store_sign_in(int s);                   /* one sign-in at a time; cancel: pin_shell_sign_in_cancel */
int  pin_shell_store_sign_out(int s);
/* Origin of installed app i: its store index; -1 = that store was removed
 * (it stays playable, no updates); -2 = sideloaded ("Sideloaded": no store,
 * no updates, no save sync until linked; also built-in apps and games
 * installed by pre-7a SDK code). */
#define PIN_SHELL_ORIGIN_GONE       (-1)
#define PIN_SHELL_ORIGIN_SIDELOADED (-2)
int  pin_shell_app_origin(int i);
/* Link a (sideloaded) app to store s: updates and save sync then use s. */
int  pin_shell_app_set_origin(int i, int s);

/* ------------------------------------------------------------- system (3a, 0.7 PROPOSED) */
/* Dashboard versions (E): the installed versions of the running shell
 * (system/shells/<id>/<version>/) and the ones the default store offers,
 * and system/shell.json ("latest" or a pinned version). Every version
 * shares system/config/ (only ever add keys there). */
#define PIN_SHELL_HAS_VERSIONS 1
struct pin_shell_version {
    char     version[32];              /* "1.4.2" */
    int      installed, in_store;
    int      running;                  /* the one drawing this */
    int      active;                   /* the one the next start launches */
    int      pinned;
    int64_t  released;                 /* unix seconds, 0 = unknown */
    uint64_t size_bytes;
    char     notes[160];               /* what's new, one line */
    /* 0.7.1: version above is the folder number ("6", unique; what _pin and
     * _remove take); these say what the list shows. number 0 = an older
     * libpinshell that put the manifest's version_name in version. */
    long     number;                   /* manifest "version" = folder name */
    char     name[32];                 /* manifest "version_name" (e.g. a build date; may repeat) */
    char     title[64];                /* manifest "title" */
};
uint32_t pin_shell_versions_generation(void);
int  pin_shell_versions_state(void);   /* enum pin_store_state of the store check */
int  pin_shell_version_count(void);    /* newest first */
int  pin_shell_version_get(int i, struct pin_shell_version *out);       /* 0 ok */
int  pin_shell_version_follow_latest(void);         /* 1 = "Always use the latest" */
int  pin_shell_version_set_follow_latest(int on);   /* on unpins; 0 ok, -1 not supported */
/* Pin one (a rollback or a chosen update): downloaded first if it is only
 * in the store; it starts at the next start. 0 ok, -1 refused. */
int  pin_shell_version_pin(const char *version);
int  pin_shell_version_progress(void); /* -1 idle, 0..1000 downloading + verifying */
/* 0.7.1: delete an installed version's folder (frees the system key). Never
 * the running, active or pinned one. 0 ok, -1 refused. */
int  pin_shell_version_remove(const char *version);
void pin_shell_restart_shell(void);    /* start the active version now */

/* Remote tools (B): the LAN service on TCP 7800 (pinctl). Off by default. */
#define PIN_SHELL_HAS_REMOTE 1
struct pin_remote_info {
    int  enabled, listening, port;
    char pairing_code[8];              /* 6 digits while enabled, else "" */
    int  code_expires_s;
    int  n_paired;
    char ip[16];                       /* where a PC reaches it */
};
struct pin_remote_pc {
    char     id[24], name[64];
    int64_t  paired, last_seen;        /* unix seconds */
};
void pin_shell_remote(struct pin_remote_info *out);
int  pin_shell_remote_set_enabled(int on);          /* 0 ok, -1 not available */
/* Developer mode (agent C) = remote tools on (pin_remote_info.enabled): the
 * PC tools can reach the console and the store shows dev-channel builds.
 * Forced on (system/devmode on the key, or a dev kernel): Settings can't
 * turn it off; show why. */
int  pin_shell_devmode_forced(void);
int  pin_shell_remote_pc(int i, struct pin_remote_pc *out);              /* 0 ok */
int  pin_shell_remote_revoke(const char *id);

/* UI sounds (F): short, quiet navigation sounds (uisnd.c), mixed without
 * blocking; ~2 ms from silence. Fire-and-forget; no-op without audio. */
#define PIN_SHELL_HAS_UI_SOUND 1
enum {
    PIN_SHELL_SOUND_MOVE = 0,   /* focus moved */
    PIN_SHELL_SOUND_SELECT,     /* item activated (A / Enter) */
    PIN_SHELL_SOUND_BACK,       /* B / Esc, page closed */
    PIN_SHELL_SOUND_TAB,        /* tab switched */
    PIN_SHELL_SOUND_ERROR,      /* refused / failed */
    PIN_SHELL_SOUND_LAUNCH,     /* a game starts */
    PIN_SHELL_SOUND_BOOT        /* start-up chime */
};
void pin_shell_ui_sound(int id);
void pin_shell_ui_sound_level(int percent);   /* 0 (off) .. 100 (default) */

/* ------------------------------------------------------- send to console (7c, 0.8) */
/* Settings > Theme > From your phone: the store's console upload session
 * (docs/marketplace-api.md "Send to console"), run from pin_shell_poll(). */
#define PIN_SHELL_HAS_SEND 1
enum pin_send_state {
    PIN_SEND_IDLE = 0,
    PIN_SEND_STARTING,                 /* asking the store for a code */
    PIN_SEND_WAITING,                  /* code + url valid: show the QR code */
    PIN_SEND_DOWNLOADING,              /* the phone uploaded; fetching the file */
    PIN_SEND_DONE,                     /* the file is here: pin_shell_send_take() */
    PIN_SEND_EXPIRED,                  /* 10 minutes passed (or the code was used elsewhere) */
    PIN_SEND_FAILED                    /* error says why; start again */
};
struct pin_send_info {
    int  state;                        /* enum pin_send_state */
    char kind[16];                     /* "background" */
    char code[16];
    char url[192];                     /* <store>/u/<code>: show as a QR code */
    int  expires_in;                   /* seconds left (WAITING) */
    /* the uploaded file (DOWNLOADING, DONE) */
    char file_id[48];
    char name[96];                     /* the phone's file name */
    char mime[32];                     /* "image/jpeg" */
    char fit[12];                      /* "cover" / "contain" (already applied) */
    int  width, height;                /* 1920x1080 for backgrounds */
    int  size;                         /* bytes */
    int  progress;                     /* 0..1000 while DOWNLOADING */
    int  error_status;                 /* HTTP status of the failure, 0 = network */
    char error[96];                    /* "" unless FAILED */
};
/* Open a code (POST /api/v1/console/uploads) for kind ("background") with
 * the default store's device token, then long-poll it and download the
 * file from pin_shell_poll(); nothing blocks. A new start cancels the
 * previous one (here and at the store). 0 started, -1 refused (no network,
 * not signed in, bad kind): pin_shell_send_info().error. */
int  pin_shell_send_start(const char *kind);
void pin_shell_send_info(struct pin_send_info *out);
/* DONE: hand over the file bytes (malloc'd; free() them) and go IDLE.
 * The SHA-256 the store announced is already checked. 0 ok, -1 not DONE. */
int  pin_shell_send_take(void **data, size_t *len);
/* The player left the screen: the code stops working (also at the store). */
void pin_shell_send_cancel(void);
/* Decode PNG / JPEG bytes (a background, a downloaded picture) to ARGB8888.
 * pixels is malloc'd: release it with pin_shell_image_free(). NULL pixels =
 * not an image this decoder reads (or out of memory). */
struct pin_image pin_shell_image_decode(const void *data, size_t len);
void pin_shell_image_free(struct pin_image *img);

/* ------------------------------------------- web store commands (7b, 0.9 PROPOSED) */
/* PROPOSED by E for D to review (PLATFORM_PLAN 2026-12-06): "Install on" /
 * "Play on" from a game page on the web store (docs/marketplace-api.md
 * "Remote install and launch"). Same shape as src/ui's ui_web_t (next /
 * report / cancelled / hello) and its codes. libpinshell holds the device
 * token, the hello, the long-poll, the signature (HMAC-SHA256) and expiry
 * checks; the shell gets each new command once and acts on it with its
 * normal install and launch paths. Nothing blocks except
 * pin_shell_web_flush. Implemented in libpinshell shell_web.c. */
#define PIN_SHELL_HAS_WEB 1
enum { PIN_WEB_INSTALL = 1, PIN_WEB_LAUNCH = 2 };              /* = UI_WEB_* (0 = unknown action) */
enum { PIN_WEB_ACK = 1, PIN_WEB_DOWNLOADING, PIN_WEB_INSTALLED, /* = UI_WEBST_* */
       PIN_WEB_BUSY, PIN_WEB_LAUNCHED, PIN_WEB_FAILED };
struct pin_web_cmd {                   /* = ui_web_cmd_t, plus expires */
    char    id[40];
    int     action;                    /* PIN_WEB_INSTALL / _LAUNCH, 0 = unknown: report FAILED */
    char    game[65];
    char    title[64];                 /* may be "" */
    int     version;                   /* the store's latest when queued (a hint), 0 = none */
    int64_t expires;                   /* unix seconds */
};
enum pin_web_state {
    PIN_WEB_OFF = 0,                   /* not started */
    PIN_WEB_CONNECTING,                /* hello / first poll on its way */
    PIN_WEB_ONLINE,                    /* long-polling: the web shows the console online */
    PIN_WEB_OFFLINE,                   /* network or store trouble: retrying (2..30 s) */
    PIN_WEB_UNAVAILABLE                /* signed out, token refused, or a store without "remote" */
};
struct pin_web_info {
    int      state;                    /* enum pin_web_state */
    char     console[48];              /* this console's id at the store ("" until known) */
    int      pending;                  /* commands waiting for pin_shell_web_next */
    uint32_t dropped;                  /* commands dropped: bad signature or expired */
    int      error_status;             /* HTTP status, 0 = network */
    char     error[96];
};
/* Start (hello, then long-poll) with the default store's device token, from
 * pin_shell_poll(). 0 running, -1 not possible now (info.error: not signed
 * in, no store); call again after a sign-in. */
int  pin_shell_web_start(void);
void pin_shell_web_stop(void);
void pin_shell_web_info(struct pin_web_info *out);
/* 1 = a new command in *out (each is handed over once), 0 = none. */
int  pin_shell_web_next(struct pin_web_cmd *out);
/* Report on a command: ACK first, then DOWNLOADING (progress 0..100; a newer
 * one replaces a queued one) and INSTALLED for an install, BUSY or LAUNCHED
 * for a launch, FAILED with a short detail for either. Sent in order from
 * pin_shell_poll(). One correction: FAILED after LAUNCHED (also by id after
 * a restart, for PIN_LAUNCH_APP_FAILED), and a late LAUNCHED by id after a
 * restart (its report didn't get out before the launch). 0 queued, -1
 * unknown / finished / not started. */
int  pin_shell_web_report(const char *id, int status, int progress, const char *detail);
/* 1 = cancelled at the store (or expired) while the shell held it: drop it. */
int  pin_shell_web_cancelled(const char *id);
/* The installed list changed (or a game starts / ends): send the hello again. */
void pin_shell_web_hello(void);
/* rc13 migration: scan without mutation, show READY's data choices, then
 * explicitly confirm its one-use token. storage.all AND system required.
 * Poll status; a reboot requires fresh confirmation, never automatic erase. */
struct pin_storage_migration;
int pin_shell_migration_plan(uint32_t options, struct pin_storage_migration *out);
int pin_shell_migration_start(uint64_t token, uint32_t selected_flags);
int pin_shell_migration_status(struct pin_storage_migration *out);
/* Before app_launch (the shell is unloaded): wait up to max_ms for queued
 * reports (LAUNCHED) to reach the store, yielding to the kernel (which moves
 * packets at pause points). 0 sent, -1 not all. */
int  pin_shell_web_flush(int max_ms);

#ifdef __cplusplus
}
#endif
#endif

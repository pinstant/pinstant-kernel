// artcache.h - a screenshot kept as card art for a game that has none.
// GPL-2.0-or-later.
//
// A game whose manifest names no card, cover or hero art shows a placeholder
// on the dashboard. The kernel keeps one picture of it instead:
//
//   - a clean quit (the game returned, or Home > Quit and it saved and went):
//     the screen is composed and halved to 960x540 at once, while its planes
//     are still the main planes (loader.c), and written later;
//   - a suspend that reached the card: its still (still.h) is kept too, so the
//     picture outlives the snapshot.
//
// Not after a crash, a kill or the app watcher's Close. Near-uniform frames
// (black, a flat loading screen) are skipped. The first good picture is kept:
// a game that already has one is not captured again.
//
// File: /pinstant/art-cache/<game id>/screenshot.pst, the still format
// (still.h, zstd). The compress and the write run as a background chore
// (core 0's chore loop, or the frame path without one), like snapdel.c.
// The shell reads it through PLV1 art_read (pin_live_view.h, liveview.c).
// Uninstall removes the folder (appmgr.c).
#ifndef ARTCACHE_H
#define ARTCACHE_H
#include <stdint.h>

#define ARTCACHE_DIR  "/pinstant/art-cache"
#define ARTCACHE_FILE "screenshot.pst"

void artcache_path(char *o, unsigned long n, const char *key);

// Pure: 1 if a picture is not worth keeping (near-black, or nearly one flat
// colour: a loading or fade frame). px is XRGB8888, packed w x h.
int artcache_plain(const uint32_t *px, unsigned w, unsigned h);

// A clean quit of game `key`, its planes still on screen (owns_display: they
// are what the screen shows). Captures now if the game wants a picture.
void artcache_game_quit(const char *key, int owns_display);

// The snapshot of `key` (with its still) has just reached the card.
void artcache_game_suspended(const char *key);

// Uninstall: the game's picture goes (also one still queued).
void artcache_remove(const char *key);

// One step of the background work: core 0's chore loop (smp.c) / the frame
// path when there is none (abi.c).
void artcache_chore(void);
void artcache_frame(void);

// Host tests: one step now (1 did work), and whether work is queued.
int artcache_step(void);
int artcache_pending(void);

// ---- what artcache.c needs from the rest of the kernel ----
// 1 if the manifest of `key` names card, cover or hero art (games.c).
int games_has_own_art(const char *key);
// Compose the app planes on screen now and halve them into dst (960x540,
// packed). 1 if anything of the game's own was composed (liveview.c).
int liveview_grab_small(uint32_t *dst);
#endif

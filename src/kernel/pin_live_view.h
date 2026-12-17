/* SPDX-License-Identifier: MIT. Live view: how the shell shows, places and
 * muffles a game while the dashboard is in front, and reads the last-frame
 * still of a suspended game. An optional side table, separate from ABI 1:
 *
 *     const struct pin_live_view_api *lv =
 *         (const void *)boot->get_abi(PIN_LIVE_VIEW_ABI, sizeof *lv);
 *
 * NULL on a console without it. Shell only (PIN_E_ACCES for anything else).
 * Main context only. docs/live-view.md in the SDK has the full contract. */
#ifndef PIN_LIVE_VIEW_H
#define PIN_LIVE_VIEW_H
#include <stdint.h>
#define PIN_LIVE_VIEW_ABI UINT32_C(0x31564C50)   /* "PLV1" */
#define PIN_LIVE_VIEW_HAS_ART_READ 1              /* this header has art_read (OS 7) */

/* pin_live_info.state */
#define PIN_LIVE_NONE    0u      /* no game is held in memory */
#define PIN_LIVE_FROZEN  1u      /* held in memory, not running (hold Home / Y) */
#define PIN_LIVE_RUNNING 2u      /* running under the dashboard: place() shows its live picture */
/* pin_live_info.flags */
#define PIN_LIVE_F_VIEW  (1u << 0)   /* place() can show its picture as a display plane */
#define PIN_LIVE_F_STILL (1u << 1)   /* still_read(id) has its last frame */

struct pin_live_info {
    uint32_t size;               /* in: sizeof(struct pin_live_info); out: bytes filled */
    uint32_t state;              /* PIN_LIVE_* */
    uint32_t flags;              /* PIN_LIVE_F_* */
    uint32_t view_w, view_h;     /* the picture at full size (the screen), 0 = no view */
    uint32_t min_w, min_h;       /* the smallest rectangle place() accepts */
    char     id[72];             /* the game (for engine-run games: the game, not the engine) */
    uint32_t _reserved[8];
};

/* pin_live_place.flags */
#define PIN_LIVE_PLACE_UNDER (1u << 0)   /* below the shell's planes: the shell commits an ARGB
                                            plane with a transparent hole over the rectangle */
#define PIN_LIVE_PLACE_REST  (1u << 1)   /* the picture stays at this size for now (not a step of an
                                            animation): a running game is told to render at about
                                            this size (PIN_EV_VIEW_CHANGED). Ignored for a frozen one;
                                            older consoles answer PIN_E_INVAL: place again without it */
struct pin_live_place {
    uint32_t size;               /* sizeof(struct pin_live_place) */
    uint32_t flags;              /* PIN_LIVE_PLACE_* (0 = above the shell's planes) */
    int32_t  x, y;               /* on the 1920x1080 screen; must lie inside it */
    uint32_t w, h;               /* w = 0 or h = 0: the view is hidden */
    uint32_t alpha;              /* 0..255, whole picture */
    uint32_t _reserved[3];
};

/* audio(mode, ramp_ms): the game's sound */
#define PIN_LIVE_AUDIO_OPEN    0u    /* no filter */
#define PIN_LIVE_AUDIO_MUFFLED 1u    /* low-passed and quieter: heard through a wall */
#define PIN_LIVE_AUDIO_CLOSED  2u    /* swept shut, then silent */

/* pin_live_still.flags */
#define PIN_LIVE_STILL_MEMORY (1u << 0)  /* newer than the card's: taken at the last freeze */
struct pin_live_still {
    uint32_t size;               /* in: sizeof(struct pin_live_still); out: bytes filled */
    uint32_t width, height;      /* 960 x 540 today; read it, do not assume it */
    uint32_t stride;             /* bytes per row = width * 4 */
    uint32_t flags;              /* PIN_LIVE_STILL_* */
    uint32_t _pad;
    int64_t  created_unix_us;    /* 0 = unknown */
    uint32_t _reserved[4];
};

struct pin_live_view_api {
    uint32_t abi_major, abi_minor, size, reserved;
    /* The game held in memory, if any. 0. */
    int (*info)(struct pin_live_info *out);
    /* Where its picture goes. Takes effect at the caller's next display_commit,
     * on the same vblank as that commit's planes, and stays until changed.
     * 0; PIN_E_NOENT no view (see info: draw the still instead); PIN_E_INVAL
     * outside the screen or smaller than min_w x min_h. */
    int (*place)(const struct pin_live_place *p);
    /* 0; PIN_E_NOSYS on a console without the filter; PIN_E_NOENT no game. */
    int (*audio)(uint32_t mode, uint32_t ramp_ms);
    /* Reserved (a game running under the dashboard). PIN_E_NOSYS. */
    int (*focus)(uint32_t to_game);
    int (*checkpoint)(uint32_t flags);
    /* The last frame of a suspended game: XRGB8888, top row first, no padding.
     * still_info: 0 and *out, or PIN_E_NOENT. still_read also copies
     * height * stride bytes to xrgb (PIN_E_NOSPC when cap_bytes is too small:
     * *out says what is needed), PIN_E_IO when the file is damaged. The still
     * outlives a system update; the suspended game may not (app_suspend_list
     * says whether it can still resume). */
    int (*still_info)(const char *id, struct pin_live_still *out);
    int (*still_read)(const char *id, void *xrgb, uint32_t cap_bytes, struct pin_live_still *out);
    /* Appended (OS 7, auto-art): check size before calling. The picture the
     * console keeps as card art of a game whose manifest names no card, cover
     * or hero art: taken at a clean quit, or its suspend still. Same contract
     * as still_read (960 x 540 today; PIN_E_NOENT none kept). xrgb 0 with
     * cap_bytes 0 asks for the size only. */
    int (*art_read)(const char *id, void *xrgb, uint32_t cap_bytes, struct pin_live_still *out);
};
#endif

/* Pinstant guide overlay, optional GDO1 side table. SPDX-License-Identifier: MIT
 *
 * A text guide pinned over a running game: the OS draws it as a translucent
 * side panel while the game keeps running, and reads its own button combos
 * (hold Select, then the d-pad / LB / RB / Y) without passing them on.
 * The Guides microapp (org.pinstant.micro.guides) pins a guide from the
 * mini-dash; nothing else needs this table. An OS without it returns NULL
 * from get_abi(PIN_GUIDE_ABI, ...). docs/guide-overlay.md.
 * Same file as the SDK's include/pinstant/pin_guide.h ABI part. */
#ifndef PIN_GUIDE_ABI_H
#define PIN_GUIDE_ABI_H
#include <stdint.h>
#define PIN_GUIDE_ABI 0x47444f31u /* GDO1 */

#define PIN_GUIDE_ID      72            /* a game id (= a prog id), NUL-terminated */
#define PIN_GUIDE_TITLE   96            /* UTF-8; the panel draws ASCII */
#define PIN_GUIDE_CREDIT  160           /* "StrategyWiki, CC BY-SA 4.0", the panel's footer */
#define PIN_GUIDE_TEXT_MAX (384u * 1024u)

/* The guide text: lines separated by '\n'. "# x" is a section (Select +
 * Left / Right jump between them), "## x" a sub-heading; other lines are
 * paragraphs, word-wrapped by the OS. ASCII is drawn as is; other bytes as
 * '?': convert first. */
#define PIN_GUIDE_LEFT  (1u << 0)       /* the panel on the left edge (default right) */
#define PIN_GUIDE_HIDE  (1u << 1)       /* pinned but hidden until Select + Y */
struct pin_guide_doc {
    uint32_t size;                      /* sizeof(struct pin_guide_doc) */
    uint32_t flags;                     /* PIN_GUIDE_* */
    const char *game;                   /* the game it is for (pin_guide_game.id) */
    const char *title, *credit;
    const char *text;
    uint32_t len;                       /* bytes of text, <= PIN_GUIDE_TEXT_MAX */
    uint32_t line;                      /* start at this line (0-based, '\n' count) */
};

struct pin_guide_game {                 /* the game under the mini-dash */
    char id[PIN_GUIDE_ID];
    char title[PIN_GUIDE_TITLE];
};

struct pin_guide_where {                /* the pinned guide now */
    char game[PIN_GUIDE_ID];
    uint32_t line;                      /* the line at the top of the panel */
    uint32_t shown;                     /* 1 = on screen (or would be, over its game) */
    uint32_t lines;                     /* lines in the text */
    uint32_t reserved;
};

struct pin_guide_api {
    uint32_t major, minor, size, reserved;   /* PIN_GUIDE_ABI, 0, sizeof, 0 */
    /* 1 = a game is under the mini-dash (running or paused), 0 = none. */
    int (*game)(struct pin_guide_game *out);
    /* Copy the guide into the OS and pin it to doc->game (replaces any other).
     * 0, PIN_E_INVAL, PIN_E_ACCES (not a microapp). */
    int (*pin)(const struct pin_guide_doc *doc);
    int (*unpin)(void);
    /* 1 = a guide is pinned (out filled), 0 = none. */
    int (*where)(struct pin_guide_where *out);
};
#endif

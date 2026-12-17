/* pin_hints.h - on-screen control hints ("A Select  B Back") in one style,
 * for the controller the player is using now. docs/control-hints.md.
 *
 * Three parts:
 *  1. The HNT1 side table (kernel, OS 7): what was used last - keyboard,
 *     mouse or gamepad, the pad's family, whether its face buttons are
 *     swapped (Nintendo layout) - and a generation that changes with any of
 *     it. pin_hints_query() reads it, and on an older OS falls back to
 *     input_last_device (no mouse, no swap setting: Switch pads are assumed
 *     to use their default Nintendo layout).
 *  2. Glyphs: a semantic action (PIN_HINT_CONFIRM, PIN_HINT_BACK, ...) or a
 *     raw button (PIN_HINT_LB, PIN_HINT_RT, PIN_HINT_LS, ...) becomes the
 *     right glyph: Xbox A/B/X/Y in their colours, Nintendo letters by
 *     position, PlayStation shapes, or keyboard key caps (Enter, Esc, Tab).
 *  3. Drawing: one standard style (sizes, colours, spacing) and a hint bar
 *     helper. It draws through five callbacks (struct pin_hints_draw), so the
 *     dashboard's GPU renderer, the kernel's mini-dash and pinui canvases
 *     (pui_hints_backend in pinui.h) all draw exactly the same thing.
 *
 *   struct pin_input_hint st; struct pin_hints_ctx cx; struct pin_hints_draw d;
 *   pin_hints_query(&st);                         // each frame; redraw when st.generation changes
 *   pin_hints_ctx_init(&cx, &st, 0);              // 0 dark theme, 1 light
 *   pui_hints_backend(&d, &canvas);               // or your own callbacks
 *   static const struct pin_hint h[] = { { PIN_HINT_CONFIRM, "Select" }, { PIN_HINT_BACK, "Back" } };
 *   pin_hints_bar(&d, &cx, 40, 1040, h, 2, 0, 0);
 *
 * The glyph code (runtime/libpin/pin_hints.c) is pure C with no kernel
 * calls; the kernel and the dashboard carry verbatim copies of it.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_HINTS_H
#define PINSTANT_PIN_HINTS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------- HNT1 side table */
#define PIN_HINTS_ABI 0x484e5431u      /* HNT1: pin_boot.get_abi(PIN_HINTS_ABI, sizeof(struct pin_hints_api)) */

#define PIN_HINT_DEV_KEYBOARD 0
#define PIN_HINT_DEV_MOUSE    1        /* hints show the keyboard's caps */
#define PIN_HINT_DEV_PAD      2

#define PIN_HINT_FAMILY_XBOX        0  /* Xbox 360 / One / Series */
#define PIN_HINT_FAMILY_NINTENDO    1  /* Switch Pro, 8BitDo in Switch mode */
#define PIN_HINT_FAMILY_PLAYSTATION 2  /* DualShock 4, DualSense */
#define PIN_HINT_FAMILY_GENERIC     3  /* any other HID pad: A B X Y, no colours */

#define PIN_HINT_F_SWAPPED  1u         /* the pad's face buttons are swapped (A/B and X/Y): Nintendo layout */
#define PIN_HINT_F_FALLBACK 2u         /* (library) no HNT1: guessed from input_last_device */

struct pin_input_hint {                /* 32 bytes */
    uint32_t size;                     /* sizeof(struct pin_input_hint), set by the kernel */
    uint32_t generation;               /* changes whenever any field below does: redraw then */
    uint8_t  device;                   /* PIN_HINT_DEV_* used last */
    uint8_t  family;                   /* PIN_HINT_FAMILY_* of the pad used last (also after a key or the mouse) */
    uint16_t pad_kind;                 /* PIN_PAD_KIND_* of that pad, 0 = no pad used since boot */
    uint32_t flags;                    /* PIN_HINT_F_* (of that pad) */
    uint32_t reserved[4];              /* zero */
};

struct pin_hints_api {
    uint32_t abi_major, abi_minor, size, reserved;   /* PIN_HINTS_ABI, 0, sizeof */
    int (*input_hint)(struct pin_input_hint *out);   /* 0; any program */
};

/* ------------------------------------------------------------ actions */
enum {
    /* semantic: what the console's UIs use */
    PIN_HINT_CONFIRM = 0,      /* pad A (south; east with the Nintendo layout)   key Enter */
    PIN_HINT_BACK,             /* pad B                                          key Esc */
    PIN_HINT_ALT,              /* pad X (west): a screen's extra action          key X */
    PIN_HINT_INFO,             /* pad Y (north): details, more                   key I */
    PIN_HINT_MENU,             /* Start / Menu / Options / +                     key M */
    PIN_HINT_OPTIONS,          /* Back / View / Create / -                       key Tab */
    PIN_HINT_TAB_PREV,         /* LB                                             key Q */
    PIN_HINT_TAB_NEXT,         /* RB                                             key E */
    PIN_HINT_TABS,             /* LB + RB as a pair                              keys Q E */
    PIN_HINT_PAGE,             /* LT + RT as a pair                              keys PgUp PgDn */
    PIN_HINT_SCROLL,           /* the right stick                                keys arrows up/down */
    PIN_HINT_MOVE,             /* the d-pad / left stick                         the arrow keys */
    PIN_HINT_LEFT_RIGHT,       /* left / right arrows, pad and keyboard alike */
    PIN_HINT_UP_DOWN,          /* up / down arrows, pad and keyboard alike */
    PIN_HINT_HOME,             /* the Home / Guide button                        key Home */
    /* raw buttons (as PIN_PAD_*: A B X Y are already swapped by the kernel,
     * so PIN_HINT_A is the button that sends PIN_PAD_A) */
    PIN_HINT_A, PIN_HINT_B, PIN_HINT_X, PIN_HINT_Y,
    PIN_HINT_LB, PIN_HINT_RB, PIN_HINT_LT, PIN_HINT_RT,
    PIN_HINT_LS, PIN_HINT_RS,  /* stick clicks (and the sticks) */
    PIN_HINT_START, PIN_HINT_SELECT, PIN_HINT_DPAD,
    PIN_HINT_ACTION_COUNT,
    PIN_HINT_KEYS_ONLY = 0x7F  /* keyboard only: shows `keys`, left out on a pad */
};

/* One hint: a glyph and its label. keys = the keyboard's caps instead of the
 * action's default, space-separated ("Ctrl S"); "<>" and "^v" are the
 * left/right and up/down arrows. "" = leave this hint out on the keyboard. */
struct pin_hint {
    int         action;        /* PIN_HINT_* */
    const char *label;
    const char *keys;          /* NULL = the action's default */
};

/* ------------------------------------------------------------ style */
struct pin_hints_style {       /* 0xAARRGGBB */
    uint32_t slate;            /* key caps, neutral buttons */
    uint32_t ink;              /* text and marks on them */
    uint32_t muted;            /* labels */
    uint32_t face[4];          /* Xbox A B X Y */
    uint32_t on_face;          /* letters on coloured buttons */
    uint32_t shade;            /* the cap's bottom shade */
};
void pin_hints_style_default(struct pin_hints_style *s, int light);

/* Who the hints are drawn for. */
struct pin_hints_ctx {
    int pad;                   /* 1: pad glyphs; 0: keyboard caps */
    int family;                /* PIN_HINT_FAMILY_* */
    int swapped;               /* face buttons swapped */
    struct pin_hints_style style;
};
void pin_hints_ctx_init(struct pin_hints_ctx *cx, const struct pin_input_hint *st, int light);

/* The standard measurements (pixels at 1080p; scale your canvas, not these). */
#define PIN_HINTS_GLYPH_H   34     /* key caps and face buttons */
#define PIN_HINTS_LABEL_GAP 10     /* glyph to label */
#define PIN_HINTS_SEP       36     /* label to the next glyph */
#define PIN_HINTS_SEP_MIN   14     /* closed up to this when the bar is short of room */
#define PIN_HINTS_BAR_H     72     /* the hint bar's band */

/* ------------------------------------------------------------ drawing */
enum { PIN_HINTS_FACE_KEY = 0,     /* key-cap text: 16 px bold in the console's UI */
       PIN_HINTS_FACE_LABEL = 1 }; /* labels: the caption style (18-20 px) */
struct pin_hints_draw {
    void *user;
    /* filled rounded rectangle (r = 0: a box); fractional coordinates */
    void  (*rrect)(void *user, float x, float y, float w, float h, float r, uint32_t argb);
    /* its outline, t px thick, inside the box */
    void  (*ring)(void *user, float x, float y, float w, float h, float r, float t, uint32_t argb);
    /* text whose line box starts at y (top); returns its advance */
    float (*text)(void *user, int face, float x, float y, uint32_t argb, const char *s);
    float (*text_w)(void *user, int face, const char *s);
    float (*line)(void *user, int face);     /* line-box height */
};

/* One glyph with its left edge at x, centred on cy; returns its width.
 * draw = 0 measures only. keys as in struct pin_hint. */
float pin_hints_glyph(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx,
                      float x, float cy, int action, const char *keys, int draw);
/* Is this hint shown for cx (a pad hides PIN_HINT_KEYS_ONLY, a keyboard keys = "")? */
int   pin_hints_shown(const struct pin_hints_ctx *cx, const struct pin_hint *h);

#define PIN_HINTS_RIGHT 1u         /* x is the bar's right edge (the dashboard's footer) */
/* A row of glyph + label pairs, centred on cy. Left-aligned from x, or with
 * PIN_HINTS_RIGHT right-aligned to x. max_w > 0: the gaps close up (to
 * PIN_HINTS_SEP_MIN) to fit. Returns the far end (the right end, or with
 * PIN_HINTS_RIGHT the left end). draw = 0 measures only. */
float pin_hints_bar_ex(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy,
                       const struct pin_hint *h, int n, unsigned flags, float max_w, int draw);
static inline float pin_hints_bar(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy,
                                  const struct pin_hint *h, int n, unsigned flags, float max_w)
{ return pin_hints_bar_ex(d, cx, x, cy, h, n, flags, max_w, 1); }

/* ------------------------------------------------------------ the state */
/* Fills *out (HNT1, or the fallback); 0, or PIN_E_NOSYS-like -38 when the OS
 * says nothing at all (then: keyboard, Xbox family). libpin. */
int pin_hints_query(struct pin_input_hint *out);
/* PIN_PAD_KIND_* -> PIN_HINT_FAMILY_*. */
int pin_hints_family_of(int pad_kind);

#ifdef __cplusplus
}
#endif
#endif /* PINSTANT_PIN_HINTS_H */

/* Pinstant on-screen keyboard, optional OSK1 side table.
 * SPDX-License-Identifier: MIT
 *
 * One keyboard for every program, drawn by the OS: a glass panel at the
 * bottom of the screen over the program, which keeps running. While it is
 * open the OS takes the pads (and typing on a physical keyboard) and hands
 * the program the edited text; the program draws its own field. The keys
 * follow the player's keyboard layout setting (UK by default; US, German,
 * French), with an accents page and a symbols page.
 *
 *   const struct pin_osk_api *osk = get_abi(PIN_OSK_ABI, sizeof *osk);   // NULL: an older OS
 *   struct pin_osk_params p = { .size = sizeof p, .kind = PIN_OSK_SEARCH,
 *                               .title = "Search games", .text = query, .cursor = -1 };
 *   osk->open(&p);
 *   ... every frame:
 *   struct pin_osk_event e = { .size = sizeof e };
 *   while (osk->poll(&e) == 1) { copy e.text; if (e.type >= PIN_OSK_EV_DONE) ...the session is over }
 *
 * Pad: d-pad / left stick move, A types the key, B deletes, Y space,
 * X shift (twice: caps), LB / RB move the cursor, LT / RT change page,
 * Start = Done, View = Cancel, left stick click = caps. A pointer (mouse /
 * air mouse) can click keys. A physical keyboard types into the text; by
 * default its first key closes the keyboard (PIN_OSK_EV_KEYBOARD) so the
 * program goes on with direct typing.
 * docs/on-screen-keyboard.md. Same file as the SDK's include/pinstant/pin_osk.h.
 */
#ifndef PIN_OSK_ABI_H
#define PIN_OSK_ABI_H
#include <stdint.h>
#define PIN_OSK_ABI 0x4f534b31u          /* OSK1 */

#define PIN_OSK_TEXT_MAX  1024           /* bytes of UTF-8 text, NUL included */
#define PIN_OSK_LEN_MAX   500            /* characters */
#define PIN_OSK_TITLE_MAX 64             /* bytes of the title shown (UTF-8) */

/* What the text is: changes the keys on offer and the Done key's label. */
enum {
    PIN_OSK_TEXT = 0,                    /* anything */
    PIN_OSK_SEARCH,                      /* Done reads "Search" */
    PIN_OSK_NUMBER,                      /* a number pad: 0-9 . - */
    PIN_OSK_URL,                         /* "/" and ".com" keys */
    PIN_OSK_EMAIL,                       /* "@" and ".com" keys */
    PIN_OSK_PASSWORD,                    /* masked in the preview (right stick click shows it) */
    PIN_OSK_KIND_COUNT
};

#define PIN_OSK_F_MULTILINE   (1u << 0)  /* an Enter key types a new line (Start is still Done) */
#define PIN_OSK_F_PREVIEW     (1u << 1)  /* the OS shows the text in the panel too (for a field the panel covers) */
#define PIN_OSK_F_KEEP_ON_KEY (1u << 2)  /* a physical keyboard types into the panel instead of closing it */

struct pin_osk_params {
    uint32_t size;                       /* sizeof(struct pin_osk_params) */
    uint32_t kind;                       /* PIN_OSK_* */
    uint32_t flags;                      /* PIN_OSK_F_* */
    uint32_t max_len;                    /* characters; 0 = 255; <= PIN_OSK_LEN_MAX */
    const char *title;                   /* the panel's heading ("Search games"), UTF-8, may be NULL */
    const char *text;                    /* the text to start from, UTF-8, may be NULL */
    int32_t cursor;                      /* byte offset in text; -1 = the end */
    uint32_t reserved[3];                /* zero */
};

enum {
    PIN_OSK_EV_NONE = 0,
    PIN_OSK_EV_EDIT,                     /* the text or the cursor changed */
    PIN_OSK_EV_DONE,                     /* Done: keep the text (session over) */
    PIN_OSK_EV_CANCEL,                   /* Cancel: text is the text it was opened with (session over) */
    PIN_OSK_EV_KEYBOARD,                 /* a physical keyboard was used: the panel closed, text has that
                                            key in it; go on with direct typing (session over) */
};

struct pin_osk_event {
    uint32_t size;                       /* in: sizeof(struct pin_osk_event) */
    uint32_t type;                       /* PIN_OSK_EV_* */
    uint32_t cursor;                     /* byte offset of the cursor in text */
    uint32_t len;                        /* bytes of text */
    int32_t  panel_y;                    /* top of the panel in 1920x1080 screen space; 0 = not on screen.
                                            Keep your field above it (or use PIN_OSK_F_PREVIEW). */
    uint32_t reserved[3];
    char     text[PIN_OSK_TEXT_MAX];     /* the whole text now, UTF-8, NUL-terminated */
};

struct pin_osk_api {
    uint32_t major, minor, size, reserved;   /* PIN_OSK_ABI, 0, sizeof, 0 */
    /* Open the keyboard for this program (again: replaces its own open one).
     * 0; PIN_E_BUSY another program's keyboard is open; PIN_E_INVAL. */
    int (*open)(const struct pin_osk_params *p);
    /* 1 = *ev filled (an edit since the last poll, or the end of the
     * session, which is reported once); 0 = nothing new; PIN_E_INVAL. */
    int (*poll)(struct pin_osk_event *ev);
    /* Take the keyboard away now (no event). 0, or 0 when none was open. */
    int (*close)(void);
    /* The program changed the text itself (a suggestion, a clear button). 0 / PIN_E_INVAL. */
    int (*set_text)(const char *text, int32_t cursor);
};
#endif

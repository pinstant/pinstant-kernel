/* SPDX-License-Identifier: MIT. Transfer progress: tell the console about a
 * download, upload or install you are running, and it shows one small
 * progress card in the toast corner (over games too): title, a bar, and
 * "12.4 of 48.0 MB · 1.3 MB/s · 27 s left". Several at once merge into one
 * card ("2 downloads", one combined bar). When one ends the card says
 * "Installed ..." (or the error) for a few seconds and goes. The console
 * hides it under Do Not Disturb, for an app muted in Settings >
 * Notifications, and while the mini-dash or a screensaver is up.
 * An optional side table, separate from ABI 1:
 *
 *     const struct pin_transfer_api *xf =
 *         (const void *)boot->get_abi(PIN_TRANSFER_ABI, sizeof *xf);
 *
 * NULL on a console without it. Any program, main context. Report as often
 * as you like (every chunk is fine): the console samples the numbers and
 * redraws a few times a second at most; it works out the speed (a smoothed
 * average over a few seconds) and the time left itself. */
#ifndef PIN_TRANSFER_H
#define PIN_TRANSFER_H
#include <stdint.h>
#define PIN_TRANSFER_ABI UINT32_C(0x31465850)   /* "PXF1" */

/* pin_xfer.kind: the verb the card uses with your title */
#define PIN_XFER_DOWNLOAD 0u     /* "Downloading <title>" -> "Downloaded <title>" */
#define PIN_XFER_UPLOAD   1u     /* "Receiving <title>"   -> "Received <title>" */
#define PIN_XFER_INSTALL  2u     /* "Installing <title>"  -> "Installed <title>" */
#define PIN_XFER_TASK     3u     /* <title> as is ("Uninstalling Doom") -> "<title> · done" */
/* pin_xfer.state */
#define PIN_XFER_RUNNING  0u
#define PIN_XFER_DONE     1u     /* shown briefly ("Installed ..."), then gone */
#define PIN_XFER_FAILED   2u     /* shown a little longer with detail as the reason */
#define PIN_XFER_GONE     3u     /* cancelled: removed at once, nothing shown */
/* pin_xfer.flags */
#define PIN_XFER_F_STEPS  (1u << 0)   /* done/total are steps (e.g. 0..1000), not bytes: no speed */

struct pin_xfer {
    uint32_t size;               /* sizeof(struct pin_xfer) */
    uint32_t kind;               /* PIN_XFER_DOWNLOAD.. */
    uint32_t state;              /* PIN_XFER_RUNNING.. */
    uint32_t flags;              /* PIN_XFER_F_* */
    uint64_t done;               /* bytes (or steps) so far */
    uint64_t total;              /* 0 = unknown: an indeterminate bar plus the speed */
    char     title[48];          /* what: "Doom v4" (the card adds the verb) */
    char     detail[64];         /* FAILED: why; DONE: optional second line ("Restart to finish") */
};

struct pin_transfer_api {
    uint32_t abi_major, abi_minor, size, reserved;
    /* id: yours to choose, one per transfer (unique within your program).
     * The same id again updates it in place; a new kind (download, then
     * install) continues the same card. 0 ok; PIN_E_INVAL (bad struct),
     * PIN_E_NOSPC (the console tracks 8 at once). Running transfers you
     * stop reporting for 60 s, or leave behind when you exit, are dropped. */
    int (*report)(uint32_t id, const struct pin_xfer *x);
};
#endif

#ifndef KBD_H
#define KBD_H

// Logical-key bitmask shared by the Doom engine and the dashboard.
// kbd_poll() returns the OR of every key currently held, from both the
// serial console (QEMU / dev) and the USB HID keyboard (Pi 400 built-in).
enum {
    K_UP     = 1,
    K_DOWN   = 2,
    K_LEFT   = 4,
    K_RIGHT  = 8,
    K_FIRE   = 16,
    K_STRAFE = 32,
    K_TURN   = 64,
    K_USE    = 128,
    K_MENU   = 256,
    K_ESC    = 512,
    // previous / next tab and page up / down (dashboard and shells):
    // pad LB / RB and LT / RT, keyboard Ctrl+Shift+Tab / Ctrl+Tab and PgUp / PgDn
    K_TAB_PREV  = 1024,
    K_TAB_NEXT  = 2048,
    K_PAGE_UP   = 4096,
    K_PAGE_DOWN = 8192,
    // the north face button (pad Y; the mini-dash's Dashboard shortcut)
    K_NORTH     = 16384
};

void kbd_init(void);
void kbd_poll(unsigned int *keys);
// Latest raw 8-byte HID boot report (modifiers, 0, six usages); NULL on
// host builds. The dashboard UI reads it for text entry.
const unsigned char *kbd_report(void);
// The kbd_poll() mask of the keys held as last read, without reading
// further reports (the mini-dash's opening guard, sysui_overlay_open_remote).
unsigned kbd_held(void);
void kbd_rebase_report(const unsigned char report[8]);
int  kbd_key_held(unsigned usage);   // raw HID usage held (latest report)   // *keys = bitmask of currently-held keys

// Host build (-DHOST): kbd_poll() just returns host_keys, so a test harness
// or the Doom engine can inject keys directly.
extern unsigned int host_keys;

#endif

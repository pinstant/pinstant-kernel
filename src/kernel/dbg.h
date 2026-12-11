#ifndef DBG_H
#define DBG_H

// On-screen debug log: the last few boot-stage lines drawn in a small box at
// the bottom-left of the framebuffer (and mirrored to the UART). This is the
// debug channel that works with nothing wired up - the KVM's HDMI capture
// sees it. Set DEBUG_OVERLAY to 0 to compile it out (calls become no-ops).
#ifndef DEBUG_OVERLAY
#define DEBUG_OVERLAY 1
#endif

#define DBG_LINES    16            // lines kept / shown
#define DBG_LINE_LEN 72            // max chars per line

#if DEBUG_OVERLAY
void dbg_log(const char *s);                       // add a line (redraws now)
void dbg_log2(const char *a, const char *b);       // "a" + "b"
void dbg_loghex(const char *a, unsigned long v);   // "a" + 0x...
void dbg_logdec(const char *a, long v);            // "a" + decimal
void dbg_draw(void);                               // draw the box (per frame)
void dbg_pin(int slot, const char *s);             // pinned status line 0..5
// Visibility (F3 / Ctrl+Alt+D toggle, handled in usbhid.c). The log shows
// during boot until dbg_boot_done() (the dashboard's first frame); after
// that only when toggled on (DEV builds default on) or after dbg_alert().
void dbg_toggle(void);
void dbg_alert(void);              // an error that matters: force it visible
void dbg_boot_done(void);
int  dbg_visible(void);
// Overlay mode: once the screen is GPU-rendered (dashboard UI, games), the
// log is drawn into its own buffer shown as an HVS overlay plane instead of
// into fb. dbg_draw() then only refreshes that plane when something changed.
void dbg_use_overlay(int on);
// Fatal path (exceptions): put the log on screen now, whatever owns it.
void dbg_panic_show(void);
#else
static inline void dbg_toggle(void) {}
static inline void dbg_alert(void) {}
static inline void dbg_boot_done(void) {}
static inline int  dbg_visible(void) { return 0; }
static inline void dbg_use_overlay(int on) { (void)on; }
static inline void dbg_panic_show(void) {}
static inline void dbg_log(const char *s) { (void)s; }
static inline void dbg_log2(const char *a, const char *b) { (void)a; (void)b; }
static inline void dbg_loghex(const char *a, unsigned long v) { (void)a; (void)v; }
static inline void dbg_logdec(const char *a, long v) { (void)a; (void)v; }
static inline void dbg_draw(void) {}
static inline void dbg_pin(int slot, const char *s) { (void)slot; (void)s; }
#endif

#endif

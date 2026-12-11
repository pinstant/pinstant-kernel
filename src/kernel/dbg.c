#include "dbg.h"
#include "boot_motion.h"
#include "spin.h"                  // agent F hook (SMP stage 2)

#if DEBUG_OVERLAY
#include "draw.h"
#include "fb.h"

extern void uart_puts(const char *s);   // kernel.c (mirror to the console)

static char lines[DBG_LINES][DBG_LINE_LEN + 1];
static int  nlines;                     // lines filled so far (<= DBG_LINES)

// Pinned status lines: drawn above the log box, never scrolled away.
#define DBG_PINS 6
static char pins[DBG_PINS][DBG_LINE_LEN + 1];

#define DBG_ZOOM  2
#define DBG_LH    (8 * DBG_ZOOM + 2)    // line height
#define DBG_BG    0x05050A
#define DBG_FG    0x7CFC9A              // terminal green
#define DBG_DIM   0x4A8A5C

// --- visibility (F3 / Ctrl+Alt+D) ---
#ifndef DBG_DEFAULT_ON
#ifdef DEBUG_HOLD_MS
#define DBG_DEFAULT_ON 1                 // DEV=1 builds: on by default
#else
#define DBG_DEFAULT_ON 0
#endif
#endif
static int dbg_on = DBG_DEFAULT_ON;
// The boot log shows until the dashboard is up only in DEV builds; release
// boots show just the logo (user). F3 / Ctrl+Alt+D, dbg_alert() and the
// panic screen still bring it up; it always goes to the ring buffer.
static int boot_phase = DBG_DEFAULT_ON;
static int ov_mode, ov_dirty = 1, ov_shown;

// Overlay plane buffer (cached RAM; cleaned before the HVS reads it).
#define OV_W ((DBG_LINE_LEN + 2) * 8 * DBG_ZOOM)
#define OV_H_MAX ((DBG_LINES + 6) * DBG_LH + 24)
#define OV_SLOT 2                        // hvs.c overlay slot reserved for the log
static unsigned int __attribute__((aligned(64))) ovbuf[OV_W * OV_H_MAX];
void hvs_set_overlay(int i, const void *buf, unsigned int w, unsigned int h, unsigned int pitch,
                     int x, int y);
void hvs_present_scaled(const void *buf, unsigned int w, unsigned int h, unsigned int pitch);
void dcache_clean_range(const void *p, unsigned long n);

int dbg_visible(void) { return boot_phase || dbg_on; }
static void ov_refresh(void) { ov_dirty = 1; dbg_draw(); }
void dbg_toggle(void) { dbg_on = !dbg_on; boot_phase = 0; ov_refresh(); }
void dbg_alert(void)  { dbg_on = 1; ov_refresh(); }
void dbg_boot_done(void) { boot_phase = 0; ov_refresh(); }
void dbg_use_overlay(int on)
{
    ov_mode = on;
    if (!on && ov_shown) { hvs_set_overlay(OV_SLOT, 0, 0, 0, 0, 0, 0); ov_shown = 0; }
    ov_refresh();
}

static void push(const char *a, const char *b)
{
    uint64_t daif = spin_irq_save();             // agent F hook (SMP stage 2): lines[] and the log, one writer
    int got = spin_lock_for(L_LOG, 100000);      // bounded: never stuck behind a hung core
    if (nlines == DBG_LINES) {           // scroll up one line
        for (int i = 1; i < DBG_LINES; i++)
            for (int j = 0; j <= DBG_LINE_LEN; j++) lines[i - 1][j] = lines[i][j];
        nlines--;
    }
    char *d = lines[nlines++];
    int n = 0;
    while (a && *a && n < DBG_LINE_LEN) d[n++] = *a++;
    while (b && *b && n < DBG_LINE_LEN) d[n++] = *b++;
    d[n] = 0;
    uart_puts(d);
    uart_puts("\n");
    ov_dirty = 1;
    if (got) spin_unlock(L_LOG);
    spin_irq_restore(daif);
    if (!spin_live || smp_core_id() != 0) dbg_draw();   // show it now, even mid-init; core 0 never draws (agent F, SMP stage 2)
}

void dbg_log(const char *s)                 { push(s, 0); }
void dbg_log2(const char *a, const char *b) { push(a, b); }

void dbg_loghex(const char *a, unsigned long v)
{
    char buf[19];
    buf[0] = '0'; buf[1] = 'x';
    int n = 0;
    for (int sh = 60; sh >= 0; sh -= 4) {
        int d = (int)((v >> sh) & 0xF);
        if (d == 0 && n == 0 && sh) continue;   // skip leading zeros
        buf[2 + n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
    }
    buf[2 + n] = 0;
    push(a, buf);
}

void dbg_logdec(const char *a, long v)
{
    char tmp[21], buf[22];
    int n = 0, neg = v < 0;
    unsigned long u = neg ? (unsigned long)-v : (unsigned long)v;
    do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    int k = 0;
    if (neg) buf[k++] = '-';
    while (n) buf[k++] = tmp[--n];
    buf[k] = 0;
    push(a, buf);
}

void dbg_pin(int slot, const char *s)
{
    if (slot < 0 || slot >= DBG_PINS) return;
    int n = 0;
    while (s && *s && n < DBG_LINE_LEN) pins[slot][n++] = *s++;
    pins[slot][n] = 0;
}

static void draw_box(int x, int y);

// Height of the box incl. pinned lines (what the overlay plane shows).
static int box_height(void)
{
    int np = 0;
    for (int i = 0; i < DBG_PINS; i++) if (pins[i][0]) np = i + 1;
    int h = DBG_LINES * DBG_LH + 8;
    if (np) h += np * DBG_LH + 8 + 4;
    return h;
}

void dbg_draw(void)
{
    /* Keep ring/UART diagnostics during the exact boot clip, but never
     * write text into its scanout/backbuffer. Panic has its own bypass. */
    if (boot_motion_owns_display()) return;
    if (!fb || nlines == 0) return;
    if (!ov_mode) {
        if (dbg_visible()) draw_box(8, (int)height - (DBG_LINES * DBG_LH + 8) - 8);
        return;
    }
    // Overlay mode: refresh the plane only when something changed.
    if (!dbg_visible()) {
        if (ov_shown) { hvs_set_overlay(OV_SLOT, 0, 0, 0, 0, 0, 0); ov_shown = 0; }
        return;
    }
    if (!ov_dirty && ov_shown) return;
    int bh = box_height();
    unsigned char *sfb = fb; unsigned int sw = width, sh = height, sp = pitch;
    fb = (unsigned char *)ovbuf; width = OV_W; height = (unsigned)bh; pitch = OV_W * 4;
    draw_box(0, bh - (DBG_LINES * DBG_LH + 8));
    fb = sfb; width = sw; height = sh; pitch = sp;
    dcache_clean_range(ovbuf, (unsigned long)OV_W * 4 * bh);
    hvs_set_overlay(OV_SLOT, ovbuf, OV_W, (unsigned)bh, OV_W * 4, 8, (int)height - bh - 8);
    ov_shown = 1;
    ov_dirty = 0;
}

// Fatal path: show the log on the plain fb plane right now (one flip).
void dbg_panic_show(void)
{
    dbg_on = 1;
    ov_mode = 0;
    hvs_set_overlay(OV_SLOT, 0, 0, 0, 0, 0, 0);
    ov_shown = 0;
    hvs_present_scaled(0, 0, 0, 0);      // a GPU frame no longer replaces fb
    fb_begin_frame();
    if (!fb) return;
    fillRect(0, 0, (int)width, (int)height, 0x000000);
    draw_box(8, (int)height - (DBG_LINES * DBG_LH + 8) - 8);
    fb_present();
}

static void draw_box(int x, int y)
{
    int w = (DBG_LINE_LEN + 2) * 8 * DBG_ZOOM;
    int h = DBG_LINES * DBG_LH + 8;
    int np = 0;
    for (int i = 0; i < DBG_PINS; i++) if (pins[i][0]) np = i + 1;
    if (np) {
        int ph = np * DBG_LH + 8;
        fillRect(x, y - ph - 4, w, ph, DBG_BG);
        for (int i = 0; i < np; i++)
            drawString(pins[i], x + 8, y - ph - 4 + 4 + i * DBG_LH, 0xFFD866, DBG_ZOOM);
    }
    fillRect(x, y, w, h, DBG_BG);
    for (int i = 0; i < nlines; i++)
        drawString(lines[i], x + 8, y + 4 + i * DBG_LH,
                   i == nlines - 1 ? DBG_FG : DBG_DIM, DBG_ZOOM);
}
#endif

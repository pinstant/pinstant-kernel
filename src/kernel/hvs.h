#ifndef HVS_H
#define HVS_H

// Draw a 320x200 test pattern on a second HVS plane, scaled x5 with 50 %
// alpha and drifting over the dashboard (spike S-A in GPU_PLAN.md).
// Off by default; build with EXTRA_CFLAGS=-DHVS_TEST_PLANE=1 to see it.
#ifndef HVS_TEST_PLANE
#define HVS_TEST_PLANE 0
// Replace the main plane with buf (w x h XRGB8888, ARM physical < 1 GB,
// already in DRAM: clean caches first) scaled to full screen, and flip
// (returns once latched at vblank). buf = 0 restores the normal main plane
// on the next hvs_flip().
void hvs_present_scaled(const void *buf, unsigned int w, unsigned int h, unsigned int pitch);

// Guest layer (agent F, guest.c): a window buffer (w x h, ARM physical < 1 GB)
// at (x,y), per-pixel alpha if argb (else opaque), over a full-screen black
// scrim of fixed alpha scrim_a12 (0 = none); under the debug log and the
// mini-dash, or above them (above_overlays: microapps). buf = 0 removes it.
// Shown from the next flip (hvs_refresh()).
void hvs_set_guest(const void *buf, unsigned int w, unsigned int h, unsigned int pitch, int x, int y,
                   int argb, unsigned int scrim_a12, int above_overlays);

#endif

// Take the display over with our own HVS display list showing `buf` (ARM
// physical address < 1 GB, w x h XRGB8888, `pitch` bytes per line).
// Returns 1 if our list is live, 0 (firmware's list restored) otherwise.
// Re-show the current main plane with the current overlays (paused program).
void hvs_refresh(void);

int  hvs_init(const void *buf, unsigned int w, unsigned int h, unsigned int pitch);

// Show `buf` (already cleaned to DRAM): rewrite the idle dlist slot, point
// SCALER_DISPLISTx at it, wait until the HVS has latched it (next vblank).
void hvs_flip(const void *buf);
// fb.c's mailbox path showed buf (frame stats and screenshots still work).
void hvs_mailbox_frame(const void *buf);

// What the main plane shows now (for screenshots): the scaled source if one
// is set (GPU frames), else the last flipped dashboard buffer. Returns 0 and
// fills the outputs, or -1 if the HVS isn't ours. XRGB8888.
int  hvs_main_frame(const void **buf, unsigned int *w, unsigned int *h, unsigned int *pitch);
// Displayed frame rate (x10) and the longest frame interval (us) of the last
// ~1 s window, whoever presents (dashboard, shell, game). 0 fps if nothing
// was shown for 2 s (then frame_us_max = time since the last frame).
void hvs_frame_stats(unsigned int *fps_x10, unsigned int *frame_us_max);

// The planes on screen now, bottom to top (for composite screenshots): the
// main plane first (scaled to dw x dh), then the overlays. XRGB8888; alpha
// is plane-wide (alpha12 0..0xFFF), multiplied by pixel alpha when argb. overlay = the
// hvs_set_overlay index, -1 for the main plane. Returns the count, or -1 if
// the HVS isn't ours.
struct hvs_plane {
    const void *buf;
    unsigned int sw, sh, pitch;         // source
    int x, y;                           // on screen
    unsigned int dw, dh;                // size on screen
    unsigned int alpha12;
    int overlay;
    int argb;                           // straight per-pixel alpha
};
void hvs_game_inset(unsigned right);
int  hvs_planes(struct hvs_plane *p, int max);

// The real HDMI output (remote status): the channel, its mode, where our
// 1920x1080 screen sits in it and how it was fitted. Overlay coordinates
// stay in 1920x1080 space; the display list maps them.
enum { HVS_FIT_MAILBOX = 0, HVS_FIT_NATIVE = 1, HVS_FIT_BARS = 2, HVS_FIT_FILL = 3 };
struct hvs_output {
    int channel;                       // -1: mailbox framebuffer (firmware scales)
    unsigned int out_w, out_h;         // the channel's mode
    unsigned int vp_x, vp_y, vp_w, vp_h;   // our screen inside it
    int fit;                           // HVS_FIT_*
    unsigned int panel_w_mm, panel_h_mm;   // from the EDID, 0 = unknown
};
void hvs_output(struct hvs_output *o);

// Show `buf` (w x h XRGB8888, ARM physical < 1 GB, not cached or cleaned by
// the caller) as opaque unity overlay plane i (0/1 demos, 2 debug log, 3 mini-dash,
// 4 toast, 5 pointer, 6 system notice, 7 performance overlay, 8 guide panel) at (x,y), next flip.
void hvs_set_overlay(int i, const void *buf, unsigned int w, unsigned int h, unsigned int pitch,
                     int x, int y);
// Overlay i blends per pixel (ARGB, not premultiplied) instead of opaque.
// A plane that runs off the right edge is cropped (slot 4: toasts, toast.c).
void hvs_set_overlay_argb(int i, int on);
int  hvs_overlay_argb(int i);        // 1: overlay i blends per pixel (screenshots)
// Overlay i's rectangle as set (1), or 0 when it has no buffer.
int  hvs_overlay_rect(int i, int *x, int *y, unsigned int *w, unsigned int *h);
// Microseconds (counter time) when the last flip latched; 0 = none yet.
#include <stdint.h>
uint64_t hvs_last_latch_us(void);
// Counter ticks spent inside waiting flips (the wait for the vblank latch)
// since boot: the foreground's idle time, for the performance overlay.
uint64_t hvs_vblank_wait_ticks(void);
// Screen size (unchanged if the HVS isn't ours yet).
void hvs_screen_size(unsigned *w, unsigned *h);
void hvs_main_source(unsigned *w, unsigned *h);   // the program's picture before scaling (performance overlay)

// Replace the main plane with buf (w x h XRGB8888, ARM physical < 1 GB,
// already in DRAM: clean caches first) scaled to full screen, and flip
// (returns once latched at vblank). buf = 0 restores the normal main plane
// on the next hvs_flip().
void hvs_present_scaled(const void *buf, unsigned int w, unsigned int h, unsigned int pitch);

// Guest layer (agent F, guest.c): a window buffer (w x h, ARM physical < 1 GB)
// at (x,y), per-pixel alpha if argb (else opaque), over a full-screen black
// scrim of fixed alpha scrim_a12 (0 = none); under the debug log and the
// mini-dash, or above them (above_overlays: microapps). buf = 0 removes it.
// Shown from the next flip (hvs_refresh()).
void hvs_set_guest(const void *buf, unsigned int w, unsigned int h, unsigned int pitch, int x, int y,
                   int argb, unsigned int scrim_a12, int above_overlays);
// docs/modal-apps.md "Window glass": the guest window's glass, drawn between the scrim and
// the window while the window shows: buf (w x h ARGB, per-pixel alpha for
// its rounded corners; cleaned from the cache) at (x, y), unscaled. buf = 0
// removes it. Takes effect at the next flip.
void hvs_set_guest_backdrop(const void *buf, unsigned int w, unsigned int h, unsigned int pitch, int x, int y);

// Agent A: an app's display_commit plane set (appplane.h: checked and
// clipped), bottom to top, in place of the main plane; over a decoded YUV
// frame when yuv != 0 (USE_VDEC). n = 0 and no yuv: a black screen. Flips
// and returns once latched. The kernel's own planes (guest window, debug
// log, mini-dash, toasts, pointer) stay on top. hvs_present_scaled(0..)
// ends it at the next flip; hvs_release_app() ends it now (waits for the
// latch: the app's buffers can be freed after it).
struct app_plane_hw;
struct hvs_yuv;
void hvs_present_app(const struct app_plane_hw *p, int n, const struct hvs_yuv *yuv);
// PIN_COMMIT_NOWAIT: request the set for the next vblank and return; 1 = queued,
// 0 = shown by an ordinary waiting flip. One queued flip at a time: check
// hvs_flip_queued() (1 = still waiting for its vblank) before the next.
int  hvs_present_app_queue(const struct app_plane_hw *p, int n);
int  hvs_flip_queued(void);
void hvs_release_app(void);
// Agent D (liveview.c): composite the app's RGB planes as shown now into dst;
// -> planes used, 0 = none (dst untouched).
unsigned hvs_hold_compose(void *dst, unsigned w, unsigned h, unsigned stride);
// The same for planes that are not on screen as the main planes (a game
// running under the dashboard): laid out for the whole screen, into dst.
unsigned hvs_compose_planes(void *dst, unsigned w, unsigned h, unsigned stride, const struct app_plane_hw *p, int n);
void hvs_begin_recovery(void);  // clear main app state and refresh fallback at first recovery latch
// Agent D: the view set (hvsview.h, docs/live-view.md). A second plane set,
// laid out for the whole screen like an app's, shown inside a rectangle
// under or over the front program's planes: a held game's picture behind
// the dashboard's transparent hole. hvs_view_set gives the planes (n = 0:
// none); hvs_view_place the rectangle on the 1920x1080 screen (r = 0 or an
// empty one hides it), the alpha 0..255 and the order. Both take effect at
// the next flip of a program's plane set, so a shell that calls place and
// then commits changes its own picture and the view on the same vblank.
// hvs_view_place: 0, or HVSV_E_RECT / _SMALL / _LBM (nothing changes).
// The view ends at hvs_release_app().
struct hvs_view_rect;
int  hvs_view_available(void);          // 0 on the firmware's framebuffer
void hvs_view_set(const struct app_plane_hw *p, int n);
int  hvs_view_place(const struct hvs_view_rect *r, unsigned alpha255, int under);
int  hvs_view_shown(struct hvs_view_rect *r);
void hvs_view_min(unsigned *w, unsigned *h);   // the smallest rectangle the current set can be shown in
// Planes an app may show at once: APP_PLANES_MAX, 1 on the firmware's
// framebuffer (the HVS isn't ours).
int  hvs_app_planes_max(void);

#if USE_VDEC
// Show a decoded SAND128 YUV picture (src/kernel/vdec/hvs_yuv.h) as the
// main plane and flip; 0 = back to the normal plane on the next flip.
struct hvs_yuv;
void hvs_present_yuv(const struct hvs_yuv *p);
#endif

// Pinstant Duo (duo.c): the number of the last display list built, and of
// the one on screen (a list built later than a change carries it).
uint64_t hvs_build_seq(void);
uint64_t hvs_latched_seq(void);
#endif

// hvs.c - our own HVS (Hardware Video Scaler) display list on the BCM2711.
//
// The firmware sets up HDMI, the pixel valve and an HVS channel showing its
// mailbox framebuffer. We leave all of that alone and only replace the
// channel's display list (dlist): a list of planes in the HVS's own dlist
// SRAM that it composites every scanline. Page flipping is one register
// write (SCALER_DISPLISTx); scaling and alpha are free.
//
// Register offsets, dlist word layouts, the PPF scaler setup and the
// Mitchell-Netravali filter kernel come from Linux drivers/gpu/drm/vc4
// (vc4_regs.h, vc4_plane.c vc4_plane_mode_set() HVS5 branch, vc4_hvs.c),
// GPL-2.0 like this project. BCM2711 = "HVS5" / VC4_GEN_5 there.

#include "perf_overlay.h"
#include "dev_overlay.h"
#include "guide_ov.h"
extern void osk_ov_prepare(void) __attribute__((weak));   // osk_ov.c (host tests go without)
#include "hvs.h"
#include "io.h"
#include "kernel.h"
#include "dbg.h"
#include "fb.h"
#include "mb.h"
#include <string.h>
#include "draw.h"
#include "sine.h"
#include "appplane.h"         // the app's plane set (agent A)
#include "display_hold.h"
#include "boot_motion.h"
#include "hvsview.h"
#include "scene.h"          // the view set (agent D)
#include "fg.h"

// DT bcm2711.dtsi: hvs@7e400000, reg size 0x8000. Bus 0x7exxxxxx is ARM
// 0xFExxxxxx in the firmware's default low-peripheral mode (io.h).
#define HVS_BASE            (PERIPHERAL_BASE + 0x400000)
#define SCALER_DISPCTRL     (HVS_BASE + 0x00)      // bit31: HVS enabled
#define SCALER_DISPSTAT     (HVS_BASE + 0x04)
#define SCALER_DISPLIST(x)  (HVS_BASE + 0x20 + 4 * (x))   // next dlist (word offset)
#define SCALER_DISPLACT(x)  (HVS_BASE + 0x30 + 4 * (x))   // dlist being shown
#define SCALER_DISPCTRLX(x) (HVS_BASE + 0x40 + 0x10 * (x))
#define SCALER_DISPSTATX(x) (HVS_BASE + 0x48 + 0x10 * (x))
#define DISPCTRLX_ENABLE    (1u << 31)
#define DISPCTRL5_W(v)      (((v) >> 16) & 0x1FFF)        // SCALER5_DISPCTRLX_WIDTH
#define DISPCTRL5_H(v)      ((v) & 0x1FFF)                // SCALER5_DISPCTRLX_HEIGHT

// Dlist SRAM: SCALER5_DLIST_START 0x4000, 16 KB = 4096 words. Linux leaves
// the first HVS_BOOTLOADER_DLIST_END (32) words to the firmware; we also
// stay clear of wherever the firmware's live list is (checked at init).
#define DLIST               ((volatile unsigned int *)(HVS_BASE + 0x4000))
#define DLIST_WORDS         4096

// Control word 0
#define CTL0_END            (1u << 31)
#define CTL0_VALID          (1u << 30)
#define CTL0_SIZE(n)        ((unsigned int)(n) << 24)
#define CTL0_ORDER_ARGB     (2u << 13)       // HVS_PIXEL_ORDER_ARGB (hvs5)
#define CTL0_FMT_RGBA8888   7u               // HVS_PIXEL_FORMAT_RGBA8888
#define CTL0_SCL_PPF_PPF    0u               // SCL0/SCL1 = H_PPF_V_PPF
#define CTL5_UNITY          (1u << 15)       // SCALER5_CTL0_UNITY
#define CTL5_ALPHA_EXPAND   (1u << 12)
#define CTL5_RGB_EXPAND     (1u << 11)
// Control word 2: fixed (plane-wide) alpha, 12 bits
#define CTL2_ALPHA_FIXED    (1u << 30)       // SCALER5_CTL2_ALPHA_MODE_FIXED
#define CTL2_ALPHA_MIX      (1u << 28)       // SCALER5_CTL2_ALPHA_MIX: pixel alpha x plane alpha
#define CTL2_ALPHA(a12)     ((unsigned int)(a12) << 4)
// Position words
#define POS0(x, y)          ((unsigned int)(x) | ((unsigned int)(y) << 16))
#define POS1(w, h)          ((unsigned int)(w) | ((unsigned int)(h) << 16))
#define POS2(w, h)          ((unsigned int)(w) | ((unsigned int)(h) << 16))
#define CONTEXT             0xC0C0C0C0u      // HVS-owned scratch words
// PPF (polyphase) scaler word
#define PPF_AGC             (1u << 30)

// ARM physical (< 1 GB) -> bus address. The 0xC0000000 alias bypasses the
// VC L2 cache (BCM2711 DT dma-ranges map bus 0xC0000000 to phys 0); it is
// the alias the mailbox hands out for its own framebuffer too.
#define BUS(p)              ((unsigned int)((unsigned long)(p) | 0xC0000000UL))

// Mitchell-Netravali B=C=1/3 kernel (vc4_hvs.c): 16 9-bit coefficients
// packed 3 per word; uploaded as 6 words then the first 5 mirrored.
#define PPF_WORD(c0, c1, c2) ((((c0) & 0x1ff) << 0) | (((c1) & 0x1ff) << 9) | (((c2) & 0x1ff) << 18))
static const unsigned int mitchell[6] = {
    PPF_WORD(0, -2, -6), PPF_WORD(-8, -10, -8), PPF_WORD(-3, 2, 18),
    PPF_WORD(50, 82, 119), PPF_WORD(155, 187, 213), PPF_WORD(227, 227, 0),
};
#define KERNEL_WORDS 11
// Nearest-neighbour kernel (vc4_hvs.c nearest_neighbour_kernel), right after
// the Mitchell one in dlist SRAM: PIN_FILTER_NEAREST app planes.
static const unsigned int nearest[6] = {
    PPF_WORD(0, 0, 0), PPF_WORD(0, 0, 0), PPF_WORD(0, 0, 1),
    PPF_WORD(1, 1, 1), PPF_WORD(255, 255, 255), PPF_WORD(255, 255, 0),
};
#define KERNELS_WORDS 32                    // both kernels, before the two slots

// --- the test plane (spike S-A) ---
#define TP_W 320
#define TP_H 200
#define TP_SCALE 5
#define TP_PITCH (TP_W * 4)
#if HVS_TEST_PLANE
static unsigned int __attribute__((aligned(4096), section(".fbmem"))) tp[TP_W * TP_H];
#endif
// LBM (line buffer) words for the vertically scaled plane: vc4_plane.c
// __vc4_lbm_size(): src width * 16 bytes, /4 per hvs5 word, align 64.
// The firmware's own unity plane needs none; we take a block mid-LBM
// (60k words on hvs5).
#define TP_LBM_START 16384

static int ch = -1;                        // HVS channel driving HDMI
static unsigned int fw_list;               // firmware's dlist (restored on failure)
static unsigned int kern_off, slot_off[2];  // our words in dlist SRAM
static int slot;                           // slot written last
static unsigned int scr_w, scr_h, scr_pitch;
static unsigned int last_written;
static int fights, timeouts;
static int boot_backings_retired;
static int recovery_seed_pending;
static uint64_t t0;

// Viewport (agent E). Everything is laid out on a scr_w x scr_h (1920x1080)
// screen. When the channel's real mode differs (a TV on HDMI1 ignores the
// HDMI0-only config.txt lines and runs its preferred mode, 2560x1080 on
// one), that screen is shown inside out_w x out_h at (vp_x, vp_y), size
// vp_w x vp_h, aspect kept, black bars around it (a full-screen black
// plane first). Same size: unity planes shifted by the offset. Other size:
// every plane goes through the scaler, with its own line buffer (LBM).
static unsigned int out_w, out_h, vp_x, vp_y, vp_w, vp_h;
static int vp_scaled, vp_bars, vp_fit;
static unsigned int panel_w, panel_h;      // EDID panel size, mm (0 = unknown)
static unsigned int lbm_next;             // next free LBM word while building a scaled list
#define LBM_WORDS   57344                  // hvs5 has ~60k words of LBM
#define BAR_LBM     (TP_LBM_START + 8192 + 1024)   // bars' tiny line buffer (unscaled viewport)
#define SLOT_WORDS  400                    // dlist words per slot (scaled planes are 17 each). Worst case
                                           // (agent A): bars 17 + YUV 32 + 4 app planes 68 + guest 34 +
                                           // overlays 2..4 51 + notice 17 + performance 17 + pointer 17 + end 1 = 254,
                                           // + the view set (agent D), 4 planes of up to 18 = 72: 326, + the guide
                                           // panel 17 (guide_ov.c): 343, + the on-screen keyboard 17 (osk_ov.c): 360, + the transfer card 17 (xfer.c): 377,
                                           // + the guest window's glass 17 (docs/modal-apps.md "Window glass"): 394. Two slots and
                                           // the kernels (32) are 832 words; the smaller of our two possible blocks
                                           // (3072..4095, hvs_init) holds 1024.

// Extra unity plane on top (hvs_set_overlay), e.g. the V3D's output.
#define NOV 12                 // 0,1 demo; 2 log; 3 mini-dash; 4 toast; 5 pointer; 6 system-card notice; 7 performance overlay; 8 guide panel; 9 keyboard; 10 dev-build tag; 11 transfer card
#define OV_POINTER 5
#define OV_NOTICE 6
#define OV_FPS 7
#define OV_GUIDE 8             // guide_ov.c: a pinned guide, over the game and under everything else
#define OV_DEVVER 10           // dev_overlay.c: the developer-build version tag, bottom-right
#define OV_XFER 11             // xfer.c: the transfer card, with the toasts
#define OV_OSK 9               // osk_ov.c: the on-screen keyboard, over the program, its guest window and the mini-dash
static const void *ov_buf[NOV];
static unsigned int ov_w[NOV], ov_h[NOV], ov_pitch[NOV];
static int ov_x[NOV], ov_y[NOV];
static unsigned char ov_argb[NOV];       // per-pixel alpha (hvs_set_overlay_argb)
static uint64_t t_latch;                 // counter value at the last latched flip (agent F: bgsched)
// Performance overlay (perf_overlay.h): a counted main-plane frame whose
// latch has not been seen yet, and the time spent waiting for latches.
static int fr_pending;
static uint64_t wait_ticks;
// Pinstant Duo (duo.c): every display list built gets a number; the number
// of the list the HVS has latched follows (hvs_latched_seq), so a program whose
// planes ride in the next list knows when its buffer is on screen.
static volatile uint64_t build_seq, latched_seq_v, slot_seq[2];
static unsigned slot_off_seq(void);
static void latched(void)
{
    unsigned s = slot_off_seq();
    if (s < 2 && slot_seq[s] > latched_seq_v) latched_seq_v = slot_seq[s];
    t_latch = read_cntpct();
    if (fr_pending) { fr_pending = 0; perf_overlay_frame_latched(t_latch); }
}
uint64_t hvs_vblank_wait_ticks(void) { return __atomic_load_n(&wait_ticks, __ATOMIC_RELAXED); }

// Plane: unity-scaled opaque XRGB buffer (w x h) at (x,y). 8 words.
static int raw_scaled(volatile unsigned int *d, const void *buf, int x, int y,
                      unsigned int sw, unsigned int sh, unsigned int sp,
                      unsigned int dw, unsigned int dh, unsigned int a12);

static int raw_unity(volatile unsigned int *d, const void *buf, int x, int y,
                     unsigned int w, unsigned int h, unsigned int pitch_)
{
    int n = 0;
    d[n++] = CTL0_VALID | CTL0_SIZE(8) | CTL0_ORDER_ARGB | CTL0_FMT_RGBA8888 |
             CTL5_UNITY | CTL5_ALPHA_EXPAND | CTL5_RGB_EXPAND;
    d[n++] = POS0(x, y);
    d[n++] = CTL2_ALPHA_FIXED | CTL2_ALPHA(0xFFF);
    d[n++] = POS2(w, h);
    d[n++] = CONTEXT;
    d[n++] = BUS(buf);
    d[n++] = CONTEXT;                       // pointer context
    d[n++] = pitch_;                        // SCALER_SRC_PITCH
    return n;
}

// A plane at logical (x,y) on the 1920x1080 screen, src sw x sh shown dw x dh,
// through the viewport. 0 words if nothing of it is left to show.
static int plane_vp(volatile unsigned int *d, const void *buf, int x, int y,
                    unsigned int sw, unsigned int sh, unsigned int sp,
                    unsigned int dw, unsigned int dh, unsigned int a12, unsigned int lbm)
{
    if (!vp_scaled) {
        x += (int)vp_x; y += (int)vp_y;
        if (sw == dw && sh == dh && a12 == 0xFFF) return raw_unity(d, buf, x, y, sw, sh, sp);
        int n = raw_scaled(d, buf, x, y, sw, sh, sp, dw, dh, a12);
        d[9] = lbm;
        return n;
    }
    unsigned int x0 = vp_x + (unsigned int)x * vp_w / scr_w, x1 = vp_x + ((unsigned int)x + dw) * vp_w / scr_w;
    unsigned int y0 = vp_y + (unsigned int)y * vp_h / scr_h, y1 = vp_y + ((unsigned int)y + dh) * vp_h / scr_h;
    unsigned int need = (sw * 4 + 63) & ~63u;
    if (x1 <= x0 || y1 <= y0 || lbm_next + need > LBM_WORDS) return 0;
    int n = raw_scaled(d, buf, (int)x0, (int)y0, sw, sh, sp, x1 - x0, y1 - y0, a12);
    d[9] = lbm_next;
    lbm_next += need;
    return n;
}

static int plane_unity_at(volatile unsigned int *d, const void *buf, int x, int y,
                          unsigned int w, unsigned int h, unsigned int pitch_)
{
    return plane_vp(d, buf, x, y, w, h, pitch_, w, h, 0xFFF, 0);
}

static int plane_unity(volatile unsigned int *d, const void *buf)
{
    return plane_unity_at(d, buf, 0, 0, scr_w, scr_h, scr_pitch);
}

void hvs_set_overlay(int i, const void *buf, unsigned int w, unsigned int h, unsigned int pitch_,
                     int x, int y)
{
    if (i < 0 || i >= NOV) return;
    ov_w[i] = w; ov_h[i] = h; ov_pitch[i] = pitch_; ov_x[i] = x; ov_y[i] = y;
    ov_buf[i] = buf;                        // shown from the next flip on
}

void hvs_set_overlay_argb(int i, int on) { if (i >= 0 && i < NOV) ov_argb[i] = (unsigned char)(on != 0); }
int hvs_overlay_rect(int i, int *x, int *y, unsigned int *w, unsigned int *h)
{
    if (i < 0 || i >= NOV || !ov_buf[i]) return 0;
    *x = ov_x[i]; *y = ov_y[i]; *w = ov_w[i]; *h = ov_h[i];
    return 1;
}
int  hvs_overlay_argb(int i) { return i >= 0 && i < NOV && ov_argb[i]; }

// Overlay i as a unity plane; one that runs off the right edge is cropped
// (toasts slide in from there). 0 words if it isn't on screen.
static int plane_overlay(volatile unsigned int *d, int i)
{
    if (!ov_buf[i] || ov_x[i] < 0 || ov_y[i] < 0 || ov_y[i] + (int)ov_h[i] > (int)scr_h || ov_x[i] >= (int)scr_w)
        return 0;
    unsigned int w = ov_w[i];
    if (ov_x[i] + (int)w > (int)scr_w) w = scr_w - (unsigned int)ov_x[i];
    int n = plane_unity_at(d, ov_buf[i], ov_x[i], ov_y[i], w, ov_h[i], ov_pitch[i]);
    if (ov_argb[i] && n) d[2] = CTL2_ALPHA(0xFFF);   // alpha mode 0: per pixel
    return n;
}

// vc4_plane.c vc4_write_ppf() for channel 0, src_x/src_y = 0:
// scale = src(16.16)/dst with the LSB cleared, phase = -1/2 pixel (6 bits).
static unsigned int ppf_word(unsigned int src, unsigned int dst)
{
    unsigned int s16 = src << 16;
    unsigned int scale = (s16 / dst) & ~1u;
    int offset = -(1 << 6 >> 1);
    int offset2 = (int)(s16 - dst * scale) >> (16 - 6);
    int phase = offset + (offset2 >> 1);
    if (phase >= 1 << 6) phase = (1 << 6) - 1;
    return PPF_AGC | (scale << 8) | ((unsigned int)phase & 0x7F);
}

// Plane: sw x sh buffer (pitch sp) scaled to (dw x dh) at (x,y), fixed
// alpha a12 (0..0xFFF), both axes through the PPF scaler. 17 words.
static int raw_scaled(volatile unsigned int *d, const void *buf, int x, int y,
                      unsigned int sw, unsigned int sh, unsigned int sp,
                      unsigned int dw, unsigned int dh, unsigned int a12)
{
    int n = 0;
    d[n++] = CTL0_VALID | CTL0_SIZE(17) | CTL0_ORDER_ARGB | CTL0_FMT_RGBA8888 |
             (CTL0_SCL_PPF_PPF << 5) | (CTL0_SCL_PPF_PPF << 8) |
             CTL5_ALPHA_EXPAND | CTL5_RGB_EXPAND;
    d[n++] = POS0(x, y);
    d[n++] = CTL2_ALPHA_FIXED | CTL2_ALPHA(a12);
    d[n++] = POS1(dw, dh);
    d[n++] = POS2(sw, sh);
    d[n++] = CONTEXT;
    d[n++] = BUS(buf);
    d[n++] = CONTEXT;
    d[n++] = sp;
    d[n++] = TP_LBM_START;                  // LBM base
    d[n++] = ppf_word(sw, dw);              // H-PPF
    d[n++] = ppf_word(sh, dh);              // V-PPF
    d[n++] = CONTEXT;                       // V-PPF context
    for (int i = 0; i < 4; i++) d[n++] = kern_off;   // kernel ptr: HPPF/VPPF x2
    return n;
}

static int plane_scaled(volatile unsigned int *d, const void *buf, int x, int y,
                        unsigned int sw, unsigned int sh, unsigned int sp,
                        unsigned int dw, unsigned int dh, unsigned int a12)
{
    return plane_vp(d, buf, x, y, sw, sh, sp, dw, dh, a12, TP_LBM_START);
}

// Guest layer (agent F, guest.c: modal apps over the dashboard, microapps in
// the mini-dash): an optional full-screen black scrim (fixed alpha), then one
// window buffer, per-pixel alpha when argb. Below or above overlays 2/3.
static const void *g_buf;
static unsigned int g_w, g_h, g_pitch, g_scrim;
static int g_x, g_y, g_argb, g_above;
static unsigned int __attribute__((aligned(64), section(".fbmem"))) g_black[16 * 16];
#define G_LBM_START (TP_LBM_START + 8192)        // the scrim's (tiny) line buffer, clear of the main plane's

static const void *gb_buf;                       // docs/modal-apps.md "Window glass": the window's glass
static unsigned int gb_w, gb_h, gb_pitch;
static int gb_x, gb_y;
void hvs_set_guest_backdrop(const void *buf, unsigned int w, unsigned int h, unsigned int pitch_, int x, int y)
{
    gb_buf = buf; gb_w = buf ? w : 0; gb_h = buf ? h : 0; gb_pitch = pitch_; gb_x = x; gb_y = y;
}
static int backdrop_on(void)
{
    return gb_buf && gb_w && gb_h && gb_x >= 0 && gb_y >= 0 &&
           gb_x + (int)gb_w <= (int)scr_w && gb_y + (int)gb_h <= (int)scr_h;
}

void hvs_set_guest(const void *buf, unsigned int w, unsigned int h, unsigned int pitch_, int x, int y,
                   int argb, unsigned int scrim_a12, int above_overlays)
{
    g_buf = buf; g_w = w; g_h = h; g_pitch = pitch_; g_x = x; g_y = y;
    g_argb = argb; g_scrim = buf ? scrim_a12 : 0; g_above = above_overlays;
}

static int plane_guest(volatile unsigned int *d)
{
    int n = 0;
    if (g_scrim) {
        n += plane_vp(d, g_black, 0, 0, 16, 16, 16 * 4, scr_w, scr_h, g_scrim, G_LBM_START);
    }
    if (g_buf && backdrop_on()) {                   // the window's glass, under it
        int k = plane_unity_at(d + n, gb_buf, gb_x, gb_y, gb_w, gb_h, gb_pitch);
        if (k) d[n + 2] = CTL2_ALPHA(0xFFF);        // per pixel: its rounded corners
        n += k;
    }
    if (g_buf && g_x >= 0 && g_y >= 0 && g_x + (int)g_w <= (int)scr_w && g_y + (int)g_h <= (int)scr_h) {
        int k = plane_unity_at(d + n, g_buf, g_x, g_y, g_w, g_h, g_pitch);
        if (g_argb && k) d[n + 2] = CTL2_ALPHA(0xFFF);   // alpha mode 0 = per pixel (pipeline)
        n += k;
    }
    return n;
}

// Full-screen source replacing the main plane (hvs_present_scaled).
static const void *main_src;
static unsigned int main_w, main_h, main_pitch;

static unsigned game_inset;
void hvs_game_inset(unsigned right) { game_inset = right; }

static int plane_bars(volatile unsigned int *d)
{
    if (!vp_bars && !game_inset) return 0;                 // the viewport fills the screen
    lbm_next = 0;
    int n = raw_scaled(d, g_black, 0, 0, 16, 16, 16 * 4, out_w, out_h, 0xFFF);
    d[9] = vp_scaled ? 0 : BAR_LBM;
    lbm_next = 64;
    return n;
}
// The app's plane set (agent A, appplane.c / abi.c display_commit): up to
// APP_PLANES_MAX RGB planes, already checked and clipped to the screen,
// bottom to top, in place of the main plane (or over a decoded YUV frame).
// Their line buffers start at LBM word 0 (APP_LBM_WORDS, below the scrim's).
static struct app_plane_hw ap[APP_PLANES_MAX];
static int n_ap;

static int plane_app(volatile unsigned int *d, const struct app_plane_hw *a)
{
    const void *buf = (const void *)(unsigned long)a->addr;
    int n = plane_vp(d, buf, a->x, a->y, a->sw, a->sh, a->pitch, a->dw, a->dh, 0xFFF, a->lbm);
    if (!n) return 0;
    if (n == 17 && a->nearest)
        for (int i = 13; i < 17; i++) d[i] = kern_off + KERNEL_WORDS;
    d[2] = a->argb ? CTL2_ALPHA(a->a12) | (a->a12 != 0xFFF ? CTL2_ALPHA_MIX : 0)   // mode 0: per pixel
                   : CTL2_ALPHA_FIXED | CTL2_ALPHA(a->a12);
    return n;
}

static int planes_app(volatile unsigned int *d)
{
    int n = 0;
    for (int i = 0; i < n_ap; i++) n += plane_app(d + n, &ap[i]);
    return n;
}

// ---- the view set (agent D, hvsview.c): a held game's picture, laid out for
// the whole screen and shown inside a rectangle, under or over the front
// program's planes. Set by hvs_view_set / hvs_view_place, shown from the
// next flip of a program's plane set (not over the kernel's own dashboard
// fallback, nor a decoded video frame). Line buffers: its own block above
// the decoder's, or the running allocation when the viewport scales.
#define VIEW_LBM_START 40960
static struct app_plane_hw view_in[APP_PLANES_MAX];
static int view_n, view_on, view_under;
static struct hvs_view_rect view_r;
static unsigned view_alpha;

// The view's planes on the real output (through the viewport), or in
// 1920x1080 screen space (screenshots, the release copy).
static int layout(const struct app_plane_hw *in, int count, struct hvs_view_rect rect, unsigned alpha,
                  struct hvs_view_plane *out, int screen_space, uint32_t lbm_base, uint32_t lbm_cap)
{
    struct hvs_view_rect r = rect;
    unsigned ow = scr_w, oh = scr_h;
    if (!screen_space) {
        ow = out_w; oh = out_h;
        if (!vp_scaled) { r.x += (int32_t)vp_x; r.y += (int32_t)vp_y; }
        else {
            unsigned x0 = vp_x + (unsigned)rect.x * vp_w / scr_w, x1 = vp_x + ((unsigned)rect.x + rect.w) * vp_w / scr_w;
            unsigned y0 = vp_y + (unsigned)rect.y * vp_h / scr_h, y1 = vp_y + ((unsigned)rect.y + rect.h) * vp_h / scr_h;
            r.x = (int32_t)x0; r.y = (int32_t)y0; r.w = x1 - x0; r.h = y1 - y0;
        }
    }
    return hvsview_map(in, count, scr_w, scr_h, &r, ow, oh, alpha, lbm_base, lbm_cap, out);
}

static int view_layout(struct hvs_view_plane *out, int screen_space, uint32_t base, uint32_t cap)
{
    if (!view_on || !view_n) return 0;
    return layout(view_in, view_n, view_r, view_alpha, out, screen_space, base, cap);
}

static int game_layout(struct hvs_view_plane *out, int screen_space)
{
    struct hvs_view_rect r;
    if (!game_inset || !n_ap || !main_src || !hvsview_beside(scr_w, scr_h, game_inset, &r)) return 0;
    // The black matte owns the first 64 words on scaled outputs.
    uint32_t base = vp_scaled ? 64 : 0;
    int n = layout(ap, n_ap, r, 255, out, 0, base, APP_LBM_WORDS - base);
    if (n <= 0 || !screen_space) return n;
    return layout(ap, n_ap, r, 255, out, 1, 0, ~0u);
}

static int emit_layout(volatile unsigned int *d, const struct hvs_view_plane *v, int m)
{
    int n = 0;
    for (int i = 0; i < m; i++) {
        uint32_t w[HVSV_PLANE_WORDS_MAX];
        int k = hvsview_words(w, &v[i], kern_off, kern_off + KERNEL_WORDS);
        for (int j = 0; j < k; j++) d[n + j] = w[j];
        n += k;
        if (vp_scaled) lbm_next += v[i].lbm_words;
    }
    return n;
}

static int planes_view(volatile unsigned int *d)
{
    struct hvs_view_plane v[APP_PLANES_MAX];
    uint32_t base = vp_scaled ? lbm_next : VIEW_LBM_START;
    return emit_layout(d, v, view_layout(v, 0, base, LBM_WORDS - base));
}

static int planes_game(volatile unsigned int *d)
{
    struct hvs_view_plane v[APP_PLANES_MAX];
    int n = game_layout(v, 0);
    return n > 0 ? emit_layout(d, v, n) : planes_app(d);
}

// The view set as screenshot planes, in screen space (overlay = -3).
static int capture_view(struct hvs_plane *p, int n, int max)
{
    struct hvs_view_plane v[APP_PLANES_MAX];
    int m = view_layout(v, 1, 0, ~0u);
    for (int i = 0; i < m && n < max; i++)
        p[n++] = (struct hvs_plane){ (const void *)(uintptr_t)v[i].addr, v[i].sw, v[i].sh, v[i].pitch,
                                     v[i].x, v[i].y, v[i].dw, v[i].dh, v[i].a12, -3, v[i].argb };
    return n;
}

int hvs_view_available(void) { return ch >= 0; }

void hvs_view_set(const struct app_plane_hw *p, int n)
{
    if (n < 0 || !p) n = 0;
    if (n > APP_PLANES_MAX) n = APP_PLANES_MAX;
    for (int i = 0; i < n; i++) view_in[i] = p[i];
    view_n = n;
    if (!n) view_on = 0;
}

int hvs_view_place(const struct hvs_view_rect *r, unsigned alpha255, int under)
{
    if (!r || !r->w || !r->h) { view_on = 0; return 0; }
    if (ch < 0 || !view_n) return HVSV_E_RECT;
    struct hvs_view_rect old_r = view_r;
    unsigned old_a = view_alpha;
    int old_on = view_on;
    view_r = *r; view_alpha = alpha255; view_on = 1;
    if ((uint64_t)r->x + r->w > scr_w || (uint64_t)r->y + r->h > scr_h || r->x < 0 || r->y < 0) {
        view_r = old_r; view_alpha = old_a; view_on = old_on;
        return HVSV_E_RECT;
    }
    struct hvs_view_plane v[APP_PLANES_MAX];
    // checked as build() will lay it out (after a main plane's worth of line buffer when the viewport scales)
    uint32_t base = vp_scaled ? 8192 : VIEW_LBM_START;
    int m = view_layout(v, 0, base, LBM_WORDS - base);
    if (m < 0) { view_r = old_r; view_alpha = old_a; view_on = old_on; return m; }
    view_under = under != 0;
    return 0;
}

int hvs_view_shown(struct hvs_view_rect *r)
{
    if (!view_on || !view_n) return 0;
    if (r) *r = view_r;
    return 1;
}

void hvs_view_min(unsigned *w, unsigned *h)
{
    unsigned mw = 1, mh = 1;
    for (int i = 0; i < view_n; i++) {               // each plane may shrink by HVSV_MAX_SHRINK at most
        unsigned nw = (unsigned)(((uint64_t)view_in[i].sw * scr_w + (uint64_t)view_in[i].dw * HVSV_MAX_SHRINK - 1) / ((uint64_t)view_in[i].dw * HVSV_MAX_SHRINK));
        unsigned nh = (unsigned)(((uint64_t)view_in[i].sh * scr_h + (uint64_t)view_in[i].dh * HVSV_MAX_SHRINK - 1) / ((uint64_t)view_in[i].dh * HVSV_MAX_SHRINK));
        if (nw > mw) mw = nw;
        if (nh > mh) mh = nh;
    }
    // viewport scaling shrinks a little more: keep a margin
    *w = mw + mw / 4 + 1; *h = mh + mh / 4 + 1;
}

#if USE_VDEC
// Decoded video (agent H, src/kernel/vdec/): a SAND128 YUV plane replacing
// the main plane, set by hvs_present_yuv(). LBM block above the scaled
// RGB plane's (TP_LBM_START, <= 16k words).
#include "vdec/hvs_yuv.h"
#define VDEC_LBM_START 32768
static struct hvs_yuv main_yuv;
static int main_is_yuv;
#endif

static void build(int s, const void *buf)
{
    slot_seq[s & 1] = ++build_seq;                   // Pinstant Duo: what this list carries (hvs_latched_seq)
    perf_overlay_prepare();
    dev_overlay_prepare();
    guide_ov_prepare();
    if (osk_ov_prepare) osk_ov_prepare();
    volatile unsigned int *d = DLIST + slot_off[s];
#if USE_VDEC
    if (main_is_yuv) {
        // the decoded frame in 1920x1080 screen coordinates, mapped into
        // the TV's mode like the RGB planes, then the same overlays on top
        lbm_next = 0;
        d += plane_bars(d);
        struct hvs_yuv y = main_yuv;
        y.kernel_off = kern_off;
        y.lbm_base = VDEC_LBM_START;
        if (vp_scaled) {
            unsigned int x0 = vp_x + (unsigned int)y.dst_x * vp_w / scr_w, x1 = vp_x + ((unsigned int)y.dst_x + y.dst_w) * vp_w / scr_w;
            unsigned int y0 = vp_y + (unsigned int)y.dst_y * vp_h / scr_h, y1 = vp_y + ((unsigned int)y.dst_y + y.dst_h) * vp_h / scr_h;
            y.dst_x = (int32_t)x0; y.dst_y = (int32_t)y0; y.dst_w = x1 - x0; y.dst_h = y1 - y0;
        } else {
            y.dst_x += (int32_t)vp_x; y.dst_y += (int32_t)vp_y;
        }
        int n = hvs_yuv_plane((volatile uint32_t *)d, &y);
        n += planes_app(d + n);                     // agent A: the app's RGB planes over its video
        n += plane_overlay(d + n, OV_GUIDE);
        if (!g_above) n += plane_guest(d + n);
        for (int i = 2; i < OV_POINTER; i++)
            n += plane_overlay(d + n, i);
        n += plane_overlay(d + n, OV_XFER);
        if (g_above) n += plane_guest(d + n);
        n += plane_overlay(d + n, OV_OSK);
        n += plane_overlay(d + n, OV_NOTICE);
        n += plane_overlay(d + n, OV_DEVVER);
        n += plane_overlay(d + n, OV_FPS);
        n += plane_overlay(d + n, OV_POINTER);
        d[n] = CTL0_END;
        return;
    }
#endif
    lbm_next = 0;
    d += plane_bars(d);
    if (main_src) {                         // e.g. a game's GPU-rendered frame
        int n = view_under ? planes_view(d) : 0;   // agent D: a held game's picture behind the dashboard's hole
        n += n_ap ? planes_game(d + n)       // agent A: the app's plane set
              : main_w == scr_w && main_h == scr_h
              ? plane_unity_at(d + n, main_src, 0, 0, main_w, main_h, main_pitch)
              : plane_scaled(d + n, main_src, 0, 0, main_w, main_h, main_pitch, scr_w, scr_h, 0xFFF);
        if (!view_under) n += planes_view(d + n);
        n += plane_overlay(d + n, OV_GUIDE);      // a pinned guide (guide_ov.c) over the game
        if (!g_above) n += plane_guest(d + n);   // agent F: modal app window over the frame
        for (int i = 2; i < OV_POINTER; i++)  // debug log, the mini-dash, toasts, over the frame
            n += plane_overlay(d + n, i);
        n += plane_overlay(d + n, OV_XFER);
        if (g_above) n += plane_guest(d + n);    // agent F: microapp window over the mini-dash
        n += plane_overlay(d + n, OV_OSK);       // the on-screen keyboard (osk_ov.c)
        n += plane_overlay(d + n, OV_NOTICE);
        n += plane_overlay(d + n, OV_DEVVER);
        n += plane_overlay(d + n, OV_FPS);
        n += plane_overlay(d + n, OV_POINTER);   // agent F: the pointer over everything
        d[n] = CTL0_END;
        return;
    }
    int n = plane_unity(d, buf);
#if HVS_TEST_PLANE
    // Drift the scaled plane around inside the screen (start must be >= 0).
    long ms = (long)((read_cntpct() - t0) * 1000 / read_cntfrq());
    int dw = TP_W * TP_SCALE, dh = TP_H * TP_SCALE;
    int mx = (int)scr_w - dw, my = (int)scr_h - dh;
    int x = mx / 2 + sine[(ms / 16) & 255] * (mx / 2) / 1000;
    int y = my / 2 + sine[((ms / 11) + 64) & 255] * (my / 2) / 1000;
    if (mx >= 0 && my >= 0)
        n += plane_scaled(d + n, tp, x, y, TP_W, TP_H, TP_PITCH, dw, dh, 0x800);   // ~50 % alpha
#endif
    if (!g_above) n += plane_guest(d + n);
    for (int i = 0; i < OV_POINTER; i++)
        n += plane_overlay(d + n, i);
    n += plane_overlay(d + n, OV_XFER);
    if (g_above) n += plane_guest(d + n);
    n += plane_overlay(d + n, OV_OSK);
    n += plane_overlay(d + n, OV_NOTICE);
    n += plane_overlay(d + n, OV_DEVVER);
    n += plane_overlay(d + n, OV_FPS);
    n += plane_overlay(d + n, OV_POINTER);    // agent F: the pointer over everything
    d[n] = CTL0_END;
}

// A flip requested by flip_nowait() that has not been seen latched yet.
static unsigned queued_off;
static uint64_t queued_deadline;
// 1 while that flip still waits for its vblank. Reasserts a request the
// firmware displaced and gives up after the same bound as a waiting flip.
static int flip_queued(void)
{
    unsigned off = queued_off;
    if (!off) return 0;
    if (mmio_read(SCALER_DISPLACT(ch)) == off && mmio_read(SCALER_DISPLIST(ch)) == off) {
        queued_off = 0;
        latched();
        return 0;
    }
    if (expired(queued_deadline)) {
        queued_off = 0;
        if (timeouts++ < 8) dbg_loghex("hvs: queued flip timeout, DISPLACT ", mmio_read(SCALER_DISPLACT(ch)));
        return 0;
    }
    if (mmio_read(SCALER_DISPLIST(ch)) != off) mmio_write(SCALER_DISPLIST(ch), off);
    return 1;
}
static void flip_settle(void) { while (flip_queued()) ; }
static unsigned slot_off_seq(void)
{
    if (ch < 0) return 2;
    unsigned a = mmio_read(SCALER_DISPLACT(ch));
    return a == slot_off[0] ? 0 : a == slot_off[1] ? 1 : 2;
}
uint64_t hvs_build_seq(void) { return build_seq; }
uint64_t hvs_latched_seq(void) { return latched_seq_v; }

// Never overwrite the list that is actually scanning out, including after
// a previous latch timeout. The last requested slot is not proof of a latch.
static int inactive_slot(void)
{
    flip_settle();                           // nor one that is requested and may latch while it is rewritten
    unsigned active = mmio_read(SCALER_DISPLACT(ch));
    if (active == slot_off[0]) return 1;
    if (active == slot_off[1]) return 0;
    return slot ^ 1;
}

// Request a flip without waiting for it (PIN_COMMIT_NOWAIT). Only one may be
// outstanding: the other slot is scanning out and this one may latch at any
// moment, so neither can be rebuilt until flip_queued() has seen the latch.
static void flip_nowait(int s)
{
    unsigned off = slot_off[s];
    mmio_write(SCALER_DISPLIST(ch), off);
    last_written = off;
    queued_off = off;
    queued_deadline = deadline_ms(100);
}

// The firmware can temporarily restore its own display list (observed as
// DISPLACT=4 and 0x334). Reassert our request if it changes, at most once per
// millisecond and within the original bounded 100ms latch deadline.
static int flip_to(int s)
{
    unsigned off = slot_off[s];
    unsigned next = mmio_read(SCALER_DISPLIST(ch));
    int displaced = last_written && next != last_written;
    unsigned foreign = next;
    mmio_write(SCALER_DISPLIST(ch), off);
    last_written = off;
    uint64_t d = deadline_ms(100), retry = deadline_ms(1), entered = read_cntpct();
    int ok = 0;
    unsigned fgd = fg_wait_begin();                  // the list is built: the other foreground core may go on (fg.h)
    for (;;) {
        if (mmio_read(SCALER_DISPLACT(ch)) == off && mmio_read(SCALER_DISPLIST(ch)) == off) { ok = 1; break; }
        if (expired(d)) break;
        if (expired(retry)) {
            next = mmio_read(SCALER_DISPLIST(ch));
            if (next != off) {
                foreign = next; displaced = 1;
                mmio_write(SCALER_DISPLIST(ch), off);
            }
            retry = deadline_ms(1);
        }
    }
    fg_wait_end(fgd);
    if (displaced && fights++ < 8) dbg_loghex("hvs: firmware list displaced ours: ", foreign);
    if (ok) latched();
    __atomic_store_n(&wait_ticks, wait_ticks + (read_cntpct() - entered), __ATOMIC_RELAXED);
    return ok;
}

#if HVS_TEST_PLANE
static void draw_test_pattern(void)
{
    for (int y = 0; y < TP_H; y++)
        for (int x = 0; x < TP_W; x++)
            tp[y * TP_W + x] = (((x / 20) ^ (y / 20)) & 1) ? 0x00C2A8 : 0xE43B6B;
    // Label it with the normal draw code: retarget the globals briefly.
    unsigned char *sfb = fb; unsigned int sw = width, sh = height, sp = pitch;
    fb = (unsigned char *)tp; width = TP_W; height = TP_H; pitch = TP_PITCH;
    drawRectOutline(0, 0, TP_W, TP_H, 0xFFFFFF);
    fillRect(60, 84, 200, 32, 0x0B0A14);
    drawString("HVS PLANE 1", 116, 96, 0xFFFFFF, 1);
    fb = sfb; width = sw; height = sh; pitch = sp;
    dcache_clean_range(tp, sizeof(tp));
}
#endif

// The panel's physical size from its EDID (firmware tag
// GET_EDID_BLOCK_DISPLAY 0x00030023, block 0; display ids 2 = HDMI0,
// 7 = HDMI1). Preferred: the one whose first detailed timing is the mode
// we drive (mw x mh), else the last valid one. mm from the detailed timing,
// else the cm bytes 21/22. 0 = none.
static int edid_panel(unsigned int mw, unsigned int mh, unsigned int *pw, unsigned int *ph, int *disp)
{
    static const unsigned int ids[2] = { 2, 7 };
    int found = 0;
    for (int i = 0; i < 2; i++) {
        mbox[0] = 40 * 4; mbox[1] = MBOX_REQUEST;
        mbox[2] = 0x00030023; mbox[3] = 136; mbox[4] = 8;
        mbox[5] = 0; mbox[6] = ids[i];
        for (int k = 7; k < 39; k++) mbox[k] = 0;
        mbox[39] = MBOX_TAG_LAST;
        if (!mbox_call(MBOX_CH_PROP) || !(mbox[4] & 0x80000000u)) continue;
        unsigned char e[128];
        for (int k = 0; k < 32; k++) { unsigned int v = mbox[7 + k]; e[4 * k] = v; e[4 * k + 1] = v >> 8; e[4 * k + 2] = v >> 16; e[4 * k + 3] = v >> 24; }
        static const unsigned char hdr[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
        if (memcmp(e, hdr, 8)) continue;
        unsigned int hw = e[66] | ((e[68] & 0xF0u) << 4), hh = e[67] | ((e[68] & 0x0Fu) << 8);
        unsigned int dw = e[56] | ((e[58] & 0xF0u) << 4), dh = e[59] | ((e[61] & 0xF0u) << 4);
        if (!(e[54] | e[55]) || !hw || !hh) { hw = e[21] * 10u; hh = e[22] * 10u; }   // no DTD size: the cm bytes
        dbg_logdec("hvs: EDID on display ", ids[i]);
        dbg_logdec("hvs: ... preferred width ", dw);
        dbg_logdec("hvs: ... preferred height ", dh);
        dbg_logdec("hvs: ... panel mm wide ", hw);
        dbg_logdec("hvs: ... panel mm high ", hh);
        if (!hw || !hh) continue;
        if (!found || (dw == mw && dh == mh)) { *pw = hw; *ph = hh; *disp = (int)ids[i]; found = 1; }
    }
    return found;
}

// How to show our w x h screen in out_w x out_h. Square pixels (the mode's
// aspect is the panel's): fit, aspect kept, black bars (2560x1080 on an
// ultrawide: 1920x1080 in the middle, 1:1). Pixels that aren't square (2560x1080 sent to a 16:9 TV,
// which stretches it): bars would look squashed, so fill the whole mode.
// Panel aspect from the EDID; without one, a mode within 3 % of 16:9 counts
// as square (TVs), any other is filled.
static void vp_choose(unsigned int w, unsigned int h)
{
    unsigned int pw = 0, ph = 0;
    int disp = -1;
    int have = edid_panel(out_w, out_h, &pw, &ph, &disp);
    if (!have) { pw = 16; ph = 9; }
    // |mode aspect / panel aspect - 1| < 3 %: compare out_w*ph with out_h*pw
    unsigned long a = (unsigned long)out_w * ph, b = (unsigned long)out_h * pw;
    int square = a * 100 < b * 103 && b * 100 < a * 103;
    panel_w = have ? pw : 0; panel_h = have ? ph : 0;
    if (square) {
        if ((unsigned long)out_w * h <= (unsigned long)out_h * w) { vp_w = out_w; vp_h = (unsigned int)((unsigned long)h * out_w / w); }
        else { vp_h = out_h; vp_w = (unsigned int)((unsigned long)w * out_h / h); }
        vp_fit = HVS_FIT_BARS;
    } else {
        vp_w = out_w; vp_h = out_h;
        vp_fit = HVS_FIT_FILL;
    }
    vp_x = (out_w - vp_w) / 2; vp_y = (out_h - vp_h) / 2;
    dbg_log(!have ? "hvs: no panel size in EDID: assuming 16:9" : "hvs: panel aspect from EDID");
    dbg_log(square ? "hvs: square pixels: fit with black bars" : "hvs: pixels not square: fill the mode");
    dbg_logdec("hvs: showing 1920x1080 at width ", vp_w);
    dbg_logdec("hvs: ... height ", vp_h);
}

void hvs_output(struct hvs_output *o)
{
    o->channel = ch; o->out_w = out_w; o->out_h = out_h;
    o->vp_x = vp_x; o->vp_y = vp_y; o->vp_w = vp_w; o->vp_h = vp_h;
    o->fit = ch < 0 ? HVS_FIT_MAILBOX : vp_fit;
    o->panel_w_mm = panel_w; o->panel_h_mm = panel_h;
}

int hvs_init(const void *buf, unsigned int w, unsigned int h, unsigned int pitch_)
{
    unsigned int ctrl = mmio_read(SCALER_DISPCTRL);
    dbg_loghex("hvs: DISPCTRL ", ctrl);
    if (!(ctrl & (1u << 31))) { dbg_log("hvs: not enabled, keep mailbox"); return 0; }
    // The channel driving HDMI: the enabled one whose output size is our
    // mode, else (a TV running another mode: we scale into it) the largest
    // enabled one. The firmware may still be bringing the display up at
    // boot, so look again for up to 2 s before giving up.
    uint64_t until = deadline_ms(2000);
    for (;;) {
        unsigned int best = 0;
        for (int x = 0; x < 3; x++) {
            unsigned int c = mmio_read(SCALER_DISPCTRLX(x)), cw = DISPCTRL5_W(c), chh = DISPCTRL5_H(c);
            if (!(c & DISPCTRLX_ENABLE) || cw < 320 || chh < 200) continue;
            if (cw == w && chh == h) { ch = x; out_w = cw; out_h = chh; break; }
            if (cw * chh > best && mmio_read(SCALER_DISPLIST(x)) < DLIST_WORDS) { best = cw * chh; ch = x; out_w = cw; out_h = chh; }
        }
        if ((ch >= 0 && out_w == w && out_h == h) || expired(until)) break;
        ch = -1;                            // not our mode yet: give the firmware a moment
        uint64_t p = deadline_ms(50);
        while (!expired(p)) { }
    }
    if (ch < 0) {
        for (int x = 0; x < 3; x++) dbg_loghex("hvs: DISPCTRLx ", mmio_read(SCALER_DISPCTRLX(x)));
        dbg_log("hvs: no enabled channel, keep mailbox");
        return 0;
    }
    if (out_w != w || out_h != h) {
        dbg_loghex("hvs: mode is not ours, DISPCTRLx ", mmio_read(SCALER_DISPCTRLX(ch)));
        vp_choose(w, h);
        if (vp_w * 3 < w * 2 || vp_h * 3 < h * 2) {     // PPF can't shrink below 2/3 (TPZ not done)
            dbg_log("hvs: mode needs a < 2/3 downscale, keep mailbox (the firmware scales)");
            ch = -1;
            return 0;
        }
    } else {
        vp_fit = HVS_FIT_NATIVE; vp_x = vp_y = 0; vp_w = w; vp_h = h;
    }
    vp_scaled = vp_w != w || vp_h != h;
    vp_bars = vp_w != out_w || vp_h != out_h;
    fw_list = mmio_read(SCALER_DISPLIST(ch));
    dbg_logdec("hvs: channel ", ch);
    dbg_logdec("hvs: firmware dlist at word ", fw_list);
    if (fw_list >= DLIST_WORDS) { dbg_log("hvs: odd dlist pointer, keep mailbox"); return 0; }

    // Our block: the half of dlist SRAM the firmware's list is not in.
    unsigned int base = fw_list < DLIST_WORDS / 2 ? 3072 : 512;
    kern_off = base;
    slot_off[0] = base + KERNELS_WORDS;
    slot_off[1] = base + KERNELS_WORDS + SLOT_WORDS;
    for (int i = 0; i < KERNEL_WORDS; i++) {
        DLIST[kern_off + i] = i < 6 ? mitchell[i] : mitchell[KERNEL_WORDS - i - 1];
        DLIST[kern_off + KERNEL_WORDS + i] = i < 6 ? nearest[i] : nearest[KERNEL_WORDS - i - 1];
    }

    scr_w = w; scr_h = h; scr_pitch = pitch_;
    t0 = read_cntpct();
#if HVS_TEST_PLANE
    draw_test_pattern();
#endif
    build(0, buf);
    if (!flip_to(0)) {
        dbg_loghex("hvs: flip timed out, DISPLACT ", mmio_read(SCALER_DISPLACT(ch)));
        mmio_write(SCALER_DISPLIST(ch), fw_list);
        return 0;
    }
    slot = 0;
    dbg_loghex("hvs: our dlist is live, DISPSTAT ", mmio_read(SCALER_DISPSTAT));
    return 1;
}

static const void *last_flip;

// Create a durable CPU backing from the first valid non-boot main frame.
// This removes the GIF from both cached back buffers and both firmware pages,
// without changing the visible app display or retaining its BO addresses.
static void retire_boot_planes(const struct hvs_plane *p, unsigned n)
{
    if (boot_backings_retired || boot_motion_owns_display() || !fb_hvs_active()) return;
    fb_begin_frame();
    if (!fb) return;
    display_hold_rgb(fb, width, height, pitch, p, n);
    fb_retire_boot_backings(fb);
    last_flip = fb;
    boot_backings_retired = 1;
    dbg_log("hvs: retired boot framebuffer backings");
}

static unsigned main_hold_planes(struct hvs_plane *hold)
{
    unsigned n = 0;
    if (n_ap) {
        for (int i=0;i<n_ap;i++) hold[n++]=(struct hvs_plane){
            (const void *)(uintptr_t)ap[i].addr,ap[i].sw,ap[i].sh,ap[i].pitch,
            ap[i].x,ap[i].y,ap[i].dw,ap[i].dh,ap[i].a12,-1,ap[i].argb};
    } else if (main_src) {
        hold[n++]=(struct hvs_plane){main_src,main_w,main_h,main_pitch,
                                     0,0,width,height,4095,-1,0};
    }
    return n;
}
static void retire_boot_main(void)
{
    if (boot_backings_retired || boot_motion_owns_display()) return;
    struct hvs_plane hold[APP_PLANES_MAX];
    unsigned n = main_hold_planes(hold);
    retire_boot_planes(hold,n);
}


// Frame statistics over ~1 s windows, counted at every flip of the main
// plane - the kernel dashboard (hvs_flip), GPU frames and programs
// (hvs_present_scaled) alike - for the remote tools' status/perf.
static uint64_t fr_t0, fr_last;
static uint32_t fr_n, fr_fps_x10, fr_max_cur, fr_max;

static void count_frame(void)
{
    uint64_t now = read_cntpct(), f = read_cntfrq();
    if (fr_last) {
        uint32_t dt = (uint32_t)((now - fr_last) * 1000000 / f);
        if (dt > fr_max_cur) fr_max_cur = dt;
    }
    fr_last = now;
    fr_pending = 1;                         // its latch time goes to the performance overlay's ring
    if (!fr_t0) fr_t0 = now;
    fr_n++;
    if (now - fr_t0 >= f) {
        fr_fps_x10 = (uint32_t)((uint64_t)fr_n * 10 * f / (now - fr_t0));
        fr_max = fr_max_cur; fr_max_cur = 0;
        fr_n = 0; fr_t0 = now;
    }
}

void hvs_frame_stats(unsigned int *fps_x10, unsigned int *frame_us_max)
{
    uint64_t now = read_cntpct(), f = read_cntfrq();
    int stale = !fr_last || now - fr_last > 2 * f;     // nothing shown for 2 s
    if (fps_x10) *fps_x10 = stale ? 0 : fr_fps_x10;
    if (frame_us_max) *frame_us_max = stale ? (fr_last ? (unsigned)((now - fr_last) * 1000000 / f) : 0) : fr_max;
}

int hvs_main_frame(const void **buf, unsigned int *w, unsigned int *h, unsigned int *pitch)
{
    if (ch < 0 && !scr_w) { scr_w = width; scr_h = height; scr_pitch = pitch_of_fb(); }
    if (main_src) { *buf = main_src; *w = main_w; *h = main_h; *pitch = main_pitch; return 0; }
    if (!last_flip) return -1;
    *buf = last_flip; *w = scr_w; *h = scr_h; *pitch = scr_pitch;
    return 0;
}

// The planes the display list shows, bottom to top, as build() lays them
// out (for composite screenshots). The HVS_TEST_PLANE plane is left out.
static int capture_guest(struct hvs_plane *p, int n, int max)
{
    if (g_scrim && n < max)
        p[n++] = (struct hvs_plane){ g_black, 16, 16, 64, 0, 0, scr_w, scr_h, g_scrim, -2, 0 };
    if (g_buf && backdrop_on() && n < max)
        p[n++] = (struct hvs_plane){ gb_buf, gb_w, gb_h, gb_pitch, gb_x, gb_y, gb_w, gb_h, 0xFFF, -2, 1 };
    if (g_buf && n < max && g_x >= 0 && g_y >= 0 &&
        g_x + (int)g_w <= (int)scr_w && g_y + (int)g_h <= (int)scr_h)
        p[n++] = (struct hvs_plane){ g_buf, g_w, g_h, g_pitch, g_x, g_y, g_w, g_h, 0xFFF, -2, g_argb };
    return n;
}

static int capture_overlay(struct hvs_plane *p, int n, int max, int i)
{
    if (n >= max || !ov_buf[i] || ov_x[i] < 0 || ov_y[i] < 0 ||
        ov_y[i] + (int)ov_h[i] > (int)scr_h || ov_x[i] >= (int)scr_w) return n;
    unsigned w = ov_w[i];
    if (ov_x[i] + (int)w > (int)scr_w) w = scr_w - (unsigned)ov_x[i];
    p[n++] = (struct hvs_plane){ ov_buf[i], w, ov_h[i], ov_pitch[i], ov_x[i], ov_y[i], w, ov_h[i], 0xFFF, i, ov_argb[i] };
    return n;
}

int hvs_planes(struct hvs_plane *p, int max)
{
    if (max <= 0) return -1;
    if (ch < 0) {
        const void *b; unsigned int bw, bh, bp;
        if (hvs_main_frame(&b, &bw, &bh, &bp)) return -1;
        p[0] = (struct hvs_plane){ b, bw, bh, bp, 0, 0, scr_w, scr_h, 0xFFF, -1, 0 };
        return 1;
    }
    int n = 0;
    int view = main_src != 0;                        // as build(): only with a program's planes
#if USE_VDEC
    if (main_is_yuv) view = 0;
#endif
    if (view && view_under) n = capture_view(p, n, max);
    struct hvs_view_plane v[APP_PLANES_MAX];
    int fit = game_layout(v, 1);
    if (fit > 0) {
        if (n < max) p[n++] = (struct hvs_plane){ g_black, 16, 16, 64, 0, 0, scr_w, scr_h, 0xFFF, -1, 0 };
        for (int i = 0; i < fit && n < max; ++i)
            p[n++] = (struct hvs_plane){ (const void *)(uintptr_t)v[i].addr, v[i].sw, v[i].sh, v[i].pitch,
                v[i].x, v[i].y, v[i].dw, v[i].dh, v[i].a12, -1, v[i].argb };
    } else if (n_ap) {
        for (int i = 0; i < n_ap && n < max; i++, n++)
            p[n] = (struct hvs_plane){ (const void *)(uintptr_t)ap[i].addr, ap[i].sw, ap[i].sh, ap[i].pitch,
                                       ap[i].x, ap[i].y, ap[i].dw, ap[i].dh, ap[i].a12, -1, ap[i].argb };
    }
#if USE_VDEC
    else if (main_is_yuv) { /* no CPU readout of SAND128/YUV: RGB overlays only */ }
#endif
    else if (main_src) {
        p[n++] = (struct hvs_plane){ main_src, main_w, main_h, main_pitch, 0, 0, scr_w, scr_h, 0xFFF, -1, 0 };
    } else {
        if (!last_flip) return -1;
        p[n++] = (struct hvs_plane){ last_flip, scr_w, scr_h, scr_pitch, 0, 0, scr_w, scr_h, 0xFFF, -1, 0 };
    }
    if (view && !view_under) n = capture_view(p, n, max);
    if (main_src) n = capture_overlay(p, n, max, OV_GUIDE);
    if (!g_above) n = capture_guest(p, n, max);
    for (int i = main_src ? 2 : 0; i < OV_POINTER; i++) n = capture_overlay(p, n, max, i);
    n = capture_overlay(p, n, max, OV_XFER);
    if (g_above) n = capture_guest(p, n, max);
    n = capture_overlay(p, n, max, OV_OSK);
    n = capture_overlay(p, n, max, OV_NOTICE);
    n = capture_overlay(p, n, max, OV_DEVVER);
    n = capture_overlay(p, n, max, OV_FPS);
    n = capture_overlay(p, n, max, OV_POINTER);
    return n;
}

// The mailbox path presented a frame (fb.c): count it for the stats.
void hvs_mailbox_frame(const void *buf) { last_flip = buf; count_frame(); }

void hvs_flip(const void *buf)
{
    if (ch < 0) return;
    if (recovery_seed_pending && !boot_motion_owns_display() && fb_seed_firmware_backings(buf))
        recovery_seed_pending = 0; // before flip/slow work; retry only if unavailable
    last_flip = buf;
    count_frame();
    slot = inactive_slot();
    build(slot, buf);
    if (flip_to(slot)) {
        if (!boot_backings_retired && !boot_motion_owns_display() && !main_src && fb_hvs_active()) {
            fb_retire_boot_backings(buf);
            boot_backings_retired = 1;
            dbg_log("hvs: retired boot framebuffer backings");
        }
    } else if (timeouts++ < 8)
        dbg_loghex("hvs: flip timeout, DISPLACT ", mmio_read(SCALER_DISPLACT(ch)));
}

// Show the same main plane again with the current overlay planes (the
// mini-dash over a paused program, which presents nothing). Waits for the
// latch; not counted as a frame in hvs_frame_stats.
void hvs_refresh(void)
{
    if (ch < 0) { if (main_src) fb_mailbox_show(main_src, main_w, main_h, main_pitch); return; }
    slot = inactive_slot();
    build(slot, main_src ? 0 : last_flip);
    flip_to(slot);
}

#if USE_VDEC
// Show a decoded YUV picture instead of the main plane and flip (returns
// once latched). p = 0 goes back to the normal plane on the next flip.
void hvs_present_yuv(const struct hvs_yuv *p)
{
    if (ch < 0) return;
    if (p) n_ap = 0;                        // agent A: hvs_present_app sets planes over it
    main_is_yuv = p != 0;
    if (!p) return;
    main_yuv = *p;
    count_frame();
    slot = inactive_slot();
    build(slot, 0);
    if (flip_to(slot)) retire_boot_main();
    else if (timeouts++ < 8)
        dbg_loghex("hvs: flip timeout, DISPLACT ", mmio_read(SCALER_DISPLACT(ch)));
}
#endif

// Show buf (w x h XRGB8888, ARM physical < 1 GB, already in DRAM) scaled to
// the whole screen instead of the dashboard, from the next vblank; returns
// once latched. buf = 0 goes back to the normal (dashboard) plane.
void hvs_present_scaled(const void *buf, unsigned int w, unsigned int h, unsigned int pitch_)
{
    if (ch < 0) {                           // mailbox fallback: the CPU copies it to the VC framebuffer
        main_src = buf; main_w = w; main_h = h; main_pitch = pitch_;
        if (buf) { fb_mailbox_show(buf, w, h, pitch_); count_frame(); }
        return;
    }
    main_src = buf; main_w = w; main_h = h; main_pitch = pitch_;
    n_ap = 0;                               // agent A: one plane (or the dashboard) replaces a plane set
#if USE_VDEC
    main_is_yuv = 0;                        // agent H: an RGB frame (or the dashboard) replaces a decoded one
#endif
    if (!buf) return;                       // next hvs_flip() shows the dashboard
    count_frame();
    slot = inactive_slot();
    build(slot, 0);
    if (flip_to(slot)) retire_boot_main();
    else if (timeouts++ < 8)
        dbg_loghex("hvs: flip timeout, DISPLACT ", mmio_read(SCALER_DISPLACT(ch)));
}

// Agent F (bgsched.c): when the last flip latched (microseconds of the
// counter, 0 = none yet). Frames are 1/60 s apart on this console.
void hvs_screen_size(unsigned *w, unsigned *h) { if (scr_w) { *w = scr_w; *h = scr_h; } }
// The size of the picture the program on screen hands over (the source of its main plane,
// before the HVS scales it): the bottom plane of a program's set, the GPU frame, else the screen.
void hvs_main_source(unsigned *w, unsigned *h)
{
    if (n_ap) { *w = ap[0].sw; *h = ap[0].sh; }
    else if (main_src) { *w = main_w; *h = main_h; }
    else { *w = scr_w; *h = scr_h; }
}
uint64_t hvs_last_latch_us(void) { return t_latch ? t_latch * 1000000ULL / read_cntfrq() : 0; }

// Agent A: the app's plane set (see hvs.h).
int hvs_app_planes_max(void) { return ch < 0 ? 1 : APP_PLANES_MAX; }

int hvs_flip_queued(void) { return ch >= 0 && flip_queued(); }
static int present_app(const struct app_plane_hw *p, int n, const struct hvs_yuv *yuv, int nowait);
void hvs_present_app(const struct app_plane_hw *p, int n, const struct hvs_yuv *yuv) { present_app(p, n, yuv, 0); }
// The same plane set, requested for the next vblank without waiting for it.
// Returns 1 if it was queued (hvs_flip_queued() reports the latch), 0 if this
// display state needed the ordinary waiting flip and it has been shown.
int hvs_present_app_queue(const struct app_plane_hw *p, int n)
{
    int queue = ch >= 0 && n > 0 && boot_backings_retired && !boot_motion_owns_display();
    return present_app(p, n, 0, queue);
}
static int present_app(const struct app_plane_hw *p, int n, const struct hvs_yuv *yuv, int nowait)
{
    if (n > APP_PLANES_MAX) n = APP_PLANES_MAX;
    if (ch < 0) {                           // the firmware's framebuffer: the bottom plane only (checked: 1)
        if (n > 0) hvs_present_scaled((const void *)(unsigned long)p[0].addr, p[0].sw, p[0].sh, p[0].pitch);
        return 0;
    }
    for (int i = 0; i < n; i++) ap[i] = p[i];
    n_ap = n;
#if USE_VDEC
    main_is_yuv = yuv != 0;                 // a decoded frame at the bottom, the RGB planes over it
    if (yuv) { main_yuv = *yuv; main_src = 0; }
    else
#else
    (void)yuv;
#endif
    {
        main_src = n ? (const void *)(unsigned long)p[0].addr : g_black;   // non-zero: the app owns the main plane
        main_w = n ? p[0].sw : 16; main_h = n ? p[0].sh : 16; main_pitch = n ? p[0].pitch : 64;
    }
    count_frame();
    slot = inactive_slot();
    scene_prepare();
    build(slot, 0);
    if (nowait) { flip_nowait(slot); return 1; }
    if (flip_to(slot)) retire_boot_main();
    else if (timeouts++ < 8)
        dbg_loghex("hvs: flip timeout, DISPLACT ", mmio_read(SCALER_DISPLACT(ch)));
    return 0;
}

// Recovery owns a CPU surface, not a program plane. Its first successfully
// latched frame must seed the firmware fallback pages even if another screen
// previously retired them. Do not keep old app or boot BO addresses live.
void hvs_begin_recovery(void)
{
    hvs_present_scaled(0,0,0,0);
    boot_backings_retired=0;
    recovery_seed_pending=1;
}

void hvs_release_app(void)
{
    // Copy the current RGB content into a kernel back buffer before the
    // program's BOs can be reused. The boot splash is not a transition frame.
    // Agent D: with a view set shown (the dashboard over a held game's
    // picture, its plane holed), the copy is the whole composition, so the
    // screen does not change when the dashboard goes; the view ends here.
    struct hvs_plane hold[APP_PLANES_MAX*2];
    unsigned n=0;
    if (view_under) n=(unsigned)capture_view(hold,0,APP_PLANES_MAX);
    n+=main_hold_planes(hold+n);
    if (!view_under) n=(unsigned)capture_view(hold,(int)n,APP_PLANES_MAX*2);
    view_on=0; view_n=0;
    // YUV-only frames have no CPU RGB source here: use a neutral background
    // rather than interpreting their tiled storage or revealing the boot logo.
    fb_begin_frame();
    display_hold_rgb(fb,width,height,pitch,hold,n);
    hvs_present_scaled(0,0,0,0);
    if (fb) fb_present();                    // latch kernel-owned memory before BO free
    else if (ch>=0 && last_flip) hvs_refresh();
}

// The app's RGB planes as the screen shows them now, composited into dst
// (w x h XRGB, stride bytes per row): the picture hvs_release_app() would
// keep. Returns the planes used; 0 (dst untouched) when the app shows none
// or only a decoded video frame, which has no CPU-readable RGB. liveview.c.
unsigned hvs_compose_planes(void *dst, unsigned w, unsigned h, unsigned stride, const struct app_plane_hw *p, int n)
{
    struct hvs_plane hold[APP_PLANES_MAX];
    unsigned m = 0;
    for (int i = 0; i < n && i < APP_PLANES_MAX; i++) hold[m++] = (struct hvs_plane){
        (const void *)(uintptr_t)p[i].addr, p[i].sw, p[i].sh, p[i].pitch,
        p[i].x, p[i].y, p[i].dw, p[i].dh, p[i].a12, -1, p[i].argb};
    if (m) display_hold_rgb(dst, w, h, stride, hold, m);
    return m;
}

unsigned hvs_hold_compose(void *dst, unsigned w, unsigned h, unsigned stride)
{
#if USE_VDEC
    if (main_is_yuv) return 0;
#endif
    struct hvs_plane hold[APP_PLANES_MAX];
    unsigned n = main_hold_planes(hold);
    if (n) display_hold_rgb(dst, w, h, stride, hold, n);
    return n;
}

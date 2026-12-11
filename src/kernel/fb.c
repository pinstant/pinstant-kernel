#include "fb.h"
#include "mb.h"
#include "hvs.h"
#include "dbg.h"
#include <string.h>
#include <stdint.h>

unsigned int width, height, pitch;
unsigned char *fb;

// The mailbox framebuffer is VideoCore memory, which mmu.c maps Normal
// non-cacheable. Drawing straight into it made every read-modify-write
// (alpha blends, AA text) an uncached DRAM round trip: dashboard ~7 fps.
// So frames are drawn into cached back buffers in ARM RAM (.fbmem, mapped
// write-back) and then presented one of two ways:
//
//  - HVS path (USE_HVS, after fb_hvs_init succeeds): our own HVS display
//    list scans the cached buffer out directly. Present = clean the buffer
//    to DRAM, rewrite the dlist, one register write, wait for the flip.
//  - Mailbox path (fallback): copy the buffer into the hidden page of the
//    2-page VC framebuffer and pan to it (SET_VIRTOFF + WAIT_FOR_VSYNC).
//
// During init (before the first fb_begin_frame) fb points at the visible
// VC page, so early debug-log lines show up immediately.

#define BB_BYTES (1920u * 1080u * 4u)
static unsigned char __attribute__((aligned(4096), section(".fbmem"))) bb[2][BB_BYTES];

static unsigned char *fb_base;          // VC framebuffer (2 pages)
static unsigned int pages = 1, draw_page;
static unsigned long fb_bytes;         // allocation returned by firmware
static int use_bb;                      // back buffers fit the mode
static int hvs_on;                      // our dlist is live
static unsigned int bb_cur;             // back buffer being drawn

// Ask the VideoCore for a 1920x1080 32bpp framebuffer (1920x2160 virtual).
void fb_init(void)
{
    mbox[0] = 35 * 4;            // length of message in bytes
    mbox[1] = MBOX_REQUEST;

    mbox[2]  = MBOX_TAG_SETPHYWH;
    mbox[3]  = 8;
    mbox[4]  = 0;
    mbox[5]  = 1920;             // width
    mbox[6]  = 1080;             // height

    mbox[7]  = MBOX_TAG_SETVIRTWH;
    mbox[8]  = 8;
    mbox[9]  = 8;
    mbox[10] = 1920;
    mbox[11] = 2160;             // two pages for double buffering

    mbox[12] = MBOX_TAG_SETVIRTOFF;
    mbox[13] = 8;
    mbox[14] = 8;
    mbox[15] = 0;
    mbox[16] = 0;

    mbox[17] = MBOX_TAG_SETDEPTH;
    mbox[18] = 4;
    mbox[19] = 4;
    mbox[20] = 32;               // bits per pixel

    mbox[21] = MBOX_TAG_SETPXLORDR;
    mbox[22] = 4;
    mbox[23] = 4;
    mbox[24] = 0;                // 0 = BGR. Our 0x00RRGGBB words land correctly.

    mbox[25] = MBOX_TAG_GETFB;
    mbox[26] = 8;
    mbox[27] = 8;
    mbox[28] = 4096;             // FrameBufferInfo.pointer
    mbox[29] = 0;                // FrameBufferInfo.size

    mbox[30] = MBOX_TAG_GETPITCH;
    mbox[31] = 4;
    mbox[32] = 4;
    mbox[33] = 0;                // bytes per line

    mbox[34] = MBOX_TAG_LAST;

    if (mbox_call(MBOX_CH_PROP) && mbox[20] == 32 && mbox[28] != 0) {
        mbox[28] &= 0x3FFFFFFF;  // VC bus address (0xC0000000 alias) -> ARM
                                 // physical address. (Keeping the 0xC... alias
                                 // drew into unrelated RAM: black screen.)
        width  = mbox[5];        // physical (visible) size
        height = mbox[6];
        pitch  = mbox[33];
        fb_base = (unsigned char *)((long)mbox[28]);
        fb_bytes = mbox[29];
        fb     = fb_base;        // page 0 is on screen during init
        pages  = (mbox[11] >= 2 * height) ? 2 : 1;
        draw_page = 0;
        use_bb = (unsigned long)height * pitch <= BB_BYTES;
    }
}

// Clean [p, p+n) from the data cache to the point of coherency, so a
// non-coherent DMA master (the HVS) sees what the CPU wrote.
void dcache_clean_range(const void *p, unsigned long n)
{
    unsigned long ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    unsigned long line = 4UL << ((ctr >> 16) & 15);     // DminLine (bytes)
    unsigned long a = (unsigned long)p & ~(line - 1), end = (unsigned long)p + n;
    for (; a < end; a += line)
        __asm__ volatile("dc cvac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
}

// 64-byte chunks with q-register loads/stores: the non-cacheable VC page
// gathers whole bursts instead of 4-byte writes. n is a multiple of 64.
static void copy64(void *dst, const void *src, unsigned long n)
{
    __asm__ volatile(
        "1: ldp q0, q1, [%1], #32\n"
        "   ldp q2, q3, [%1], #32\n"
        "   stp q0, q1, [%0], #32\n"
        "   stp q2, q3, [%0], #32\n"
        "   subs %2, %2, #64\n"
        "   b.gt 1b\n"
        : "+r"(dst), "+r"(src), "+r"(n) : : "v0", "v1", "v2", "v3", "memory", "cc");
}

// Try to take the display over with our own HVS display list (hvs.c).
// Call after init (USB up, watchdog armed); on any doubt it stays on the
// mailbox path.
void fb_hvs_init(void)
{
#if USE_HVS
    if (!fb_base || !use_bb) return;
    // The first HVS frame shows bb[0]: seed it with what is on screen now.
    for (unsigned long y = 0; y < height; y++)
        copy64(bb[0] + y * pitch, fb + y * pitch, pitch);
    dcache_clean_range(bb[0], (unsigned long)height * pitch);
    if (hvs_init(bb[0], width, height, pitch)) {
        hvs_on = 1;
        bb_cur = 1;
    }
#endif
}

int fb_hvs_active(void) { return hvs_on; }

// Recovery may need firmware fallback pages before a new HVS list latches.
// Seed only those non-cacheable VC pages: never write either cached scanout
// buffer here. The caller supplies a fully drawn kernel CPU frame.
int fb_seed_firmware_backings(const void *image)
{
    unsigned long n = (unsigned long)height * pitch;
    if (!hvs_on || !use_bb || !fb_base || !image || !n || n > BB_BYTES || fb_bytes < n) return 0;
    unsigned count = pages;
    if (count > fb_bytes / n) count = (unsigned)(fb_bytes / n);
    if (count > 2) count = 2;
    if (!count) return 0;
    // Refuse a malformed framebuffer allocation that aliases cached scanout.
    for (unsigned i=0;i<count;i++) {
        uintptr_t lo=(uintptr_t)fb_base+(uintptr_t)i*n;
        if (lo>UINTPTR_MAX-n) return 0;
        for (unsigned j=0;j<2;j++) {
            uintptr_t cached=(uintptr_t)bb[j];
            if (lo<cached+BB_BYTES && cached<lo+n) return 0;
        }
    }
    for (unsigned i=0;i<count;i++) {
        unsigned char *dst=fb_base+(unsigned long)i*n;
        if (!(n&63)) copy64(dst,image,n); else memcpy(dst,image,n);
    }
    __asm__ volatile("dsb sy" ::: "memory");
    return 1;
}

// After a non-boot HVS frame has latched, cached buffers may also retire.
// The separately callable early seed above must never copy these buffers.
void fb_retire_boot_backings(const void *image)
{
    unsigned long n = (unsigned long)height * pitch;
    if (!hvs_on || !use_bb || !fb_base || !image || !n || n > BB_BYTES) return;
    for (unsigned i = 0; i < 2; i++) {
        if (image != bb[i]) memcpy(bb[i], image, n);
        dcache_clean_range(bb[i], n);
    }
    (void)fb_seed_firmware_backings(image);
}


// Point fb at the buffer to draw the next frame into.
void fb_begin_frame(void)
{
    if (!fb_base) return;
    if (use_bb) { fb = bb[bb_cur]; return; }
    draw_page = pages == 2 ? (draw_page ^ 1) : 0;
    fb = fb_base + (unsigned long)draw_page * height * pitch;
}

static void pan(void);

// Show the frame just drawn. Both paths return only after the new frame is
// latched, so the next frame never draws into a buffer still on screen.
void fb_present(void)
{
    if (!fb_base) return;
    if (hvs_on) {
        dcache_clean_range(fb, (unsigned long)height * pitch);
        hvs_flip(fb);
        bb_cur ^= 1;
        return;
    }
    hvs_mailbox_frame(fb);
    if (pages < 2) {
        if (use_bb) copy64(fb_base, fb, (unsigned long)height * pitch);
        return;
    }
    if (use_bb) {
        draw_page ^= 1;
        copy64(fb_base + (unsigned long)draw_page * height * pitch, fb,
               (unsigned long)height * pitch);
    }
    pan();
}

void fb_mailbox_show(const void *src, unsigned int w, unsigned int h, unsigned int sp)
{
    if (!fb_base || !w || !h) return;
    unsigned int page = pages == 2 ? (draw_page ^ 1) : 0;
    unsigned char *dst = fb_base + (unsigned long)page * height * pitch;
    const unsigned char *s = src;
    if (w == width && h == height && !((width * 4) & 63)) {
        for (unsigned int y = 0; y < height; y++) copy64(dst + (unsigned long)y * pitch, s + (unsigned long)y * sp, width * 4);
    } else {                                 // nearest-neighbour scale (fallback only)
        static unsigned int row[1920];
        unsigned int ww = width > 1920 ? 1920 : width;
        for (unsigned int y = 0; y < height; y++) {
            const unsigned int *sr = (const unsigned int *)(s + (unsigned long)(y * h / height) * sp);
            for (unsigned int x = 0; x < ww; x++) row[x] = sr[x * w / width];
            unsigned int *dr = (unsigned int *)(dst + (unsigned long)y * pitch);
            for (unsigned int x = 0; x < ww; x++) dr[x] = row[x];
        }
    }
    if (pages < 2) return;
    draw_page = page;
    pan();
}

static void pan(void)
{
    mbox[0] = 12 * 4;
    mbox[1] = MBOX_REQUEST;
    mbox[2] = MBOX_TAG_SETVIRTOFF;
    mbox[3] = 8;
    mbox[4] = 0;
    mbox[5] = 0;
    mbox[6] = draw_page * height;
    mbox[7] = 0x0004800E;        // FRAMEBUFFER_WAIT_FOR_VSYNC
    mbox[8] = 4;
    mbox[9] = 0;
    mbox[10] = 0;
    mbox[11] = MBOX_TAG_LAST;
    mbox_call(MBOX_CH_PROP);
}

int fb_pages(void) { return (int)pages; }
unsigned int pitch_of_fb(void) { return pitch; }

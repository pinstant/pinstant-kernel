#ifndef FB_H
#define FB_H

// Use our own HVS display list for scan-out (hvs.c). 0 = mailbox only.
#ifndef USE_HVS
#define USE_HVS 1
#endif

// Framebuffer state (filled by fb_init via the mailbox)
extern unsigned int width;
extern unsigned int height;
extern unsigned int pitch;      // bytes per scanline
extern unsigned char *fb;       // buffer being drawn (cached RAM after init)

void fb_init(void);
void fb_hvs_init(void);      // try the HVS takeover (falls back to mailbox)
int  fb_hvs_active(void);    // 1 if our HVS display list is on screen
void fb_begin_frame(void);   // fb -> the back buffer for the next frame
int fb_seed_firmware_backings(const void *image); // VC-only, completed recovery CPU frame
void fb_retire_boot_backings(const void *image); // HVS-only, after non-boot latch
void fb_present(void);       // show it (returns once it is latched)
int  fb_pages(void);         // 2 if double buffering is active
// Mailbox path: show src (w x h XRGB8888) on the VC framebuffer, scaled to it
// (nearest) if the size differs; returns after the pan (vsync).
void fb_mailbox_show(const void *src, unsigned int w, unsigned int h, unsigned int sp);
unsigned int pitch_of_fb(void);   // the VC framebuffer's bytes per line
void dcache_clean_range(const void *p, unsigned long n);

#endif

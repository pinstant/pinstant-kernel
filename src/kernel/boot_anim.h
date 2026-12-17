/* Procedural boot animation (replaces the GIF frames); GPL-2.0-or-later.
 * Pure CPU renderer, no hardware access: boot_motion.c owns timing and
 * presentation. Composition is the supplied GIF's 640x360 frame, drawn at
 * BOOT_ANIM_W x BOOT_ANIM_H (1.5x) and upscaled into the framebuffer. */
#ifndef BOOT_ANIM_H_INCLUDED
#define BOOT_ANIM_H_INCLUDED
#define BOOT_ANIM_W 960u
#define BOOT_ANIM_H 540u
#define BOOT_ANIM_MS 3000u
#define BOOT_ANIM_FPS 60u
#define BOOT_ANIM_FRAMES (BOOT_ANIM_MS * BOOT_ANIM_FPS / 1000u) /* last index */
/* Allocate scratch and per-pixel tables (~4 MB). 0 = ok, -1 = no memory. */
int boot_anim_init(void);
void boot_anim_free(void);
/* Draw frame n (time n/60 s) into the internal buffer. Frames past
 * BOOT_ANIM_FRAMES are the idle loop that continues the final scene. */
void boot_anim_render(unsigned frame);
/* The same in phases, so boot_motion can spread the heavy ones over cores:
 * prepare (caller's core) -> polar parts -> band parts -> overlay (caller's
 * core). Each phase's parts are independent and must all finish before the
 * next phase starts. polar/band/blit_part touch only this module's buffers
 * (and dst) and need no other kernel state. */
void boot_anim_prepare(unsigned frame);
void boot_anim_polar(unsigned part, unsigned parts);
void boot_anim_band(unsigned part, unsigned parts);
void boot_anim_overlay(void);
/* Scale the internal buffer by keep/256 (the hand-over fade-out). */
void boot_anim_fade(int keep);
void boot_anim_fit(unsigned w, unsigned h, int *ox, int *oy, int *ow, int *oh);
void boot_anim_blit_part(unsigned char *dst, unsigned w, unsigned h, unsigned pitch,
                         unsigned part, unsigned parts);
/* Upscale the internal buffer into dst (XRGB8888, aspect-fit, black bars);
 * reports the composition rectangle for overlays. */
void boot_anim_blit(unsigned char *dst, unsigned w, unsigned h, unsigned pitch,
                    int *ox, int *oy, int *ow, int *oh);
#endif

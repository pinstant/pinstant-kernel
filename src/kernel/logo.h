#ifndef LOGO_H
#define LOGO_H

// Render one frame of the animated boot logo.
//   t       = elapsed time in ms (monotonic)
//   progress= 0..1000 (per-mille), how far the boot bar has filled
void logo_render(long t, int progress);

void logo_motion_lockup(int x, int y, int w, int h, int alpha);

// The supplied pinstant art (logo_art.h) for other CPU-drawn screens.
// a = opacity 0..1000.
void logo_blit_argb(int x, int y, int w, int h, const unsigned *px, int a);
void logo_blit_mask(int x, int y, int w, int h, const unsigned char *m, unsigned color, int a);
int  logo_lockup_small(int x, int y, int a);   // 44px icon + wordmark; returns the right edge

#endif

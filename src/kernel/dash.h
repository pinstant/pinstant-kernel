#ifndef DASH_H
#define DASH_H

// Busy frame for blocking storage jobs (draws the boot logo; t = ms).
void dash_render(long t);

// USE_UI2: run one frame of the dashboard (src/ui) on the GPU. Returns 1 if
// it drew + presented the frame, 0 if it can't run (GPU init failed): the
// caller shows the recovery screen. keys = kbd_poll() bits.
int dash2_frame(long t, unsigned int keys);

#endif

#ifndef QUAKE_GLUE_H
#define QUAKE_GLUE_H
// quake_glue.c: run Quake on this kernel. GPL-2.0-or-later.
void quake_start(void) __attribute__((noreturn));    // never returns
void quake_glue_show_dashboard(void);                  // main plane back to fb
// pgl back-ends: show a finished frame (XRGB8888 in DRAM) scaled to the screen
void quake_glue_present(const void *buf, int w, int h, int pitch);
extern int quake_video_up;
#endif

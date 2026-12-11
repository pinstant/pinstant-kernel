// pi_platform.h - what the Quake port needs from the machine underneath.
// Implemented by src/kernel/quake_glue.c on the Pi and by
// test/quake_host/host_plat.c for host tests. GPL-2.0.
#ifndef PI_PLATFORM_H
#define PI_PLATFORM_H

double plat_time(void);                 // seconds, monotonic
void   plat_print(const char *s);       // console text (debug overlay / stdout)
int    plat_key_event(int *key, int *down);  // next Quake key event; 0 = none
int    plat_mouse(int *dx, int *dy);    // mouse motion since the last call; 0 = none (no mouse)
void   plat_frame(void);                // once per host frame: watchdog, USB, ...
void   plat_quit(void) __attribute__((noreturn));
void   plat_error(const char *msg) __attribute__((noreturn));
int    plat_render_size(int *w, int *h);     // GL render target size
const char *plat_cmdline(void);         // extra Quake command line ("" = none)

#endif

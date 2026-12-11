// view_host.h - the kernel interfaces view.c uses, for the host test
// (test/view/view_test.c defines them). Same shapes as hvs.h, vinput.h,
// gamepad.h, pointer.h.
#ifndef VIEW_HOST_H
#define VIEW_HOST_H
#include <stdint.h>
struct hvs_plane {
    const void *buf;
    unsigned int sw, sh, pitch;
    int x, y;
    unsigned int dw, dh;
    unsigned int alpha12;
    int overlay;
    int argb;
};
int hvs_planes(struct hvs_plane *p, int max);
int hvs_overlay_argb(int i);
uint64_t read_cntpct(void);
uint32_t read_cntfrq(void);
void dbg_log(const char *s);
enum { PAD_A, PAD_B, PAD_X, PAD_Y, PAD_LB, PAD_RB, PAD_BACK, PAD_START,
       PAD_LS, PAD_RS, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_LT, PAD_RT, PAD_MISC, PAD_GUIDE, PAD_NBUTTONS };
enum { VEV_KEY = 1, VEV_MOUSE_MOVE, VEV_MOUSE_BUTTON, VEV_MOUSE_WHEEL, VEV_PAD_BUTTON, VEV_PAD_AXIS };
int vinput_remote_pad(int kind, uint32_t buttons, uint32_t mask, int axis, int axis_value);
int vinput_remote_mouse(int type, int code, int value, int value2);
struct pin_pointer_state { int32_t x, y; uint32_t buttons, visible, _pad[4]; };
int pointer_abi_get(struct pin_pointer_state *out);
extern int view_host_core3;
extern _Thread_local int view_host_foreground;
int smp_run_on(uint32_t core, void (*fn)(void));
#endif

// Host test of src/kernel/pointer.c (the OS pointer service) with the HVS,
// keyboard, pads and loader stubbed: remote and ABI enables, the owner rule,
// the overlay plane, clipping at the edges, auto-hide on idle / pad / key.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "pointer.h"
#include "touchpad.h"
#include "bt/bt_pads.h"
#include "hvs.h"
#include "loader_int.h"
#include "gamepad.h"
#include "vinput.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

uint64_t pointer_host_us = 1000000;
struct prog *cur;
// ---- stubs ----
static const void *ov_buf; static unsigned ov_w, ov_h, ov_pitch; static int ov_x, ov_y, ov_argb, refreshes;
void hvs_set_overlay(int i, const void *b, unsigned w, unsigned h, unsigned p, int x, int y)
{ if (i == 5) { ov_buf = b; ov_w = w; ov_h = h; ov_pitch = p; ov_x = x; ov_y = y; } }
void hvs_set_overlay_argb(int i, int on) { if (i == 5) ov_argb = on; }
void hvs_refresh(void) { refreshes++; }
static uint32_t screen[1080][1920];
int hvs_planes(struct hvs_plane *p, int max)
{
    if (max < 1) return 0;
    memset(p, 0, sizeof *p);
    p->buf = screen; p->sw = 1920; p->sh = 1080; p->pitch = 1920 * 4; p->dw = 1920; p->dh = 1080; p->alpha12 = 0xFFF; p->overlay = -1;
    return 1;
}
void dcache_clean_range(const void *p, unsigned long n) { (void)p; (void)n; }
static unsigned char kb[8];
const unsigned char *kbd_report(void) { return kb; }
static struct pad_event pq[64]; static uint32_t pq_n;
uint32_t gamepad_cursor(void) { return pq_n; }
int gamepad_events(uint32_t *c, struct pad_event *o, int max) { int n = 0; while (*c < pq_n && n < max) o[n++] = pq[(*c)++]; return n; }
int loader_overlay_active(void) { return 0; }
static int pad_kind=PAD_KIND_PS4,touch_mouse=1;
static int16_t pad_axes[PAD_MAX][PAD_NAXES];
int gamepad_state(int slot,struct pad_state *state){memset(state,0,sizeof *state);state->kind=(uint16_t)pad_kind;memcpy(state->axis,pad_axes[slot],sizeof state->axis);return 0;}
int touchpad_mouse_enabled(void){return touch_mouse;}
static int logs;
void st_log(const char *f, ...) { va_list a; va_start(a, f); printf("  log: "); vprintf(f, a); printf("\n"); va_end(a); logs++; }

static void frame(struct prog *p) { pointer_host_us += 16667; pointer_present(p); pointer_tick(p); }

int main(void)
{
    static struct prog dash, game;
    strcpy(dash.id, "org.pinstant.dashboard"); strcpy(game.id, "com.idsoftware.quake");
    for (int y = 0; y < 1080; y++) for (int x = 0; x < 1920; x++) screen[y][x] = ((x / 64 + y / 64) & 1) ? 0x202030 : 0xE0E0E0;

    // off: nothing drawn
    frame(&dash);
    CHECK(!ov_buf);
    // the remote switch: the next presenter owns it, drawn at the centre at once
    pointer_remote(1);
    frame(&dash);
    CHECK(ov_buf && ov_argb && ov_w > 30 && ov_h > 50);
    CHECK(ov_x > 900 && ov_x < 1000 && ov_y > 480 && ov_y < 560);
    // a mouse move moves it
    int x0 = ov_x;
    pointer_mouse(VEV_MOUSE_MOVE, 0, 100, 0);
    frame(&dash);
    CHECK(ov_x > x0 + 60);
    // another program presenting: not drawn
    frame(&game);
    CHECK(!ov_buf);
    frame(&dash);
    CHECK(ov_buf);
    // the corner: clipped, still on screen
    pointer_mouse(VEV_MOUSE_MOVE, 0, -5000, -5000);
    frame(&dash);
    CHECK(ov_buf && ov_x == 0 && ov_y == 0);
    pointer_mouse(VEV_MOUSE_MOVE, 0, 5000, 5000);
    frame(&dash);
    CHECK(ov_buf && ov_y + (int)ov_h <= 1080 && ov_x < 1920);
    // pad input hides it; the mouse brings it back
    pq[pq_n++] = (struct pad_event){ PADEV_BUTTON, 0, PAD_A, 1 };
    frame(&dash);
    frame(&dash);
    CHECK(!ov_buf);
    pointer_mouse(VEV_MOUSE_MOVE, 0, -10, 0);
    frame(&dash);
    CHECK(ov_buf);
    // The newest modality must win, even when both arrive before the next tick.
    pq[pq_n++] = (struct pad_event){PADEV_BUTTON,0,PAD_A,1};
    pointer_mouse(VEV_MOUSE_MOVE,0,-5,0);
    frame(&dash);frame(&dash);CHECK(ov_buf);
    // If controller activity really comes after the mouse, hiding still works.
    pointer_mouse(VEV_MOUSE_MOVE,0,-5,0);
    pq[pq_n++] = (struct pad_event){PADEV_AXIS,0,PAD_AX_LX,20000};
    frame(&dash);frame(&dash);CHECK(!ov_buf);
    pointer_mouse(VEV_MOUSE_MOVE,0,-5,0);frame(&dash);CHECK(ov_buf);
    // A connected pad can deflect/drift while the user employs an unrelated
    // USB trackpad. A mouse event adopts the current axis baseline.
    pad_axes[0][PAD_AX_LX]=22000;
    pointer_mouse(VEV_MOUSE_MOVE,0,-3,0);frame(&dash);CHECK(ov_buf);
    for(int i=0;i<6;i++){
        pq[pq_n++]=(struct pad_event){PADEV_AXIS,0,PAD_AX_LX,22000+i*128};
        frame(&dash);CHECK(ov_buf);
    }
    pq[pq_n++]=(struct pad_event){PADEV_AXIS,0,PAD_AX_LX,29000};frame(&dash);frame(&dash);CHECK(!ov_buf);
    pad_axes[0][PAD_AX_LX]=0;pointer_mouse(VEV_MOUSE_MOVE,0,-5,0);frame(&dash);CHECK(ov_buf);
    // At 25% speed, many touch samples have zero integer displacement. A
    // contact remains mouse input even when later axis/button noise arrives.
    pointer_touch_contact(0,1);frame(&dash);
    for(int i=0;i<8;i++){
        pointer_touch_contact(0,1);
        pq[pq_n++]=(struct pad_event){PADEV_AXIS,0,PAD_AX_LX,20000+i*128};
        pq[pq_n++]=(struct pad_event){PADEV_BUTTON,0,PAD_MISC,1};
        frame(&dash);CHECK(ov_buf);
    }
    pq[pq_n++]=(struct pad_event){PADEV_BUTTON,1,PAD_A,1};frame(&dash);frame(&dash);CHECK(!ov_buf);
    pointer_mouse(VEV_MOUSE_MOVE,0,-1,0);frame(&dash);CHECK(ov_buf);
    pointer_touch_contact(0,0);
    pq[pq_n++]=(struct pad_event){PADEV_BUTTON,0,PAD_DOWN,1};frame(&dash);frame(&dash);CHECK(!ov_buf);
    pointer_touch_contact(0,1);frame(&dash);CHECK(ov_buf);
    pointer_host_us+=200000; // stopped reports cannot suppress future pads forever
    pq[pq_n++]=(struct pad_event){PADEV_BUTTON,0,PAD_DOWN,1};frame(&dash);frame(&dash);CHECK(!ov_buf);
    pointer_touch_contact(0,0);pointer_mouse(VEV_MOUSE_MOVE,0,-5,0);frame(&dash);CHECK(ov_buf);
    // a key press hides it
    kb[2] = 0x04;
    frame(&dash); frame(&dash);
    CHECK(!ov_buf);
    kb[2] = 0;
    pointer_mouse(VEV_MOUSE_MOVE, 0, -10, 0);
    frame(&dash);
    CHECK(ov_buf);
    // The DS4 touchpad's pad event must not hide its own mouse click.
    pointer_mouse(VEV_MOUSE_BUTTON,0,1,0);pq[pq_n++]=(struct pad_event){PADEV_BUTTON,0,PAD_MISC,1};frame(&dash);frame(&dash);CHECK(ov_buf);
    pointer_mouse(VEV_MOUSE_BUTTON,0,0,0);
    // App-owned touch and other controllers retain normal hide-on-pad behavior.
    touch_mouse=0;pq[pq_n++]=(struct pad_event){PADEV_BUTTON,0,PAD_MISC,1};frame(&dash);frame(&dash);CHECK(!ov_buf);
    touch_mouse=1;pad_kind=PAD_KIND_PS5;pointer_mouse(VEV_MOUSE_MOVE,0,1,0);pq[pq_n++]=(struct pad_event){PADEV_BUTTON,0,PAD_MISC,1};frame(&dash);frame(&dash);CHECK(!ov_buf);
    pad_kind=PAD_KIND_PS4;pointer_mouse(VEV_MOUSE_MOVE,0,1,0);frame(&dash);
    // idle: hidden after 5 s still
    for (int i = 0; i < 60 * 6; i++) frame(&dash);
    CHECK(!ov_buf);
    // ABI: the owner configures; others can't
    pointer_mouse(VEV_MOUSE_MOVE, 0, 1, 0);
    cur = &game;
    struct pin_pointer_config c = { sizeof c, 0, 0, 100, 0, { 0 } };
    CHECK(pointer_abi_config(&c) == PIN_E_ACCES);
    cur = &dash;
    CHECK(pointer_abi_config(&c) == 0);            // no auto-hide at all now
    for (int i = 0; i < 60 * 7; i++) frame(&dash);
    CHECK(ov_buf);
    struct pin_pointer_state st;
    CHECK(pointer_abi_get(&st) == 0 && st.visible && st.x > 0);
    // a program that doesn't present: pointer_tick redraws when the mouse moves
    int rf = refreshes;
    pointer_host_us += 100000;
    pointer_mouse(VEV_MOUSE_MOVE, 0, -50, 0);
    pointer_tick(&dash);
    CHECK(refreshes == rf + 1);
    // the owner exits: gone
    pointer_owner_gone(&dash);
    frame(&dash);
    CHECK(!ov_buf);
    // ABI enable: hidden until the mouse moves
    cur = &game;
    CHECK(pointer_abi_show(1) == 0);
    frame(&game);
    CHECK(!ov_buf);
    pointer_mouse(VEV_MOUSE_MOVE, 0, 3, 3);
    frame(&game);
    CHECK(ov_buf);
    // Actual BT normalization + second-slot touch + production pointer.
    CHECK(pointer_abi_set_pos(500,400)==0);
    struct tpad touch;struct tp_ev te;tpad_init(&touch);
    uint8_t raw[79]={0},touch_report[76]={0},normalized[96];touch_report[0]=1;touch_report[33]=1;touch_report[35]=0x80;
    for(int packet=0;packet<2;packet++){
        unsigned x=300+packet*10,y=200+packet*5,stamp=packet*750;
        touch_report[10]=(uint8_t)stamp;touch_report[11]=(uint8_t)(stamp>>8);touch_report[39]=7;touch_report[40]=(uint8_t)x;touch_report[41]=(uint8_t)((x>>8)|((y&15)<<4));touch_report[42]=(uint8_t)(y>>4);
        raw[0]=HIDP_DATA_IN;raw[1]=0x11;memcpy(raw+4,touch_report+1,75);
        size_t size=btpad_input(BTPAD_DS4,raw,sizeof raw,normalized,sizeof normalized);CHECK(size==76);
        if(tpad_ds4(&touch,normalized,(unsigned)size,1000+packet*4,&te)) {
            // Real DS4 report: pad events first, then its touch mouse motion.
            pq[pq_n++]=(struct pad_event){PADEV_AXIS,0,PAD_AX_LX,20000};
            pointer_mouse(VEV_MOUSE_MOVE,0,te.dx,te.dy);
        }
        frame(&game);
    }
    CHECK(pointer_abi_get(&st)==0&&st.visible&&st.x>500&&st.y>400);
    char js[512];
    pointer_perf_json(js, sizeof js);
    printf("  perf: %s\n", js);
    if (fails) { printf("pointer: %d failure(s)\n", fails); return 1; }
    printf("pointer: all passed\n");
    return 0;
}

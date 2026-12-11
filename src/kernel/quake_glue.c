// quake_glue.c - runs Quake (src/quake, id Software GPL-2.0) on the kernel:
// the platform layer behind src/quake/pi_platform.h.
//
//   - libc heap: 1 GB of cached RAM at 1 GB physical (the Pi 400 has 4 GB)
//   - id1/pak0.pak: loaded into RAM by the firmware (config.txt
//     "initramfs pak0.pak 0x18000000"; keys made before 2026-12-06 still say
//     0x10000000), registered in libc's RAM file system
//   - time: the ARM generic timer
//   - keys: raw USB HID reports diffed into Quake key down/up events
//   - display: the pgl back-end presents frames as a scaled HVS plane
//   - console text: the on-screen debug log (until Quake draws its own)
//
// GPL-2.0-or-later (this project).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../quake/pi_platform.h"
#include "kernel.h"
#include "dbg.h"
#include "fb.h"
#include "usbhid.h"
#include "vinput.h"         // mice (agent F)
#include "quake_glue.h"
#include "../font/font.h"
#include "hvs.h"
#if USE_AUDIO
#include "audio.h"         // agent F
#endif
#if USE_PADS
#include "gamepad.h"       // agent F
#endif

#ifndef QUAKE_PAK_ADDR
#define QUAKE_PAK_ADDR 0x18000000UL        // PLATFORM_PLAN.md 1a (was 0x10000000 until 2026-12-06)
#endif
#define QUAKE_PAK_OLD  0x10000000UL        // old config.txt: only usable while the kernel ends below it
extern char _end[];
#ifndef QUAKE_RENDER_W
#define QUAKE_RENDER_W 1280
#define QUAKE_RENDER_H 720
#endif
#ifndef QUAKE_CMDLINE
#define QUAKE_CMDLINE ""
#endif

void libc_heap_init(void *base, unsigned long size);
void quake_main(void) __attribute__((noreturn));
extern void (*libc_exit_hook)(int code);

static uint64_t t_base;
int quake_video_up;                       // first frame presented

static void feed(void)
{
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
}

// ---- console text -> debug overlay (one log line per output line) ----
static char linebuf[DBG_LINE_LEN + 1];
static int linelen;
static uint64_t last_show;

static void show_log(int force)
{
    // Until Quake's own video is up, redraw the log on the dashboard
    // framebuffer now and then so boot progress is visible.
    if (quake_video_up) return;
    uint64_t now = read_cntpct();
    if (!force && now - last_show < read_cntfrq() / 5) return;
    last_show = now;
    fb_begin_frame();
    for (unsigned y = 0; y < height; y++) memset(fb + y * pitch, 0, width * 4);
    dbg_draw();
    fb_present();
}

void plat_print(const char *s)
{
    for (; *s; s++) {
        char c = *s;
        if (c == '\n' || linelen == DBG_LINE_LEN) {
            linebuf[linelen] = 0;
            if (linelen) dbg_log(linebuf);
            linelen = 0;
            if (c == '\n') continue;
        }
        if ((unsigned char)c >= 32 && (unsigned char)c < 127) linebuf[linelen++] = c;
        else if ((unsigned char)c >= 128 + 32 && (unsigned char)c < 255) linebuf[linelen++] = (char)(c - 128);   // Quake "red" text
    }
    feed();
    show_log(0);
}

static void console_hook(const char *s) { plat_print(s); }

// ---- time ----
double plat_time(void)
{
    return (double)(read_cntpct() - t_base) / (double)read_cntfrq();
}

// ---- keys ----
#define K_TAB 9
#define K_ENTER 13
#define K_ESCAPE 27
#define K_SPACE 32
#define K_BACKSPACE 127
#define K_UPARROW 128
#define K_DOWNARROW 129
#define K_LEFTARROW 130
#define K_RIGHTARROW 131
#define K_ALT 132
#define K_CTRL 133
#define K_SHIFT 134
#define K_F1 135
#define K_INS 147
#define K_DEL 148
#define K_PGDN 149
#define K_PGUP 150
#define K_HOME 151
#define K_END 152
#define K_PAUSE 255

static int hid_to_quake(unsigned u)
{
    if (u >= 0x04 && u <= 0x1D) return 'a' + (int)(u - 0x04);
    if (u >= 0x1E && u <= 0x26) return '1' + (int)(u - 0x1E);
    if (u >= 0x3A && u <= 0x45) return K_F1 + (int)(u - 0x3A);
    switch (u) {
    case 0x27: return '0';
    case 0x28: case 0x58: return K_ENTER;
    case 0x29: return K_ESCAPE;
    case 0x2A: return K_BACKSPACE;
    case 0x2B: return K_TAB;
    case 0x2C: return K_SPACE;
    case 0x2D: return '-';
    case 0x2E: return '=';
    case 0x2F: return '[';
    case 0x30: return ']';
    case 0x31: return '\\';
    case 0x33: return ';';
    case 0x34: return '\'';
    case 0x35: return '`';
    case 0x36: return ',';
    case 0x37: return '.';
    case 0x38: return '/';
    case 0x48: return K_PAUSE;
    case 0x49: return K_INS;
    case 0x4A: return K_HOME;
    case 0x4B: return K_PGUP;
    case 0x4C: return K_DEL;
    case 0x4D: return K_END;
    case 0x4E: return K_PGDN;
    case 0x4F: return K_RIGHTARROW;
    case 0x50: return K_LEFTARROW;
    case 0x51: return K_DOWNARROW;
    case 0x52: return K_UPARROW;
    }
    return 0;
}

#define QSIZE 64
static struct { short key, down; } q[QSIZE];
static int qh, qt;
static unsigned char prev[8];

static void push(int key, int down)
{
    if (!key) return;
    int n = (qt + 1) % QSIZE;
    if (n == qh) return;
    q[qt].key = (short)key;
    q[qt].down = (short)down;
    qt = n;
}

static void poll_keys(void)
{
    unsigned char r[8];
    // A report with a tapped key is followed by one without it, so each
    // poll's report is diffed against the previous one.
    for (int guard = 0; guard < 4 && usbhid_poll(r); guard++) {
        static const struct { unsigned char mask; short key; } mods[3] = {
            { 0x11, K_CTRL }, { 0x22, K_SHIFT }, { 0x44, K_ALT } };
        for (int m = 0; m < 3; m++) {
            int was = (prev[0] & mods[m].mask) != 0, is = (r[0] & mods[m].mask) != 0;
            if (was != is) push(mods[m].key, is);
        }
        for (int i = 2; i < 8; i++) {          // released
            if (!prev[i]) continue;
            int still = 0;
            for (int j = 2; j < 8; j++) if (r[j] == prev[i]) still = 1;
            if (!still) push(hid_to_quake(prev[i]), 0);
        }
        for (int i = 2; i < 8; i++) {          // pressed
            if (!r[i]) continue;
            int was = 0;
            for (int j = 2; j < 8; j++) if (prev[j] == r[i]) was = 1;
            if (!was) push(hid_to_quake(r[i]), 1);
        }
        memcpy(prev, r, 8);
    }
}

#if USE_PADS
// Pads -> Quake keys. In menus/console A = Enter, B = Esc (Quake's menus
// only know keyboard keys); in game they are K_JOY1/2 (bound in autoexec).
// D-pad = arrow keys everywhere, Start = Esc (menu), the rest K_JOY / K_AUX.
#define K_JOY1 203
#define K_AUX1 207
extern int key_dest;                       // keys.h keydest_t: 0 = key_game
static void poll_pads(void)
{
    static uint32_t cur;
    static int cur_ok;
    static short held[PAD_MAX][PAD_NBUTTONS];   // Quake key sent for each press
    static const short base[PAD_NBUTTONS] = {
        [PAD_A] = K_JOY1, [PAD_B] = K_JOY1 + 1, [PAD_X] = K_JOY1 + 2, [PAD_Y] = K_JOY1 + 3,
        [PAD_LB] = K_AUX1, [PAD_RB] = K_AUX1 + 1, [PAD_LT] = K_AUX1 + 2, [PAD_RT] = K_AUX1 + 3,
        [PAD_BACK] = K_AUX1 + 4, [PAD_START] = K_ESCAPE, [PAD_LS] = K_AUX1 + 5, [PAD_RS] = K_AUX1 + 6,
        [PAD_UP] = K_UPARROW, [PAD_DOWN] = K_DOWNARROW, [PAD_LEFT] = K_LEFTARROW, [PAD_RIGHT] = K_RIGHTARROW,
        [PAD_MISC] = K_AUX1 + 7 };
    struct pad_event e[16];
    int n;
    if (!cur_ok) { cur = gamepad_cursor(); cur_ok = 1; }
    while ((n = gamepad_events(&cur, e, 16)) > 0)
        for (int i = 0; i < n; i++) {
            if (e[i].type != PADEV_BUTTON || e[i].code >= PAD_NBUTTONS) continue;
            short *h = &held[e[i].slot][e[i].code];
            if (e[i].value) {
                short k = base[e[i].code];
                if (key_dest != 0 && e[i].code == PAD_A) k = K_ENTER;
                if (key_dest != 0 && e[i].code == PAD_B) k = K_ESCAPE;
                if (!k) continue;
                *h = k;
                push(k, 1);
            } else if (*h) {
                push(*h, 0);
                *h = 0;
            }
        }
}

// Analogue sticks for IN_Move (in_pi.c): the first pad present.
int plat_pad_axes(short ax[6])
{
    struct pad_state st;
    for (int s = 0; s < PAD_MAX; s++)
        if (gamepad_state(s, &st) == 0) { for (int i = 0; i < 6; i++) ax[i] = st.axis[i]; return 1; }
    return 0;
}
#else
int plat_pad_axes(short ax[6]) { (void)ax; return 0; }
#endif

// Mice (USB, virtual): motion adds up for IN_Move (mouse look), buttons are
// K_MOUSE1..3, the wheel a K_MWHEEL press + release. Agent F.
#define K_MOUSE1 200
#define K_MWHEELUP 239
#define K_MWHEELDOWN 240
static int mouse_dx, mouse_dy, mouse_seen;

static void poll_mouse(void)
{
    struct vin_ev e[16];
    int n;
    while ((n = vinput_mouse_drain(e, 16)) > 0)
        for (int i = 0; i < n; i++) {
            if (e[i].type == VEV_MOUSE_MOVE) { mouse_dx += e[i].value; mouse_dy += e[i].value2; mouse_seen = 1; }
            else if (e[i].type == VEV_MOUSE_BUTTON) { if (e[i].code < 3) push(K_MOUSE1 + e[i].code, e[i].value != 0); mouse_seen = 1; }
            else if (e[i].type == VEV_MOUSE_WHEEL && e[i].value) {
                int k = e[i].value > 0 ? K_MWHEELUP : K_MWHEELDOWN;
                push(k, 1); push(k, 0);
            }
        }
}

int plat_mouse(int *dx, int *dy)
{
    poll_mouse();
    *dx = mouse_dx; *dy = mouse_dy;
    mouse_dx = mouse_dy = 0;
    return mouse_seen;
}

int plat_key_event(int *key, int *down)
{
    if (qh == qt) poll_keys();
    if (qh == qt) poll_mouse();
#if USE_PADS
    if (qh == qt) poll_pads();
#endif
    if (qh == qt) return 0;
    *key = q[qh].key;
    *down = q[qh].down;
    qh = (qh + 1) % QSIZE;
    return 1;
}

void plat_frame(void)
{
    feed();
    poll_keys();
    poll_mouse();
#if USE_PADS
    poll_pads();
#endif
#if USE_AUDIO
    audio_pump();
#endif
}

int plat_render_size(int *w, int *h)
{
    *w = QUAKE_RENDER_W;
    *h = QUAKE_RENDER_H;
    return 0;
}

const char *plat_cmdline(void) { return QUAKE_CMDLINE; }

static void halt_with_log(void) __attribute__((noreturn));
static void halt_with_log(void)
{
    // Show the log on the dashboard plane for a while, then reboot.
    quake_glue_show_dashboard();
    quake_video_up = 0;
    uint64_t end = read_cntpct() + 60ULL * read_cntfrq();
    while (read_cntpct() < end) {
        show_log(1);
        feed();
        unsigned char r[8];
        usbhid_poll(r);                        // keeps Ctrl+Alt+Del working
    }
    pi_reboot();
    for (;;) ;
}

void plat_quit(void)
{
    // Quake's globals can't be re-initialised in place: the way back to the
    // dashboard is a reboot (a few seconds; the dashboard comes straight up).
    dbg_log("quake: quit");
    pi_reboot();
    for (;;) ;
}

void plat_error(const char *msg)
{
    dbg_alert();
    dbg_log("quake: Sys_Error:");
    char b[DBG_LINE_LEN + 1];
    strncpy(b, msg, DBG_LINE_LEN);
    b[DBG_LINE_LEN] = 0;
    dbg_log(b);
    dbg_pin(5, b);
    halt_with_log();
}

static void exit_hook(int code)
{
    char b[32];
    snprintf(b, sizeof b, "quake: exit(%d)", code);
    plat_error(b);
}

static unsigned rd32(const unsigned char *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24;
}

// Pak size from its header and directory: the end of whichever comes last,
// the directory or a file (id's pak0.pak has progs.dat after the directory).
static unsigned long pak_size(const unsigned char *p)
{
    if (p[0] != 'P' || p[1] != 'A' || p[2] != 'C' || p[3] != 'K') return 0;
    unsigned long dirofs = rd32(p + 4), dirlen = rd32(p + 8);
    if (dirofs + dirlen > 64UL << 20) return 0;
    unsigned long end = dirofs + dirlen;
    for (unsigned long i = 0; i + 64 <= dirlen; i += 64) {
        unsigned long e = (unsigned long)rd32(p + dirofs + i + 56) + rd32(p + dirofs + i + 60);
        if (e > end) end = e;
    }
    return end;
}

void quake_start(void)
{
    t_base = read_cntpct();
    libc_heap_init((void *)0x40000000UL, 0x40000000UL);
    libc_console_hook = console_hook;
    libc_exit_hook = exit_hook;
    dbg_log("quake: starting");
    const unsigned char *pak = (const unsigned char *)QUAKE_PAK_ADDR;
    unsigned long sz = pak_size(pak);
    if ((!sz || sz > 64UL << 20) && (unsigned long)_end <= QUAKE_PAK_OLD) {
        pak = (const unsigned char *)QUAKE_PAK_OLD;   // a key whose config.txt has the old address
        sz = pak_size(pak);
        if (sz && sz <= 64UL << 20) dbg_log("quake: pak0.pak at the old 256 MB address: update config.txt to 0x18000000");
    }
    if (!sz || sz > 64UL << 20) {
        dbg_loghex("quake: no pak0.pak at ", QUAKE_PAK_ADDR);
        plat_error("pak0.pak missing (config.txt initramfs?)");
    }
    dbg_logdec("quake: pak0.pak bytes ", (long)sz);
    ramfs_add("id1/pak0.pak", (void *)pak, sz);
    // Extra key bindings on top of id's default.cfg (arrows, ctrl fire,
    // space jump, enter/esc menus): WASD movement, E also jumps.
    static const char autoexec[] =
        "bind w +forward\nbind s +back\nbind a +moveleft\nbind d +moveright\n"
        "bind e +jump\n"
#if USE_PADS
        // pad: A jump, B swim down, X/Y and LB/RB weapons, RT fire, LT jump,
        // L-stick click run, Back scores (sticks move/look: in_pi.c)
        "bind JOY1 +jump\nbind JOY2 +movedown\nbind JOY3 \"impulse 12\"\nbind JOY4 \"impulse 10\"\n"
        "bind AUX1 \"impulse 12\"\nbind AUX2 \"impulse 10\"\nbind AUX3 +jump\nbind AUX4 +attack\n"
        "bind AUX5 +showscores\nbind AUX6 +speed\n"
#endif
#if USE_AUDIO
        "_snd_mixahead 0.07\n"
#endif
        ;
    ramfs_add("id1/autoexec.cfg", (void *)autoexec, sizeof autoexec - 1);
    usbhid_poll(prev);                         // current key state = baseline
    quake_main();
}

// One line of stats drawn over the game image (pgl back-end fills quake_hud).
char quake_hud[160];
#ifndef QUAKE_HUD
#define QUAKE_HUD 1                        // -DQUAKE_HUD=0 hides the stats line
#endif
int quake_hud_on = QUAKE_HUD;
static unsigned hud_frames;
static uint64_t hud_t0;
static int hud_fps10;

static void hud_draw(uint32_t *px, int w, int h, int pitch, const char *s)
{
    int x0 = 4, y0 = 4;
    for (int i = 0; s[i] && x0 + 8 * (i + 1) < w; i++) {
        unsigned c = (unsigned char)s[i];
        if (c < 32) c = 32;
        const unsigned char *g = font[c < 224 ? c : 32];
        for (int y = 0; y < 8 && y0 + y < h; y++)
            for (int x = 0; x < 8; x++) {
                uint32_t *d = (uint32_t *)((char *)px + (size_t)(y0 + y) * pitch) + x0 + 8 * i + x;
                *d = (g[y] & (1u << x)) ? 0xFFFFFF40u : 0xFF000000u;
            }
    }
}

void quake_glue_present(const void *buf, int w, int h, int pitch)
{
    quake_video_up = 1;
    hud_frames++;
    uint64_t now = read_cntpct();
    if (!hud_t0) hud_t0 = now;
    if (now - hud_t0 >= read_cntfrq()) {
        hud_fps10 = (int)(hud_frames * 10ULL * read_cntfrq() / (now - hud_t0));
        hud_frames = 0;
        hud_t0 = now;
    }
    if (quake_hud_on && dbg_visible()) {   // F3 / Ctrl+Alt+D toggles it with the log
        char line[200];
        snprintf(line, sizeof line, "%d.%d fps  %s", hud_fps10 / 10, hud_fps10 % 10, quake_hud);
        hud_draw((uint32_t *)buf, w, h, pitch, line);
    }
    hvs_present_scaled(buf, (unsigned)w, (unsigned)h, (unsigned)pitch);
}

void quake_glue_show_dashboard(void)
{
    hvs_present_scaled(0, 0, 0, 0);
}

// PGL_SOFT=1 (reference software rasteriser) on the Pi: RGBA -> XRGB into a
// cached display buffer, clean it to DRAM, flip.
#define QDISP_MAX (1280 * 720)
static uint32_t __attribute__((aligned(4096), section(".fbmem"))) qdisp[2][QDISP_MAX];
static int qdisp_cur;
void pgl_soft_present(const uint32_t *rgba, int w, int h)
{
    if (w * h > QDISP_MAX) return;
    uint32_t *d = qdisp[qdisp_cur];
    for (int i = 0; i < w * h; i++) {
        uint32_t p = rgba[i];
        d[i] = 0xFF000000u | (p & 0xFF) << 16 | (p & 0xFF00) | ((p >> 16) & 0xFF);
    }
    dcache_clean_range(d, (unsigned long)w * h * 4);
    quake_glue_present(d, w, h, w * 4);
    qdisp_cur ^= 1;
    feed();
}

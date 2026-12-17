"""Home is the OS's only: no program ever sees it (the project owner, 2026-12-12).

Compiles abi.c's real keyboard path (kbd_last, kbd_rebase, poll_input) on the
host with stubs and drives it with boot reports: Home pressed, held and
released in the dashboard and in a game, across front switches, with the
"editing Home key" setting on and off. A program must never get a KEY_DOWN /
KEY_UP for 0x4A nor have it in its key state; the OS (homekey_key) must see
every press, first time, even when the hold switched the front program.
Also checks the other routes keep stripping it (inputdev.c for games,
the pad state ABI, the built-in Quake). Run: python3 test/homekey_host/test_no_home.py
"""
from pathlib import Path
import subprocess, tempfile, os, re, sys

ROOT = Path(__file__).resolve().parents[2]
abi = (ROOT / 'src/kernel/abi.c').read_text()

def body(src, signature):
    start = src.index(signature); end = src.index('{', start) + 1; depth = 1
    while depth:
        depth += (src[end] == '{') - (src[end] == '}'); end += 1
    return src[start:end]

start = abi.index('static unsigned char kbd_last[8];')
block = abi[start:abi.index('void abi_kbd_report_seen(', start)]
block += body(abi, 'void abi_kbd_report_seen(') + '\n'
block += body(abi, 'static void kbd_rebase(') + '\n'
block += body(abi, 'static void poll_input(') + '\n'

c = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "oskeys.h"
#define USE_PADS 0
#define HID_HOME 0x4A
#define HID_MEDIA_FIRST 0xE8
#define HID_MEDIA_LAST  0xEB
#define PIN_APP_SHELL 1
#define PIN_APP_GAME 0
#define PIN_EV_KEY_DOWN 1
#define PIN_EV_KEY_UP 2
#define HOMEKEY_KBD 0
#define OS_HOME_EDIT_HOME 1
struct prog { int slot, app_type; uint8_t hid_prev[8], keys[32]; };
static struct prog dash = { 1, PIN_APP_SHELL }, game = { 0, PIN_APP_GAME };
static int front_slot, setting = 1, homekey_level, homekey_presses, bad, keyevents;
static int bgsched_is_bg(struct prog *p) { (void)p; return 0; }
static int loader_front(void *x) { (void)x; return front_slot; }
static int loader_overlay_active(void) { return 0; }
static int os_settings_home_key(int k) { (void)k; return setting; }
static void volkeys_kbd_report(const unsigned char *r) { (void)r; }
static int volkeys_kbd_key(int k) { return k >= 0x7F && k <= 0x81 ? 0 : -1; }
static void media_key(int k) { (void)k; }
static void homekey_key(int src, int down) { (void)src; if (down && !homekey_level) homekey_presses++; homekey_level = down; }
static void set_key(struct prog *p, unsigned u, int on)
{
    if (u == HID_HOME && on) bad++;
    if (on) p->keys[u >> 3] |= (uint8_t)(1u << (u & 7)); else p->keys[u >> 3] &= (uint8_t)~(1u << (u & 7));
}
static void abi_event_push(struct prog *p, int type, int code, int value)
{
    (void)p; (void)type; (void)value;
    keyevents++;
    if (code == HID_HOME) { bad++; printf("FAIL a program got Home (event %d)\n", type); }
}
static void legacy_input_sample(void *r, uint8_t *k, void *p, void *e, void *pd) { (void)r; (void)k; (void)p; (void)e; (void)pd; }
static void *route(struct prog *p) { return p; }
static void routed_emit(void) {}
static void routed_pad(void) {}
static unsigned char q[64][8]; static int qh, qt;
static int usbhid_poll(unsigned char r[8]) { if (qh == qt) return 0; memcpy(r, q[qh++], 8); return 1; }
static void report(const unsigned char *keys, int n) { memset(q[qt], 0, 8); for (int i = 0; i < n; i++) q[qt][2 + i] = keys[i]; qt++; }
''' + block + r'''
static int fails;
#define CHECK(c, m) do { if (!(c)) { fails++; printf("FAIL %s\n", m); } else printf("ok   %s\n", m); } while (0)
static void frame(struct prog *p) { front_slot = p->slot; poll_input(p); }
static int has_home(struct prog *p) { return (p->keys[HID_HOME >> 3] >> (HID_HOME & 7)) & 1; }
static const unsigned char HOME[] = { HID_HOME }, ENTER[] = { 0x28 }, HOME_A[] = { HID_HOME, 0x04 };
int main(void)
{
    for (setting = 1; setting >= 0; setting--) {
        printf("-- editing Home key is Home: %d\n", setting);
        memset(&dash.keys, 0, 32); memset(&game.keys, 0, 32); memset(dash.hid_prev, 0, 8); memset(game.hid_prev, 0, 8);
        bad = 0; homekey_presses = homekey_level = 0;
        // dashboard: Enter launches the game; its release goes to the game
        report(ENTER, 1); frame(&dash);
        report(0, 0); frame(&game);
        // Home held in the game (with A pressed during it); the hold puts the
        // game away, so Home comes up under the dashboard
        report(HOME, 1); frame(&game);
        report(HOME_A, 2); frame(&game);
        report(HOME, 1); frame(&game);
        report(0, 0); frame(&dash);
        int first = homekey_presses;
        // back to the game; hold again: the OS must see this press
        frame(&game);
        report(HOME, 1); frame(&game);
        report(0, 0); frame(&game);
        // Home tapped in the dashboard itself
        report(HOME, 1); frame(&dash);
        report(0, 0); frame(&dash);
        CHECK(bad == 0, "no program got Home down, up or held");
        CHECK(!has_home(&dash) && !has_home(&game), "Home is in no program's key state");
        CHECK(!(dash.keys[0x28 >> 3] & (1u << (0x28 & 7))), "the dashboard's Enter is released (its KEY_UP came on return)");
        if (setting) {
            CHECK(first == 1, "the OS saw the first hold");
            CHECK(homekey_presses == 3, "the OS saw every Home press, the one after going back included");
        } else CHECK(homekey_presses == 0, "setting off: Home does nothing, and still reaches no program");
    }
    printf(fails ? "no-home: %d FAILED\n" : "no-home: all passed\n", fails);
    return fails != 0;
}
'''
fails = 0
with tempfile.TemporaryDirectory() as d:
    src = os.path.join(d, 't.c'); exe = os.path.join(d, 't')
    open(src, 'w').write(c)
    subprocess.check_call(['cc', '-std=c11', '-I', str(ROOT / 'src/kernel'), '-Wall', '-Wno-unused-function', '-Wno-unused-parameter', '-Werror', '-fsanitize=address,undefined', src, '-o', exe])
    fails += subprocess.call([exe])

def need(path, pattern, what):
    global fails
    s = (ROOT / path).read_text()
    if re.search(pattern, s): print('ok   ' + what)
    else: print('FAIL ' + what); fails += 1
need('src/kernel/inputdev.c', r'oskey_strip_map\(keys\)', 'games: inputdev strips the OS keys from every program route')
need('src/kernel/inputdev.c', r'buttons &= ~OSKEY_PAD_MASK', 'games: inputdev strips Guide from pad state')
need('src/kernel/abi.c', r'o->buttons = ps\.buttons & ~OSKEY_PAD_MASK', 'shell: the pad state ABI masks Guide')
need('src/kernel/abi.c', r'memcpy\(state, p->keys, 32\);\s*oskey_strip_map\(state\)', 'input_keys strips the OS keys')
need('src/kernel/abi.c', r'oskey_strip_map\(snapshot\.keys\)', 'input_player strips the OS keys')
sys.exit(1 if fails else 0)

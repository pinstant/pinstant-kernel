"""OS 7.2 input: the OS-key choke point, PIN_EV_TEXT and the INP1 pad deadzone.

Compiles abi.c's real abi_event_push_ex, pad_deadzone and pad_emit plus
keylayout.c on the host with stubs, and checks:
  - no event with an OS key (Home, Mute/Volume, media) or Guide is ever queued,
    whatever path made it;
  - PIN_EV_TEXT only when the program asked (INP1), with the layout applied
    (UK / DE / FR), Shift and AltGr, repeats; never for Ctrl / Alt / GUI chords
    nor control characters;
  - the deadzone: 0 inside, full range past it, triggers separately, repeated
    in-deadzone moves not resent; off = raw as before.
Run: python3 test/homekey_host/test_input_72.py
"""
from pathlib import Path
import subprocess, tempfile, os, sys

ROOT = Path(__file__).resolve().parents[2]
abi = (ROOT / 'src/kernel/abi.c').read_text()

def body(src, signature):
    start = src.index(signature); end = src.index('{', start) + 1; depth = 1
    while depth:
        depth += (src[end] == '{') - (src[end] == '}'); end += 1
    return src[start:end]

code = body(abi, 'void abi_event_push_ex(') + '\n' + body(abi, 'static int pad_deadzone(') + '\n' + body(abi, 'static void pad_emit(') + '\n'

c = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "oskeys.h"
#include "pin_input_abi.h"
#define PIN_APP_SHELL 1
#define PIN_APP_GAME 0
#define PIN_EV_KEY_DOWN 1
#define PIN_EV_KEY_UP 2
#define PIN_EV_PAD_BUTTON 3
#define PIN_EV_PAD_AXIS 4
#define PIN_EV_DEVICE_ADDED 16
#define PIN_EV_DEVICE_REMOVED 17
#define PIN_MOD_CTRL 1
#define PIN_MOD_SHIFT 2
#define PIN_MOD_ALT 4
#define PIN_MOD_GUI 8
#define PROG_EVQ 64
enum { PADEV_BUTTON, PADEV_AXIS, PADEV_ADDED, PADEV_REMOVED };
struct pm_event { int type; uint8_t slot; uint16_t code; int value; };
struct pin_event { uint16_t type, device, code, mods; int32_t value, value2; uint64_t time_us; };
struct prog { int app_type; uint8_t hid_prev[8], keys[32]; uint32_t input_flags; uint16_t dz_stick, dz_trig; int16_t dz_last[4][6];
              uint64_t last_input_ms; struct pin_event evq[PROG_EVQ]; int evh, evt, susp_evidx; };
static struct { int x; } evq_st;
static int layout = 2;
static int inputdev_text_layout(void) { return layout; }
int keylayout_cp(int layout, unsigned usage, unsigned mods);
static uint64_t abi_prog_time_us(struct prog *p) { (void)p; return 0; }
static uint64_t st_ms(void) { return 0; }
static void scrsave_event(struct prog *p, int t, int v, int v2) { (void)p; (void)t; (void)v; (void)v2; }
static int appthreads_loading_input(struct prog *p, uint32_t t, uint32_t c, int v) { (void)p; (void)t; (void)c; (void)v; return 0; }
static void evq_log(void) {}
static int evq_push(struct pin_event *q, int cap, int *h, int *t, const struct pin_event *e, void *st, int *idx)
{ (void)h; (void)st; (void)idx; if (*t < cap) q[(*t)++] = *e; return 0; }
static int loader_overlay_active(void) { return 0; }
static void *route(struct prog *p) { return p; }
static void legacy_input_pad_emitted(void *r, const struct pm_event *e) { (void)r; (void)e; }
static void event_push_dev(struct prog *p, int type, int code, int value, int device);
''' + code + r'''
static void event_push_dev(struct prog *p, int type, int code, int value, int device) { abi_event_push_ex(p, type, code, value, 0, device); }
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL "); } else printf("ok   "); printf(__VA_ARGS__); printf("\n"); } while (0)
static struct prog P;
static void reset(int type, uint32_t flags) { memset(&P, 0, sizeof P); P.app_type = type; P.input_flags = flags;
    P.dz_stick = PIN_INPUT_DEADZONE_STICK; P.dz_trig = PIN_INPUT_DEADZONE_TRIGGER; }
static int count(int type) { int n = 0; for (int i = 0; i < P.evt; i++) n += P.evq[i].type == type; return n; }
static int texts(uint32_t *out, int max) { int n = 0; for (int i = 0; i < P.evt; i++) if (P.evq[i].type == PIN_EV_TEXT && n < max) out[n++] = (uint32_t)P.evq[i].value; return n; }
static void key(int code, uint8_t mods, int rep) { P.hid_prev[0] = mods; P.keys[28] = mods; abi_event_push_ex(&P, PIN_EV_KEY_DOWN, code, rep, 0, 0); }
static void axis(int slot, int a, int v) { struct pm_event e = { PADEV_AXIS, (uint8_t)slot, (uint16_t)a, v }; pad_emit(&P, &e); }
int main(void)
{
    /* the OS keys, any path, any program */
    for (int t = 0; t < 2; t++) {
        reset(t ? PIN_APP_SHELL : PIN_APP_GAME, PIN_INPUT_F_TEXT);
        const int os[] = { 0x4A, 0x7F, 0x80, 0x81, 0xE8, 0xE9, 0xEA, 0xEB, 0xFF };
        for (unsigned i = 0; i < sizeof os / sizeof os[0]; i++) {
            abi_event_push_ex(&P, PIN_EV_KEY_DOWN, os[i], 0, 0, 0);
            abi_event_push_ex(&P, PIN_EV_KEY_UP, os[i], 0, 0, 0);
        }
        abi_event_push_ex(&P, PIN_EV_PAD_BUTTON, OSKEY_PAD_GUIDE_BIT, 1, 0, 1);
        abi_event_push_ex(&P, PIN_EV_PAD_BUTTON, OSKEY_PAD_GUIDE_BIT, 0, 0, 1);
        CHECK(P.evt == 0, "%s: no OS key or Guide event is ever queued (%d)", t ? "shell" : "game", P.evt);
        abi_event_push_ex(&P, PIN_EV_KEY_DOWN, 0x4B, 0, 0, 0);
        abi_event_push_ex(&P, PIN_EV_PAD_BUTTON, 0, 1, 0, 1);
        CHECK(count(PIN_EV_KEY_DOWN) == 1 && count(PIN_EV_PAD_BUTTON) == 1, "%s: other keys and buttons still are", t ? "shell" : "game");
    }
    uint32_t tx[16]; int n;
    /* text: off unless asked */
    reset(PIN_APP_GAME, 0); key(0x04, 0, 0);
    CHECK(count(PIN_EV_TEXT) == 0, "no PIN_EV_TEXT for a program that did not ask (old packages)");
    /* UK (INPUT_KBD_UK = 2) */
    layout = 2; reset(PIN_APP_GAME, PIN_INPUT_F_TEXT);
    key(0x04, 0, 0); key(0x04, 0x02, 0); key(0x1F, 0x02, 0); key(0x32, 0, 0); key(0x04, 0, 3);
    n = texts(tx, 16);
    CHECK(n == 5 && tx[0] == 'a' && tx[1] == 'A' && tx[2] == '"' && tx[3] == '#' && tx[4] == 'a', "UK: a A \" # and a repeat (%d: %x %x %x %x)", n, tx[0], tx[1], tx[2], tx[3]);
    CHECK(P.evq[P.evt - 1].type == PIN_EV_TEXT && P.evq[P.evt - 1].value2 == 3 && P.evq[P.evt - 1].code == 0x04, "the repeat count and the key travel with the character");
    /* DE: z/y swapped, AltGr+Q = @, AltGr+E = euro */
    layout = 3; reset(PIN_APP_SHELL, PIN_INPUT_F_TEXT);
    key(0x1C, 0, 0); key(0x1D, 0, 0); key(0x14, 0x40, 0); key(0x08, 0x40, 0);
    n = texts(tx, 16);
    CHECK(n == 4 && tx[0] == 'z' && tx[1] == 'y' && tx[2] == '@' && tx[3] == 0x20AC, "DE: z y @ euro (%d: %x %x %x %x)", n, tx[0], tx[1], tx[2], tx[3]);
    /* FR: A on the Q key, e-acute on 2 */
    layout = 4; reset(PIN_APP_GAME, PIN_INPUT_F_TEXT);
    key(0x14, 0, 0); key(0x1F, 0, 0);
    n = texts(tx, 16);
    CHECK(n == 2 && tx[0] == 'a' && tx[1] == 0xE9, "FR: a, e-acute (%d: %x %x)", n, tx[0], tx[1]);
    /* no text for chords and control keys */
    layout = 1; reset(PIN_APP_GAME, PIN_INPUT_F_TEXT);
    key(0x06, 0x01, 0); key(0x06, 0x10, 0); key(0x06, 0x04, 0); key(0x06, 0x08, 0);
    key(0x28, 0, 0); key(0x2A, 0, 0); key(0x29, 0, 0); key(0x2B, 0, 0); key(0x4F, 0, 0); key(0x3A, 0, 0);
    CHECK(count(PIN_EV_TEXT) == 0 && count(PIN_EV_KEY_DOWN) == 10, "no text for Ctrl / Alt / GUI chords, Enter, Backspace, Esc, Tab, arrows, F1 (keys still come)");
    /* deadzone */
    reset(PIN_APP_GAME, 0);
    axis(0, 0, 3000); axis(0, 0, 3000);
    CHECK(count(PIN_EV_PAD_AXIS) == 2 && P.evq[0].value == 3000, "deadzone off: raw values as before");
    reset(PIN_APP_GAME, PIN_INPUT_F_PAD_DEADZONE);
    axis(0, 0, 3000); axis(0, 0, 7999); axis(0, 0, -7000);
    CHECK(count(PIN_EV_PAD_AXIS) == 0, "inside the stick deadzone: nothing sent (it rests at 0)");
    axis(0, 0, 32767); axis(0, 0, -32768); axis(0, 0, 20384);
    CHECK(count(PIN_EV_PAD_AXIS) == 3 && P.evq[0].value == 32767 && P.evq[1].value == -32768, "full range past it (%d %d)", P.evq[0].value, P.evq[1].value);
    CHECK(P.evq[2].value > 16000 && P.evq[2].value < 16800, "rescaled in between (20384 -> %d)", P.evq[2].value);
    axis(0, 4, 1500); axis(0, 4, 2500); axis(0, 4, 32767);
    CHECK(count(PIN_EV_PAD_AXIS) == 5 && P.evq[3].value > 0 && P.evq[3].value < 1000 && P.evq[4].value == 32767, "triggers: their own deadzone (2000)");
    axis(0, 0, 0);
    CHECK(count(PIN_EV_PAD_AXIS) == 6 && P.evq[5].value == 0, "back to rest: one 0");
    P.dz_stick = 0; /* (the table's 0 means default; pad_deadzone itself takes what is stored) */
    printf(fails ? "input-7.2: %d FAILED\n" : "input-7.2: all passed\n", fails);
    return fails != 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src = os.path.join(d, 't.c'); exe = os.path.join(d, 't')
    open(src, 'w').write(c)
    subprocess.check_call(['cc', '-std=c11', '-Wall', '-Wno-unused-function', '-Wno-unused-parameter', '-Werror', '-fsanitize=address,undefined',
                           '-I', str(ROOT / 'src/kernel'), '-DKEYLAYOUT_HOST', src, str(ROOT / 'src/kernel/keylayout.c'), '-o', exe])
    sys.exit(subprocess.call([exe]))

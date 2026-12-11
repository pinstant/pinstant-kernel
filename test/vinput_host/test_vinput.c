// Host test of src/kernel/vinput.c (pure part) + virtual pads in gamepad.c.
#include <stdio.h>
#include <string.h>
#include "vinput.h"
#include "gamepad.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint8_t last_rep[8];
static int kbd_calls, notes, note_dev, note_kind, mouse_n, mouse_last[4];
static void s_kbd(const uint8_t r[8]) { memcpy(last_rep, r, 8); kbd_calls++; }
static int s_attach(int kind, int want) { return gamepad_attach_virtual(kind, want); }
static int s_set(int slot, uint32_t b, const int16_t ax[6]) { return gamepad_set_state(slot, b, ax); }
static void s_detach(int slot) { gamepad_detach(slot); }
static void s_mouse(int t, int c, int v, int v2) { mouse_n++; mouse_last[0] = t; mouse_last[1] = c; mouse_last[2] = v; mouse_last[3] = v2; }
static void s_note(int d, int k) { notes++; note_dev = d; note_kind = k; }
static const struct vin_sink SINK = { s_kbd, s_attach, s_set, s_detach, s_mouse, s_note };

static int has_key(const uint8_t r[8], int u) { for (int i = 2; i < 8; i++) if (r[i] == u) return 1; return 0; }

#define A ((uintptr_t)0x1000)
#define Bo ((uintptr_t)0x2000)

static void key(struct vin *v, uintptr_t o, int h, int u, int down, uint64_t t)
{
    struct vin_ev e = { VEV_KEY, (uint16_t)u, down, 0 };
    CHECK(vin_push(v, o, h, &e, 1, t) == 1);
}

int main(void)
{
    static struct vin v;
    vin_init(&v, &SINK);
    uint64_t t = 1000000;

    // ---- keyboards: merge, modifiers, rollover, ups ----
    int k1 = vin_create(&v, A, VIN_KEYBOARD, 0, -1, "kbd one", t);
    int k2 = vin_create(&v, Bo, VIN_KEYBOARD, 0, -1, "kbd two", t);
    CHECK(k1 > 0 && k2 > 0 && k1 != k2);
    key(&v, A, k1, 0x04, 1, t);                 // a
    key(&v, A, k1, 0xE1, 1, t);                 // left shift
    key(&v, Bo, k2, 0x05, 1, t);                // b on the other keyboard
    key(&v, Bo, k2, 0x04, 1, t);                // a again: listed once
    CHECK(last_rep[0] == 0x02 && has_key(last_rep, 0x04) && has_key(last_rep, 0x05));
    int cnt = 0; for (int i = 2; i < 8; i++) cnt += last_rep[i] == 0x04;
    CHECK(cnt == 1);
    CHECK(notes > 0 && note_dev == 0);
    key(&v, A, k1, 0x04, 0, t);
    CHECK(has_key(last_rep, 0x04));             // still held by keyboard two
    for (int u = 0x10; u < 0x18; u++) key(&v, A, k1, u, 1, t);   // more than 6: extras dropped, no crash
    CHECK(!vin_push(&v, Bo, k1, 0, 0, t) || vin_push(&v, Bo, k1, 0, 0, t) == -1);   // not the owner
    CHECK(vin_push(&v, Bo, k1, 0, 0, t) == -1);

    // ---- owner gone: everything up ----
    vin_owner_gone(&v, A);
    CHECK(last_rep[0] == 0 && !has_key(last_rep, 0x10) && has_key(last_rep, 0x05));
    CHECK(vin_push(&v, A, k1, 0, 0, t) == -1);  // old handle dead
    vin_owner_gone(&v, Bo);
    for (int i = 0; i < 8; i++) CHECK(last_rep[i] == 0);
    CHECK(vin_count(&v) == 0);

    // ---- limits ----
    int hs[8];
    for (int i = 0; i < 4; i++) CHECK((hs[i] = vin_create(&v, A, VIN_KEYBOARD, 0, -1, "x", t)) > 0);
    CHECK(vin_create(&v, A, VIN_KEYBOARD, 0, -1, "x", t) == -2);   // per owner
    for (int i = 4; i < 8; i++) CHECK((hs[i] = vin_create(&v, (uintptr_t)(0x3000 + i), VIN_MOUSE, 0, -1, "m", t)) > 0);
    CHECK(vin_create(&v, Bo, VIN_KEYBOARD, 0, -1, "x", t) == -2);  // in all
    CHECK(vin_create(&v, Bo, 9, 0, -1, "x", t) == -1);
    vin_owner_gone(&v, A);
    for (int i = 4; i < 8; i++) vin_owner_gone(&v, (uintptr_t)(0x3000 + i));

    // ---- rate limit: burst 256, then 1000/s ----
    int kr = vin_create(&v, A, VIN_KEYBOARD, 0, -1, "fast", t);
    static struct vin_ev many[600];
    for (int i = 0; i < 600; i++) many[i] = (struct vin_ev){ VEV_KEY, 0x04, i & 1, 0 };
    CHECK(vin_push(&v, A, kr, many, 600, t) == VIN_BURST);
    CHECK(v.drops_total == 600 - VIN_BURST);
    CHECK(vin_push(&v, A, kr, many, 600, t + 100000) == 100);       // 100 ms later: 100 more
    vin_owner_gone(&v, A);

    // ---- mouse ----
    int m = vin_create(&v, A, VIN_MOUSE, 0, -1, "mouse", t);
    struct vin_ev me[3] = { { VEV_MOUSE_MOVE, 0, 5, -3 }, { VEV_MOUSE_BUTTON, 0, 1, 0 }, { VEV_KEY, 0x04, 1, 0 } };
    mouse_n = 0;
    CHECK(vin_push(&v, A, m, me, 3, t) == 3);
    CHECK(mouse_n == 2 && mouse_last[0] == VEV_MOUSE_BUTTON && mouse_last[2] == 1);   // key on a mouse ignored
    vin_owner_gone(&v, A);
    CHECK(mouse_n == 3 && mouse_last[0] == VEV_MOUSE_BUTTON && mouse_last[2] == 0);   // button let go

    // ---- pads: slots, events like USB, Guide, release ----
    uint32_t cur = gamepad_cursor();
    int p1 = vin_create(&v, A, VIN_PAD, PAD_KIND_PS5, 2, "player 3", t);
    CHECK(p1 > 0);
    struct pad_state ps;
    CHECK(gamepad_state(2, &ps) == 0 && ps.kind == PAD_KIND_PS5 && gamepad_source(2) == PAD_SRC_VIRTUAL);
    CHECK(vin_create(&v, Bo, VIN_PAD, PAD_KIND_XBOXONE, 2, "taken", t) == -2);
    int p2 = vin_create(&v, Bo, VIN_PAD, 0, -1, "any", t);
    CHECK(p2 > 0 && gamepad_state(0, &ps) == 0 && ps.kind == PAD_KIND_XBOXONE);
    struct pad_event pe[32];
    int n = gamepad_events(&cur, pe, 32);
    CHECK(n == 2 && pe[0].type == PADEV_ADDED && pe[0].slot == 2 && pe[0].code == PAD_KIND_PS5 && pe[0].value == PAD_SRC_VIRTUAL);
    notes = 0;
    struct vin_ev pb[3] = { { VEV_PAD_BUTTON, PAD_A, 1, 0 }, { VEV_PAD_AXIS, PAD_AX_LX, -32768, 0 }, { VEV_PAD_AXIS, PAD_AX_RT, 40000, 0 } };
    CHECK(vin_push(&v, A, p1, pb, 3, t) == 3);
    CHECK(notes == 1 && note_dev == 1 && note_kind == PAD_KIND_PS5);
    CHECK(gamepad_state(2, &ps) == 0 && (ps.buttons & (1u << PAD_A)) && (ps.buttons & (1u << PAD_RT)) &&
          ps.axis[PAD_AX_LX] == -32768 && ps.axis[PAD_AX_RT] == 32767);
    n = gamepad_events(&cur, pe, 32);
    int sawA = 0, sawRT = 0, sawLX = 0;
    for (int i = 0; i < n; i++) {
        if (pe[i].type == PADEV_BUTTON && pe[i].code == PAD_A && pe[i].value == 1 && pe[i].slot == 2) sawA = 1;
        if (pe[i].type == PADEV_BUTTON && pe[i].code == PAD_RT && pe[i].value == 1) sawRT = 1;
        if (pe[i].type == PADEV_AXIS && pe[i].code == PAD_AX_LX && pe[i].value == -32768) sawLX = 1;
    }
    CHECK(sawA && sawRT && sawLX);
    CHECK(gamepad_keys() != 0);                  // the kernel UI sees it too
    // Guide: counted for the OS, never an app event
    struct vin_ev g = { VEV_PAD_BUTTON, PAD_GUIDE, 1, 0 };
    vin_push(&v, A, p1, &g, 1, t);
    CHECK(gamepad_guide_down() && gamepad_guide_taken() == 1);
    n = gamepad_events(&cur, pe, 32);
    for (int i = 0; i < n; i++) CHECK(!(pe[i].type == PADEV_BUTTON && pe[i].code == PAD_GUIDE));
    // release: all ups, pad stays
    CHECK(vin_release(&v, A, p1) == 0);
    CHECK(gamepad_state(2, &ps) == 0 && ps.buttons == 0 && ps.axis[PAD_AX_LX] == 0 && !gamepad_guide_down());
    n = gamepad_events(&cur, pe, 32);
    int upA = 0;
    for (int i = 0; i < n; i++) if (pe[i].type == PADEV_BUTTON && pe[i].code == PAD_A && pe[i].value == 0) upA = 1;
    CHECK(upA);
    // a USB-style report can't touch a virtual pad's state through gamepad_set_state's twin
    CHECK(gamepad_set_state(1, 1, ps.axis) == -1);   // empty slot
    // crash of the owner: removed
    vin_push(&v, A, p1, pb, 1, t);
    vin_owner_gone(&v, A);
    CHECK(gamepad_state(2, &ps) == -1 || ps.kind == 0);
    n = gamepad_events(&cur, pe, 32);
    int up = 0, rem = 0;
    for (int i = 0; i < n; i++) { if (pe[i].type == PADEV_BUTTON && pe[i].value == 0) up = 1; if (pe[i].type == PADEV_REMOVED && pe[i].slot == 2) rem = 1; }
    CHECK(up && rem);

    // ---- revoke: all gone, owners refused until they go ----
    CHECK(vin_create(&v, A, VIN_KEYBOARD, 0, -1, "k", t) > 0);
    CHECK(vin_revoke_all(&v) == 2);              // Bo's pad + A's keyboard
    CHECK(vin_count(&v) == 0 && gamepad_count() == 0);
    CHECK(vin_create(&v, A, VIN_KEYBOARD, 0, -1, "k", t) == -3);
    vin_owner_gone(&v, A);
    CHECK(vin_create(&v, A, VIN_KEYBOARD, 0, -1, "k", t) > 0);
    vin_owner_gone(&v, A);

    // ---- remote idle: release after 15 s, remove after 60 s ----
    int rk = vin_create(&v, VIN_OWNER_REMOTE, VIN_KEYBOARD, 0, -1, "pinctl keyboard", t);
    key(&v, VIN_OWNER_REMOTE, rk, 0x2C, 1, t);
    vin_idle(&v, t + 10000000ull);
    CHECK(has_key(last_rep, 0x2C));
    vin_idle(&v, t + 16000000ull);
    CHECK(!has_key(last_rep, 0x2C) && vin_count(&v) == 1);
    vin_idle(&v, t + 61000000ull);
    CHECK(vin_count(&v) == 0);
    int pk = vin_create(&v, A, VIN_KEYBOARD, 0, -1, "app", t);     // programs never time out
    key(&v, A, pk, 0x2C, 1, t);
    vin_idle(&v, t + 120000000ull);
    CHECK(has_key(last_rep, 0x2C) && vin_count(&v) == 1);
    vin_owner_gone(&v, A);

    if (fails) { printf("vinput: %d failure(s)\n", fails); return 1; }
    printf("vinput: all passed\n");
    return 0;
}

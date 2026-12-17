// test_duo.c - Pinstant Duo, phase 0: the halves, the player mapping and
// the per-copy input routes (legacy_input_sample_ex). GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "duo.h"
#include "legacy_input.h"
#include "gamepad.h"
#include "pin_abi.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// ---- fake input devices: OS players 0..7 --------------------------------
static struct input_player_state os[8];
uint32_t inputdev_player_epoch(unsigned p) { (void)p; return 1; }
int inputdev_player_legacy(unsigned p, struct input_player_state *out) { if (p >= 8) return -1; *out = os[p]; return 0; }
void padmedia_reset_slot(unsigned s) { (void)s; }

struct seen { int pad_buttons[8]; int added[8]; int keys_down; };
static void emit(void *c, int type, int dev, int code, int v, int v2)
{
    (void)dev; (void)code; (void)v; (void)v2;
    struct seen *s = c;
    if (type == PIN_EV_KEY_DOWN) s->keys_down++;
}
static void pad(void *c, const struct pm_event *e)
{
    struct seen *s = c;
    if (e->type == PADEV_BUTTON && e->value) s->pad_buttons[e->slot] |= 1 << e->code;
    if (e->type == PADEV_ADDED) s->added[e->slot]++;
}

int main(void)
{
    struct duo_rect r;
    duo_half(DUO_SPLIT_SIDE, 0, 1920, 1080, &r);
    CHECK(r.x == 0 && r.y == 0 && r.w == 960 && r.h == 1080);
    duo_half(DUO_SPLIT_SIDE, 1, 1920, 1080, &r);
    CHECK(r.x == 960 && r.y == 0 && r.w == 960 && r.h == 1080);
    duo_half(DUO_SPLIT_STACKED, 0, 1920, 1080, &r);
    CHECK(r.x == 0 && r.y == 0 && r.w == 1920 && r.h == 540);
    duo_half(DUO_SPLIT_STACKED, 1, 1920, 1080, &r);
    CHECK(r.x == 0 && r.y == 540 && r.h == 540);
    duo_half(DUO_SPLIT_SIDE, 1, 1280, 720, &r);
    CHECK(r.w == 640 && r.x == 640 && (r.w % 16) == 0);
    duo_half(DUO_SPLIT_SIDE, 1, 1366, 768, &r);   // odd widths: 16-aligned, flush right
    CHECK(r.w == 672 && r.x + (int)r.w == 1366);

    CHECK(duo_os_player(0, 0) == 0);
    CHECK(duo_os_player(1, 0) == 1);
    CHECK(duo_os_player(1, 1) == -1);   // a copy sees only its own player
    CHECK(duo_os_player(0, 3) == -1);

    // Routes: copy 1 (base 0) and copy 2 (base 1), one player each.
    os[0].flags = 1; os[0].pad_kind = 1; os[0].buttons = 1u << 0;   // P1 holds A
    os[1].flags = 1; os[1].pad_kind = 1; os[1].buttons = 1u << 1;   // P2 holds B
    os[2].flags = 1; os[2].pad_kind = 1; os[2].buttons = 1u << 2;   // P3: nobody's
    os[1].keys[4] = 1;                                                // a key on P2's keyboard
    struct legacy_input r1, r2;
    legacy_input_reset(&r1); legacy_input_reset(&r2);
    uint8_t k1[32], k2[32];
    struct seen s1, s2; memset(&s1, 0, sizeof s1); memset(&s2, 0, sizeof s2);
    legacy_input_sample_ex(&r1, 0, 1, k1, &s1, emit, pad);
    legacy_input_sample_ex(&r2, 1, 1, k2, &s2, emit, pad);
    CHECK(s1.added[0] == 1 && s1.pad_buttons[0] == 1);              // copy 1: P1's A as its player 0
    CHECK(s2.added[0] == 1 && s2.pad_buttons[0] == 2);              // copy 2: P2's B as its player 0
    for (int p = 1; p < 8; p++) {
        CHECK(!s1.added[p] && !s1.pad_buttons[p]);                  // nobody else's pad leaks in
        CHECK(!s2.added[p] && !s2.pad_buttons[p]);
    }
    CHECK(s1.keys_down == 0 && s2.keys_down == 1);                  // keys follow the player
    CHECK(k2[4] == 1 && k1[4] == 0);

    // The old entry point still sees all eight.
    struct legacy_input r3; legacy_input_reset(&r3);
    uint8_t k3[32]; struct seen s3; memset(&s3, 0, sizeof s3);
    legacy_input_sample(&r3, k3, &s3, emit, pad);
    CHECK(s3.added[0] && s3.added[1] && s3.added[2]);
    CHECK(s3.pad_buttons[1] == 2 && s3.pad_buttons[2] == 4);

    char msg[PIN_DUO_MAX] = "join", rx[PIN_DUO_MAX];
    duo_link_reset(1);
    CHECK(duo_link_call(0, PIN_DUO_INDEX, NULL, 0) == 0);
    CHECK(duo_link_call(1, PIN_DUO_INDEX, NULL, 0) == 1);
    CHECK(duo_link_call(0, PIN_DUO_MODE, NULL, 0) == 1);
    CHECK(duo_link_call(0, PIN_DUO_JOIN, NULL, 0) < 0);
    CHECK(duo_link_call(0, PIN_DUO_ACCEPT, NULL, 0) == 0);
    CHECK(duo_link_call(1, PIN_DUO_JOIN, NULL, 0) == 1);
    CHECK(duo_link_call(1, PIN_DUO_SEND, msg, 5) == 1);
    CHECK(duo_link_call(0, PIN_DUO_ACCEPT, NULL, 0) == 1);
    CHECK(duo_link_call(0, PIN_DUO_ACCEPT, NULL, 0) == 0);
    CHECK(duo_link_call(1, PIN_DUO_RECV, rx, sizeof rx) == 0);
    CHECK(duo_link_call(0, PIN_DUO_RECV, rx, 4) < 0);
    CHECK(duo_link_call(0, PIN_DUO_RECV, rx, sizeof rx) == 5 && !memcmp(rx, msg, 5));
    CHECK(duo_link_call(0, PIN_DUO_SEND, msg, sizeof msg + 1) < 0);
    CHECK(duo_link_call(0, PIN_DUO_SEND, NULL, 1) < 0);
    int slots = duo_link_call(0, PIN_DUO_SPACE, NULL, 0);
    CHECK(slots > 1);
    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < slots - 1; ++i) {
            msg[0] = i;
            CHECK(duo_link_call(0, PIN_DUO_FAST, msg, 1) == 1);
        }
        CHECK(duo_link_call(0, PIN_DUO_FAST, msg, 1) == 0);
        CHECK(duo_link_call(0, PIN_DUO_SEND, msg, sizeof msg) == 1);
        CHECK(duo_link_call(0, PIN_DUO_SEND, msg, 1) == 0);
        for (int i = 0; i < slots - 1; ++i)
            CHECK(duo_link_call(1, PIN_DUO_RECV, rx, sizeof rx) == (1 | PIN_DUO_FAST_FLAG) && rx[0] == i);
        CHECK(duo_link_call(1, PIN_DUO_RECV, rx, sizeof rx) == sizeof msg && !memcmp(rx, msg, sizeof msg));
    }
    CHECK(duo_link_call(0, PIN_DUO_SEND, msg, 5) == 1);
    CHECK(duo_link_call(0, PIN_DUO_CLOSE, NULL, 0) == 1);
    CHECK(duo_link_call(1, PIN_DUO_RECV, rx, sizeof rx) < 0);
    duo_link_reset(0);
    CHECK(duo_link_call(1, PIN_DUO_JOIN, NULL, 0) == 1);
    CHECK(duo_link_call(1, PIN_DUO_RECV, rx, sizeof rx) == 0);

    // A tab reserves Q/E alongside the bumpers. They are edge-triggered,
    // hidden from client events and snapshots, and ordinary keys elsewhere.
    {
        struct legacy_input tab = {0};
        struct seen seen = {0};
        uint8_t keys[32];
        memset(os, 0, sizeof os);
        tab.steal = (1u << PIN_PAD_LB) | (1u << PIN_PAD_RB);
        os[0].keys[2] = 16;
        legacy_input_sample(&tab, keys, &seen, emit, pad);
        CHECK(tab.stolen == (1u << PIN_PAD_LB) && !keys[2] && !seen.keys_down);
        tab.stolen = 0;
        legacy_input_sample(&tab, keys, &seen, emit, pad);
        CHECK(!tab.stolen);
        os[0].keys[2] = 0; os[0].keys[1] = 1;
        legacy_input_sample(&tab, keys, &seen, emit, pad);
        CHECK(tab.stolen == (1u << PIN_PAD_RB) && !keys[1] && !seen.keys_down);
        struct input_player_state snapshot = os[0];
        legacy_input_visible(&tab, 0, &snapshot, 0);
        CHECK(!snapshot.keys[1]);
        legacy_input_reset(&tab);
        legacy_input_sample(&tab, keys, &seen, emit, pad);
        CHECK(keys[1] && seen.keys_down == 1 && !tab.stolen);
    }
    printf("duo_host: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

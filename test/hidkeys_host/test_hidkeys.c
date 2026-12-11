// Host test and fuzz of src/kernel/hidkeys.c: the consumer / system-control
// keys of real descriptor shapes, then hostile descriptors and reports
// (built with the address and undefined-behaviour sanitizers by run.py).
// GPL-2.0-or-later.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/kernel/hidkeys.h"
static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)
#define B(k) (1u << (k))

// A wireless receiver's second interface: mouse (ID 2), consumer keys as a
// 16-bit array of two (ID 3), system control as a 2-bit array (ID 4).
static const uint8_t receiver[] = {
    0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x85,0x02, 0x09,0x01, 0xA1,0x00,
      0x05,0x09, 0x19,0x01, 0x29,0x10, 0x15,0x00, 0x25,0x01, 0x95,0x10, 0x75,0x01, 0x81,0x02,
      0x05,0x01, 0x16,0x01,0xF8, 0x26,0xFF,0x07, 0x75,0x0C, 0x95,0x02, 0x09,0x30, 0x09,0x31, 0x81,0x06,
      0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x09,0x38, 0x81,0x06,
      0x05,0x0C, 0x0A,0x38,0x02, 0x95,0x01, 0x81,0x06,
    0xC0, 0xC0,
    0x05,0x0C, 0x09,0x01, 0xA1,0x01, 0x85,0x03, 0x75,0x10, 0x95,0x02, 0x15,0x01, 0x26,0x8C,0x02,
      0x19,0x01, 0x2A,0x8C,0x02, 0x81,0x00, 0xC0,
    0x05,0x01, 0x09,0x80, 0xA1,0x01, 0x85,0x04, 0x75,0x02, 0x95,0x01, 0x15,0x01, 0x25,0x03,
      0x09,0x82, 0x09,0x81, 0x09,0x83, 0x81,0x60, 0x75,0x06, 0x81,0x03, 0xC0,
};
// A keyboard's own second interface: one bit per key, no report ID, with a
// 32-bit (extended) usage and usages on two pages in one report.
static const uint8_t bitmap[] = {
    0x05,0x0C, 0x09,0x01, 0xA1,0x01, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08,
      0x09,0xE9, 0x09,0xEA, 0x09,0xE2, 0x09,0xCD, 0x09,0xB5, 0x09,0xB6, 0x09,0xB7, 0x0A,0x23,0x02, 0x81,0x02,
      0x95,0x03, 0x0B,0x81,0x00,0x01,0x00, 0x0B,0x82,0x00,0x01,0x00, 0x0B,0x83,0x00,0x01,0x00, 0x81,0x02,
      0x95,0x05, 0x81,0x01,
    0xC0,
};
// A range of bits: Usage Minimum / Maximum over a variable field.
static const uint8_t ranged[] = {
    0x05,0x0C, 0x09,0x01, 0xA1,0x01, 0x85,0x07, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08,
      0x19,0xB5, 0x29,0xBC, 0x81,0x02, 0xC0,
};
// No keys of ours: a plain boot keyboard.
static const uint8_t keyboard[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
    0x95,0x01, 0x75,0x08, 0x81,0x01, 0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x19,0x00, 0x29,0x65, 0x81,0x00, 0xC0,
};

static uint32_t rnd_state = 0x1234567;
static uint32_t rnd(void) { rnd_state ^= rnd_state << 13; rnd_state ^= rnd_state >> 17; rnd_state ^= rnd_state << 5; return rnd_state; }

// Whatever the bytes are: parse must stay inside them, and what it returns
// must be usable by decode on any report without reading outside that either.
static void hostile(const uint8_t *d, size_t n)
{
    struct hidkeys k;
    uint8_t *copy = malloc(n ? n : 1);               // exact size: the sanitizer sees any read past the end
    if (n) memcpy(copy, d, n);
    int r = hidkeys_parse(copy, n, &k);
    free(copy);
    if (r < 0) { if (k.nf || k.nlist) { printf("FAIL: a refused descriptor left fields behind\n"); fails++; } return; }
    if (r != k.nf || k.nf > HIDKEYS_FIELDS || k.nlist > HIDKEYS_LIST) { printf("FAIL: field counts out of range\n"); fails++; return; }
    for (int t = 0; t < 6; t++) {
        size_t len = t == 0 ? 0 : t == 1 ? 1 : rnd() % 70;
        uint8_t *rep = malloc(len ? len : 1);
        for (size_t i = 0; i < len; i++) rep[i] = (uint8_t)rnd();
        uint32_t down = rnd();
        hidkeys_decode(&k, rep, len, &down);
        free(rep);
    }
}

int main(void)
{
    struct hidkeys k;
    uint32_t down = 0;
    // ---- the receiver ----
    CHECK(hidkeys_parse(receiver, sizeof receiver, &k) == 2 && k.uses_ids, "receiver: a consumer array and a system-control array");
    uint8_t home[] = { 3, 0x23, 0x02, 0, 0 }, none[] = { 3, 0, 0, 0, 0 }, vol_and_home[] = { 3, 0xE9, 0, 0x23, 0x02 };
    uint8_t mouse[] = { 2, 0, 0, 5, 0, 0, 0, 0 }, sleep_[] = { 4, 1 }, power[] = { 4, 2 }, sys_up[] = { 4, 0 };
    CHECK(hidkeys_decode(&k, home, sizeof home, &down) == 1 && down == B(HK_HOME), "AC Home down");
    CHECK(hidkeys_decode(&k, mouse, sizeof mouse, &down) == 0 && down == B(HK_HOME), "a mouse report is not ours and changes nothing");
    CHECK(hidkeys_decode(&k, power, sizeof power, &down) == 1 && down == (B(HK_HOME) | B(HK_POWER)), "the power key, on its own report ID, leaves Home held");
    CHECK(hidkeys_decode(&k, vol_and_home, sizeof vol_and_home, &down) == 1 && down == (B(HK_HOME) | B(HK_VOL_UP) | B(HK_POWER)), "two consumer keys at once");
    CHECK(hidkeys_decode(&k, none, sizeof none, &down) == 1 && down == B(HK_POWER), "consumer keys released; power still held");
    CHECK(hidkeys_decode(&k, sleep_, sizeof sleep_, &down) == 1 && down == B(HK_SLEEP), "sleep replaces power in the same slot");
    CHECK(hidkeys_decode(&k, sys_up, sizeof sys_up, &down) == 1 && down == 0, "released");
    uint8_t other[] = { 3, 0x8A, 0x01, 0, 0 };       // AL Email: a consumer key we do not name
    CHECK(hidkeys_decode(&k, other, sizeof other, &down) == 1 && down == 0, "a consumer key outside the list is nothing");
    uint8_t shortrep[] = { 3, 0x23 };
    down = B(HK_MUTE);
    CHECK(hidkeys_decode(&k, shortrep, sizeof shortrep, &down) == 0 && down == B(HK_MUTE), "a report cut short is ignored");
    CHECK(hidkeys_decode(&k, home, 0, &down) == 0 && hidkeys_decode(&k, 0, 5, &down) == 0, "an empty report is ignored");
    uint8_t unknown_id[] = { 9, 0x23, 0x02, 0, 0 };
    CHECK(hidkeys_decode(&k, unknown_id, sizeof unknown_id, &down) == 0, "an unknown report ID is ignored");
    // ---- one bit per key, no report ID ----
    CHECK(hidkeys_parse(bitmap, sizeof bitmap, &k) == 11 && !k.uses_ids, "bitmap: eleven keys, no report ID");
    static const int order[11] = { HK_VOL_UP, HK_VOL_DOWN, HK_MUTE, HK_PLAY_PAUSE, HK_NEXT, HK_PREV, HK_STOP, HK_HOME, HK_POWER, HK_SLEEP, HK_WAKE };
    for (int i = 0; i < 11; i++) {
        uint8_t r[2] = { 0, 0 };
        r[i / 8] = (uint8_t)(1u << (i % 8));
        down = 0xFFFFFFFF;
        CHECK(hidkeys_decode(&k, r, 2, &down) == 1 && (down & (B(HK_N) - 1)) == B(order[i]), "bitmap: each bit is its key, and the others are released");
    }
    // ---- a usage range over bits ----
    CHECK(hidkeys_parse(ranged, sizeof ranged, &k) == 3, "range 0xB5..0xBC: next, previous, stop");
    uint8_t rr[] = { 7, 0x05 };
    down = 0;
    CHECK(hidkeys_decode(&k, rr, 2, &down) == 1 && down == (B(HK_NEXT) | B(HK_STOP)), "range: bits 0 and 2");
    // ---- nothing of ours ----
    CHECK(hidkeys_parse(keyboard, sizeof keyboard, &k) == 0, "a boot keyboard's descriptor has none of these keys");
    CHECK(hidkeys_parse(0, 0, &k) == 0 && hidkeys_parse(keyboard, 0, &k) == 0, "an empty descriptor has none");
    CHECK(hidkeys_key(0x0C, 0x223) == HK_HOME && hidkeys_key(0x01, 0x81) == HK_POWER && hidkeys_key(0x07, 0x4A) < 0 && hidkeys_key(0x0C, 0) < 0, "the usage table");
    for (int i = 0; i < HK_N; i++) CHECK(hidkeys_name(i)[0], "every key has a name");

    // ---- hostile descriptors, by hand ----
    static const uint8_t trunc1[] = { 0x05 }, trunc2[] = { 0x05,0x0C, 0x0A,0x23 }, trunc4[] = { 0x05,0x0C, 0x0B,0x23,0x02,0x0C };
    CHECK(hidkeys_parse(trunc1, sizeof trunc1, &k) == -1 && hidkeys_parse(trunc2, sizeof trunc2, &k) == -1 && hidkeys_parse(trunc4, sizeof trunc4, &k) == -1,
          "an item cut off mid-data is refused");
    static const uint8_t longcut[] = { 0xFE, 0x40, 0x10, 1, 2, 3 }, longcut2[] = { 0xFE, 0x00 };
    CHECK(hidkeys_parse(longcut, sizeof longcut, &k) == -1 && hidkeys_parse(longcut2, sizeof longcut2, &k) == -1, "a long item that runs past the end is refused");
    static const uint8_t longok[] = { 0xFE, 0x03, 0x10, 9, 9, 9, 0x05,0x0C, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x01, 0x0A,0x23,0x02, 0x81,0x02 };
    CHECK(hidkeys_parse(longok, sizeof longok, &k) == 1, "a whole long item is skipped");
    static const uint8_t absurd_count[] = { 0x05,0x0C, 0x75,0x08, 0x97,0xFF,0xFF,0xFF,0x7F, 0x0A,0x23,0x02, 0x81,0x02 };
    static const uint8_t absurd_size[] = { 0x05,0x0C, 0x77,0xFF,0xFF,0xFF,0xFF, 0x95,0x02, 0x0A,0x23,0x02, 0x81,0x02 };
    static const uint8_t overflow[] = { 0x05,0x0C, 0x75,0x20, 0x96,0x00,0x08, 0x81,0x03, 0x81,0x03, 0x81,0x03 };   // 3 x 65536 bits
    CHECK(hidkeys_parse(absurd_count, sizeof absurd_count, &k) == -1 && hidkeys_parse(absurd_size, sizeof absurd_size, &k) == -1 &&
          hidkeys_parse(overflow, sizeof overflow, &k) == -1, "absurd report sizes and counts are refused, not wrapped");
    static const uint8_t wide[] = { 0x05,0x0C, 0x75,0x40, 0x95,0x01, 0x0A,0x23,0x02, 0x81,0x02, 0x75,0x01, 0x09,0xE2, 0x81,0x02 };
    CHECK(hidkeys_parse(wide, sizeof wide, &k) == 1 && k.f[0].key == HK_MUTE && k.f[0].bit == 64, "a 64-bit field is stepped over, the key after it found");
    uint8_t deep[80]; size_t dn = 0;
    for (int i = 0; i < 5; i++) deep[dn++] = 0xA4;   // Push x5
    CHECK(hidkeys_parse(deep, dn, &k) == -1, "pushing deeper than four is refused");
    static const uint8_t pop[] = { 0xB4 };
    CHECK(hidkeys_parse(pop, sizeof pop, &k) == -1, "a pop with nothing pushed is refused");
    uint8_t nest[300]; dn = 0;
    for (int i = 0; i < 120; i++) { nest[dn++] = 0xA1; nest[dn++] = 0x00; }          // 120 nested collections
    for (int i = 0; i < 20; i++) nest[dn++] = 0xC0;
    CHECK(hidkeys_parse(nest, dn, &k) == 0, "deeply nested and unbalanced collections are harmless");
    static const uint8_t id0[] = { 0x85,0x00, 0x05,0x0C, 0x75,0x01, 0x95,0x01, 0x0A,0x23,0x02, 0x81,0x02 };
    static const uint8_t idbig[] = { 0x86,0x00,0x01, 0x05,0x0C, 0x75,0x01, 0x95,0x01, 0x0A,0x23,0x02, 0x81,0x02 };
    CHECK(hidkeys_parse(id0, sizeof id0, &k) == -1 && hidkeys_parse(idbig, sizeof idbig, &k) == -1, "report ID 0 and IDs over one byte are refused");
    static const uint8_t zero[] = { 0x05,0x0C, 0x75,0x00, 0x95,0x00, 0x0A,0x23,0x02, 0x81,0x02, 0x75,0x01, 0x95,0x00, 0x09,0xE2, 0x81,0x02 };
    CHECK(hidkeys_parse(zero, sizeof zero, &k) == 0, "zero-size and zero-count fields carry nothing");
    uint8_t many[600]; dn = 0;
    many[dn++] = 0x05; many[dn++] = 0x0C; many[dn++] = 0x75; many[dn++] = 0x01; many[dn++] = 0x95; many[dn++] = 0x01;
    for (int i = 0; i < 100; i++) { many[dn++] = 0x0A; many[dn++] = 0x23; many[dn++] = 0x02; many[dn++] = 0x81; many[dn++] = 0x02; }
    CHECK(hidkeys_parse(many, dn, &k) == HIDKEYS_FIELDS, "more fields than there is room for: the first sixteen, no overflow");
    uint8_t lists[900]; dn = 0;
    lists[dn++] = 0x05; lists[dn++] = 0x0C; lists[dn++] = 0x75; lists[dn++] = 0x08; lists[dn++] = 0x95; lists[dn++] = 0x01;
    for (int a = 0; a < 12; a++) { for (int i = 0; i < 30; i++) { lists[dn++] = 0x09; lists[dn++] = (uint8_t)(i ? 0xE9 : 0xCD); } lists[dn++] = 0x81; lists[dn++] = 0x00; }
    CHECK(hidkeys_parse(lists, dn, &k) > 0 && k.nlist <= HIDKEYS_LIST, "more listed usages than there is room for: bounded");
    hostile(lists, dn); hostile(many, dn > 600 ? 600 : dn);

    // ---- fuzz: random bytes, random items, and the real descriptors with bytes changed, cut and repeated ----
    static const struct { const uint8_t *d; size_t n; } seed[] = { { receiver, sizeof receiver }, { bitmap, sizeof bitmap }, { ranged, sizeof ranged }, { keyboard, sizeof keyboard } };
    uint8_t buf[512];
    long runs = 0;
    for (int it = 0; it < 60000; it++, runs++) {
        size_t n = rnd() % 200;
        for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)rnd();
        hostile(buf, n);
    }
    for (int it = 0; it < 60000; it++, runs++) {                      // well-formed items with wild values
        size_t n = 0;
        static const uint8_t pf[] = { 0x05,0x06,0x07, 0x15,0x16,0x17, 0x25,0x26, 0x75,0x76,0x77, 0x95,0x96,0x97, 0x85, 0x09,0x0A,0x0B, 0x19,0x1A,0x29,0x2A,
                                      0x81,0x81,0x81, 0x91, 0xB1, 0xA1, 0xC0, 0xA4, 0xB4, 0xFE };
        while (n < 180) {
            uint8_t p = pf[rnd() % sizeof pf];
            unsigned sz = p == 0xFE ? 2 + rnd() % 6 : (p & 3) == 3 ? 4 : (p & 3);
            buf[n++] = p;
            for (unsigned b = 0; b < sz; b++) buf[n++] = (uint8_t)(rnd() % 4 ? rnd() % 4 : rnd());
            if (p == 0xFE) buf[n - sz] = (uint8_t)(rnd() % 8);
        }
        hostile(buf, rnd() % 5 ? n : rnd() % n);
    }
    for (int it = 0; it < 80000; it++, runs++) {                      // mutations of real descriptors
        unsigned s = rnd() % 4;
        size_t n = seed[s].n;
        memcpy(buf, seed[s].d, n);
        for (int m = rnd() % 4; m >= 0; m--) buf[rnd() % n] = (uint8_t)(rnd() % 3 ? rnd() : 0xFF);
        if (rnd() % 3 == 0) n = rnd() % (n + 1);                      // cut
        if (rnd() % 5 == 0 && n * 2 <= sizeof buf) { memcpy(buf + n, buf, n); n *= 2; }   // repeated
        hostile(buf, n);
    }

    // ---- the keys held across devices ----
    uint32_t a = 0, b2 = 0, p0 = hidkeys_presses(HK_VOL_UP);
    hidkeys_report(&a, B(HK_VOL_UP));
    hidkeys_report(&b2, B(HK_VOL_UP) | B(HK_MUTE));
    CHECK(hidkeys_down(HK_VOL_UP) && hidkeys_down(HK_MUTE) && hidkeys_presses(HK_VOL_UP) == p0 + 2, "two devices hold the same key: two presses");
    hidkeys_report(&a, 0);
    CHECK(hidkeys_down(HK_VOL_UP), "still held on the other");
    hidkeys_report(&b2, 0);                                           // that device was unplugged
    CHECK(!hidkeys_down(HK_VOL_UP) && !hidkeys_down(HK_MUTE) && a == 0 && b2 == 0, "released everywhere");
    hidkeys_report(&a, 0xFFFFFFFF);
    CHECK(a == B(HK_N) - 1 && !hidkeys_down(HK_N) && !hidkeys_down(-1) && hidkeys_presses(99) == 0, "bits outside the table are dropped");
    hidkeys_report(&a, 0);
    printf(fails ? "hid keys: FAILED\n" : "hid keys: receiver array, bitmap, range, report IDs, short and empty reports; truncated, long, absurd, nested, zero and overfull descriptors; %ld fuzzed descriptors PASS\n", runs);
    return fails != 0;
}

// hidkeys.h - the keys a keyboard sends outside its key matrix: the
// consumer page's Home / volume / transport keys and the system-control
// power keys. They are not in the 8-byte boot report; a device describes
// them in a HID report descriptor, usually on a second interface or under
// their own report ID (docs/home-key.md).
//
// Pure C, no kernel calls: the descriptor and every report come from the
// device, so this is host-tested and fuzzed (test/hidkeys_host).
// GPL-2.0-or-later.
#ifndef HIDKEYS_H
#define HIDKEYS_H
#include <stddef.h>
#include <stdint.h>

enum {
    HK_HOME,            // consumer 0x223 AC Home (the "house" key)
    HK_VOL_UP,          // consumer 0xE9
    HK_VOL_DOWN,        // consumer 0xEA
    HK_MUTE,            // consumer 0xE2
    HK_PLAY_PAUSE,      // consumer 0xCD
    HK_NEXT,            // consumer 0xB5 Scan Next Track
    HK_PREV,            // consumer 0xB6 Scan Previous Track
    HK_STOP,            // consumer 0xB7
    HK_POWER,           // generic desktop 0x81 System Power Down
    HK_SLEEP,           // generic desktop 0x82 System Sleep
    HK_WAKE,            // generic desktop 0x83 System Wake Up
    HK_N
};
int hidkeys_key(unsigned page, unsigned usage);     // HK_*, -1 = not one of them
const char *hidkeys_name(int key);

#define HIDKEYS_FIELDS 16
#define HIDKEYS_LIST   64
struct hidkeys_field {
    uint16_t bit;               // offset in the report, after the report ID byte
    uint8_t  size;              // bits per value, 1..32
    uint8_t  id;                // report ID (0 = the device uses none)
    uint8_t  array;             // 0: one value, non-zero = `key` is down. 1: `count` slots, each naming a usage
    uint8_t  key;               // (value) HK_*
    uint8_t  list, nlist;       // (array) explicit usages: keys[list..list+nlist), each HK_* + 1 or 0
    uint16_t count;             // (array) slots
    uint16_t page, umin, umax;  // (array, no list) the usage range the slots index
    int32_t  lmin;              // (array) the value that means the first usage
    uint32_t covers;            // (array) bit per HK_* it can report
};
struct hidkeys {
    uint8_t uses_ids, nf, nlist;
    struct hidkeys_field f[HIDKEYS_FIELDS];
    uint8_t keys[HIDKEYS_LIST];
};

// Read a report descriptor. Returns how many fields carry one of the keys
// above (0 = none: nothing to listen for), -1 if the descriptor is malformed
// (*k is then empty). Bounded for any input: no read past d[n), no field
// past 65535 bits.
int hidkeys_parse(const uint8_t *d, size_t n, struct hidkeys *k);
// One input report as received (with its ID byte if k->uses_ids). Updates the
// bits of *down (1 << HK_*) that this report speaks for and leaves the others.
// Returns 1 if the report carried any of the fields, 0 if not (another ID,
// too short, empty).
int hidkeys_decode(const struct hidkeys *k, const uint8_t *rep, size_t len, uint32_t *down);

// ---- the keys held, across every device ------------------------------------
// The HID paths report each device's keys as they change; anything may read.
// Safe from any core. Bound: Home (homekey.c), volume up / down and mute (volkeys.c).
void hidkeys_report(uint32_t *dev_down, uint32_t now_down);   // *dev_down: that device's last state (0 at first; pass 0 when it goes away)
int  hidkeys_down(int key);                                   // held on any device
uint32_t hidkeys_presses(int key);                            // presses since boot

#endif

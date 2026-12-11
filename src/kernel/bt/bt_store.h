// bt_store.h - paired Bluetooth devices (sys:/system/config/bt.json,
// docs/bt-design.md): address, name, kind, link key and its type, last
// use. In-memory table + parse / format; the kernel glue reads and writes
// the file (atomically, with a .bak like wifi.json). Link keys are secrets:
// nothing here logs them. Pure C (test/bt_host). GPL-2.0-or-later. Agent G.
#ifndef BT_STORE_H
#define BT_STORE_H
#include <stdint.h>
#include <stddef.h>

#define BTS_MAX 8

struct bts_dev {
    uint8_t addr[6];
    char name[49];
    char kind[12];                // "ds4", "switch", "keyboard", "mouse", "pad", ...
    uint8_t key[16], key_type;    // Classic: link key; LE: the LTK (key_type = its size)
    uint8_t le;                   // 0 Classic; LE: 1 + address type (1 public, 2 random)
    uint8_t ediv[2], rnd[8];      // LE: the LTK's EDIV and Rand
    int64_t last;                 // seconds (wall clock if known, else 0)
};

struct bts {
    int enabled;
    int n;
    struct bts_dev d[BTS_MAX];    // most recently used first
};

void bts_init(struct bts *s);
// Parse bt.json text: 0 ok (bad entries skipped), -1 not a bt.json object.
int  bts_parse(struct bts *s, const char *js, size_t n);
// Format into out: length (like snprintf; output NUL-terminated if cap > 0).
size_t bts_format(const struct bts *s, char *out, size_t cap);
struct bts_dev *bts_find(struct bts *s, const uint8_t addr[6]);
// Add or update (moves it first; the oldest drops out past BTS_MAX).
struct bts_dev *bts_remember(struct bts *s, const uint8_t addr[6], const uint8_t key[16], uint8_t key_type);
void bts_set_info(struct bts *s, const uint8_t addr[6], const char *name, const char *kind, int64_t last);
int  bts_forget(struct bts *s, const uint8_t addr[6]);   // 0 removed, -1 not there
// "aa:bb:cc:dd:ee:ff" (printed order = addr[5] first, as HCI addresses are little-endian)
void bts_addr_str(const uint8_t a[6], char out[18]);
int  bts_addr_parse(const char *s, uint8_t a[6]);
#endif

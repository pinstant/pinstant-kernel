// hidkeys.c - consumer and system-control keys from HID report descriptors
// (hidkeys.h). Written from the HID 1.11 specification (6.2.2 items, 8.4
// report format) and the HID Usage Tables. GPL-2.0-or-later.
#include <string.h>
#include "hidkeys.h"
#include "hidrep.h"                      // hid_bits

static const struct { uint16_t page, usage; const char *name; } table[HK_N] = {
    [HK_HOME]       = { 0x0C, 0x223, "home" },
    [HK_VOL_UP]     = { 0x0C, 0x0E9, "volume up" },
    [HK_VOL_DOWN]   = { 0x0C, 0x0EA, "volume down" },
    [HK_MUTE]       = { 0x0C, 0x0E2, "mute" },
    [HK_PLAY_PAUSE] = { 0x0C, 0x0CD, "play/pause" },
    [HK_NEXT]       = { 0x0C, 0x0B5, "next track" },
    [HK_PREV]       = { 0x0C, 0x0B6, "previous track" },
    [HK_STOP]       = { 0x0C, 0x0B7, "stop" },
    [HK_POWER]      = { 0x01, 0x081, "power" },
    [HK_SLEEP]      = { 0x01, 0x082, "sleep" },
    [HK_WAKE]       = { 0x01, 0x083, "wake" },
};

int hidkeys_key(unsigned page, unsigned usage)
{
    for (int i = 0; i < HK_N; i++) if (table[i].page == page && table[i].usage == usage) return i;
    return -1;
}
const char *hidkeys_name(int key) { return key >= 0 && key < HK_N ? table[key].name : ""; }

#define MAXUSE   64                      // local usages remembered per main item
#define MAXBITS  65535u                  // a report longer than this is not a keyboard's

struct glob { uint32_t page; int32_t lmin; uint32_t rsize, rcount, rid; };
struct use { uint16_t page, usage; };    // page 0 = the global page at the main item

int hidkeys_parse(const uint8_t *d, size_t n, struct hidkeys *k)
{
    uint16_t off[256];                   // input bits so far, per report ID
    struct glob g = { 0 }, stack[4];
    struct use use[MAXUSE], umin = { 0, 0 }, umax = { 0, 0 };
    int sp = 0, nuse = 0, have_min = 0, have_max = 0;
    memset(k, 0, sizeof *k);
    memset(off, 0, sizeof off);
    if (!d) return n ? -1 : 0;

    for (size_t i = 0; i < n; ) {
        uint8_t pfx = d[i];
        if (pfx == 0xFE) {                                   // long item: its size byte, its tag, then the data
            if (n - i < 3 || n - i - 3 < d[i + 1]) goto bad;
            i += 3u + d[i + 1];
            continue;
        }
        unsigned sz = pfx & 3; if (sz == 3) sz = 4;
        unsigned type = (pfx >> 2) & 3, tag = pfx >> 4;
        if (n - i - 1 < sz) goto bad;                        // the item's data is cut off
        uint32_t uv = 0;
        for (unsigned b = 0; b < sz; b++) uv |= (uint32_t)d[i + 1 + b] << (8 * b);
        int32_t sv = sz == 1 ? (int8_t)uv : sz == 2 ? (int16_t)uv : (int32_t)uv;
        i += 1 + sz;

        if (type == 1) {                                     // global
            switch (tag) {
            case 0: g.page = uv; break;
            case 1: g.lmin = sv; break;
            case 7: g.rsize = uv; break;
            case 8: g.rid = uv; k->uses_ids = 1; break;
            case 9: g.rcount = uv; break;
            case 10: if (sp == 4) goto bad; stack[sp++] = g; break;
            case 11: if (!sp) goto bad; g = stack[--sp]; break;
            }
            continue;
        }
        if (type == 2) {                                     // local
            struct use u = { sz == 4 ? (uint16_t)(uv >> 16) : 0, (uint16_t)uv };
            if (tag == 0) { if (nuse < MAXUSE) use[nuse++] = u; }
            else if (tag == 1) { umin = u; have_min = 1; }
            else if (tag == 2) { umax = u; have_max = 1; }
            continue;
        }
        if (type != 0) goto bad;                             // reserved item type

        if (tag == 8) {                                      // Input
            if (g.rid > 255 || (k->uses_ids && !g.rid)) goto bad;   // a report ID is one byte, and never 0
            uint64_t bits = (uint64_t)g.rsize * g.rcount;
            if (g.rsize > MAXBITS || g.rcount > MAXBITS || off[g.rid] + bits > MAXBITS) goto bad;
            int range = have_min && have_max && umax.usage >= umin.usage && umin.page == umax.page;
            if (!(uv & 1) && g.rsize >= 1 && g.rsize <= 32 && g.rcount) {       // data, and a size we can read
#define PAGE(u) ((u).page ? (u).page : g.page > 0xFFFF ? 0 : (uint16_t)g.page)
                if (uv & 2) {                                // variable: one usage per value
                    for (uint32_t v = 0; v < g.rcount && v < 1024 && k->nf < HIDKEYS_FIELDS; v++) {
                        struct use u;
                        if (nuse) u = use[v < (uint32_t)nuse ? v : (uint32_t)nuse - 1];
                        else if (range && v <= (uint32_t)(umax.usage - umin.usage)) { u = umin; u.usage = (uint16_t)(umin.usage + v); }
                        else break;
                        int key = hidkeys_key(PAGE(u), u.usage);
                        if (key < 0) continue;
                        struct hidkeys_field *f = &k->f[k->nf++];
                        f->bit = (uint16_t)(off[g.rid] + v * g.rsize); f->size = (uint8_t)g.rsize; f->id = (uint8_t)g.rid;
                        f->array = 0; f->key = (uint8_t)key;
                    }
                } else if (k->nf < HIDKEYS_FIELDS && (nuse || range)) {         // array: each slot names a usage
                    struct hidkeys_field f = { 0 };
                    f.bit = off[g.rid]; f.size = (uint8_t)g.rsize; f.id = (uint8_t)g.rid; f.array = 1;
                    f.count = (uint16_t)(g.rcount > 64 ? 64 : g.rcount);          // more slots than keys anyone can hold
                    f.lmin = g.lmin;
                    if (nuse) {
                        int room = HIDKEYS_LIST - k->nlist, m = nuse < room ? nuse : room;
                        f.list = k->nlist; f.nlist = (uint8_t)m;
                        for (int j = 0; j < m; j++) {
                            int key = hidkeys_key(PAGE(use[j]), use[j].usage);
                            k->keys[f.list + j] = (uint8_t)(key + 1);
                            if (key >= 0) f.covers |= 1u << key;
                        }
                        k->nlist = (uint8_t)(k->nlist + m);
                    } else {
                        f.page = PAGE(umin); f.umin = umin.usage; f.umax = umax.usage;
                        for (int key = 0; key < HK_N; key++)
                            if (table[key].page == f.page && table[key].usage >= f.umin && table[key].usage <= f.umax) f.covers |= 1u << key;
                    }
                    if (f.covers) k->f[k->nf++] = f;
                    else k->nlist = f.nlist ? f.list : k->nlist;                  // nothing of ours: give the list room back
                }
#undef PAGE
            }
            off[g.rid] = (uint16_t)(off[g.rid] + bits);
        }
        // every main item (Input, Output, Feature, Collection, End Collection) ends the local items
        nuse = 0; have_min = have_max = 0;
    }
    return k->nf;
bad:
    memset(k, 0, sizeof *k);
    return -1;
}

int hidkeys_decode(const struct hidkeys *k, const uint8_t *rep, size_t len, uint32_t *down)
{
    unsigned id = 0;
    int any = 0;
    if (!k || !k->nf || !rep || !len) return 0;
    if (k->uses_ids) { id = rep[0]; rep++; len--; }
    for (int i = 0; i < k->nf && i < HIDKEYS_FIELDS; i++) {
        const struct hidkeys_field *f = &k->f[i];
        if (f->id != id || !f->size || f->size > 32) continue;
        if (!f->array) {
            if ((size_t)f->bit + f->size > len * 8 || f->key >= HK_N) continue;      // the report is too short for it
            any = 1;
            if (hid_bits(rep, len, f->bit, f->size, 0)) *down |= 1u << f->key;
            else *down &= ~(1u << f->key);
            continue;
        }
        if ((size_t)f->bit + (size_t)f->size * f->count > len * 8) continue;
        any = 1;
        *down &= ~f->covers;
        for (unsigned s = 0; s < f->count; s++) {
            int64_t idx = (int64_t)hid_bits(rep, len, f->bit + s * f->size, f->size, f->lmin < 0) - f->lmin;
            int key = -1;
            if (idx < 0) continue;
            if (f->nlist) { if (idx < f->nlist && (unsigned)f->list + (unsigned)idx < HIDKEYS_LIST) key = (int)k->keys[f->list + idx] - 1; }
            else if (idx <= (int64_t)f->umax - f->umin) key = hidkeys_key(f->page, (unsigned)(f->umin + idx));
            if (key >= 0 && (f->covers >> key & 1)) *down |= 1u << key;
        }
    }
    return any;
}

// ---- the keys held, across every device ----------------------------------------
static int held[HK_N];
static uint32_t presses[HK_N];
extern void homekey_usage(unsigned page, unsigned usage, int down) __attribute__((weak));   // homekey.c
extern void volkeys_usage(int key, int down) __attribute__((weak));                           // volkeys.c

void hidkeys_report(uint32_t *dev_down, uint32_t now)
{
    uint32_t ch = (*dev_down ^ now) & ((1u << HK_N) - 1);
    *dev_down = now & ((1u << HK_N) - 1);
    for (int key = 0; ch && key < HK_N; key++) {
        if (!(ch >> key & 1)) continue;
        int on = now >> key & 1;
        __atomic_add_fetch(&held[key], on ? 1 : -1, __ATOMIC_RELEASE);
        if (on) __atomic_add_fetch(&presses[key], 1, __ATOMIC_RELEASE);
        if (key == HK_HOME && homekey_usage) homekey_usage(table[key].page, table[key].usage, on);
        if ((key == HK_VOL_UP || key == HK_VOL_DOWN || key == HK_MUTE) && volkeys_usage) volkeys_usage(key, on);
    }
}
int hidkeys_down(int key) { return key >= 0 && key < HK_N && __atomic_load_n(&held[key], __ATOMIC_ACQUIRE) > 0; }
uint32_t hidkeys_presses(int key) { return key >= 0 && key < HK_N ? __atomic_load_n(&presses[key], __ATOMIC_ACQUIRE) : 0; }

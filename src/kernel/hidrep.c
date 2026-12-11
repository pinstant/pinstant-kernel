// hidrep.c - HID report-descriptor parsing for mice (see hidrep.h).
// Written from the HID 1.11 specification (6.2.2 items, 8.4 report format).
// GPL-2.0-or-later (this project). Agent G.
#include <string.h>
#include "hidrep.h"

#define MAXID   256
#define MAXUSE  32

int32_t hid_bits(const uint8_t *p, size_t len, unsigned bit, unsigned size, int sign)
{
    if (!size || size > 32 || bit + size > len * 8) return 0;
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++) {
        unsigned b = bit + i;
        if (p[b >> 3] & (1u << (b & 7))) v |= 1ull << i;
    }
    if (sign && size < 32 && (v & (1ull << (size - 1)))) v |= ~0ull << size;
    return (int32_t)(uint32_t)v;
}

struct glob { uint32_t page; int32_t lmin, lmax; uint32_t rsize, rcount, rid; };

int hid_find_mouse(const uint8_t *d, size_t n, struct hid_mouse *out)
{
    // Pass over the descriptor once, keeping the input bit offset of every
    // report ID; remember fields of interest per ID, then pick the ID that
    // has relative X and Y.
    static uint16_t off[MAXID];             // input bits so far per ID
    struct cand { struct hid_mouse m; uint8_t has_x, has_y; } c[8];
    int nc = 0;
    memset(off, 0, sizeof off);
    memset(c, 0, sizeof c);
    struct glob g = { 0 }, stack[4];
    int sp = 0, used_id = 0;
    uint32_t use[MAXUSE]; int nuse = 0;
    uint32_t umin = 0, umax = 0; int have_range = 0;

    for (size_t i = 0; i < n; ) {
        uint8_t pfx = d[i];
        if (pfx == 0xFE) {                                   // long item: skip
            if (i + 2 >= n) return -1;
            i += 3 + d[i + 1];
            continue;
        }
        unsigned sz = pfx & 3; if (sz == 3) sz = 4;
        unsigned type = (pfx >> 2) & 3, tag = pfx >> 4;
        if (i + 1 + sz > n) return -1;
        uint32_t uv = 0;
        for (unsigned k = 0; k < sz; k++) uv |= (uint32_t)d[i + 1 + k] << (8 * k);
        int32_t sv = sz == 1 ? (int8_t)uv : sz == 2 ? (int16_t)uv : (int32_t)uv;
        i += 1 + sz;

        if (type == 1) {                                     // global
            switch (tag) {
            case 0: g.page = uv; break;
            case 1: g.lmin = sv; break;
            case 2: g.lmax = sv; break;
            case 7: g.rsize = uv; break;
            case 8: g.rid = uv & 0xFF; used_id = 1; break;
            case 9: g.rcount = uv; break;
            case 10: if (sp < 4) stack[sp++] = g; break;     // push
            case 11: if (sp) g = stack[--sp]; break;         // pop
            }
        } else if (type == 2) {                              // local
            uint32_t u = sz == 4 ? uv : (g.page << 16) | uv; // extended usages carry their page
            if (tag == 0 && nuse < MAXUSE) use[nuse++] = u;
            else if (tag == 1) { umin = u; have_range |= 1; }
            else if (tag == 2) { umax = u; have_range |= 2; }
        } else if (type == 0) {                              // main
            if (tag == 8) {                                  // Input
                uint32_t bits = g.rsize * g.rcount;
                uint16_t base = off[g.rid];
                int cst = uv & 1, var = (uv >> 1) & 1, rel = (uv >> 2) & 1;
                if (!cst && var && g.rsize && g.rsize <= 32) {
                    int k;
                    for (k = 0; k < nc; k++) if (c[k].m.id == g.rid) break;
                    if (k == nc && nc < 8) { memset(&c[nc], 0, sizeof c[nc]); c[nc].m.id = (uint8_t)g.rid; nc++; }
                    if (k < 8) {
                        struct cand *cd = &c[k];
                        for (uint32_t j = 0; j < g.rcount; j++) {
                            uint32_t u;
                            if (have_range == 3) u = umin + j <= umax ? umin + j : umax;
                            else if (nuse) u = use[j < (uint32_t)nuse ? j : (uint32_t)nuse - 1];
                            else continue;
                            uint16_t bit = (uint16_t)(base + j * g.rsize);
                            struct hid_fld f = { bit, (uint8_t)g.rsize, g.lmin < 0, (uint8_t)rel };
                            uint32_t pg = u >> 16, us = u & 0xFFFF;
                            if (pg == 9 && us >= 1 && us <= 16 && g.rsize == 1) {
                                if (!cd->m.nbtn) cd->m.btn_bit = bit;
                                if (bit == cd->m.btn_bit + cd->m.nbtn) cd->m.nbtn = (uint8_t)(cd->m.nbtn + 1);
                            } else if (pg == 1 && us == 0x30 && !cd->has_x) { cd->m.x = f; cd->has_x = 1; }
                            else if (pg == 1 && us == 0x31 && !cd->has_y) { cd->m.y = f; cd->has_y = 1; }
                            else if (pg == 1 && us == 0x38 && !cd->m.wheel.size) cd->m.wheel = f;
                            else if (pg == 0x0C && us == 0x238 && !cd->m.pan.size) cd->m.pan = f;
                        }
                    }
                }
                off[g.rid] = (uint16_t)(base + bits);
            }
            if (tag == 8 || tag == 9 || tag == 11 || tag == 10) { nuse = 0; have_range = 0; }   // locals end at main items
        }
    }
    for (int k = 0; k < nc; k++) {
        struct cand *cd = &c[k];
        if (!cd->has_x || !cd->has_y || !cd->m.x.rel || !cd->m.y.rel) continue;
        *out = cd->m;
        if (!used_id) out->id = 0;
        out->bytes = (uint16_t)((off[cd->m.id] + 7) / 8);
        return 0;
    }
    return -1;
}

void hid_boot_mouse(struct hid_mouse *m)
{
    memset(m, 0, sizeof *m);
    m->nbtn = 3; m->btn_bit = 0;
    m->x = (struct hid_fld){ 8, 8, 1, 1 };
    m->y = (struct hid_fld){ 16, 8, 1, 1 };
    m->wheel = (struct hid_fld){ 24, 8, 1, 1 };
    m->bytes = 3;
}

int hid_mouse_decode(const struct hid_mouse *m, const uint8_t *rep, size_t len, struct hid_mouse_state *o)
{
    if (m->id) {
        if (!len || rep[0] != m->id) return -1;
        rep++; len--;
    }
    if (len < 1 || len * 8 < (size_t)m->y.bit + m->y.size) return -1;
    memset(o, 0, sizeof *o);
    for (unsigned b = 0; b < m->nbtn && b < 32; b++)
        if (hid_bits(rep, len, m->btn_bit + b, 1, 0)) o->buttons |= 1u << b;
    o->dx = hid_bits(rep, len, m->x.bit, m->x.size, m->x.sign);
    o->dy = hid_bits(rep, len, m->y.bit, m->y.size, m->y.sign);
    if (m->wheel.size) o->wheel = hid_bits(rep, len, m->wheel.bit, m->wheel.size, m->wheel.sign);
    if (m->pan.size) o->pan = hid_bits(rep, len, m->pan.bit, m->pan.size, m->pan.sign);
    return 0;
}

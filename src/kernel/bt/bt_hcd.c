// bt_hcd.c - .hcd patch file walking (see bt_hcd.h). GPL-2.0-or-later. Agent G.
#include "bt_hcd.h"

int hcd_next(const uint8_t *f, size_t n, size_t *off, struct hcd_cmd *c)
{
    size_t o = *off;
    if (o == n) return 0;
    if (o + 3 > n) return -1;
    c->opcode = (uint16_t)(f[o] | (f[o + 1] << 8));
    c->len = f[o + 2];
    if (o + 3 + c->len > n) return -1;
    c->params = f + o + 3;
    *off = o + 3 + c->len;
    return 1;
}

int hcd_check(const uint8_t *f, size_t n)
{
    size_t off = 0;
    struct hcd_cmd c;
    int k = 0, launch = 0, r;
    while ((r = hcd_next(f, n, &off, &c)) == 1) { k++; if (c.opcode == HCD_LAUNCH_RAM) launch = 1; }
    if (r < 0) return -1;
    return launch ? k : -2;
}

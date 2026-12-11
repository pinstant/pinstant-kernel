/* Same-card recovery policy; no I/O. GPL-2.0-or-later. */
#ifndef CARDGUARD_H
#define CARDGUARD_H
#include <stdint.h>
#include <string.h>
struct cardguard { uint8_t cid[16]; uint64_t sectors; uint32_t serial; int bound, missing; };
static inline int cardguard_accept(struct cardguard *g, const uint8_t cid[16], uint64_t sectors, uint32_t serial)
{
    if (g->bound && (memcmp(g->cid, cid, 16) || g->sectors != sectors || g->serial != serial)) return 0;
    memcpy(g->cid, cid, 16); g->sectors = sectors; g->serial = serial; g->bound = 1; g->missing = 0; return 1;
}
static inline void cardguard_removed(struct cardguard *g) { if (g->bound) g->missing = 1; }
#endif

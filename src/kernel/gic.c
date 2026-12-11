// gic.c - the BCM2711 GIC-400 (GICv2). See gic.h. Agent E, GPL-2.0-or-later.
//
// Banked per core: SGI/PPI enables (GICD_ISENABLER0 / ICENABLER0), their
// priorities (IPRIORITYR 0..31) and the whole CPU interface. Everything
// else is shared and set up once by core 0.
#include <stdio.h>
#include "gic.h"

#define GICD 0xFF841000UL
#define GICC 0xFF842000UL

#define GICD_CTLR        (GICD + 0x000)
#define GICD_TYPER       (GICD + 0x004)
#define GICD_IIDR        (GICD + 0x008)
#define GICD_IGROUPR(n)  (GICD + 0x080 + 4 * (n))
#define GICD_ISENABLER(n) (GICD + 0x100 + 4 * (n))
#define GICD_ICENABLER(n) (GICD + 0x180 + 4 * (n))
#define GICD_ICPENDR(n)  (GICD + 0x280 + 4 * (n))
#define GICD_IPRIORITYR  (GICD + 0x400)
#define GICD_ITARGETSR   (GICD + 0x800)
#define GICD_ICFGR(n)    (GICD + 0xC00 + 4 * (n))
#define GICD_SGIR        (GICD + 0xF00)
#define GICC_CTLR        (GICC + 0x000)
#define GICC_PMR         (GICC + 0x004)
#define GICC_BPR         (GICC + 0x008)
#define GICC_IAR         (GICC + 0x00C)
#define GICC_EOIR        (GICC + 0x010)

static inline uint32_t r32(uintptr_t a) { return *(volatile uint32_t *)a; }
static inline void w32(uintptr_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static inline void w8(uintptr_t a, uint8_t v) { *(volatile uint8_t *)a = v; }

static int dist_ready;

static uint32_t n_ids(void) { return ((r32(GICD_TYPER) & 0x1F) + 1) * 32; }

void gic_init(void)
{
    if (dist_ready) return;
    uint32_t n = n_ids();
    if (n > 1020) n = 1020;
    // keep what is on (bgsched / the watcher may have enabled PPIs on core 0
    // already: banked, untouched here); SPIs: off, core 0, 0xA0, level
    w32(GICD_CTLR, 0);
    for (uint32_t i = 1; i < n / 32; i++) {
        w32(GICD_ICENABLER(i), 0xFFFFFFFFu);
        w32(GICD_ICPENDR(i), 0xFFFFFFFFu);
        w32(GICD_IGROUPR(i), 0);
    }
    for (uint32_t id = 32; id < n; id++) {
        w8(GICD_IPRIORITYR + id, 0xA0);
        w8(GICD_ITARGETSR + id, 0x01);
    }
    for (uint32_t i = 2; i < n / 16; i++) w32(GICD_ICFGR(i), 0);   // level-sensitive
    __asm__ volatile("dsb sy" ::: "memory");
    w32(GICD_CTLR, 1);
    dist_ready = 1;
}

void gic_init_cpu(void)
{
    uint64_t mp;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mp));
    if ((mp & 3) == 0) gic_init();
    w32(GICC_PMR, 0xF0);
    w32(GICC_BPR, 0);
    w32(GICC_CTLR, r32(GICC_CTLR) | 1);
}

void gic_enable(uint32_t id, uint8_t prio)
{
    if (id >= 1020) return;
    w8(GICD_IPRIORITYR + id, prio);
    w32(GICD_ISENABLER(id / 32), 1u << (id % 32));
}

void gic_disable(uint32_t id)
{
    if (id >= 1020) return;
    w32(GICD_ICENABLER(id / 32), 1u << (id % 32));
}

void gic_set_target(uint32_t spi, uint8_t cores)
{
    if (spi < 32 || spi >= 1020) return;
    w8(GICD_ITARGETSR + spi, cores & 0x0F);
}

uint32_t gic_ack(void) { return r32(GICC_IAR); }
void gic_eoi(uint32_t iar) { w32(GICC_EOIR, iar); }

void gic_send_sgi(int core, uint32_t n)
{
    if (core < 0 || core > 3 || n > 15) return;
    __asm__ volatile("dsb ishst" ::: "memory");          // what the target reads is visible first
    w32(GICD_SGIR, (1u << (16 + core)) | n);             // TargetListFilter 0: the list
}

int gic_describe(char *out, int n)
{
    uint32_t iidr = r32(GICD_IIDR);
    int ok = (iidr & 0xFFF) == 0x43B && ((iidr >> 20) & 0xFFF) == 0x020;   // ARM, product 0x02 (GIC-400)
    snprintf(out, n, "gic: %s (IIDR %#x), %u IDs, distributor %s", ok ? "GIC-400" : "unknown", (unsigned)iidr,
             (unsigned)n_ids(), (r32(GICD_CTLR) & 1) ? "on" : "off");
    return ok;
}

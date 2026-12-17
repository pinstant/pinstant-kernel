// smp.c - SMP stage 1: bring cores 1 to 3 up and leave them idle in WFE
// (docs/smp-design.md, "Stage 1"). Build flag USE_SMP (default 0: nothing
// here runs and the cores stay in the firmware's spin table).
//
// Core 0 releases each core through the firmware spin table (the device
// tree's cpu-release-addr, else 0xE0/0xE8/0xF0). The core arrives at EL2
// with the MMU and caches off, in smp_secondary_entry below: FP/SIMD on, its
// own 16 KB stack, core 0's vector table, then mmu_enable_secondary()
// (mmu.c, agent E: core 0's MAIR/TCR/TTBR0/SCTLR on this core), then
// smp_secondary_main(), which reports in and waits in WFE, counting wakes.
// IRQs stay masked on cores 1-3. GPL-2.0-or-later.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "kernel.h"
#include "storage.h"
#include "storage_int.h"
#include "smp.h"
#include "mmu.h"                    // exc_sp[] (agent E): each core's fault stack
#include "v3d.h"

#ifndef USE_SMP
#define USE_SMP 0
#endif

#define SMP_STACK (16 * 1024)          // the secondaries' entry stacks (BSS: the image ends 36 KB short of a 2 MB step)

struct cpu smp_cpu[SMP_CORES] __attribute__((aligned(64)));
uint8_t smp_stack[SMP_CORES][SMP_STACK] __attribute__((aligned(64)));
// A small fresh stack per core for the fault handler (exc_sp, mmu.c): a fault
// caused by a blown sp must not fault again on the same sp.
// From the kernel heap, not BSS: the NOLOAD sections already reach the pak
// at 256 MB, so BSS has no 2 MB step to spare.
#if USE_SMP
#include <stdlib.h>
#define SMP_FAULT_STACK (8 * 1024)
static unsigned long fault_top(void)
{
    uint8_t *p = malloc(SMP_FAULT_STACK);
    return p ? (unsigned long)(uintptr_t)(p + SMP_FAULT_STACK) & ~15UL : 0;   // 0: keep the core's own sp
}
#endif
uint64_t smp_vbar;                      // core 0's VBAR_EL2, read by the secondaries with the MMU off

// mmu.c (agent E). Weak until it exists: without it smp_init does nothing.
void mmu_enable_secondary(void) __attribute__((weak));

#if USE_SMP
static void civac(const void *p, unsigned long n)  // clean + invalidate to the point of coherency
{
    uintptr_t a = (uintptr_t)p & ~63UL, e = (uintptr_t)p + n;
    for (; a < e; a += 64) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
#endif

__asm__(
    ".text\n"
    ".weak mmu_enable_secondary\n"          // agent E, mmu.c (absent: smp_init does nothing)
    ".global smp_secondary_entry\n"
    ".balign 16\n"
    "smp_secondary_entry:\n"
    "    mrs  x19, mpidr_el1\n"
    "    and  x19, x19, #3\n"
    "    mov  x1, #(3 << 20)\n"          // FP/SIMD: CPACR_EL1.FPEN, CPTR_EL2 = 0x33ff
    "    msr  cpacr_el1, x1\n"
    "    mov  x1, #0x33ff\n"
    "    msr  cptr_el2, x1\n"
    "    mrs  x1, sctlr_el2\n"
    "    orr  x1, x1, #(1 << 12)\n"      // I-cache
    "    msr  sctlr_el2, x1\n"
    "    isb\n"
    "    adrp x1, smp_stack\n"           // sp = &smp_stack[id + 1][0]
    "    add  x1, x1, :lo12:smp_stack\n"
    "    add  x2, x19, #1\n"
    "    add  x1, x1, x2, lsl #14\n"          // SMP_STACK = 16 KB
    "    mov  sp, x1\n"
    "    adrp x1, smp_vbar\n"
    "    ldr  x1, [x1, :lo12:smp_vbar]\n"
    "    msr  vbar_el2, x1\n"
    "    isb\n"
    "    bl   mmu_enable_secondary\n"
    "    adrp x1, smp_cpu\n"             // TPIDR_EL2 = &smp_cpu[id]
    "    add  x1, x1, :lo12:smp_cpu\n"
    "    mov  x2, #64\n"
    "    madd x1, x19, x2, x1\n"
    "    msr  tpidr_el2, x1\n"
    "    mov  x0, x19\n"
    "    bl   smp_secondary_main\n"
    "1:  wfe\n"
    "    b    1b\n");
void smp_secondary_entry(void);

// Performance overlay: CNTPCT ticks each core spent asleep in WFE with nothing to do
// (this job loop, and the app-thread scheduler's idle wait on cores 2 and 3).
static uint64_t idle_ticks[4];
void smp_idle_add(uint32_t core, uint64_t ticks)
{
    if (core < 4) __atomic_store_n(&idle_ticks[core], idle_ticks[core] + ticks, __ATOMIC_RELAXED);   // one writer: that core
}
void smp_idle_since(uint64_t t0)
{
    uint64_t m, now = read_cntpct();
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(m));
    if (now > t0 && (m & 3)) smp_idle_add((uint32_t)(m & 3), now - t0);
}
uint64_t smp_idle_ticks(uint32_t core) { return core < 4 ? __atomic_load_n(&idle_ticks[core], __ATOMIC_RELAXED) : 0; }

void smp_secondary_main(uint32_t id)
{
    struct cpu *c = &smp_cpu[id];
    c->id = id;
    __atomic_store_n(&c->alive, 1, __ATOMIC_RELEASE);
    __asm__ volatile("sev");
    for (;;) {
        uint64_t t0 = read_cntpct();
        __asm__ volatile("wfe" ::: "memory");
        smp_idle_add(id, read_cntpct() - t0);
        __atomic_store_n(&c->wakes, c->wakes + 1, __ATOMIC_RELAXED);
        uint64_t j = __atomic_load_n(&c->job, __ATOMIC_ACQUIRE);
        if (j) {
            c->jobs++;
            ((void (*)(void))(uintptr_t)j)();
            __atomic_store_n(&c->job, 0, __ATOMIC_RELEASE);   // free for the next one
        }
    }
}

int smp_run_on(uint32_t core, void (*fn)(void))
{
    if (!fn || core == 0 || core >= SMP_CORES || !__atomic_load_n(&smp_cpu[core].alive, __ATOMIC_ACQUIRE)) return -1;
    uint64_t idle = 0;
    if (!__atomic_compare_exchange_n(&smp_cpu[core].job, &idle,
          (uint64_t)(uintptr_t)fn, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return -1;
    __asm__ volatile("sev" ::: "memory");
    return 0;
}

#if USE_SMP
// ---- release addresses from the device tree ----------------------------------
extern uint64_t boot_dtb_ptr;           // sysboot.c
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// cpu-release-addr of /cpus/cpu@<n> (n = 1..3), 0 if not found.
static uint64_t dt_release_addr(int n)
{
    const uint8_t *f = (const uint8_t *)(uintptr_t)boot_dtb_ptr;
    if (!f || be32(f) != 0xd00dfeed) return 0;
    const uint8_t *p = f + be32(f + 8), *end = f + be32(f + 4);
    const char *strs = (const char *)f + be32(f + 12);
    char want[16];
    snprintf(want, sizeof want, "cpu@%d", n);
    int depth = 0, in_cpus = 0, in_cpu = 0;
    while (p + 4 <= end) {
        uint32_t tok = be32(p);
        p += 4;
        if (tok == 1) {                                  // BEGIN_NODE
            const char *name = (const char *)p;
            size_t l = strlen(name);
            p += (l + 4) & ~3UL;
            depth++;
            if (depth == 2 && !strcmp(name, "cpus")) in_cpus = depth;
            else if (in_cpus && depth == 3 && !strcmp(name, want)) in_cpu = depth;
        } else if (tok == 2) {                           // END_NODE
            if (in_cpu == depth) in_cpu = 0;
            if (in_cpus == depth) in_cpus = 0;
            depth--;
        } else if (tok == 3) {                           // PROP
            uint32_t len = be32(p), nameoff = be32(p + 4);
            const uint8_t *val = p + 8;
            p += 8 + ((len + 3) & ~3U);
            if (in_cpu && depth == in_cpu && !strcmp(strs + nameoff, "cpu-release-addr")) {
                if (len == 8) return (uint64_t)be32(val) << 32 | be32(val + 4);
                if (len == 4) return be32(val);
            }
        } else if (tok == 9) break;                      // END
    }
    return 0;
}

#endif

// ---- core 0 ----------------------------------------------------------------------
int smp_init(void)
{
#if !USE_SMP
    return 0;
#else
    int started = 0;
    if (!mmu_enable_secondary) { st_log("smp: off (no mmu_enable_secondary yet)"); return 0; }
    __asm__ volatile("mrs %0, vbar_el2" : "=r"(smp_vbar));
    memset(smp_cpu, 0, sizeof smp_cpu);
    smp_cpu[0].alive = 1;
    for (int n = 1; n < SMP_CORES; n++) exc_sp[n] = fault_top();     // faults happen with the MMU on: no clean needed
    // the secondaries run with the MMU and caches off until mmu_enable_secondary:
    // what they read or write before that must be in RAM, not in core 0's cache
    civac(&smp_vbar, sizeof smp_vbar);
    civac(smp_cpu, sizeof smp_cpu);
    civac(smp_stack, sizeof smp_stack);
    for (int n = 1; n < SMP_CORES; n++) {
        uint64_t rel = dt_release_addr(n), fallback = 0xE0 + 8 * (uint64_t)(n - 1);
        if (!rel) rel = fallback;
        volatile uint64_t *slot = (volatile uint64_t *)(uintptr_t)rel;
        *slot = (uint64_t)(uintptr_t)smp_secondary_entry;
        civac((const void *)(uintptr_t)rel, 8);
        __asm__ volatile("sev" ::: "memory");
        uint64_t t0 = read_cntpct(), lim = (uint64_t)read_cntfrq() / 10;   // 100 ms
        while (!__atomic_load_n(&smp_cpu[n].alive, __ATOMIC_ACQUIRE) && read_cntpct() - t0 < lim) ;
        uint64_t us = (read_cntpct() - t0) * 1000000ULL / read_cntfrq();
        if (smp_cpu[n].alive) { started++; st_log("smp: core %d up in %llu us (release %#llx)", n, (unsigned long long)us, (unsigned long long)rel); }
        else st_log("smp: core %d did NOT come up (release %#llx)", n, (unsigned long long)rel);
    }
    return started;
#endif
}

// ---- SMP stage 2: the hand-over (USE_SMP=2, docs/smp.md) ----------------------
#if USE_SMP >= 2
#include "loader_int.h"                 // struct ctx
#include "gic.h"
#include "spin.h"
#include "smpcall.h"
#include "snapdel.h"
#include "artcache.h"
#include "chore.h"
#include "perf_overlay.h"
#include "wreq.h"                    // worker requests: core 0 carries them out
#include "appthreads.h"              // appthreads_watch (the workers chore)
#if USE_AUDIO
#include "audio.h"
#include "hdmi_audio.h"
#endif
void ctx_switch(struct ctx *save, const struct ctx *load);

// Which chores core 0 takes at the hand-over (docs/smp.md "Order of work"):
// step 3 = audio. Build with SMP_CHORES=0 for the bare step 2 hand-over.
#ifndef SMP_CHORES
#if USE_AUDIO
#define SMP_CHORES CH_AUDIO
#else
#define SMP_CHORES 0
#endif
#endif
#include "../net/net_abi.h"
#include "wifi.h"
#include "bt_chip.h"
// Interrupt routing per chore: a moved chore's interrupts stay on (or go to)
// core 0, everything else follows the main thread to core 1.
static int chore_irq(uint32_t id)
{
#if USE_V3D
    if(id==V3D_IRQ_ID)return 1;
#endif
#if USE_AUDIO
    if (SMP_CHORES & CH_AUDIO) {
        if (id == 27) return 1;                                   // the CNTV refill timer (PPI)
        if (hdmi_audio_dma_irq_id() >= 0 && id == (uint32_t)hdmi_audio_dma_irq_id()) return 1;   // the DMA period (SPI)
    }
#endif
    (void)id;
    return 0;
}

#define CORE0_STACK (128 * 1024)
static struct ctx ho_main;              // the kernel main thread: saved on core 0, resumed on core 1
static struct ctx ho_core0;             // core 0's new life: its own stack, chore loop
static struct ctx ho_scratch;           // core 1's job context, never resumed
static uint64_t ho_daif, ho_hcr, ho_cntvoff;
static uint32_t ho_cntv_on, ho_spis;

// Clean (write back) this core's L1 data cache by set/way: DMA code cleans
// by VA (broadcast), but anything left dirty in core 0's L1 must not depend
// on a later set/way clean, which would run on core 1 and miss it.
static void l1_clean_setway(void)
{
    uint64_t ccsidr;
    __asm__ volatile("msr csselr_el1, xzr; isb; mrs %0, ccsidr_el1" : "=r"(ccsidr));
    uint32_t lsz = (uint32_t)(ccsidr & 7) + 4;                  // log2(line bytes)
    uint32_t ways = (uint32_t)((ccsidr >> 3) & 0x3FF) + 1;
    uint32_t sets = (uint32_t)((ccsidr >> 13) & 0x7FFF) + 1;
    uint32_t wshift = ways > 1 ? (uint32_t)__builtin_clz(ways - 1) : 0;
    for (uint32_t w = 0; w < ways; w++)
        for (uint32_t s = 0; s < sets; s++) {
            uint64_t v = ((uint64_t)w << wshift) | ((uint64_t)s << lsz);   // level 1: bits 3:1 = 0
            __asm__ volatile("dc csw, %0" :: "r"(v) : "memory");
        }
    __asm__ volatile("dsb sy" ::: "memory");
}

// Boot self-test on cores 2 and 3 (the A72's ordering, which the host test
// can't show): both take a lock 50000 times around a plain increment, and
// core 2 writes a seqlock that core 3 reads.
#define ST_N 50000
static struct spin st_lock = { .rank = SPIN_LOG, .name = "selftest" };
static volatile uint64_t st_count;
static volatile uint32_t st_done, st_torn, st_reads;
static struct { volatile uint32_t seq; volatile uint32_t a, b; } st_sq;
static void st_core2(void)
{
    for (uint32_t i = 0; i < ST_N; i++) {
        spin_lock(&st_lock);
        st_count = st_count + 1;
        spin_unlock(&st_lock);
        uint32_t b = smp_seq_write_begin(&st_sq.seq);
        st_sq.a = i;
        st_sq.b = i * 3 + 1;
        smp_seq_write_end(&st_sq.seq, b);
    }
    __atomic_add_fetch(&st_done, 1, __ATOMIC_RELEASE);
}
static void st_core3(void)
{
    for (uint32_t i = 0; i < ST_N; i++) {
        spin_lock(&st_lock);
        st_count = st_count + 1;
        spin_unlock(&st_lock);
        uint32_t s0, a, b;
        do {
            s0 = smp_seq_read_begin(&st_sq.seq);
            a = st_sq.a;
            b = st_sq.b;
        } while (smp_seq_read_retry(&st_sq.seq, s0));
        if (s0 && b != a * 3 + 1) st_torn++;
        st_reads++;
    }
    __atomic_add_fetch(&st_done, 1, __ATOMIC_RELEASE);
}

// ---- the foreground thread hops between core 1 and core 3 ----------------
// docs/smp-foreground.md. One thread of control runs the foreground: on
// core 1 while it runs a game, on core 3 while it runs the system side
// (dashboard, screensaver, apps). smp_fg_hop moves it. It is the boot
// hand-over again (the same per-core state follows the thread), done at
// every change of side: in the order of tens of microseconds.
//
// On by default (smp.h); built with USE_FG_CORE3=0, smp_fg_hop does nothing
// and the foreground stays on core 1.
#if USE_FG_CORE3
#include "fg.h"
#include "clockgov.h"
static struct ctx hop_thread;               // the thread while it is between cores
static struct ctx *hop_loop3;               // core 3's worker loop, while the thread runs there
static volatile uint32_t hop_ready;         // the core that may take the thread (set once its context is saved)
static struct {
    uint64_t hcr, cntvoff, fpcr, fpsr, tpidr0, tpidr1;
    uint64_t cntp_ctl, cntp_cval, cnthp_ctl, cnthp_cval, cntv_ctl, cntv_cval;
    uint32_t audio_here;                    // the audio refill timer is the foreground's (not core 0's chore)
} hop;
static uint64_t hop_count, hop_max_us, hop_refused;

// The source core, after the thread's context is saved: let the other core take it.
static void hop_left(void)
{
    __atomic_store_n(&hop_ready, spin_fg_core, __ATOMIC_RELEASE);
    __asm__ volatile("sev" ::: "memory");
}

// The destination core, interrupts masked: everything per-core the thread had.
static void hop_arrive(uint32_t me)
{
    __asm__ volatile("msr hcr_el2, %0; msr cntvoff_el2, %1; isb" :: "r"(hop.hcr), "r"(hop.cntvoff) : "memory");
    __asm__ volatile("msr fpcr, %0; msr fpsr, %1; msr tpidr_el0, %2; msr tpidr_el1, %3"
                     :: "r"(hop.fpcr), "r"(hop.fpsr), "r"(hop.tpidr0), "r"(hop.tpidr1) : "memory");
    // this core's TLB and branch predictor have not seen what the thread mapped or loaded since boot
    __asm__ volatile("tlbi alle2; dsb nsh; isb" ::: "memory");
    gic_init_cpu();
    gic_enable(GIC_PPI_CNTHP, 0xA0);
    if (hop.audio_here) gic_enable(27, 0xA0);
    gic_enable(GIC_PPI_CNTP, 0xA0);
    for (uint32_t n = 1; n < 32; n++) {                  // its peripheral interrupts follow it; core 0's chores stay
        uint32_t en = *(volatile uint32_t *)(uintptr_t)(0xFF841100UL + 4 * n);
        for (uint32_t b = 0; en && b < 32; b++)
            if ((en & (1u << b)) && !chore_irq(32 * n + b)) gic_set_target(32 * n + b, (uint8_t)(1u << me));
    }
    // its timers, as they were armed (compare values are absolute; the counter is shared)
    __asm__ volatile("msr cntp_cval_el0, %0; msr cntp_ctl_el0, %1" :: "r"(hop.cntp_cval), "r"(hop.cntp_ctl & 3) : "memory");
    __asm__ volatile("msr cnthp_cval_el2, %0; msr cnthp_ctl_el2, %1" :: "r"(hop.cnthp_cval), "r"(hop.cnthp_ctl & 3) : "memory");
    if (hop.audio_here)
        __asm__ volatile("msr cntv_cval_el0, %0; msr cntv_ctl_el0, %1" :: "r"(hop.cntv_cval), "r"(hop.cntv_ctl & 3) : "memory");
    __asm__ volatile("isb" ::: "memory");
}

// Core 1's job when the thread comes back from core 3.
static void hop_arrive1(void)
{
    hop_arrive(1);
    ctx_switch(&ho_scratch, &hop_thread);
    hop_left();                                          // it left again
}

// Core 3's worker loop calls this every pass (appthreads_platform.c): takes
// the thread when it has hopped here and runs it until it hops away.
// Returns 1 if it ran.
int smp_fg_take(struct ctx *loop)
{
    if (__atomic_load_n(&hop_ready, __ATOMIC_ACQUIRE) != 3) return 0;
    __atomic_store_n(&hop_ready, 0, __ATOMIC_RELEASE);
    hop_loop3 = loop;
    hop_arrive(3);
    ctx_switch(loop, &hop_thread);
    // the thread left for core 1 (its context is saved): core 1 is in its job loop
    hop_loop3 = 0;
    while (smp_run_on(1, hop_arrive1)) __asm__ volatile("yield" ::: "memory");
    return 1;
}

int smp_fg_hop(uint32_t to)
{
    uint32_t from = smp_core_id();
    if (!spin_live || from == to || from != spin_fg_core) return 0;
    if ((to != 1 && to != 3) || !smp_cpu[to].alive) return 0;
    for (int i = 0; i < SPIN_N; i++)                      // a lock remembers its core: none may travel
        if (&spin_locks[i] != L_FG && spin_held_by_me(&spin_locks[i])) { hop_refused++; return 0; }
    if (to == 3 && appthreads_core3_loop()) { hop_refused++; return 0; }   // the loop that will take us
    uint64_t t0 = read_cntpct(), daif;
    unsigned depth = fg_wait_begin();
    __asm__ volatile("mrs %0, daif; msr daifset, #2" : "=r"(daif) :: "memory");
    __asm__ volatile("mrs %0, hcr_el2; mrs %1, cntvoff_el2" : "=r"(hop.hcr), "=r"(hop.cntvoff));
    __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr; mrs %2, tpidr_el0; mrs %3, tpidr_el1"
                     : "=r"(hop.fpcr), "=r"(hop.fpsr), "=r"(hop.tpidr0), "=r"(hop.tpidr1));
    __asm__ volatile("mrs %0, cntp_ctl_el0; mrs %1, cntp_cval_el0" : "=r"(hop.cntp_ctl), "=r"(hop.cntp_cval));
    __asm__ volatile("mrs %0, cnthp_ctl_el2; mrs %1, cnthp_cval_el2" : "=r"(hop.cnthp_ctl), "=r"(hop.cnthp_cval));
    hop.audio_here = !chore_irq(27);
    if (hop.audio_here) {
        __asm__ volatile("mrs %0, cntv_ctl_el0; mrs %1, cntv_cval_el0" : "=r"(hop.cntv_ctl), "=r"(hop.cntv_cval));
        __asm__ volatile("msr cntv_ctl_el0, %0" :: "r"(2ULL) : "memory");
        gic_disable(27);
    }
    __asm__ volatile("msr cntp_ctl_el0, %0; msr cnthp_ctl_el2, %0; isb" :: "r"(2ULL) : "memory");   // masked, off
    gic_disable(GIC_PPI_CNTHP);                          // this core's bank: it takes no foreground interrupts now
    gic_disable(GIC_PPI_CNTP);
    unsigned long e = exc_sp[to];                        // the thread's fault stack goes with it
    exc_sp[to] = exc_sp[from];
    exc_sp[from] = e;
    fg_calls.consumer = to;                              // the call rings' foreground end
    os_calls.producer = to;
    spin_fg_core = to;
    if (from == 1) ctx_switch(&hop_thread, &ho_scratch); // core 1: to its job loop, which publishes us (hop_left)
    else {
        struct ctx *loop = hop_loop3;
        ctx_switch(&hop_thread, loop);                   // core 3: to its worker loop, which hands us to core 1
    }
    // ---- from here on: core `to` ----
    __asm__ volatile("msr daif, %0" :: "r"(daif) : "memory");
    fg_wait_end(depth);
    uint64_t us = (read_cntpct() - t0) * 1000000ULL / read_cntfrq();
    if (us > hop_max_us) hop_max_us = us;
    hop_count++;
    return 1;
}
int smp_fg_json(char *out, int n)
{
    return snprintf(out, (size_t)n, "{\"core\":%u,\"hops\":%llu,\"max_us\":%llu,\"refused\":%llu}", (unsigned)spin_fg_core,
                    (unsigned long long)hop_count, (unsigned long long)hop_max_us, (unsigned long long)hop_refused);
}
#else
int smp_fg_hop(uint32_t to) { (void)to; return 0; }
int smp_fg_take(struct ctx *loop) { (void)loop; return 0; }
int smp_fg_json(char *out, int n) { return snprintf(out, (size_t)n, "{\"core\":1,\"hops\":0}"); }
#endif

static void core1_take_over(void)
{
    // per-core state the main thread had on core 0: IRQ routing to EL2, the
    // virtual counter offset (audio's CNTV), the GIC CPU interface and the
    // PPIs of the background slices (26), the audio refill (27), the watcher (30)
    __asm__ volatile("msr hcr_el2, %0; msr cntvoff_el2, %1; isb" :: "r"(ho_hcr), "r"(ho_cntvoff) : "memory");
    gic_init_cpu();
    gic_enable(GIC_PPI_CNTHP, 0xA0);
    if (!chore_irq(27)) gic_enable(27, 0xA0);
    gic_enable(GIC_PPI_CNTP, 0xA0);
    // peripheral interrupts (SPIs) the main thread enabled follow it (they
    // were routed to core 0), except those of the chores core 0 took
    for (uint32_t n = 1; n < 32; n++) {
        uint32_t en = *(volatile uint32_t *)(uintptr_t)(0xFF841100UL + 4 * n);   // GICD_ISENABLERn
        for (uint32_t b = 0; en && b < 32; b++)
            if ((en & (1u << b)) && !chore_irq(32 * n + b)) { gic_set_target(32 * n + b, 1u << 1); ho_spis++; }
    }
    ctx_switch(&ho_scratch, &ho_main);                   // into smp_handover, now on core 1
#if USE_FG_CORE3
    hop_left();                                          // the thread hopped to core 3: back to the job loop
#else
    for (;;) __asm__ volatile("wfe");
#endif
}

static void __attribute__((noreturn)) core0_life(void)
{
    l1_clean_setway();
    spin_go_live();                                      // no lock is held anywhere: core 1 isn't running yet
    smp_run_on(1, core1_take_over);
    smp_run_on(2, st_core2);
    smp_run_on(3, st_core3);
#if USE_V3D
    chore_add("gpu", v3d_poll);
    v3d_irq_start();
    __asm__ volatile("msr daifclr, #2" ::: "memory");
#endif
#if USE_AUDIO
    if (SMP_CHORES & CH_AUDIO) {
        chore_add("audio", audio_pump);                  // the frame-loop backstop and the status lines
        if (ho_cntv_on) audio_timer_start();             // the CNTV refill stays here (PPI 27 is on in core 0's bank)
        __asm__ volatile("msr daifclr, #2" ::: "memory");   // core 0 takes the audio interrupts from here
    }
#endif
    if (SMP_CHORES & CH_NET) chore_add("net", net_kernel_chore);
    if (SMP_CHORES & CH_WIFI) chore_add("wifi", wifi_kernel_frame);
    if (SMP_CHORES & CH_BT) chore_add("bt", bt_kernel_frame);
    chore_add("snapdel", snapdel_chore);                 // a quit game's snapshot removed off the frame path
    chore_add("artcache", artcache_chore);               // a quit game's picture packed and written off the frame path
    chore_add("storage", storage_chore);                 // sd-stall: an inbox install's card work off the frame path
    chore_add("perf", perf_overlay_sample);
    chore_add("clockgov", clockgov_chore);               // the clock governor: 250 ms ticks (docs/performance.md)              // idle unless the overlay shows a detail level
    chore_add("wreq", wreq_chore);                       // worker requests (wreq.c): one load while none wait
    chore_add("workers", appthreads_watch);              // a worker that never yields is logged (no preemption)
    chore_loop();
}

int smp_handover(void)
{
    if (!smp_cpu[1].alive) { st_log("smp: hand-over skipped (core 1 is not up)"); return 0; }
    uint8_t *core0_stack = malloc(CORE0_STACK);          // core 0's chore stack (lwIP, FatFs, Wi-Fi later)
    if (!core0_stack) { st_log("smp: hand-over skipped (no memory for core 0's stack)"); return 0; }
    uint64_t t0 = read_cntpct(), cntv;
    __asm__ volatile("mrs %0, daif; msr daifset, #2" : "=r"(ho_daif) :: "memory");
    __asm__ volatile("mrs %0, hcr_el2; mrs %1, cntvoff_el2; mrs %2, cntv_ctl_el0" : "=r"(ho_hcr), "=r"(ho_cntvoff), "=r"(cntv));
    ho_cntv_on = (uint32_t)(cntv & 1);
    if (!chore_irq(27)) {
        __asm__ volatile("msr cntv_ctl_el0, %0; isb" :: "r"(2ULL) : "memory");   // core 0's audio timer off (masked)
        gic_disable(27);
    }
    gic_disable(GIC_PPI_CNTHP);                          // core 0's bank: it takes no foreground IRQs any more
    gic_disable(GIC_PPI_CNTP);
    chore_moved = SMP_CHORES;                            // before core 1 runs: its pumps skip these from now on
    exc_sp[1] = exc_sp[0];                               // the main thread's fault stack (__stack_top) goes with it
    exc_sp[0] = fault_top();                             // core 0's own from here
    memset(&ho_core0, 0, sizeof ho_core0);
    ho_core0.sp = (uint64_t)(uintptr_t)(core0_stack + CORE0_STACK) & ~15ULL;
    ho_core0.x[11] = (uint64_t)(uintptr_t)core0_life;      // x30: where ctx_switch returns to
    ctx_switch(&ho_main, &ho_core0);
    // ---- from here on: core 1 ----
#if USE_AUDIO
    if (ho_cntv_on && !chore_irq(27)) audio_timer_start();   // the 2 ms refill, re-armed on this core
#endif
    __asm__ volatile("msr daif, %0" :: "r"(ho_daif) : "memory");
    uint64_t us = (read_cntpct() - t0) * 1000000ULL / read_cntfrq();
    st_log("smp: hand-over in %llu us: the kernel runs on core %u (%u SPIs moved with it), core 0 runs the chores (moved %#x)",
           (unsigned long long)us, smp_core_id(), (unsigned)ho_spis, (unsigned)chore_moved);
    uint64_t lim = read_cntpct() + read_cntfrq() / 10;   // the self-test, up to 100 ms
    while (__atomic_load_n(&st_done, __ATOMIC_ACQUIRE) < 2 && read_cntpct() < lim) ;
    st_log("smp: self-test on cores 2+3 %s: lock count %llu of %u, seqlock %u reads, %u torn",
           st_done < 2 ? "still running" : st_count == 2ull * ST_N && !st_torn ? "ok" : "FAILED",
           (unsigned long long)st_count, 2 * ST_N, (unsigned)st_reads, (unsigned)st_torn);
    return 1;
}
#else
int smp_handover(void) { return 0; }
int smp_fg_hop(uint32_t to) { (void)to; return 0; }
int smp_fg_take(struct ctx *loop) { (void)loop; return 0; }
int smp_fg_json(char *out, int n) { return snprintf(out, (size_t)n, "{\"core\":1,\"hops\":0}"); }
#endif

int smp_cores_json(char *out, int n)
{
    if (n <= 0) return 0;
    __asm__ volatile("sev");                             // wake the idle cores: their wake counts show they live
    int o = snprintf(out, n, "[");
    for (int i = 0; i < SMP_CORES && o < n; i++) {
        o += snprintf(out + o, n - o, "%s{\"alive\":%u,\"wakes\":%llu,\"jobs\":%llu", i ? "," : "",
                      (unsigned)smp_cpu[i].alive, (unsigned long long)smp_cpu[i].wakes,
                      (unsigned long long)smp_cpu[i].jobs);
#if USE_SMP >= 2
        if (i == 0 && spin_live && o < n) {
            o += snprintf(out + o, n - o, ",\"selftest\":{\"count\":%llu,\"want\":%u,\"reads\":%u,\"torn\":%u},\"chores\":",
                          (unsigned long long)st_count, 2 * ST_N, (unsigned)st_reads, (unsigned)st_torn);
            if (o < n) o += chore_json(out + o, n - o);
        }
#endif
        if (o < n) o += snprintf(out + o, n - o, "}");
    }
    if (o < n) o += snprintf(out + o, n - o, "]");
    return o < n ? o : n - 1;
}

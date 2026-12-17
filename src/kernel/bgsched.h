// bgsched.h - background ticks for microapps (docs/modal-apps.md,
// "Background ticks"). A microapp with "background": true has a resident
// instance in a 32 MB background slot. The KERNEL calls its tick function:
//   - at most once every 10 frames of whatever program is in front, with a
//     hard 2 ms budget (the EL2 timer interrupt preempts it: no cooperation);
//   - plus spare time, only at a present that leaves real headroom before
//     the next vblank (a safe fraction of it, never past it).
// Ticks run between frames on the game's core for now (a dedicated core
// hosts them once SMP lands, next to the planned network core). A tick may
// use the network, its own memory, badges and toasts; nothing else (no
// drawing, files, input, sound). An app that keeps overrunning is parked.
// GPL-2.0-or-later (this project).
#ifndef BGSCHED_H
#define BGSCHED_H

#include <stdint.h>
#include <stddef.h>

// ---- pure part (test/bgsched_host) ------------------------------------

struct bg_cfg {
    uint32_t period_frames;     // a tick is due every this many presents (10)
    uint32_t tick_us;           // its hard budget (2000)
    uint32_t margin_us;         // never run closer than this to the vblank (1500)
    uint32_t spare_pct;         // share of the measured headroom a tick may take (50)
    uint32_t spare_min_us;      // less than this is not worth a slice (500)
    uint32_t spare_cap_us;      // the most spare time per present (4000)
    uint32_t force_after;       // due but short of headroom this many presents: take the raw headroom (10)
    uint32_t force_guard_us;    // ... if that still leaves this much before the vblank (300)
    uint32_t force_late_ok;     // 1 = after that, run even if the game's frame is late (0: never)
    uint32_t park_overruns;     // this many overruns in a row parks the app (5)
    uint32_t frame_us;          // display frame (16667)
};
void bg_cfg_default(struct bg_cfg *c);

enum { BG_NONE = 0, BG_BASE, BG_FORCED, BG_SPARE };
struct bg_acct {                // per app, also what pinctl perf shows
    uint32_t since;             // presents since its last base tick
    uint32_t waited;            // presents it has been due without headroom
    int      wants_more;        // its last tick returned "more work" (or was preempted)
    int      parked;
    uint32_t overrun_run;       // overruns in a row
    uint64_t ticks, slices, overruns, forced, spare_slices, starved;   // starved: presents due with no room
    uint64_t cpu_us, spare_us, max_us;
};

// Time left before the next vblank at now, given the last latch (0 = unknown -> 0).
uint32_t bg_headroom_us(const struct bg_cfg *c, uint64_t now_us, uint64_t last_latch_us);
// At a present of the front program: budget for this app now (0 = none) and
// the kind. Counts the present.
uint32_t bg_plan(const struct bg_cfg *c, struct bg_acct *a, uint32_t headroom_us, int *kind);
// After a slice: used = time it ran, preempted = the timer stopped it,
// more = it asked for more time. Returns 1 if this parked it.
int bg_account(const struct bg_cfg *c, struct bg_acct *a, int kind, uint32_t used_us, int preempted, int more);
// Index of the next app to consider after `last` among n (round robin over
// the usable ones; -1 = none). usable[i] = loaded, ready, not parked.
int bg_next(const int *usable, int n, int last);
// Eviction when every background slot is full: the least recently used slot
// among the evictable ones (-1 = none), and whether `want` may evict at all.
int bg_victim(const int *evictable, const uint64_t *used_us, int n);
int bg_may_evict_for(int was_evicted, int asked);

// ---- the background program pool (pure) ----------------------------------
// Background instances get their memory from a pool of 4 MB granules over
// two free RAM regions (PLATFORM_PLAN.md 1a): the 64 MB at 0x1400_0000 and
// the RAM from 0x3000_0000 (above the firmware DTB) to the ARM RAM end the
// firmware reports (gpu_mem decides it; measured on the 4 GB Pi 400 with
// gpu_mem=64: 0x3BF0_0000, so whole granules to 0x3BBF_FFFF, 188 MB). 63 granules, 252 MB there (the old
// estimate 0x3B40_0000 is mmu.c's fallback: 61, 244 MB). An instance gets
// the size its manifest declares ("background_memory_mb", default 32, at
// most 64), contiguous, in one region.
#define BGPOOL_GRANULE   0x400000ULL
#define BGPOOL_LO_BASE   0x14000000ULL
#define BGPOOL_LO_END    0x1C000000ULL     // the GPU pool above (v3d_pool.h)
// 0x1800_0000..0x1BFF_FFFF was the built-in Quake's pak0.pak (config.txt
// initramfs). OS 7.2 retired that Quake and sysboot's config repair drops the
// line (bootcfg_drop_pak); a console not yet repaired still has the firmware
// copy the pak there before the kernel starts, which nothing reads, so the
// pool may overwrite it.
#define BGPOOL_HI_BASE   0x30000000ULL     // the firmware DTB area below
#define BGPOOL_HI_CAP    0x3C000000ULL     // never past this (1 GB minus the smallest gpu_mem split)
#define BGPOOL_MAX       96                // granules
#define BGPOOL_DEFAULT_MB 32
#define BGPOOL_MAX_MB    64
struct bgpool {
    unsigned n;                            // granules
    uint64_t addr[BGPOOL_MAX];
    int8_t owner[BGPOOL_MAX];              // record using it, -1 = free
};
// The pool over the two regions; arm_ram_end cuts the upper one.
void bgpool_init(struct bgpool *p, uint64_t arm_ram_end);
// Granules for a manifest size (0 = default; rounded up; capped).
unsigned bgpool_granules(int mb);
// Where `need` granules go: the first granule, or -1 (no room even by
// eviction). *victims: records (bit i = record i) to evict first, 0 when
// free granules fit. Free space first; otherwise the window whose most
// recently used victim is the oldest (least recently used first), then the
// one with the fewest victims. evictable[r]: record r may go (not playing,
// buffering, in a session or holding commands); used_us[r]: its last use.
int bgpool_place(const struct bgpool *p, unsigned need, const int *evictable, const uint64_t *used_us, int nrec, uint32_t *victims);
void bgpool_claim(struct bgpool *p, int first, unsigned need, int rec);
void bgpool_release(struct bgpool *p, int rec);
unsigned bgpool_free(const struct bgpool *p);     // granules

// ---- kernel part ---------------------------------------------------------
#ifndef BGSCHED_HOST
// The rc8 entries (docs/modal-apps-abi.patch) after the kernel's struct
// pin_abi: table index 98 = theme_get, 99 micro_badge, 100 micro_notify_at,
// 101 micro_background, 102 toast, 103 route_take. Until 🟧E merged
// screensaver_run/inhibit (96, 97) into pin_abi.h the struct had 96
// entries and ext[0..1] stood for them; with the merged header (98) the
// rc8 entries start at ext[0]. Both headers give the same table layout.
#include "pin_abi.h"
#define ABI_RC7_N      ((PIN_ABI_SIZE_1_0 - 16) / 8)
#define ABI_EXT_SKIP   (98 - ABI_RC7_N)
#define ABI_EXT_N      (ABI_EXT_SKIP + 54)                                // 98..151
enum { EXT_THEME = ABI_EXT_SKIP, EXT_BADGE, EXT_NOTIFY_AT, EXT_BACKGROUND, EXT_TOAST, EXT_ROUTE_TAKE,
       EXT_VIN_CREATE, EXT_VIN_PUSH, EXT_VIN_RELEASE, EXT_VIN_DESTROY,     // 104..107: virtual input (docs/virtual-input.md)
       EXT_REQ_QUIT, EXT_REQ_SUSPEND, EXT_LOADING, EXT_SUSPEND_CARD,       // 108..111: app lifecycle (E's merge)
       EXT_PTR_SHOW, EXT_PTR_SET_POS, EXT_PTR_GET, EXT_PTR_CONFIG,         // 112..115: the OS pointer (docs/pointer.md)
       EXT_VDEC0, EXT_UDP_QUEUE0 = EXT_VDEC0 + 4,                          // 116..119 vdec, 120..122 UDP deep queues
       EXT_AAC0 = EXT_UDP_QUEUE0 + 3, EXT_AUDIO0 = EXT_AAC0 + 4,           // 123..126 aac, 127..140 audio (rc11)
       EXT_MEDIA0 = EXT_AUDIO0 + 14,                                    // 141..145 media session
       EXT_MIGRATE0 = EXT_MEDIA0 + 5, EXT_GROUP = EXT_MIGRATE0 + 3,
       EXT_PLAYER = EXT_GROUP + 1,                                       // 150 player input (denied in background)
       EXT_AUDIO_VIZ = EXT_PLAYER + 1, EXT_END = EXT_AUDIO_VIZ + 1 };   // 151 music visualiser read (rc18)
_Static_assert(EXT_END == ABI_EXT_N, "ext[] covers entries 98..151");
// Entry ix (98..) of the kernel's full table (abi.c's abi_v1x.ext).
#define ABI_FULL_EXT(full, ix) (((void *const *)(const void *)((const char *)(full) + 16))[(ix)])
// The background instance at a present: does it have music playing (it keeps
// its ticks under overlays, and the overlay mute leaves its voices alone)?
struct prog;
int bgsched_bg_playing(const struct prog *p);
// The paused loop under the mini-dash (abi.c): ticks for background apps with
// music playing (nothing else runs there).
void bgsched_overlay_frame(void);
struct prog;
// Once at boot (after the HVS): GIC + EL2 timer interrupt, self-test.
void bgsched_init(void);
// abi.c show_planes(): the front program p is about to present (before the
// flip is queued). Runs due ticks / spare slices within the budget.
void bgsched_present(struct prog *p);
// From guest_frame on the dashboard: load background microapps (idle time only).
void bgsched_shell_frame(struct prog *shell);
int bgsched_migration_quiesce(int enable); /* explicit stop; suppress autoload */
// The ABI table a background instance sees (restricted); NULL for others.
const void *bgsched_get_abi(uint32_t major, uint32_t min_size);
// A background instance's id, if p is one (for toasts / badges).
int  bgsched_is_bg(const struct prog *p);
// agent D (liverun.c): the slice timer (CNTHP) for a game running under the dashboard; us = 0 stops it.
int  bgsched_slice_timer_ok(void);
void bgsched_slice_timer(uint32_t us);
// Separate tick-stack memory, valid only for the exact currently running owner.
int bgsched_stack_range_ok(const struct prog *p, const void *m, uint64_t n);
// pinctl perf: {"<id>":{"cpu_ms":..,"ticks":..,...},...} into out. Length.
int  bgsched_perf_json(char *out, int n);
#endif

#endif

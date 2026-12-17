// suspend.h - suspend to disk: a frozen game's memory, GPU buffers and
// kernel-side handles written to the game card, and restored later (also
// after a reboot). docs/suspend-design.md; phase S2 = images are valid only
// for the exact kernel build that wrote them. GPL-2.0-or-later. Agent A.
#ifndef SUSPEND_H
#define SUSPEND_H

#include <stdint.h>
#include <stddef.h>

struct prog;

// Snapshots live in /pinstant/suspend/<key>/suspend.pss, one per game. The
// key is the launched game's id (the game, not the engine, for engine-run
// games).
#define SUSPEND_DIR "/pinstant/suspend"

// The key a program is stored under.
const char *suspend_key(const struct prog *p);

// Write a snapshot of the frozen program p (state PROG_SUSPENDED, at a pause
// point). Shows a progress panel. Applies the space budget afterwards
// (10% of the card's free space, oldest snapshots removed first). 0 = ok.
int suspend_persist(struct prog *p);

// 1 if a snapshot for `key` exists and this kernel can restore it.
int suspend_exists(const char *key);

// Newest restorable snapshot's key, or NULL. Cached; cheap to call often.
const char *suspend_latest(void);

// Restore the snapshot for `key` into p (the free game slot struct): memory,
// GPU buffers, handles. On success p is PROG_SUSPENDED and resumes with
// loader_run_prog(). < 0 with err filled otherwise (p is then free again).
// SUSPEND_E_GPU_IN_USE: a GPU range the game had is taken by someone else (a
// parked shell's buffers); freeing them and trying again can succeed.
#define SUSPEND_E_GPU_IN_USE (-5)
int suspend_restore(struct prog *p, const char *key, char *err, size_t es);

// Remove the snapshot for `key` (the game ended, or the player quit it).
void suspend_delete(const char *key);

// Would a snapshot of p (running, in the game slot) fit the space budget?
// An estimate (memory touched so far + GPU buffers, at a cautious 4:1):
// 0 = yes, -1 = no card / no room.
int suspend_room(const struct prog *p);

// The card's snapshots for app_suspend_list (applife.h); -> count (<= max).
struct applife_susp;
int suspend_scan(struct applife_susp *out, int max);
// app_suspend_list's entries from items (room for cap + 1): the ABI call,
// and core 0 for a worker's PIN_REQ_SUSPEND_LIST (L_FS held). -> total.
#define ABI_SUSP_CAP 48
struct pin_suspend_entry;
int abi_suspend_list_fill(struct applife_susp *items, int cap, struct pin_suspend_entry *o, uint32_t max, uint32_t first);

// Cloud (docs/suspend-design.md 7): the shell downloads a snapshot to
// SUSPEND_DIR/<key>/cloud.pss, then app_suspend_import -> suspend_import:
// 0 ok, -1 no download, -2 damaged (removed), -3 another kernel build
// (removed), -4 over the card's space budget (removed).
#define SUSPEND_CLOUD_FILE "cloud.pss"
int suspend_import(const char *key);
// sha256 of this kernel's code + rodata: snapshots restore only on the same
// build (also in pin_sys_info, rc9 proposal "kernel_build").
const uint8_t *suspend_kernel_hash(void);

#endif

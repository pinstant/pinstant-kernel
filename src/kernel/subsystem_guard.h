// Inherited-owner guards for shared leaf APIs. GPL-2.0-or-later.
#ifndef SUBSYSTEM_GUARD_H
#define SUBSYSTEM_GUARD_H
#if (defined(__aarch64__) && !defined(HOST)) || defined(SMP_GUARD_HOST)
#include "spin.h"
static inline int subsystem_take(struct spin *lock)
{
    if (!spin_live || spin_held_by_me(lock)) return 0;
    spin_lock(lock); return 1;
}
struct subsystem_guard { struct spin *lock; int held; };
static inline void subsystem_drop(struct subsystem_guard *g) { if (g->held) spin_unlock(g->lock); }
#define SUBSYSTEM_GUARD(name,l) struct subsystem_guard name __attribute__((cleanup(subsystem_drop), unused)) = { l, subsystem_take(l) }
#define FS_GUARD SUBSYSTEM_GUARD(fs_guard,L_FS)
#define USB_GUARD SUBSYSTEM_GUARD(usb_guard,L_USB)
// Never waits: ok = 0 when another core holds L_FS (skip the work, don't
// wait); ok = 1 with it held (or already held here) until the scope ends.
static inline int subsystem_try(struct spin *lock, int *held)
{
    *held = 0;
    if (!spin_live || spin_held_by_me(lock)) return 1;
    return *held = spin_trylock(lock);
}
#define FS_TRY_GUARD(ok) struct subsystem_guard fs_guard __attribute__((cleanup(subsystem_drop), unused)) = { L_FS, 0 }; \
    int ok = subsystem_try(L_FS, &fs_guard.held)
#else
// Pure driver/filesystem host fixtures do not link the kernel's SMP runtime.
#define FS_GUARD ((void)0)
#define USB_GUARD ((void)0)
#define FS_TRY_GUARD(ok) int ok = 1
#endif
#endif

// FatFs public calls share L_FS across the network and foreground cores.
// Pure FatFs host users need no kernel; SMP_GUARD_HOST enables real host locks.
// GPL-2.0-or-later integration; FatFs itself retains ChaN's licence.
#ifndef FF_SMP_H
#define FF_SMP_H
#if (defined(__aarch64__) && !defined(HOST)) || defined(SMP_GUARD_HOST)
#include "../kernel/subsystem_guard.h"
void st_busy_tick(void) __attribute__((weak));
static inline void ff_foreground_progress(void)
{
    // A legacy busy painter can poll networking. Run it before L_FS and
    // only on the foreground, never from core 0's download/remote callback.
    if (st_busy_tick && spin_live && smp_on_fg_core() &&
        !spin_held_by_me(L_NET) && !spin_held_by_me(L_FS) && !spin_held_by_me(L_USB)) st_busy_tick();
}
#define FF_SMP_GUARD ff_foreground_progress(); FS_GUARD
#else
#define FF_SMP_GUARD ((void)0)
#endif
#endif

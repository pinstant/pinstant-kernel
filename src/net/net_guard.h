// net_guard.h - lwIP NO_SYS serialization at public boundaries. GPL-2.0-or-later.
#ifndef NET_GUARD_H
#define NET_GUARD_H
#if (defined(__aarch64__) && !defined(HOST)) || defined(SMP_GUARD_HOST)
#include "../kernel/spin.h"
// Nested helpers inherit the caller's ownership instead of recursively taking
// the lock. No network boundary may wait for a foreground reply while holding it.
static inline int net_guard_take(void)
{
    if (!spin_live || spin_held_by_me(L_NET)) return 0;
    spin_lock(L_NET);
    return 1;
}
static inline void net_guard_drop(int *held) { if (*held) spin_unlock(L_NET); }
#define NET_GUARD int net_guard_held __attribute__((cleanup(net_guard_drop), unused)) = net_guard_take()
#else
#define NET_GUARD ((void)0)
#endif
#endif

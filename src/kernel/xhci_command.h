// SPDX-License-Identifier: MIT
#ifndef XHCI_COMMAND_H
#define XHCI_COMMAND_H
#include <stdint.h>

// Commands are synchronous under L_USB. A timed-out command may still be owned
// by the controller: never reuse this ring until a proven controller reset.
struct xhci_command_wait {
    uint64_t pointer;
    uint32_t active, done, poisoned, cc, slot, unmatched;
};
static inline void xhci_command_reset(struct xhci_command_wait *w)
{
    *w = (struct xhci_command_wait){0};
}
static inline int xhci_command_begin(struct xhci_command_wait *w,uint64_t pointer)
{
    if(w->poisoned) return -3;
    if(w->active) return -2;
    w->pointer=pointer;w->active=1;w->done=0;w->cc=0;w->slot=0;
    return 0;
}
static inline int xhci_command_complete(struct xhci_command_wait *w,uint64_t pointer,
                                       uint32_t cc,uint32_t slot)
{
    if(!w->active||w->poisoned||w->done||pointer!=w->pointer){w->unmatched++;return 0;}
    w->cc=cc;w->slot=slot;w->done=1;
    return 1;
}
static inline void xhci_command_timeout(struct xhci_command_wait *w)
{
    w->active=0;w->poisoned=1;
}
static inline int xhci_command_result(struct xhci_command_wait *w)
{
    w->active=0;
    return w->cc==1?0:-(int)w->cc-100;
}
// Claim at most one boot retry, before any host device/context is live. A reset
// failure consumes this attempt too. Never use this gate from runtime hotplug.
static inline int xhci_boot_recovery_claim(uint32_t *attempted,uint32_t poisoned,
                                          uint32_t devices,uint32_t live_slots)
{
    if(*attempted||!poisoned||devices||live_slots) return 0;
    *attempted=1;return 1;
}
#endif

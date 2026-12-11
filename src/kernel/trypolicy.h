// trypolicy.h - when a tryboot kernel (os/next) becomes os/current (agent E).
// Pure logic, shared by sysboot.c and its host test (test/trypolicy_host).
//
// A tryboot started by a PC over the network (need_confirm) is promoted only
// once that PC reaches the new kernel again and confirms (POST /v1/os/confirm),
// and the shell has run for HEALTHY_MS; unconfirmed for CONFIRM_MS, it goes
// back to os/current. Any other tryboot is promoted once healthy.
//
// The orders that went wrong on hardware: a confirm that arrives after the
// promotion has started must still answer "confirmed" (it said "nothing to
// confirm"), and a reboot during the promotion (which runs in the background
// for seconds) must not throw it away: the next boot came back on the old
// os/current. So a confirm is accepted at any time in a tryboot, and a
// reboot finishes a started promotion first, or runs it then and there if
// the PC has confirmed.
#ifndef TRYPOLICY_H
#define TRYPOLICY_H
#include <stdint.h>

enum { TRY_NONE, TRY_START, TRY_REVERT };

struct trystate {
    int tryboot;          // this boot is a firmware tryboot of os/next
    int need_confirm;     // a PC asked for it: wait for its confirm
    int confirmed;        // the PC confirmed
    int started;          // the promotion has started (or finished)
    int cancelled;        // os/current or os/next is being replaced: never promote this boot
};

// POST /v1/os/confirm. 0 = nothing to confirm (not a tryboot, or cancelled),
// 1 = confirmed now, 2 = already confirmed / promotion already under way.
static inline int try_confirm(struct trystate *s)
{
    if (!s->tryboot || s->cancelled) return 0;
    int again = s->confirmed || s->started;
    s->confirmed = 1;
    return again ? 2 : 1;
}

static inline int try_may_promote(const struct trystate *s)
{
    return !s->need_confirm || s->confirmed;
}

// Once per frame. healthy: the shell has run for HEALTHY_MS.
// TRY_START: begin the promotion now; TRY_REVERT: reboot into os/current.
static inline int try_frame(struct trystate *s, int healthy, uint64_t uptime_ms, uint64_t confirm_ms)
{
    if (!s->tryboot || s->started || s->cancelled) return TRY_NONE;
    if (!try_may_promote(s)) return uptime_ms >= confirm_ms ? TRY_REVERT : TRY_NONE;
    if (!healthy) return TRY_NONE;
    s->started = 1;
    return TRY_START;
}

// About to reboot. 0 = nothing to do; 1 = finish the promotion under way
// first; 2 = start it and finish it first (the PC confirmed, health not yet
// proven: better than losing the deploy).
static inline int try_on_reboot(struct trystate *s)
{
    if (!s->tryboot || s->cancelled) return 0;
    if (s->started) return 1;
    if (s->confirmed) { s->started = 1; return 2; }
    return 0;
}

#endif

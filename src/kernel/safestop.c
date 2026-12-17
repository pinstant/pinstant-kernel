// safestop.c - the rules of the save-first stop (safestop.h). Pure: no kernel
// calls, so every case is a host test. GPL-2.0-or-later.
#include "safestop.h"

// Unattended, and the game cannot be saved: nothing stops, nothing is lost.
static int defer(struct safestop *s, int fail)
{
    s->state = SS_IDLE; s->fail = SS_FAIL_NONE;
    s->deferred = s->how; s->deferred_fail = fail; s->deferred_flags = s->flags;
    return SS_DO_DEFER;
}

int safestop_deferred_timeout(struct safestop *s, unsigned long waiting_ms)
{
    if (s->state != SS_IDLE || !s->deferred || !(s->deferred_flags & SAFESTOP_F_TIMEOUT) ||
        waiting_ms < SAFESTOP_DEFER_MAX_MS) return 0;
    int how = s->deferred;
    s->deferred = 0; s->deferred_fail = SS_FAIL_NONE; s->deferred_flags = 0;
    return how;
}

int safestop_deferred_due(const struct safestop *s, int game)
{
    return s->state == SS_IDLE && game == SS_GAME_NONE ? s->deferred : 0;
}

int safestop_request(struct safestop *s, int how, int flags, int game, int can_snapshot)
{
    if (s->state != SS_IDLE) return flags & SAFESTOP_F_FORCE ? SS_DO_FORCE : SS_DO_NOTHING;
    s->how = how; s->flags = flags; s->game = game; s->fail = SS_FAIL_NONE; s->unsaved = 0;
    if (flags & SAFESTOP_F_UNATTENDED) { s->deferred = 0; s->deferred_fail = SS_FAIL_NONE; }   // the retry, or a newer one
    if (game == SS_GAME_NONE) { s->state = SS_FINISHING; return SS_DO_FINISH; }
    if (can_snapshot) {
        s->state = SS_SAVING;
        return game == SS_GAME_FRONT ? SS_DO_SUSPEND_FRONT : SS_DO_PERSIST_HELD;
    }
    // It can't be snapshotted (opted out, or it runs native threads). Closing
    // it loses its place, so the player chooses, unless they were just told.
    if (flags & SAFESTOP_F_UNATTENDED) return defer(s, SS_FAIL_NOSNAPSHOT);   // nobody to ask: the game stays
    if (flags & SAFESTOP_F_TOLD) { s->state = SS_CLOSING; s->unsaved = 1; return SS_DO_CLOSE_GAME; }
    s->state = SS_ASKING; s->fail = SS_FAIL_NOSNAPSHOT;
    return SS_DO_ASK;
}

int safestop_saved(struct safestop *s, int fail)
{
    if (s->state != SS_SAVING) return SS_DO_NOTHING;
    if (fail == SS_FAIL_NONE) { s->state = SS_FINISHING; return SS_DO_FINISH; }
    if (s->flags & SAFESTOP_F_UNATTENDED) return defer(s, fail);
    s->state = SS_ASKING; s->fail = fail;            // never silently lost: the player decides
    return SS_DO_ASK;
}

int safestop_closed(struct safestop *s)
{
    // Also a game that ends while it was being saved (it quit or crashed at
    // SUSPENDING): there is nothing left to save, and no resume point.
    if (s->state != SS_CLOSING && s->state != SS_SAVING) return SS_DO_NOTHING;
    if (s->state == SS_SAVING) s->unsaved = 1;
    s->state = SS_FINISHING;
    return SS_DO_FINISH;
}

int safestop_answer(struct safestop *s, int answer)
{
    if (s->state != SS_ASKING) return SS_DO_NOTHING;
    if (answer != SS_ANSWER_STOP_ANYWAY) { s->state = SS_IDLE; s->fail = SS_FAIL_NONE; return SS_DO_CANCELLED; }
    s->unsaved = 1;
    if (s->fail == SS_FAIL_NOSNAPSHOT) { s->state = SS_CLOSING; return SS_DO_CLOSE_GAME; }   // its own saves still get their window
    s->state = SS_FINISHING;                         // the game flushed its own saves at SUSPENDING already
    return SS_DO_FINISH;
}

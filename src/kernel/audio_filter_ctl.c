// audio_filter_ctl.c - policy around the mixer's owner filter (audio.h,
// docs/audio-filter.md): who is exempt, what the stored settings say, and
// the mini-dash hook. The mixer itself knows no programs, settings or media
// sessions, so its host tests link without this file. GPL-2.0-or-later.
#include "audio.h"
#include "bgsched.h"
#include "loader.h"
#include "loader_int.h"
#include "media.h"
#include "os_settings.h"

extern struct prog progs[SLOT_COUNT];                 // loader.c

// Media programs are not muffled (live-dash decision 12): a program with a
// media session, and a background music instance (never touched either way).
int audio_filter_policy_exempt(const void *owner)
{
    return media_owner_session(owner) || bgsched_is_bg((const struct prog *)owner);
}

// -N dB as a Q12 gain, N = 0..24.
static const uint16_t db_q12[25] = {
    4096, 3649, 3251, 2896, 2580, 2298, 2053, 1830, 1630, 1453, 1295, 1154, 1029,
    917, 817, 728, 649, 578, 515, 459, 410, 365, 325, 290, 258,
};

// The stored tuning (mini-dash > Settings) into the mixer, when it changed.
// A value tried through the debug control stays until the settings change.
void audio_filter_settings_apply(void)
{
    static uint32_t seen = ~0u;
    uint32_t gen = os_settings_generation();
    if (__atomic_exchange_n(&seen, gen, __ATOMIC_ACQ_REL) == gen) return;
    struct os_settings s;
    os_settings_get(&s);
    int db = s.muffle_db < 0 ? 0 : s.muffle_db > 24 ? 24 : s.muffle_db;
    ax_filter_set_ramp((uint32_t)s.muffle_ramp_ms);
    ax_filter_tune((uint32_t)s.muffle_hz, db_q12[db]);
}

// ---- the mini-dash ---------------------------------------------------------
// abi.c calls these where it used to call audio_mute(1) / audio_mute(0).
// With the setting on, a game under the mini-dash is muffled instead of
// everything being muted: what it left playing (loops, music the kernel
// decodes) goes "outside the club" and comes back when the panel closes.
// The shell, exempt programs and the setting being off keep the old mute.
static struct prog *overlay_filtered, *overlay_muted;

void audio_overlay_pause(struct prog *p, int live)
{
    if (!p || overlay_muted == p) return;                             // (a live owner comes here every pump)
    // (the mode is asked again: a program that exited under the panel took
    // its filter with it, and the next one in its slot is another program)
    if (overlay_filtered == p && ax_owner_filter_mode(p) == AX_FILTER_MUFFLED) return;
    overlay_filtered = 0;
    if (os_settings_muffle_minidash() && p->app_type != PIN_APP_SHELL && !audio_filter_policy_exempt(p)) {
        // live: it keeps running under the panel, so its streams keep coming
        int r = live ? ax_owner_filter(p, AX_FILTER_MUFFLED, 0) : ax_owner_filter_paused(p, 0);
        if (!r && ax_owner_filter_mode(p) == AX_FILTER_MUFFLED) { overlay_filtered = p; return; }
    }
    overlay_muted = p;
    audio_mute(1);                                                    // 5 ms ramp, queue kept
}

void audio_overlay_resume(struct prog *p)
{
    (void)p;
    if (overlay_filtered) ax_owner_filter(overlay_filtered, AX_FILTER_OPEN, 0);
    overlay_filtered = overlay_muted = 0;
    audio_mute(0);
}

// The debug control's target (remote.c): the game if one is loaded, else
// whatever is in front (the dashboard: handy for tuning by ear with no game).
const void *audio_filter_debug_owner(int slot)
{
    if (slot < 0) slot = progs[SLOT_GAME].state != PROG_FREE ? SLOT_GAME : loader_front(0);
    if (slot < 0 || slot >= SLOT_COUNT || progs[slot].state == PROG_FREE) return 0;
    return &progs[slot];
}

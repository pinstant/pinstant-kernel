#include "clockgov.h"
#include "chore.h"
// abi.c - kernel side of the Pinstant ABI (pin_abi.h, major 1): the function
// table a program gets from pin_boot.get_abi(), per-program resources (GPU
// BOs, files, display planes, events) and their teardown.
// PLATFORM_PLAN.md 6a-6c. GPL-2.0-or-later.
//
// v1 limits (honest): one display plane is shown (the first enabled plane,
// scaled to the full screen; dst rect/alpha/filter ignored); GPU submit is
// asynchronous GPU fences cover graphics and compute; TFU is still NOSYS.
// Programs run at EL2: the sandbox (paths, roots, permissions) is checked
// here but not enforced by hardware.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "loader.h"
#include "safestop.h"
#include "loader_int.h"
#include "appthreads.h"
#include "fgrelay.h"
#include "gpu_submit_check.h"
#include "spin.h"
#include "smp.h"
#include "evq.h"
#include "rng.h"
#include "storage.h"
#include "storage_int.h"
#include "kernel.h"
#include "syspolicy.h"
#include "store_backup.h"
#include "dbg.h"
#include "fb.h"
#include "hvs.h"
#include "usbhid.h"
#include "kbd.h"
#include "touchpad.h"
#include "inputdev.h"
#include "legacy_input.h"
#include "input_player_abi.h"
#include "pin_debug_nav.h"
#include "pin_native_ui.h"
#include "native_ui_render.h"
#include "native_ui_text.h"
#include "context_tab.h"
#include "social.h"                    // SOC1 friends / playing line / invites (docs/social.md)
#include "inputhint.h"                 // HNT1 control hints (docs/control-hints.md)
#include "engset.h"                    // engine settings (PES1, docs/engine-settings.md)
#include "pin_engine_settings.h"
#include "pin_dynres_abi.h"                // dynamic resolution report (PDR1)
#include "perf_overlay.h"
#if USE_AUDIO
#include "audio.h"             // agent F: kernel mixer -> HDMI audio
#endif
#if USE_PADS
#include "gamepad.h"           // agent F: USB gamepads
#endif
#include "v3d.h"
#include "mb.h"
#include "games.h"
#include "applife.h"
#include "scrsave.h"
#include "sdmigrate.h"
#include "guest.h"            // agent F: screensavers (idle timer, wake on input)
#include "bgsched.h"
#include "watch.h"            // agent A: the app watcher
#include "toast.h"            // rc8 toast / route_take (agent F)
#include "xfer.h"             // the transfer card (PXF1, pin_transfer.h)
#include "wreq.h"             // worker requests (WRQ1, pin_req.h)
#include "volkeys.h"          // volume keys: master / the playing app's volume
#include "launch_cover.h"
#include "os_settings.h"
#include "vinput.h"           // virtual input (agent F)
#include "pointer.h"          // the OS pointer (agent F)          // agent F: background ticks
#include "aacdec.h"           // rc10 AAC decoder, faad2 (agent E)
#include "../lib/json.h"
#include "appplane.h"         // the app's plane set (agent A)
#include "sysdrive.h"           // agent E: shells from the USB system drive ("1:/...")
#include "sysboot.h"
#include "boot_motion.h"
#include "appmgr.h"            // agent E: rc7 storage management (Settings > Storage)
#include "suspend.h"
#include "snapdel.h"                         // background removal of a quit game's snapshot
#include "artcache.h"                        // a quit game's picture as card art, written in the background
#include "liveview.h"
#include "pin_live_surface.h"
#include "mdg.h"
#include "liverun.h"                     // agent D: a game running under the dashboard
#include "hvsview.h"
#include "sysui.h"                     // the mini-dash (system overlay); agent G
#include "oskeys.h"                    // the OS keys: one list, never a program's
#include "pin_input_abi.h"             // INP1: text events, pad deadzone (7.2)
#include "homekey.h"                   // Home / Guide: short press vs hold; agent G
#include "bt_chip.h"                   // Bluetooth bring-up; agent G
#include "wifi.h"
#define ON_SYS(p) ((p)->game_dir[0] == '1' && (p)->game_dir[1] == ':')
#define SYSD_ROOT SYS_DRV
#include "../net/net_abi.h"            // the net group (agent B)
#if USE_REMOTE
#include "../net/remote.h"             // agent E: rc5 remote_* over B's accessors
#include "../ui/pin_shell.h"           // struct pin_remote_info / pin_remote_pc (remote_shell_*)
#include "media.h"                   // the OS media session, entries 141..145 (agent H)
#include "audio_viz.h"               // the music visualiser tap, entry 151 (MUSIC-VIZ-PLAN.md 2.2)
#include "padmedia.h"                // its pad shortcut (agent H)
#include "vdec/vdec_abi.h"             // HEVC decoder entries 116..119 (agent H, USE_VDEC)
#include "vdec/hvs_yuv.h"
static void abi_social_shell_frame(struct prog *shell);   // social: an accepted invite (below, SOC1)
static int social_str(const struct prog *p, const char *s, char *out, size_t cap);
#include "guide_ov.h"                 // GDO1: the guide overlay
#include "osk_ov.h"                   // OSK1: the on-screen keyboard
#include "sysui_int.h"               // su_title: the game under the mini-dash
#include "duo.h"                      // Pinstant Duo: two copies of a game (duo.c)
#include "fg.h"
#endif

#if USE_AUDIO
static void abi_audio_events(struct prog *p);   // agent H (rc11, below)
#endif
#define HID_HOME 0x4A           // reserved by the OS (system overlay)
// Media keys in the keyboard page as boot keyboards send them (Linux's
// hid-input map: 0xE8 play/pause, 0xE9 stop, 0xEA previous, 0xEB next):
// the OS media session's commands, never delivered (docs/media-session.md).
// volkeys.c sends them (volkeys_kbd_report, with the consumer page's).
#define HID_MEDIA_FIRST 0xE8
#define HID_MEDIA_LAST  0xEB

static uint64_t vblanks;
uint64_t abi_vblanks(void) { return vblanks; }
// Program time: the counter plus the program's offset, which keeps time_us()
// continuous for a program restored from a suspend snapshot (suspend.c).
uint64_t abi_prog_time_us(struct prog *p)
{
    uint64_t t = read_cntpct() * 1000000ULL / read_cntfrq();
    return p ? (uint64_t)((int64_t)t + p->t_off_us) : t;
}

// The calling program. On the foreground core it is cur; on the worker
// cores (2, 3) it is the owner of the context running there: a worker or a
// background program's loop (bgsched.c, appthreads_platform.c). Entries a
// worker-core context may call (the background table) are owner-safe: they
// take their subsystem's lock and act for P(), never for cur.
static inline struct prog *P(void)
{
    struct prog *o = appthreads_context_owner();
    if (o) return o;
    o = duo_core_prog();                             // Duo copy 2 on core 3 (duo.c)
    return o ? o : cur;
}
// Runtime-only input caches must never enter struct prog: PSS serializes it.
// Loader-owned programs have a stable slot in [0,SLOT_COUNT).
static struct legacy_input legacy_routes[SLOT_COUNT];
static struct legacy_input *route(struct prog *p) { return &legacy_routes[p->slot]; }
// A Duo copy sees one player, OS player (copy + 1) as its player 0; anything else all eight.
static void route_sample(struct prog *p);
// Only the program whose buffers actually replace the main plane may release it.
// A guest owns a separate HVS window; resident/background teardown must not
// reveal the kernel's boot framebuffer under the running dashboard/game.
static struct prog *display_owner;
static void release_main_display(struct prog *p)
{
    if (display_owner != p) return;
    hvs_release_app();
    display_owner = 0;
}
// agent D: a shell that stays loaded, parked for a game already running under
// it (shown in its view): its planes stay on screen until the game's first
// frame, as its memory stays. No copy of the screen, which took 426 ms on the
// Pi 400 at 1080p and was the gap after the opening morph. Until that frame,
// parked_shown names it; if it is unloaded first, the copy is made then.
static struct prog *parked_shown;
static void parked_shown_gone(void) { parked_shown = 0; }
int abi_display_owned(const struct prog *p) { return p && display_owner == p; }   // agent D: its planes are the main planes now
static void event_push_dev(struct prog *p, int type, int code, int value, int device);
#if USE_PADS
// pad events after padmedia.c's filter (agent H)
// INP1: an axis past the deadzone, rescaled so the full range remains
// (sticks -32768..32767 around 0, triggers 0..32767).
static int pad_deadzone(const struct prog *p, unsigned axis, int v)
{
    int dz = axis >= 4 ? p->dz_trig : p->dz_stick, a = v < 0 ? -v : v, top = v < 0 ? 32768 : 32767;
    if (a <= dz) return 0;
    if (dz >= top) return 0;
    int r = (int)((int64_t)(a - dz) * top / (top - dz));
    return v < 0 ? -r : r;
}
static void pad_emit(void *ctx, const struct pm_event *e)
{
    struct prog *p = ctx;
    int t = e->type == PADEV_BUTTON ? PIN_EV_PAD_BUTTON : e->type == PADEV_AXIS ? PIN_EV_PAD_AXIS :
            e->type == PADEV_ADDED ? PIN_EV_DEVICE_ADDED : PIN_EV_DEVICE_REMOVED;
    if (loader_overlay_active() && (t == PIN_EV_PAD_BUTTON || t == PIN_EV_PAD_AXIS)) return;
    if (p->app_type != PIN_APP_SHELL) legacy_input_pad_emitted(route(p), e);
    int v = e->value;
    if (t == PIN_EV_PAD_AXIS && (p->input_flags & PIN_INPUT_F_PAD_DEADZONE) && e->code < 6) {
        v = pad_deadzone(p, e->code, v);
        if (e->slot < 4) {                           // a stick moving inside the deadzone says nothing new
            if (p->dz_last[e->slot][e->code] == v) return;
            p->dz_last[e->slot][e->code] = (int16_t)v;
        }
    }
    event_push_dev(p, t, e->code, v, e->slot + 1);
}
static void pad_media_command(void *ctx, uint32_t cmd, int step)
{
    (void)ctx;
    if (cmd == PIN_MEDIA_CMD_VOLUME) {
        volkeys_media_step(step * PADMEDIA_VOL_STEP);   // and the volume card, as the keyboard's keys show
        return;
    }
    media_send(0, 1, PIN_MEDIA_SRC_KEY, cmd, 0, 0, 0);
}
#endif

// ---- the OS media session (media.c, docs/media-session.md; agent H) ----
static int media_trusted(const struct prog *p) { return p->app_type == PIN_APP_SHELL; }
static int prog_range_ok(const struct prog *p, const void *m, uint64_t n)
{
    uint64_t a = (uint64_t)(uintptr_t)m;
    return p && m && a >= p->base && n <= p->size && a - p->base <= p->size - n;
}
static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }
// agent D: how long a hand-over from the shell takes until the game's first
// frame is on its way (the gap after the opening morph). 0 = none pending.
static uint64_t handover_t0_us;
extern uint64_t liverun_front_us;                 // liverun_to_front
// Storage jobs (appmgr.c: uninstall, move) on the transfer card, as a task
// with its own text ("Uninstalling Doom"); its end shows briefly.
static void appmgr_xfer(void)
{
    static uint32_t id;
    static int running;
    struct pin_job_status j;
    memset(&j, 0, sizeof j);
    j.size = sizeof j;
    if (appmgr_job(&j) < 0) return;
    if (j.state == PIN_JOB_RUNNING) {
        if (!running) { id = xfer_new_id(); running = 1; }
        xfer_report("", id, PIN_XFER_TASK, PIN_XFER_RUNNING, PIN_XFER_F_STEPS, j.progress < 0 ? 0 : (uint64_t)j.progress,
                    j.progress < 0 ? 0 : 1000, j.text, 0);
    } else if (running) {
        running = 0;
        xfer_report("", id, PIN_XFER_TASK, j.state == PIN_JOB_FAILED ? PIN_XFER_FAILED : PIN_XFER_DONE, PIN_XFER_F_STEPS,
                    1000, 1000, 0, j.error);
    }
}

// Media arguments may be locals in a resident tick's kernel-allocated stack.
// Other ABI callers keep the original program-region-only validation.
static int media_range_ok(const struct prog *p, const void *m, uint64_t n)
{
    return prog_range_ok(p, m, n) || bgsched_stack_range_ok(p, m, n);
}
static int a_media_session_update(const struct pin_media_info *in)
{
    struct prog *p = P();
    if (!media_range_ok(p, in, sizeof *in)) return PIN_E_INVAL;
    if (in->art && in->art_w <= PIN_MEDIA_ART_MAX && in->art_h <= PIN_MEDIA_ART_MAX &&
        !media_range_ok(p, in->art, (uint64_t)in->art_w * in->art_h * 4)) return PIN_E_INVAL;
    int rc = media_update(p, p->id, in, us_now());
#if USE_AUDIO
    // Never nest the session and mixer locks. All voices from this owner
    // follow the shared bus, including ones opened after publication.
    if (!rc) ax_media_owner(p, in->state != PIN_MEDIA_STOPPED);
#endif
    return rc;
}
static int a_media_session_end(void)
{
    struct prog *p = P();
    int rc = media_end(p);
#if USE_AUDIO
    if (!rc) ax_media_owner(p, 0);
#endif
    return rc;
}
static int a_media_session_get(uint32_t which, struct pin_media_status *out)
{
    if (!media_range_ok(P(), out, sizeof *out) || which > PIN_MEDIA_OWN_APP) return PIN_E_INVAL;
    if (out->art_out && !media_range_ok(P(), out->art_out, (uint64_t)out->art_cap * 4)) return PIN_E_INVAL;
    return media_get(which == PIN_MEDIA_OWN_APP ? P()->id : 0, out, us_now());
}
static int a_media_command(uint32_t cmd, int64_t arg, const void *data, uint32_t len)
{
    struct prog *p = P();
    if (len && !media_range_ok(p, data, len)) return PIN_E_INVAL;
    return media_send(p->id, media_trusted(p), media_trusted(p) ? PIN_MEDIA_SRC_OS : PIN_MEDIA_SRC_APP, cmd, arg, data, len);
}
static int a_media_command_take(struct pin_media_cmd *out, void *data, uint32_t cap)
{
    struct prog *p = P();
    if (!media_range_ok(p, out, sizeof *out) || (data && cap && !media_range_ok(p, data, cap))) return PIN_E_INVAL;
    return media_take(p->id, out, data, cap);
}
// At p's pause points: a command waiting for p's app, or the active session
// changed (shells and the player's own app hear about it).
static void abi_media_events(struct prog *p)
{
    static const struct prog *seen_p;
    static uint32_t seen_serial;
    static int seen_waiting;
    if (seen_p != p) { seen_p = p; seen_serial = 0; seen_waiting = 0; }
    int w = media_waiting(p->id);
    if (w > seen_waiting) abi_event_push(p, PIN_EV_MEDIA_COMMAND, 0, w);
    seen_waiting = w;
    uint32_t s = media_serial();
    if (s != seen_serial) {
        const char *app = media_active_app();
        if (media_trusted(p) || (app && !strcmp(app, p->id)) || (!app && seen_serial)) abi_event_push(p, PIN_EV_MEDIA_CHANGED, 0, (int)s);
        seen_serial = s;
    }
}

void console_drain(void);           // kernel.c: serial log ring (PIN_SERIAL_LOG), never waits
static void feed(void)
{
    watch_beat();
    chore_fg_beat();
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
    console_drain();
}

// ------------------------------------------------------------- events ---
// A full queue never loses key or button transitions (evq.c): axis and
// repeat events merge or go first, then press/release pairs coalesce.
// Overflows are counted and logged (at most once a second).
static struct evq_stats evq_st, evq_st_logged;
static uint64_t evq_log_t;

static void evq_log(void)
{
    if (!memcmp(&evq_st, &evq_st_logged, sizeof evq_st)) return;
    uint64_t now = read_cntpct();
    if (evq_log_t && now - evq_log_t < read_cntfrq()) return;
    evq_log_t = now;
    evq_st_logged = evq_st;
    char b[128];
    snprintf(b, sizeof b, "abi: event queue full: merged %u, pruned %u, coalesced %u, dropped %u, lost %u (since boot)",
             (unsigned)evq_st.merged, (unsigned)evq_st.pruned, (unsigned)evq_st.coalesced,
             (unsigned)evq_st.dropped, (unsigned)evq_st.lost);
    dbg_log(b);
}

// value2 (mouse moves): vinput.c (agent F hook, docs/virtual-input.md)
void abi_event_push_ex(struct prog *p, int type, int code, int value, int value2, int device)
{
    struct pin_event e;
    memset(&e, 0, sizeof e);
    e.type = (uint16_t)type;
    e.device = (uint16_t)device;
    e.code = (uint16_t)code;
    e.value = value;
    e.value2 = value2;
    unsigned mods = p->app_type == PIN_APP_SHELL ? p->hid_prev[0] : p->keys[28];
    e.mods = (uint16_t)(((mods & 0x11) ? PIN_MOD_CTRL : 0) | ((mods & 0x22) ? PIN_MOD_SHIFT : 0) |
                        ((mods & 0x44) ? PIN_MOD_ALT : 0) | ((mods & 0x88) ? PIN_MOD_GUI : 0));
    e.time_us = abi_prog_time_us(p);
    // The OS keys never reach a program, whichever path made the event (oskeys.h).
    if ((type == PIN_EV_KEY_DOWN || type == PIN_EV_KEY_UP) && oskey_kbd((unsigned)code)) return;
    if (type == PIN_EV_PAD_BUTTON && code == OSKEY_PAD_GUIDE_BIT) return;
    if ((type == PIN_EV_KEY_DOWN && value == 0) || (type == PIN_EV_PAD_BUTTON && value == 1))
        p->last_input_ms = st_ms();                  // the player acted (sys_request_suspend)
    if (scrsave_event(p, type, code, value, value2)) return;
    if(appthreads_loading_input(p,(uint32_t)type,(uint32_t)code,value))return;
    if (evq_push(p->evq, PROG_EVQ, &p->evh, &p->evt, &e, &evq_st, &p->susp_evidx)) evq_log();   // loader.c's SUSPENDING index follows its event
    // INP1: the character this press types, under the keyboard's layout
    if (type == PIN_EV_KEY_DOWN && (p->input_flags & PIN_INPUT_F_TEXT) && !(mods & 0x9D)) {   // no Ctrl / left Alt / GUI (AltGr 0x40 types)
        int cp = keylayout_cp(inputdev_text_layout(), (unsigned)code, mods);
        if (cp >= 0x20 && cp != 0x7F) {
            e.type = PIN_EV_TEXT; e.value = cp; e.value2 = value;
            if (evq_push(p->evq, PROG_EVQ, &p->evh, &p->evt, &e, &evq_st, &p->susp_evidx)) evq_log();
        }
    }
}

static void event_push_dev(struct prog *p, int type, int code, int value, int device) { abi_event_push_ex(p, type, code, value, 0, device); }

void abi_event_push(struct prog *p, int type, int code, int value) { event_push_dev(p, type, code, value, 0); }

static void set_key(struct prog *p, unsigned u, int on)
{
    if (u >= 256) return;
    if (on) p->keys[u >> 3] |= (uint8_t)(1u << (u & 7));
    else p->keys[u >> 3] &= (uint8_t)~(1u << (u & 7));
}

#if USE_PADS
static struct prog *pad_route_owner;
static uint32_t pad_cur;                            // gamepad event cursor (reset per program)
#endif

static void routed_emit(void *ctx,int type,int device,int code,int value,int value2)
{
    abi_event_push_ex(ctx,type,code,value,value2,device);
}
static void routed_pad(void *ctx,const struct pm_event *e)
{
#if USE_PADS
    const struct padmedia_io io = { pad_emit, pad_media_command, ctx };
    uint32_t now = (uint32_t)(read_cntpct()*1000ULL/read_cntfrq());
    padmedia_input(&io,e,now,media_serial()!=0);
#else
    (void)ctx;(void)e;
#endif
}

// The keyboard as the console last saw it, and whose diff it was. Each
// program diffs reports against its own hid_prev, but only the program in
// front sees them: a key pressed in one program and released in another
// (Home held on a game: down in the game, up under the dashboard; Enter on
// the dashboard's Back to game: down there, up in the game) left a stale key
// in the first one's hid_prev. Back in front, the next press of that key
// was no edge: the first Home hold after going back to a live-run game did
// nothing (7.0.1 too), and a stale Enter could reach the dashboard as a
// release later. So Home and the media keys are edges of the console's
// keyboard, and a program coming back in front is brought up to date first.
// Home is the OS's only (the project owner, 2026-12-12): no program sees it down, up or
// held, in events or in the key state, on any path (inputdev.c strips it
// from the game route, gamepad.c never emits Guide, the pad state ABI masks
// it). The "editing Home key" setting only decides whether it acts as Home.
static unsigned char kbd_last[8];
static struct prog *kbd_last_owner;
static int hid_in(const unsigned char *r, unsigned char k) { for (int j = 2; j < 8; j++) if (r[j] == k) return 1; return 0; }
void abi_kbd_report_seen(const unsigned char *r)      // sysui.c: the mini-dash drained a report
{
    if (!r) return;
    memcpy(kbd_last, r, 8);
    kbd_last_owner = 0;
}
// Coming back in front: keys it saw down that are up now are released (it
// gets the KEY_UP it missed); keys held now that it never saw go down are
// not new presses (they belong to whatever had the keyboard).
static void kbd_rebase(struct prog *p)
{
    for (int m = 0; m < 8; m++) {
        int was = (p->hid_prev[0] >> m) & 1, is = (kbd_last[0] >> m) & 1;
        if (was && !is && p->app_type == PIN_APP_SHELL) { set_key(p, 0xE0 + m, 0); abi_event_push(p, PIN_EV_KEY_UP, 0xE0 + m, 0); }
    }
    for (int i = 2; i < 8; i++) {
        unsigned char k = p->hid_prev[i];
        if (k < 4 || hid_in(kbd_last, k) || oskey_kbd(k)) continue;
        if (p->app_type != PIN_APP_SHELL) continue;
        set_key(p, k, 0);
        abi_event_push(p, PIN_EV_KEY_UP, k, 0);
    }
    memcpy(p->hid_prev, kbd_last, 8);
}

// HID boot reports -> key events (modifiers as usages 0xE0..0xE7).
static void poll_input(struct prog *p)
{
    // Duo copy 2 (core 3): no keyboard reports, no pad cursor, no media
    // filter of its own; its player's state only. Copy 1's pump polls the devices.
    if (duo_secondary(p)) {
        if (loader_overlay_active()) legacy_input_neutral(route(p), p->keys, p, routed_emit);
        else route_sample(p);
        return;
    }
    // Background event drains must not consume the foreground input stream.
    if (bgsched_is_bg(p) || loader_front(0)!=p->slot) return;
    if (kbd_last_owner != p) { kbd_rebase(p); kbd_last_owner = p; }
    unsigned char r[8];
#if USE_PADS
    if (pad_route_owner != p) { padmedia_reset(); pad_route_owner=p; }
#endif
    for (int guard = 0; guard < 4 && usbhid_poll(r); guard++) {
        volkeys_kbd_report(r);                      // Volume Up / Down / Mute (0x80 / 0x81 / 0x7F): the OS's
        if (os_settings_home_key(OS_HOME_EDIT_HOME) && hid_in(kbd_last, HID_HOME) != hid_in(r, HID_HOME))
            homekey_key(HOMEKEY_KBD, hid_in(r, HID_HOME));   // homekey.c: short / hold (the console's edge, see kbd_last)
        for (int m = 0; m < 8; m++) {
            int was = (p->hid_prev[0] >> m) & 1, is = (r[0] >> m) & 1;
            if (was != is) {
                if (p->app_type != PIN_APP_SHELL) continue;
                set_key(p, 0xE0 + m, is);
                if (!loader_overlay_active()) abi_event_push(p, is ? PIN_EV_KEY_DOWN : PIN_EV_KEY_UP, 0xE0 + m, 0);
            }
        }
        for (int i = 2; i < 8; i++) {               // released
            if (!p->hid_prev[i]) continue;
            int still = 0;
            for (int j = 2; j < 8; j++) if (r[j] == p->hid_prev[i]) still = 1;
            if (still) continue;
            if (oskey_kbd(p->hid_prev[i])) continue;   // Home, volume, media: the OS's, always (oskeys.h)
            if (p->app_type != PIN_APP_SHELL) continue;
            set_key(p, p->hid_prev[i], 0);
            abi_event_push(p, PIN_EV_KEY_UP, p->hid_prev[i], 0);
        }
        for (int i = 2; i < 8; i++) {               // pressed
            if (r[i] < 4) continue;                 // 0 none, 1-3 error codes
            int was = 0;
            for (int j = 2; j < 8; j++) if (p->hid_prev[j] == r[i]) was = 1;
            if (was) continue;
            if (oskey_kbd(r[i])) continue;             // never delivered (oskeys.h; handled above / volkeys.c)
            if (loader_overlay_active() || p->app_type != PIN_APP_SHELL) continue; // ordinary keys route below
            set_key(p, r[i], 1);
            abi_event_push(p, PIN_EV_KEY_DOWN, r[i], 0);
        }
        memcpy(p->hid_prev, r, 8);
        memcpy(kbd_last, r, 8);
    }
#if USE_PADS
    // Pads (test/audio/abi_proposal.md): PIN_EV_PAD_BUTTON / _AXIS with
    // device = slot + 1, DEVICE_ADDED/REMOVED (code = kind). Guide = Home.
    {
        struct pad_event pe[16];
        int n;
        // Guide = Home: homekey_frame (pump) reads it.
        // agent H: through the media shortcut filter (Start + Select + RB / LB / A / LT / RT,
        // padmedia.c), only while a media session exists
        const struct padmedia_io io = { pad_emit, pad_media_command, p };
        uint32_t now_ms = (uint32_t)(read_cntpct() * 1000ULL / read_cntfrq());
        int active = media_serial() != 0;
        while ((n = gamepad_events(&pad_cur, pe, 16)) > 0)
            for (int i = 0; i < n; i++) {
                struct pm_event e = { pe[i].type, pe[i].slot, pe[i].code, pe[i].value };
                if (p->app_type == PIN_APP_SHELL) padmedia_input(&io, &e, now_ms, active);
            }
        if (p->app_type != PIN_APP_SHELL) {
            if (route(p)->media_active != active) {
                memset(route(p)->filtered_taps,0,sizeof route(p)->filtered_taps);
                route(p)->media_active=active;
            }
            if (loader_overlay_active()) { legacy_input_neutral(route(p),p->keys,p,routed_emit); padmedia_reset(); }
            else {
                route_sample(p);
            }
        }
        padmedia_tick(&io, now_ms, active);
    }
#else
    if (p->app_type != PIN_APP_SHELL && !loader_overlay_active())
        route_sample(p);
#endif
}
static void route_sample(struct prog *p)
{
    route(p)->steal = guest_tab_steal(p);
    if (duo_is(p)) legacy_input_sample_ex(route(p), duo_player_base(p), 1, p->keys, p, routed_emit, routed_pad);
    else legacy_input_sample(route(p), p->keys, p, routed_emit, routed_pad);
    uint32_t took = route(p)->stolen;
    route(p)->stolen = 0;
    if (took) guest_tab_stolen(p, took);
}

// agent H: where the kernel's per-frame housekeeping spends time. The
// longest of each step per 20 s goes to the log when one took > 8 ms (a
// game's frame pays for it; before the audio timer refill it also starved
// the sound). "rest" = the card and storage-generation checks.
enum { PS_IN, PS_STOR, PS_NET, PS_SD, PS_APP, PS_BOOT, PS_WIFI, PS_REST, PS_N };
static uint32_t ps_max[PS_N];
static uint64_t ps_t, ps_log_t;
static void ps_mark(int k)
{
    uint64_t n = read_cntpct();
    uint32_t us = (uint32_t)((n - ps_t) * 1000000 / read_cntfrq());
    if (us > ps_max[k]) ps_max[k] = us;
    ps_t = n;
}
static void ps_report(void)
{
    uint64_t n = read_cntpct();
    if (n - ps_log_t < 20 * read_cntfrq()) return;
    ps_log_t = n;
    uint32_t worst = 0;
    for (int k = 0; k < PS_N; k++) if (ps_max[k] > worst) worst = ps_max[k];
    if (worst > 8000)
        st_log("abi: pump max ms in %u st %u net %u sd %u app %u boot %u wifi %u rest %u",
               ps_max[PS_IN] / 1000, ps_max[PS_STOR] / 1000, ps_max[PS_NET] / 1000, ps_max[PS_SD] / 1000,
               ps_max[PS_APP] / 1000, ps_max[PS_BOOT] / 1000, ps_max[PS_WIFI] / 1000, ps_max[PS_REST] / 1000);
    for (int k = 0; k < PS_N; k++) ps_max[k] = 0;
}

// Kernel housekeeping at every pause point: watchdog, input, card
// presence, overlay pause, lifecycle requests.
void view_foreground(void) __attribute__((weak));

// Games, a shell scheduling a minimized game, and opt-in context tabs
// get control back after one panel step. Other programs wait for closure.
static struct prog *live_overlay_owner;
static void live_overlay_end(struct prog *p)
{
    if(live_overlay_owner!=p)return;
    live_overlay_owner=0;
    inputdev_clear_taps();
#if USE_AUDIO
    audio_overlay_resume(p);                        // audio_mute(0), or the owner filter opens (audio_filter_ctl.c)
#endif
}
static int overlay_live(struct prog *p)
{
    return loader_live_panel(p) || context_tab_live(p);
}
static int live_overlay_input_owned(struct prog *p)
{
    // A parked Media browser still pumps discovery and draws. Keep *all*
    // of its input paths (including event_poll) off the panel's HID stream.
    return loader_overlay_active() && (live_overlay_owner==p || overlay_live(p) ||
                                       guest_tab_browsing(p));
}

// Duo copy 2's pause point (core 3): its input, its sound events, its
// lifecycle. Everything console-wide (devices, storage, network, the
// mini-dash) is copy 1's pump. Both simulations keep presenting.
static void duo_pump(struct prog *p)
{
    poll_input(p);
#if USE_AUDIO
    abi_audio_events(p);
#endif
    prog_pause_point(p);
}

static void pump(struct prog *p)
{
    if (duo_secondary(p)) { duo_pump(p); return; }
    // agent D (liverun.c): a game running under the dashboard has no input,
    // no Home key and no chores of its own: its pause point only
    if (liverun_is(p)) { liverun_pump(p); return; }
    appthreads_dispatch(); // requests from workers execute only on owning main
    touchpad_foreground_frame();                   // no FS/USB/NET lock held here
    inputdev_settings_poll();                     // defer identity/assignment I/O to foreground
    os_settings_poll();                           // mini-dash > Settings: load once, save after a change
    engset_poll();                                // mini-dash > Engine settings: save after a change
#if USE_REMOTE
    remote_foreground_poll(0);                       // queued input before poll_input; never holds L_NET
#endif
    ps_t = read_cntpct();
    feed();
    if(live_overlay_owner==p && !loader_overlay_active())live_overlay_end(p);
    if(live_overlay_input_owned(p)) {
        // The OS, not the live app, owns all reports while the panel is open.
        legacy_input_neutral(route(p),p->keys,p,routed_emit);
#if USE_PADS
        padmedia_reset();
#endif
    } else if (!scrsave_covers(p)) {                // background slice reads no input
        poll_input(p);
        if (!boot_motion_owns_display()) homekey_frame(); // Home / Guide: short = mini-dash, hold = dashboard
    }
    if (!bgsched_is_bg(p)) volkeys_frame();          // volume keys (any keyboard): master, or the app playing
    ps_mark(PS_IN);
    storage_set_slice_us(p->app_type == PIN_APP_SHELL ? 8000 : 1500);   // agent E: install slice (a game's frame pays it)
    storage_poll();
#if USE_AUDIO
    audio_pump();
    abi_audio_events(p);                             // agent H: PIN_EV_AUDIO_NEED / _DRAINED
#endif
    abi_media_events(p);                             // agent H: PIN_EV_MEDIA_COMMAND / _CHANGED
    ps_mark(PS_STOR);
    {   // move packets; tell net-permitted programs when link/address changes
        int nf = netabi_pump();
        if (nf >= 0 && (p->perms & (PIN_PERM_NET | PIN_PERM_MULTIPLAYER))) abi_event_push(p, PIN_EV_NET_CHANGED, 0, nf);
    }
    ps_mark(PS_NET);
    sysdrive_kernel_frame();                         // agent E: USB system drive
    ps_mark(PS_SD);
    {   // agent E: storage-management jobs and size counting, a little per frame
        int jr = 0;
        if (appmgr_frame(&jr) && (p->perms & PIN_PERM_APPS_MANAGE)) abi_event_push(p, PIN_EV_JOB_DONE, 0, jr);
        appmgr_xfer();                               // the transfer card: "Uninstalling Doom" and how far
    }
    ps_mark(PS_APP);
    sysboot_frame();                                 // tryboot health -> promote
    snapdel_frame();                                 // a quit game's snapshot, removed bit by bit (no chore loop only)
    artcache_frame();                                // a quit game's picture as card art (no chore loop only)
    rng_frame();                                     // agent C: RNG pool (never waits)
    ps_mark(PS_BOOT);
    if (p->app_type == PIN_APP_SHELL) wifi_kernel_frame();   // Wi-Fi bring-up/service: shells only, games pay nothing
    if (p->app_type == PIN_APP_SHELL) bt_kernel_frame();     // Bluetooth bring-up (bt_chip.c; off unless USE_BT)
    ps_mark(PS_WIFI);
    if (!p->card_gone && !ON_SYS(p) && !storage_mounted()) {   // system-drive shells: card is optional
        p->card_gone = 1;
        abi_event_push(p, PIN_EV_CARD_REMOVED, 0, 0);
        st_log("abi: card removed under %s", p->id);
    }
    if (p->perms & PIN_PERM_STORAGE_ALL) {
        uint32_t g = storage_generation();
        if (g != p->card_gen) { p->card_gen = g; abi_event_push(p, PIN_EV_CARD_CHANGED, 0, (int)storage_state()); }
        if (p->job_running && storage_progress() < 0) {
            p->job_running = 0;
            storage_info_t si;
            storage_info(&si);
            abi_event_push(p, PIN_EV_JOB_DONE, 0, si.error[0] ? PIN_E_IO : 0);
        }
    }
    ps_mark(PS_REST);
    ps_report();
    toast_loading_frame(p);                       // long setup jobs also draw without application frames
    if (view_foreground && !bgsched_is_bg(p)) view_foreground();
    if (loader_overlay_active()) {
        if(live_overlay_owner!=p && !loader_live_panel(p))appthreads_pause(p);
        if(overlay_live(p)) {
            live_overlay_owner=p;
            legacy_input_neutral(route(p),p->keys,p,routed_emit);
        }
        // Live owners return after one panel step. Other apps wait here.
#if USE_AUDIO
        audio_overlay_pause(p, live_overlay_owner==p);   // audio_mute(1), or a game is muffled (audio_filter_ctl.c)
#endif
        while (loader_overlay_active() && !p->kill_req && !p->suspend_req) {
#if USE_REMOTE
            remote_foreground_poll(0);
#endif
            feed();
            if (safestop_due(p)) {                  // a restart / shut down waits for this program's pause point,
                st_log("loader: a stop is due: the mini-dash closes so it can start");   // which a paused game never reaches
                sysui_overlay_close();
                break;
            }
            sysui_overlay_frame();
            // Keep the visible browser updating while the panel consumes
            // input. The normal guest checkpoint below still yields to a game.
            if (guest_tab_browsing(p)) break;
            guest_panel_yield(p);
            if (view_foreground) view_foreground();
            bgsched_overlay_frame();                // agent H: music players keep their ticks (docs/media-session.md)
            sysboot_frame();                        // trial health/promotion/revert must progress with a panel open
            storage_poll();
            int nf = netabi_pump();                 // keep the link (and Wi-Fi's netif) serviced
            if (nf >= 0 && (p->perms & (PIN_PERM_NET | PIN_PERM_MULTIPLAYER))) abi_event_push(p, PIN_EV_NET_CHANGED, 0, nf);
            wifi_kernel_frame();
#if USE_AUDIO
            audio_pump();
#endif
#if USE_PADS
            {   // pad presses while open belong to the overlay: drop them
                struct pad_event pe[16];
                while (gamepad_events(&pad_cur, pe, 16) > 0) { }
            }
#endif
            // Keep checking lifecycle requests even when only the panel has focus.
            if(loader_overlay_active() && overlay_live(p)) {
                if(p->kill_req || p->suspend_req || p->susp_phase || p->quit_deadline){
                    sysui_overlay_close(); // lifecycle request takes priority
                    break;
                }
                prog_pause_point(p);
                return;
            }
            // A 1 ms breather between passes, counted idle: polling flat out
            // here read the paused game's core 100 % busy (clock governor,
            // 12-13). A timed wait, not WFE: this core may have no event stream.
            { uint64_t t0 = read_cntpct(), end = t0 + read_cntfrq() / 1000; while (read_cntpct() < end) ; smp_idle_since(t0); }
        }
        if (live_overlay_owner==p && loader_overlay_active() && (p->kill_req || p->suspend_req))
            sysui_overlay_close();
        if(live_overlay_owner==p)live_overlay_end(p);
#if USE_AUDIO
        else audio_overlay_resume(p);
#endif
    }
    appthreads_resume(p);
    guest_panel_yield(p);
    scrsave_frame(p);                                // agent F: idle -> screensaver over the shell
    if (p->slot == SLOT_SHELL) abi_social_shell_frame(p);   // an accepted invite starts its game (may not return)
    prog_pause_point(p);
}

// -------------------------------------------------------------- sys ---
static void a_sys_log(int level, const char *msg, size_t len)
{
    struct prog *p = P();
#ifdef WATCH_SELFTEST
    watch_selftest_log(msg, len);                    // agent A: test kernels only (hang inside a kernel call)
#endif
    for (size_t i = 0; i < len; i++) {
        char c = msg[i];
        if (c == '\n' || p->loglen >= DBG_LINE_LEN - 2 - (int)strlen(p->id) / 4) {
            p->logbuf[p->loglen] = 0;
            if (p->loglen) st_log("%s%s", level >= PIN_LOG_ERROR ? "!" : "", p->logbuf);
            p->loglen = 0;
            if (c == '\n') continue;
        }
        if ((unsigned char)c >= 32 && (unsigned char)c < 127) p->logbuf[p->loglen++] = c;
    }
}

_Static_assert(sizeof(struct pin_sys_info) == PIN_SYS_INFO_PERF_SIZE, "pin_sys_info with the OS 7.2 perf fields");
static void __attribute__((noreturn)) a_sys_exit(int code) { prog_exit(P(), code); }

static int a_sys_info(struct pin_sys_info *o)
{
    if (!o) return PIN_E_INVAL;
    uint32_t want = o->size;
    struct pin_sys_info t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    t.abi_major = 1; t.abi_minor = PIN_ABI_MINOR;
    t.cpu_count = appthreads_available() ? 1 + appthreads_worker_cores(P()) : 1;   // its main core + the worker cores it may use
    t.cpu_hz = (uint64_t)mbox_get_clock(MBOX_CLK_ARM);
    t.ram_bytes = 4ULL << 30;
    snprintf(t.board, sizeof t.board, "Raspberry Pi 400");
    snprintf(t.kernel_version, sizeof t.kernel_version, "pinstant " __DATE__);
    memcpy(t._reserved, suspend_kernel_hash(), 32);   // rc9 proposal: "kernel_build", snapshots restore on the same
#ifdef BOOT_WATCHDOG
    t.flags |= PIN_SYS_DEV;
#endif
    if (netabi_flags() & PIN_NET_CONFIGURED) t.flags |= PIN_SYS_ONLINE;
    {   // OS 7.2: clocks, temperature, the governor (clockgov.c; docs/performance.md)
        struct clockgov_status g;
        clockgov_status(&g);
        t.arm_mhz = g.arm_mhz; t.v3d_mhz = g.v3d_mhz; t.temp_mc = g.temp_mc; t.throttled = g.throttled;
        t.gov_mode = (uint32_t)g.mode; t.gov_state = (uint32_t)g.state;
        t.arm_target_mhz = (uint32_t)g.arm_target; t.v3d_target_mhz = (uint32_t)g.v3d_target;
        t.arm_min_mhz = (uint32_t)g.arm_lo; t.arm_max_mhz = (uint32_t)g.arm_hi;
        t.v3d_min_mhz = (uint32_t)g.v3d_lo; t.v3d_max_mhz = (uint32_t)g.v3d_hi;
        t.arm_ceiling_mhz = (uint32_t)g.arm_ceil; t.v3d_ceiling_mhz = (uint32_t)g.v3d_ceil; t.over_voltage = (uint32_t)g.ov;
        t.cpu_pct = g.cpu_pct; t.gpu_pct = g.gpu_pct; t.perf_flags = g.flags;
    }
    if (want > sizeof t || want == 0) want = sizeof t;
    memcpy(o, &t, want);
    o->size = want;
    return 0;
}

static void a_sys_yield(void) { pump(P()); }
void appthreads_main_poll(void) { pump(P()); }

// ------------------------------------------------------------- memory ---
static int a_mem_region(uint32_t which, struct pin_mem_region *o)
{
    if (which != PIN_MEM_HEAP || !o) return PIN_E_INVAL;
    o->base = P()->heap_base;
    o->size = P()->heap_size;
    o->flags = PIN_MEM_CACHED;
    o->_pad = 0;
    return 0;
}
static void a_cache_clean(const void *a, size_t n) { cache_clean_range(a, n); }
static void a_cache_inval(void *a, size_t n) { cache_invalidate_range(a, n); }
static void a_icache_sync(const void *a, size_t n) { cache_sync_code(a, n); }

// ---------------------------------------------------------------- GPU ---
static struct prog_bo *bo_get(struct prog *p, uint32_t h)
{
    if (!h || h > PROG_MAX_BOS || !p->bos || p->bos[h - 1].handle != h) return 0;
    return &p->bos[h - 1];
}

static int a_gpu_get_param(uint32_t param, uint64_t *v)
{
    if (!v) return PIN_E_INVAL;
    switch (param) {
    case PIN_V3D_PARAM_POOL_SIZE: *v = v3d_pool_size(); return 0;
    case PIN_V3D_PARAM_POOL_USED: *v = v3d_pool_used(); return 0;
    case PIN_V3D_PARAM_UP: *v = (uint64_t)v3d_up(); return 0;
    case PIN_V3D_PARAM_SUPPORTS_BIN_OVERLAP: *v = (uint64_t)v3d_up(); return 0;
    case PIN_V3D_PARAM_SUPPORTS_CHAINED_BCL: *v = (uint64_t)v3d_up(); return 0;
    case PIN_V3D_PARAM_SUPPORTS_CSD: *v = (uint64_t)v3d_up(); return 0;
    case PIN_V3D_PARAM_SUPPORTS_TFU:   // hardware formatting is not served yet
    case PIN_V3D_PARAM_SUPPORTS_PERFMON: case PIN_V3D_PARAM_SUPPORTS_MULTISYNC_EXT:
    case PIN_V3D_PARAM_SUPPORTS_CPU_QUEUE: case PIN_V3D_PARAM_MAX_PERF_COUNTERS:
        *v = 0; return 0;
    }
    if (param <= PIN_V3D_PARAM_SUPPORTS_CACHE_FLUSH)
        return v3d_get_param((int)param, v) == 0 ? 0 : PIN_E_NOSYS;
    return PIN_E_INVAL;
}

static int raw_gpu_bo_create(uint64_t size, uint32_t flags, struct pin_bo *o)
{
    struct prog *p = P();
    if (!o || !size || size > 0x40000000ULL) return PIN_E_INVAL;
    if (!v3d_up()) return PIN_E_NOSYS;
    for (uint32_t k = 0; k < PROG_MAX_BOS; k++) {
        uint32_t i = (p->next_bo + k) % PROG_MAX_BOS;
        if (p->bos[i].handle) continue;
        struct prog_bo *b = &p->bos[i];
        if (v3d_bo_create(&b->bo, (uint32_t)size)) return PIN_E_NOMEM;
        b->handle = i + 1;
        b->gpu_ticket = 0;
        b->scanned = 0;
        b->flags = flags & PIN_BO_SCANOUT;          // GPU pool is non-cacheable: CACHED not granted
        p->next_bo = i + 1;
        o->handle = b->handle;
        o->offset = b->bo.offset;
        o->size = b->bo.size;
        o->map = b->bo.map;
        o->flags = b->flags;
        o->_pad = 0;
        return 0;
    }
    return PIN_E_NOSPC;
}
static int a_gpu_bo_create(uint64_t size, uint32_t flags, struct pin_bo *o) {
    uint64_t irq=spin_lock_irqsave(L_GRES);
    int r=raw_gpu_bo_create(size,flags,o);
    spin_unlock_irqrestore(L_GRES,irq);
    // agent D: GPU memory ran out for a game while the dashboard waits loaded
    // behind it: the dashboard is unloaded (it starts afresh afterwards, the
    // old path) and the game gets one more try. Only on the foreground core:
    // a worker's allocation just fails as before.
    if(r==PIN_E_NOMEM&&smp_on_fg_core()&&P()->slot==SLOT_GAME&&loader_shell_evict()){
        st_log("abi: GPU memory short for %s: the parked dashboard was unloaded",P()->id);
        irq=spin_lock_irqsave(L_GRES);
        r=raw_gpu_bo_create(size,flags,o);
        spin_unlock_irqrestore(L_GRES,irq);
    }
    if(r==PIN_E_NOSPC)st_log("abi: GPU buffer handle limit %u reached",PROG_MAX_BOS);
    return r;
}


static int show_set(struct prog *p, int nowait);
static int raw_gpu_bo_free(uint32_t h)
{
    struct prog *p = P();
    struct prog_bo *b = bo_get(p, h);
    if (!b) return PIN_E_BADF;
    // A set replaced by a NOWAIT commit is on screen until that commit latches,
    // though it is no longer in p->planes: never free memory still scanned out.
    if (b->scanned) while (hvs_flip_queued()) ;
#if USE_VDEC
    vdec_abi_bo_freeing(p, h);                       // agent H: a decode using it finishes first
#endif
    int shown = 0;                                   // still on screen: off it (latched) before the memory goes
    for (uint32_t i = 0; i < p->n_planes; i++)
        if (p->planes[i].bo_handle == h) { p->planes[i].bo_handle = 0; shown = 1; }
    if (shown) liverun_forget_frame(p);
    if (shown && !scrsave_covers(p) && (display_owner == p || guest_owns_window(p))) {
        int left = 0;
        for (uint32_t i = 0; i < p->n_planes; i++) left |= p->planes[i].bo_handle != 0;
        if (left) show_set(p, 0);
        else if (!guest_present(p, 0, 0, width, height)) release_main_display(p);
    }
    v3d_bo_free(&b->bo);                             // drains hardware before reuse
    b->handle = 0;
    return 0;
}
static int a_gpu_bo_free(uint32_t h) {
    uint64_t irq=spin_lock_irqsave(L_GRES);
    int r=raw_gpu_bo_free(h);
    spin_unlock_irqrestore(L_GRES,irq);return r;
}


static int raw_gpu_bo_info(uint32_t h, struct pin_bo *o)
{
    struct prog_bo *b = bo_get(P(), h);
    if (!b || !o) return PIN_E_BADF;
    o->handle = h; o->offset = b->bo.offset; o->size = b->bo.size; o->map = b->bo.map; o->flags = b->flags; o->_pad = 0;
    return 0;
}
static int a_gpu_bo_info(uint32_t h, struct pin_bo *o) {
    uint64_t irq=spin_lock_irqsave(L_GRES);
    int r=raw_gpu_bo_info(h,o);
    spin_unlock_irqrestore(L_GRES,irq);return r;
}


static int gpu_owned_range(void *owner,uint32_t address,uint64_t length)
{
    struct prog *p=owner;
    if (!p->bos || !length) return 0;
    for (uint32_t i=0;i<PROG_MAX_BOS;i++) {
        const struct prog_bo *b=&p->bos[i];
        if (b->handle && address>=b->bo.offset &&
            (uint64_t)address-b->bo.offset<b->bo.size &&
            length<=b->bo.size-((uint64_t)address-b->bo.offset)) return 1;
    }
    return 0;
}
static int gpu_owned_handle(void *owner,uint32_t handle) { return bo_get(owner,handle)!=0; }
// BOs a chained binner list passed through, so the job's ticket can be recorded
// on each even if the caller left one out of its handle list. L_GRES guards it.
static struct prog_bo *gpu_chain_bos[GPU_BCL_MAX_JUMPS+2];
static uint32_t gpu_chain_count;
static const uint8_t *gpu_owned_span(void *owner,uint32_t address,uint32_t *left)
{
    struct prog *p=owner;
    if (!p->bos) return 0;
    for (uint32_t i=0;i<PROG_MAX_BOS;i++) {
        struct prog_bo *b=&p->bos[i];
        if (!b->handle || address<b->bo.offset || (uint64_t)address-b->bo.offset>=b->bo.size) continue;
        if (gpu_chain_count<GPU_BCL_MAX_JUMPS+2) gpu_chain_bos[gpu_chain_count++]=b;
        *left=(uint32_t)(b->bo.size-(address-b->bo.offset));
        return (const uint8_t *)b->bo.map+(address-b->bo.offset);
    }
    return 0;
}
// Local fences map to global FIFO tickets. Never reuse a live ring entry.
// L_GRES protects admission, fence progress and BO frees. A BO free drains the
// global queue, keeping all admitted command/data BOs alive until DMA ends.
static uint64_t gpu_tickets[SLOT_COUNT][V3D_JOB_QUEUE_CAPACITY];
// Remember the newest job naming each BO, as DRM's per-BO reservation does, so
// WAIT_BO need not drain unrelated work. FIFO completion of that ticket proves
// every earlier job, and its cache cleaning, finished too. BO frees still drain
// the whole queue. Caller holds L_GRES; handles were validated for this owner.
static void gpu_mark_bos(struct prog *p,const uint32_t *handles,uint32_t count,uint64_t ticket) {
    for(uint32_t i=0;i<count;i++) {
        struct prog_bo *b=bo_get(p,handles[i]);
        if(b)b->gpu_ticket=ticket;
    }
}
static int raw_gpu_wait_prog(struct prog *p,int64_t fence,uint64_t timeout_us) {
    if(fence<=p->fence_done)return 0;
    int r=v3d_wait_ticket(gpu_tickets[p->slot][(fence-1)%V3D_JOB_QUEUE_CAPACITY],timeout_us);
    if(!r)p->fence_done=fence; // FIFO completion also proves all earlier local fences.
    return r==1?PIN_E_TIMEDOUT:r?PIN_E_GPU_HUNG:0;
}
static int raw_gpu_drain_prog(struct prog *p,uint64_t timeout_us) {
    return raw_gpu_wait_prog(p,p->fence_submitted,timeout_us);
}
static int raw_gpu_make_room(struct prog *p,int nonblocking) {
    if(p->fence_submitted-p->fence_done<V3D_JOB_QUEUE_CAPACITY)return 0;
    int r=raw_gpu_wait_prog(p,p->fence_done+1,nonblocking?0:UINT64_MAX);
    return r==PIN_E_TIMEDOUT && nonblocking?PIN_E_AGAIN:r;
}
static int gpu_drain_prog(struct prog *p,uint64_t timeout_us) {
    uint64_t irq=spin_lock_irqsave(L_GRES);
    int r=raw_gpu_drain_prog(p,timeout_us);
    spin_unlock_irqrestore(L_GRES,irq);return r;
}
static int64_t raw_gpu_submit_cl(struct prog *p,const struct pin_v3d_submit_cl *s,int nonblocking)
{
    gpu_chain_count=0;
    int valid=gpu_submit_check(s,p,gpu_owned_range,gpu_owned_handle,p->base,p->size,PROG_MAX_BOS,gpu_owned_span);
    if (valid) return valid;
    if (p->fence_submitted==INT64_MAX) return PIN_E_NOSPC;
    struct v3d_submit_cl k;
    k.bcl_start = s->bcl_start; k.bcl_end = s->bcl_end;
    k.rcl_start = s->rcl_start; k.rcl_end = s->rcl_end;
    k.qma = s->qma; k.qms = s->qms; k.qts = s->qts;
    k.flags = s->flags;
    // Re-read the handle list once and bound it again, so a caller racing its
    // own descriptor cannot steer the per-BO marking or the statistics walk.
    uint64_t list=s->bo_handles;uint32_t listed=s->bo_handle_count;
    if(listed>PROG_MAX_BOS || (list&3) || list<p->base || list-p->base>=p->size ||
       (uint64_t)listed*4>p->size-(list-p->base))listed=0;
    int r=raw_gpu_make_room(p,nonblocking);
    if(r)return r;
    do {
        uint64_t *ticket=&gpu_tickets[p->slot][p->fence_submitted%V3D_JOB_QUEUE_CAPACITY];
        r=v3d_submit_cl_async_bos(&k,2000,ticket,(const uint32_t *)(uintptr_t)list,listed);
        if(r==-11) {if(nonblocking)return PIN_E_AGAIN;v3d_poll();}
    } while(r==-11);
    if(r)return PIN_E_GPU_HUNG;
    gpu_mark_bos(p,(const uint32_t *)(uintptr_t)list,listed,
                 gpu_tickets[p->slot][p->fence_submitted%V3D_JOB_QUEUE_CAPACITY]);
    for(uint32_t i=0;i<gpu_chain_count;i++)
        gpu_chain_bos[i]->gpu_ticket=gpu_tickets[p->slot][p->fence_submitted%V3D_JOB_QUEUE_CAPACITY];
    if(gpu_chain_count)v3d_note_chain(gpu_chain_count);
    ++p->fence_submitted;
    return p->fence_submitted;
}
static int64_t gpu_submit_for(struct prog *p,const struct pin_v3d_submit_cl *s,int nonblocking) {
    uint64_t irq=spin_lock_irqsave(L_GRES);
    int64_t r=raw_gpu_submit_cl(p,s,nonblocking);
    spin_unlock_irqrestore(L_GRES,irq);return r;
}
static int64_t a_gpu_submit_cl(const struct pin_v3d_submit_cl *s) {
    feed();
    if(liverun_is(P()))liverun_gpu_gate(P());        // agent D: its frame starts on the GPU when the front program is out of the way
    return gpu_submit_for(P(),s,0);
}
int64_t abi_gpu_submit_worker(struct prog *p,const struct pin_v3d_submit_cl *s) {
    return gpu_submit_for(p,s,1);
}
static int64_t a_gpu_submit_tfu(const struct pin_v3d_submit_tfu *s) { (void)s; return PIN_E_NOSYS; }
static int64_t gpu_csd_for(struct prog *p,const struct pin_v3d_submit_csd *s,int nonblocking) {
    uint64_t address=(uint64_t)(uintptr_t)s;
    if(!s || address<p->base || address-p->base>=p->size ||
       sizeof(*s)>p->size-(address-p->base))return PIN_E_INVAL;
    struct pin_v3d_submit_csd copy=*s;
    uint64_t irq=spin_lock_irqsave(L_GRES);
    int64_t result=gpu_csd_check(&copy,p,gpu_owned_range,gpu_owned_handle,
                                 p->base,p->size,PROG_MAX_BOS);
    if(result)goto done;
    if(p->fence_submitted==INT64_MAX){result=PIN_E_NOSPC;goto done;}
    result=raw_gpu_make_room(p,nonblocking);if(result)goto done;
    struct v3d_submit_csd job;memcpy(job.cfg,copy.cfg,sizeof(job.cfg));
    do {
        uint64_t *ticket=&gpu_tickets[p->slot][p->fence_submitted%V3D_JOB_QUEUE_CAPACITY];
        result=v3d_submit_csd_async_bos(&job,2000,ticket,(const uint32_t *)(uintptr_t)copy.bo_handles,copy.bo_handle_count);
        if(result==-11) {if(nonblocking){result=PIN_E_AGAIN;goto done;}v3d_poll();}
    }while(result==-11);
    if(result){result=PIN_E_GPU_HUNG;goto done;}
    gpu_mark_bos(p,(const uint32_t *)(uintptr_t)copy.bo_handles,copy.bo_handle_count,
                 gpu_tickets[p->slot][p->fence_submitted%V3D_JOB_QUEUE_CAPACITY]);
    result=++p->fence_submitted;
done:
    spin_unlock_irqrestore(L_GRES,irq);return result;
}
static int64_t a_gpu_submit_csd(const struct pin_v3d_submit_csd *s) {
    feed();return gpu_csd_for(P(),s,0);
}
int64_t abi_gpu_submit_csd_worker(struct prog *p,const struct pin_v3d_submit_csd *s) {
    return gpu_csd_for(p,s,1);
}

static int gpu_wait_for(struct prog *p,int64_t fence,uint64_t timeout_us) {
    uint64_t irq=spin_lock_irqsave(L_GRES);
    int r=PIN_E_INVAL;
    if(fence>0 && fence<=p->fence_submitted)
        r=raw_gpu_wait_prog(p,fence,timeout_us);
    spin_unlock_irqrestore(L_GRES,irq);return r;
}
static int a_gpu_wait(int64_t fence,uint64_t timeout_us) {
    uint64_t start=v3d_clock_us();                   // diagnostic: main-thread time blocked on GPU fences
    int r;
    if(liverun_is(P())) {
        // agent D: a game under the dashboard never spins on the GPU with the
        // core: it looks, and lets the front program on until its job is done
        struct prog *p=P();
        for(;;) {
            r=gpu_wait_for(p,fence,0);
            if(r!=PIN_E_TIMEDOUT || !liverun_is(p) || v3d_clock_us()-start>=timeout_us)break;
            liverun_yield(p);
        }
        if(r==PIN_E_TIMEDOUT && v3d_clock_us()-start<timeout_us)r=gpu_wait_for(p,fence,timeout_us-(v3d_clock_us()-start));
        if(!r)liverun_gpu_done(p);
    }
    else if(duo_is(P())) {
        // Duo: never hold L_GRES / L_FG across the fence; the other copy submits meanwhile
        struct prog *p=P();
        for(;;) {
            r=gpu_wait_for(p,fence,0);
            if(r!=PIN_E_TIMEDOUT || v3d_clock_us()-start>=timeout_us)break;
            duo_relax();
        }
    }
    else r=gpu_wait_for(P(),fence,timeout_us);
    v3d_note_drain(2,v3d_clock_us()-start);
    return r;
}
int abi_gpu_poll_worker(struct prog *p,int64_t fence) {return gpu_wait_for(p,fence,0);}

static int a_gpu_wait_bo(uint32_t h, uint64_t timeout_us)
{
    // DRM WAIT_BO: wait only for the newest job that names this BO. The ticket is
    // read under L_GRES and waited for outside it, so admissions from this
    // program's workers are not held up behind a CPU map of an idle buffer.
    uint64_t irq = spin_lock_irqsave(L_GRES);
    struct prog_bo *b = bo_get(P(), h);
    uint64_t ticket = b ? b->gpu_ticket : 0;
    spin_unlock_irqrestore(L_GRES, irq);
    if (!b) return PIN_E_BADF;
    if (!ticket) return 0;
    uint64_t start = v3d_clock_us();                 // diagnostic: main-thread time blocked on BO use
    int r;
    if (liverun_is(P())) {                           // agent D: as a_gpu_wait
        struct prog *p = P();
        for (;;) {
            r = v3d_wait_ticket(ticket, 0);
            if (r != 1 || !liverun_is(p) || v3d_clock_us() - start >= timeout_us) break;
            liverun_yield(p);
        }
        if (r == 1 && v3d_clock_us() - start < timeout_us) r = v3d_wait_ticket(ticket, timeout_us - (v3d_clock_us() - start));
    }
    else if (duo_is(P())) {                          // Duo: as a_gpu_wait
        for (;;) {
            r = v3d_wait_ticket(ticket, 0);
            if (r != 1 || v3d_clock_us() - start >= timeout_us) break;
            duo_relax();
        }
    }
    else r = v3d_wait_ticket(ticket, timeout_us);
    v3d_note_drain(1, v3d_clock_us() - start);
    return r == 1 ? PIN_E_TIMEDOUT : r ? PIN_E_GPU_HUNG : 0;
}

// ------------------------------------------------------------ display ---
static int a_display_info(struct pin_display_info *o)
{
    if (!o) return PIN_E_INVAL;
    uint32_t want = o->size;
    struct pin_display_info t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    t.width = width; t.height = height;
    struct duo_rect dr;
    if (duo_rect_of(P(), &dr)) { t.width = dr.w; t.height = dr.h; }   // a Duo copy: its half is its screen
    t.refresh_mhz = 60000;
    t.max_planes = (uint32_t)hvs_app_planes_max();   // agent A: 4 (1 on the firmware's framebuffer); the kernel's own planes not counted
    t.formats = (1u << PIN_FMT_XRGB8888) | (1u << PIN_FMT_ARGB8888);
#if USE_VDEC
    t.formats |= 1u << PIN_FMT_NV12_SAND128;         // agent H: decoder frames
#endif
    t.max_src_width = 4096; t.max_src_height = 4096;
    t.pitch_align = 16; t.addr_align = 16;
    t.commit_flags = PIN_COMMIT_WAIT | PIN_COMMIT_NOWAIT | PIN_COMMIT_POLL;
    if (want > sizeof t || want == 0) want = sizeof t;
    memcpy(o, &t, want);
    o->size = want;
    return 0;
}

#if USE_VDEC
// agent H: PIN_FMT_NV12_SAND128 (pitch = rows per 128-byte column, chroma
// at + align8(src_h) * 128, or explicit coded rows with the opt-in flag),
// fitted to the screen keeping its aspect when
// dst_w/dst_h are 0.
static uint32_t sand_rows(const struct pin_plane *pl) {
    return (pl->flags & PIN_PLANE_SAND_CODED_ROWS) ? pl->_pad : (pl->src_h + 7) & ~7u;
}

static void show_yuv(struct prog_bo *b, const struct pin_plane *pl, const struct app_plane_set *s)
{
    struct hvs_yuv y;
    memset(&y, 0, sizeof y);
    y.y_phys = (uint64_t)b->bo.offset + pl->bo_offset;
    y.c_phys = y.y_phys + (uint64_t)sand_rows(pl) * 128;
    y.col_height = pl->pitch;
    y.src_w = pl->src_w;
    y.src_h = pl->src_h;
    uint32_t dw = pl->dst_w, dh = pl->dst_h;
    int32_t dx = pl->dst_x, dy = pl->dst_y;
    if (!dw || !dh) {
        if ((uint64_t)width * pl->src_h <= (uint64_t)height * pl->src_w) { dw = width; dh = (uint32_t)((uint64_t)pl->src_h * width / pl->src_w); }
        else { dh = height; dw = (uint32_t)((uint64_t)pl->src_w * height / pl->src_h); }
        dx = (int32_t)(width - dw) / 2;
        dy = (int32_t)(height - dh) / 2;
    }
    if (dx < 0) dx = 0;
    if (dy < 0) dy = 0;
    y.dst_x = dx; y.dst_y = dy; y.dst_w = dw; y.dst_h = dh;
    y.matrix = (pl->flags & PIN_PLANE_BT709) ? HVS_YUV_BT709 : HVS_YUV_BT601;
    y.full_range = (pl->flags & PIN_PLANE_FULL_RANGE) != 0;
    y.alpha12 = 0xFFF;
    hvs_present_app(s->p, s->n, &y);                 // agent A: with the app's RGB planes over it
}

static int sand_plane_ok(const struct prog_bo *b, const struct pin_plane *pl)
{
    uint32_t rows = sand_rows(pl);
    if (!pl->src_w || !pl->src_h || pl->src_w > 4096 || pl->src_h > 4096 || (pl->bo_offset & 127) ||
        rows < ((pl->src_h + 7) & ~7u) || rows > 4096 || (rows & 7) ||
        pl->pitch < rows + rows / 2 || pl->flags & ~(PIN_PLANE_BT709 | PIN_PLANE_FULL_RANGE | PIN_PLANE_SAND_CODED_ROWS)) return 0;
    uint64_t cols = (pl->src_w + 127) / 128;
    return (uint64_t)pl->bo_offset + cols * pl->pitch * 128 <= b->bo.size;
}
#endif

// Agent A: check p's planes (or a new set) and lay them out for the HVS.
static int plane_set(struct prog *p, const struct pin_plane *pl, uint32_t n, struct app_plane_set *s)
{
    struct app_bo bo[APP_PLANES_MAX];
    memset(bo, 0, sizeof bo);
    for (uint32_t i = 0; i < n && i < APP_PLANES_MAX; i++) {
        if (!pl[i].bo_handle) continue;
        struct prog_bo *b = bo_get(p, pl[i].bo_handle);
        if (!b) continue;                            // ok = 0: PIN_E_BADF
        bo[i].addr = (uint64_t)(uintptr_t)b->bo.map;
        bo[i].size = b->bo.size;
        bo[i].ok = 1;
    }
    struct duo_rect dr;
    if (duo_rect_of(p, &dr)) {                       // a Duo copy: its half is its screen
        int e = appplane_build(pl, n, bo, dr.w, dr.h, (uint32_t)hvs_app_planes_max(), USE_VDEC, s);
        if (e) return e;
        for (int i = 0; i < s->n; i++) { s->p[i].x += dr.x; s->p[i].y += dr.y; }
        s->yuv_x += dr.x; s->yuv_y += dr.y;
        return 0;
    }
    return appplane_build(pl, n, bo, width, height, (uint32_t)hvs_app_planes_max(), USE_VDEC, s);
}

// ---- Pinstant Duo (duo.c): copy 2's picture is the HVS view set ----------
// Copy 1 flips the display as any game; every list it builds carries copy
// 2's newest planes. Copy 2 sets them and waits (without the foreground
// lock) until a list built after that has latched, so it never draws into
// a buffer still being scanned out. 100 ms at most (copy 1 loading).
uint32_t abi_screen_w(void) { return width; }
uint32_t abi_screen_h(void) { return height; }
void abi_duo_view_off(void) { hvs_view_place(0, 0, 0); hvs_view_set(0, 0); }
static void duo_wait_latch(uint64_t seq)
{
    // Polled without the foreground lock: holding it between polls starved
    // copy 1 (2026-12-13 run: core 1 waited 1.9 s in every 5 s).
    uint64_t end = read_cntpct() + read_cntfrq() / 10;
    unsigned d = fg_wait_begin();
    while (hvs_latched_seq() <= seq && read_cntpct() < end) __asm__ volatile("yield");
    fg_wait_end(d);
}
static void duo_view(const struct app_plane_hw *pl, int n)
{
    hvs_view_set(pl, n);
    if (n) {
        struct hvs_view_rect full = { 0, 0, width, height };   // laid out in screen space already: no scaling
        if (hvs_view_place(&full, 255, 0)) { static int warned; if (!warned++) st_log("duo: copy 2's planes don't fit the view set"); }
    }
}

void abi_duo_relayout(struct prog *p)
{
    struct app_plane_set s;
    if (p->state != PROG_RUNNING || !p->n_planes ||
        plane_set(p, p->planes, p->n_planes, &s) || s.yuv >= 0 || !s.n)
        abi_duo_view_off();
    else
        duo_view(s.p, s.n);
}

static int duo_present2(struct prog *p, const struct app_plane_hw *pl, int n, int nowait)
{
    duo_view(pl, n);
    uint64_t seq = hvs_build_seq();
    duo_note_frame(p);
    if (!nowait) duo_wait_latch(seq);
    return 0;
}

static void boot_display_service(void *ctx)
{
    (void)ctx;
    /* No Home/overlay loop or app launches while the boot surface owns
     * display. All these chores run outside driver locks, and normal ABI
     * input/events resume as soon as this first valid frame is visible. */
    feed();
    unsigned keys;
    kbd_poll(&keys);
    storage_poll();
    sysdrive_kernel_frame();
    (void)netabi_pump();
    rng_frame();
#if USE_AUDIO
    audio_pump();
#endif
}

void remote_burst_flip(void) __attribute__((weak));
// Put p's plane set on screen (no frame counting); 0 on success.
static int show_set(struct prog *p, int nowait)
{
    struct app_plane_set s;
    int r = plane_set(p, p->planes, p->n_planes, &s);
    if (r) return r;                                 // (checked at commit: a BO freed since is unshown there)
    int first = -1;
    for (uint32_t i = 0; i < p->n_planes && first < 0; i++) if (p->planes[i].bo_handle) first = (int)i;
    if (first < 0) {                                 // nothing to show
        if (!guest_present(p, 0, 0, width, height)) release_main_display(p);
        return 0;
    }
    if (first != s.yuv) {                            // agent F: a modal/micro window shows its first plane
        const struct pin_plane *pl = &p->planes[first];
        if (guest_present(p, (const uint8_t *)bo_get(p, pl->bo_handle)->bo.map + pl->bo_offset, pl, width, height)) return 0;
    }
    if (boot_motion_pending()) {
        if (!boot_motion_before_app(boot_display_service, p)) return 0;
        /* Gate chores may free/replace a BO. Never use the pre-wait
         * layout or a dangling mapping for the first app flip. */
        r = plane_set(p, p->planes, p->n_planes, &s);
        if (r) return r;
        if ((!s.n && s.yuv < 0) || p->kill_req || p->suspend_req) return 0;
        boot_motion_release_app(); // last validation passed: no more boot drawing
    }
#if USE_VDEC
    if (s.yuv >= 0) {                                // agent H: a decoded frame at the bottom, the RGB planes over it
        const struct pin_plane *pl = &p->planes[s.yuv];
        uint64_t before_latch=hvs_last_latch_us();
        show_yuv(bo_get(p, pl->bo_handle), pl, &s);
        launch_cover_presented(p,before_latch);
        display_owner = p;
        parked_shown_gone();
        return 0;
    }
#endif
    uint64_t before_latch=hvs_last_latch_us();
    // Queue only an ordinary fullscreen frame; the launch cover's hand-over
    // needs to see its first frame latch.
    liverun_front_built();                           // agent D: this list shows the newest frame of a game under the dashboard
    if (nowait && !launch_cover_pending(p)) hvs_present_app_queue(s.p, s.n);
    else if (liverun_game() && !launch_cover_pending(p)) {
        // ... which runs in the time this flip waits for its vblank (liverun.c)
        hvs_present_app_queue(s.p, s.n);
        liverun_front_wait();
    }
    else hvs_present_app(s.p, s.n, 0);
    launch_cover_presented(p,before_latch);
    display_owner = p;
    parked_shown_gone();                             // its planes are not shown any more
    if (remote_burst_flip) remote_burst_flip();      // agent D: a frame sequence asked for by the remote tools (remote.c)
    return 0;
}

// Show plane set of p; 0 on success.
static int show_planes_mode(struct prog *p, int nowait)
{
    bgsched_present(p);                              // agent F: due background ticks / spare slices, before the flip
    int r = show_set(p, nowait);
    vblanks++;
    return r;
}
static int show_planes(struct prog *p) { return show_planes_mode(p, 0); }

static int a_display_commit(const struct pin_plane *planes, uint32_t count, uint32_t flags)
{
    // Without PIN_COMMIT_NOWAIT this always waits for the latch, as v1 did
    // whatever the flags. See pin_abi.h for NOWAIT / POLL.
    struct prog *p = P();
    uint64_t t_in = handover_t0_us ? us_now() : 0;   // agent D: hand-over timing
    int live = liverun_is(p);                        // agent D: under the dashboard its frames go to the view planes
    if (flags & PIN_COMMIT_POLL) return live ? liverun_poll(p) : hvs_flip_queued() ? PIN_E_AGAIN : 0;
    int nowait = (flags & (PIN_COMMIT_NOWAIT | PIN_COMMIT_WAIT)) == PIN_COMMIT_NOWAIT && count;
    if (nowait && (live ? liverun_poll(p) == PIN_E_AGAIN : hvs_flip_queued())) return PIN_E_AGAIN;   // before anything changes
    if (count > APP_PLANES_MAX || (count && !planes)) return PIN_E_INVAL;
    struct app_plane_set s;                          // agent A: every plane, BO, range and size (appplane.c)
    int e = plane_set(p, planes, count, &s);
    if (e) return e;
#if USE_VDEC
    if (s.yuv >= 0 && !sand_plane_ok(bo_get(p, planes[s.yuv].bo_handle), &planes[s.yuv])) return PIN_E_INVAL;   // agent H
#endif
    memcpy(p->planes, planes, sizeof(struct pin_plane) * count);
    p->n_planes = count;
    for (uint32_t i = 0; i < count; i++) {
        struct prog_bo *shown = bo_get(p, planes[i].bo_handle);
        if (shown) shown->scanned = 1;
    }
    int r = 0;
    if (live && liverun_is(p)) {                     // (it may have come back to the front inside the poll above)
        r = liverun_present(p, s.p, s.yuv >= 0 ? 0 : s.n, nowait);   // a decoded video frame has no view: the shell shows the still
        vblanks++;
    }
    else if (scrsave_covers(p)) scrsave_slice_done(p);    // agent D: kept, shown when the screensaver ends; the slice ends here
    else if (duo_secondary(p)) { r = duo_present2(p, s.p, s.yuv >= 0 ? 0 : s.n, nowait); vblanks++; }
    else { r = show_planes_mode(p, nowait); if (duo_is(p)) duo_note_frame(p); }
    if (handover_t0_us && p->slot == SLOT_GAME && count) {
        uint64_t t = us_now();
        st_log("hand-over: in %llu out %llu front %llu ms", // (log lines are cut at 64)
               (unsigned long long)(t_in > handover_t0_us ? (t_in - handover_t0_us) / 1000 : 0),
               (unsigned long long)((t - handover_t0_us) / 1000),
               (unsigned long long)(liverun_front_us > handover_t0_us ? (liverun_front_us - handover_t0_us) / 1000 : 0));
        handover_t0_us = 0;
    }
    if (!r && count && display_owner == p) sysboot_shell_frame(); // actual main frame: boot timeline/painter gate
    // A dispatched callback must return before lifecycle work can join workers.
    if (!appthreads_main_call_active(p)) pump(p);      // outer checkpoint pumps callbacks
    return r;
}

static int a_display_wait_vsync(uint64_t *count)
{
    struct prog *p = P();
    if (liverun_is(p)) { liverun_wait_flip(p); vblanks++; }   // agent D: under the dashboard: the front program's next flip
    else if (scrsave_covers(p)) scrsave_slice_done(p);    // agent D: background slice: ends here, no wait
    else if (duo_secondary(p)) duo_wait_latch(hvs_latched_seq());   // Duo copy 2: copy 1's next flip
    else if (p->n_planes) show_planes(p);             // re-latch = one vblank
    else {
        uint64_t t0 = read_cntpct(), end = t0 + read_cntfrq() / 60;
        while (read_cntpct() < end) ;
        smp_idle_since(t0);                            // a timed wait, not work (clock governor)
        vblanks++;
    }
    pump(p);
    if (count) *count = vblanks;
    return 0;
}

// agent D (liverun.c): a game going under the dashboard and coming back.
void abi_liverun_background(struct prog *p)
{
    legacy_input_neutral(route(p), p->keys, p, routed_emit);   // every key and button it holds is let go
}
void abi_liverun_foreground(struct prog *p)
{
    legacy_input_reset(route(p));
    inputdev_clear_taps();
    legacy_input_neutral(route(p), p->keys, p, routed_emit);
#if USE_PADS
    padmedia_reset(); pad_route_owner = p;
#endif
    p->last_input_ms = 0;
    show_planes(p);                                  // its newest frame, full screen
}
int abi_liverun_planes(struct prog *p, struct app_plane_hw *out)
{
    struct app_plane_set s;
    if (!p->n_planes || plane_set(p, p->planes, p->n_planes, &s) || s.yuv >= 0) return 0;
    for (int i = 0; i < s.n; i++) out[i] = s.p[i];
    return s.n;
}
void abi_liverun_events(struct prog *p)
{
#if USE_AUDIO
    abi_audio_events(p);                             // PIN_EV_AUDIO_NEED / _DRAINED: its sound goes on
#endif
}
void abi_liverun_feed(void) { feed(); }

void abi_display_save_and_release(struct prog *p)
{
    release_main_display(p);                         // retain a safe frame; p->planes still saved
}
void abi_display_park(struct prog *p)
{
    if (display_owner != p) return;
    if (!liverun_game()) { release_main_display(p); return; }   // anything else may draw first: the copy
    display_owner = 0;
    parked_shown = p;
}
void abi_display_unpark(struct prog *p)              // before a parked shell's memory goes
{
    if (parked_shown != p) return;
    parked_shown = 0;
    hvs_release_app();
}
void abi_display_reveal(struct prog *p) { show_planes(p); }

void abi_display_restore(struct prog *p)
{
    if (p->app_type != PIN_APP_SHELL) {
        if (p->slot == SLOT_GAME) social_game_started(p->id);   // a new run: the last one's "playing" line is gone
    legacy_input_reset(route(p));
        inputdev_clear_taps();
        // Old static libpin data restored from RAM/PSS may still contain
        // physical slot axes/connection bits. Neutralize before RESUMED.
        abi_event_push(p,PIN_EV_PAUSED,0,0);
        legacy_input_neutral(route(p),p->keys,p,routed_emit);
#if USE_PADS
        padmedia_reset(); pad_route_owner=p;
#endif
    }
    show_planes(p);
}

// ------------------------------------------------------------- events ---
static int a_event_poll(struct pin_event *out, uint32_t max)
{
    struct prog *p = P();
    if (!out && max) return PIN_E_INVAL;
    if (p->evh == p->evt) { if (!scrsave_covers(p) && !live_overlay_input_owned(p)) poll_input(p); prog_pause_point(p); }
    uint32_t n = 0;
    while (n < max && p->evh != p->evt) {
        out[n++] = p->evq[p->evh];
        p->evh = (p->evh + 1) % PROG_EVQ;
    }
    return (int)n;
}
static int a_input_keys(uint8_t state[32])
{
    if (!state) return PIN_E_INVAL;
    struct prog *p=P();
    if (p && live_overlay_input_owned(p)) { memset(state, 0, 32); return 0; }
    if (!p || bgsched_is_bg(p) || (loader_front(0)!=p->slot && !duo_is(p)) || loader_overlay_active()) return PIN_E_ACCES;
    poll_input(p);
    memcpy(state, p->keys, 32);
    oskey_strip_map(state);                          // oskeys.h: whatever the route
    return 0;
}

// -------------------------------------------------------------- files ---
static int map_fr(FRESULT r)
{
    switch (r) {
    case FR_OK: return 0;
    case FR_NO_FILE: case FR_NO_PATH: return PIN_E_NOENT;
    case FR_EXIST: return PIN_E_EXIST;
    case FR_DENIED: return PIN_E_ACCES;          // also: dir not empty / disk full on create
    case FR_WRITE_PROTECTED: return PIN_E_ACCES;
    case FR_INVALID_NAME: return PIN_E_INVAL;
    case FR_NOT_ENOUGH_CORE: return PIN_E_NOMEM;
    case FR_NOT_READY: case FR_INVALID_OBJECT: case FR_NOT_ENABLED: case FR_NO_FILESYSTEM: return PIN_E_GONE;
    default: return PIN_E_IO;
    }
}

// Validate a relative sandbox path and build the FatFs path. 0 or PIN_E_*.
static int mkpath(struct prog *p, uint32_t root, const char *path, char *out, size_t outsz, int write)
{
    static const uint64_t need[5] = { 0, 0, PIN_PERM_STORAGE_ALL, PIN_PERM_APPS_MANAGE, PIN_PERM_SAVES_ALL };
    if (root > PIN_ROOT_LOCAL) return PIN_E_INVAL;
    if (!path) return PIN_E_INVAL;
    if (root == PIN_ROOT_LOCAL) {       // (agent E) rc7: own local folder on the system drive, any program
    } else
    if (root == PIN_ROOT_SYSTEM) {      // (agent E) rc5: the system drive's /system/ folder
        // without "system": stores.json for store clients, certs/cacert.pem
        // read-only for "net" (syspolicy.h; agent C)
        if (!syspolicy_allowed(p->perms, path, write, loader_first_party(p))) return PIN_E_ACCES;
    } else if (root >= PIN_ROOT_ENGINE) { if (p->app_type != PIN_APP_ENGINE) return PIN_E_ACCES; }
    else if ((p->perms & need[root]) != need[root]) return PIN_E_ACCES;
    if (root == PIN_ROOT_SYSTEM || root == PIN_ROOT_LOCAL) {
        if (!sysdrive_mounted()) return PIN_E_GONE;
    } else
    if (ON_SYS(p) && (root == PIN_ROOT_GAME || root == PIN_ROOT_SAVE)) {   // agent E: own folders on "1:"
        if (!sysdrive_mounted()) return PIN_E_GONE;
        if (write && root == PIN_ROOT_GAME) return PIN_E_ACCES;
    } else
    {
    if (root == PIN_ROOT_SYSTEM || root == PIN_ROOT_LOCAL) return PIN_E_GONE;   // (agent E) no system drive in this build
    if (root == PIN_ROOT_CARD ? !storage_fs_mounted() : (p->card_gone || !storage_mounted())) return PIN_E_GONE;
    if (write && (root == PIN_ROOT_GAME || root == PIN_ROOT_APPS || root == PIN_ROOT_ENGINE ||
                  (root != PIN_ROOT_CARD && !storage_writable()))) return PIN_E_ACCES;   // (agent E: also during a sliced install)
    }
    size_t n = strlen(path);
    if (n > 255) return PIN_E_NAMETOOLONG;
    if (path[0] == '/') return PIN_E_ACCES;
    const char *s = path;
    while (*s) {
        const char *e = s;
        while (*e && *e != '/') e++;
        size_t k = (size_t)(e - s);
        if (k == 0 || (k == 1 && s[0] == '.') || (k == 2 && s[0] == '.' && s[1] == '.')) return PIN_E_ACCES;
        for (const char *q = s; q < e; q++) if (*q == '\\' || *q == ':' || (unsigned char)*q < 32) return PIN_E_ACCES;
        s = *e ? e + 1 : e;
    }
    const char *dir = root == PIN_ROOT_GAME ? p->game_dir : root == PIN_ROOT_SAVE ? p->save_dir :
                      root == PIN_ROOT_CARD ? "" : root == PIN_ROOT_APPS ? PIN_GAMES :
                      root == PIN_ROOT_SAVES ? PIN_SAVES : root == PIN_ROOT_ENGINE ? p->engine_dir :
                      root == PIN_ROOT_SYSTEM ? SYS_DRV "/system" :          // (agent E) rc5
                      p->engine_save_dir;
    char ldir[160];
    if (root == PIN_ROOT_LOCAL) {       // (agent E) rc7: 1:/system/local/<id>, made on first use
        if (!p->id[0] || strchr(p->id, '/') || strchr(p->id, '\\') || strchr(p->id, ':')) return PIN_E_ACCES;
        snprintf(ldir, sizeof ldir, SYS_DRV "/system/local/%s", p->id);
        FILINFO lfi;
        if (f_stat(ldir, &lfi) != FR_OK && st_mkdir_p(ldir) != FR_OK) return PIN_E_IO;
        dir = ldir;
    }
    int w = n ? snprintf(out, outsz, "%s/%s", dir, path) : snprintf(out, outsz, "%s", dir);
    return (size_t)w >= outsz ? PIN_E_NAMETOOLONG : 0;
}

static struct prog_fd *fd_get(struct prog *p, int fd)
{
    if (fd < 0 || fd >= PROG_MAX_FDS || !p->fds || !p->fds[fd].used || p->fds[fd].stale) return 0;
    return &p->fds[fd];
}

static int a_fs_open(uint32_t root, const char *path, uint32_t flags)
{
    struct prog *p = P();
    int write = (flags & (PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC | PIN_O_APPEND)) != 0;
    char fp[300];
    int e = mkpath(p, root, path, fp, sizeof fp, write);
    if (e) return e;
    if (write && (e = store_backup_before_store_mutation(fp, 0)) != 0) return e;
    int fd = -1;
    for (int i = 0; i < PROG_MAX_FDS; i++) if (!p->fds[i].used) { fd = i; break; }
    if (fd < 0) return PIN_E_NOMEM;
    struct prog_fd *f = &p->fds[fd];
    memset(f, 0, sizeof *f);
    if (flags & PIN_O_DIRECTORY) {
        if (write) return PIN_E_INVAL;
        FRESULT r = f_opendir(&f->d, fp);
        if (r) return r == FR_NO_PATH ? PIN_E_NOENT : map_fr(r);
        f->used = 1; f->dir = 1;
        f->root = root; f->oflags = flags;
        snprintf(f->path, sizeof f->path, "%s", fp);
        return fd;
    }
    BYTE mode = 0;
    if (flags & PIN_O_READ) mode |= FA_READ;
    if (flags & (PIN_O_WRITE | PIN_O_APPEND | PIN_O_TRUNC)) mode |= FA_WRITE;
    if (!(mode & (FA_READ | FA_WRITE))) mode |= FA_READ;
    if (flags & PIN_O_CREATE) {
        if (flags & PIN_O_EXCL) mode |= FA_CREATE_NEW;
        else if (flags & PIN_O_TRUNC) mode |= FA_CREATE_ALWAYS;
        else mode |= FA_OPEN_ALWAYS;
        mode |= FA_WRITE;
    }
    FRESULT r = f_open(&f->f, fp, mode);
    if (r) return map_fr(r);
    if ((flags & PIN_O_TRUNC) && !(flags & PIN_O_CREATE)) f_truncate(&f->f);
    if (flags & PIN_O_APPEND) f_lseek(&f->f, f_size(&f->f));
    f->used = 1;
    f->root = root; f->oflags = flags;
    snprintf(f->path, sizeof f->path, "%s", fp);
    return fd;
}

static int64_t a_fs_read(int fd, void *buf, uint64_t len)
{
    struct prog_fd *f = fd_get(P(), fd);
    if (!f || f->dir) return PIN_E_BADF;
    if (P()->card_gone) return PIN_E_GONE;
    uint8_t *b = buf;
    uint64_t got = 0;
    while (len) {
        UINT k = len > (16u << 20) ? (16u << 20) : (UINT)len, br = 0;
        FRESULT r = f_read(&f->f, b, k, &br);
        if (r) return got ? (int64_t)got : map_fr(r);
        got += br; b += br; len -= br;
        if (br < k) break;
        feed();
    }
    return (int64_t)got;
}

static int64_t a_fs_write(int fd, const void *buf, uint64_t len)
{
    struct prog_fd *f = fd_get(P(), fd);
    if (!f || f->dir) return PIN_E_BADF;
    if (P()->card_gone) return PIN_E_GONE;
    int backup = store_backup_before_store_mutation(f->path, 0);
    if (backup) return backup;
    UINT bw = 0;
    if (len > 0x7FFFFFFF) len = 0x7FFFFFFF;
    FRESULT r = f_write(&f->f, buf, (UINT)len, &bw);
    if (r) return map_fr(r);
    if (bw < len) return bw ? (int64_t)bw : PIN_E_NOSPC;
    return (int64_t)bw;
}

static int64_t a_fs_seek(int fd, int64_t off, int whence)
{
    struct prog_fd *f = fd_get(P(), fd);
    if (!f || f->dir) return PIN_E_BADF;
    int64_t base = whence == PIN_SEEK_SET ? 0 : whence == PIN_SEEK_CUR ? (int64_t)f_tell(&f->f) :
                   whence == PIN_SEEK_END ? (int64_t)f_size(&f->f) : -1;
    if (base < 0 || base + off < 0) return PIN_E_INVAL;
    // FatFs extends the file when seeking past the end of a writable file;
    // POSIX does that lazily, close enough for games.
    if ((f->oflags & (PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC | PIN_O_APPEND)) &&
        (uint64_t)(base + off) > f_size(&f->f)) {
        int backup = store_backup_before_store_mutation(f->path, 0);
        if (backup) return backup;
    }
    FRESULT r = f_lseek(&f->f, (FSIZE_t)(base + off));
    if (r) return map_fr(r);
    return (int64_t)f_tell(&f->f);
}

static int a_fs_sync(int fd)
{
    struct prog_fd *f = fd_get(P(), fd);
    if (!f || f->dir) return PIN_E_BADF;
    return map_fr(f_sync(&f->f));
}

static int a_fs_close(int fd)
{
    struct prog *p = P();
    if (fd >= 0 && fd < PROG_MAX_FDS && p->fds && p->fds[fd].used && p->fds[fd].stale) {
        p->fds[fd].used = p->fds[fd].stale = 0;     // never re-opened after a restore
        return 0;
    }
    struct prog_fd *f = fd_get(p, fd);
    if (!f) return PIN_E_BADF;
    FRESULT r = f->dir ? f_closedir(&f->d) : f_close(&f->f);
    if(r==FR_OK&&!f->dir&&(f->oflags&(PIN_O_WRITE|PIN_O_CREATE|PIN_O_TRUNC|PIN_O_APPEND)))guest_theme_path_changed(f->path);
    f->used = 0;
    return P()->card_gone ? 0 : map_fr(r);
}

static int64_t fat_time_us(WORD d, WORD t)
{
    if (!d) return 0;
    int y = 1980 + (d >> 9), m = (d >> 5) & 15, dd = d & 31;
    // days from civil (Howard Hinnant)
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + dd - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    int64_t s = days * 86400 + (t >> 11) * 3600 + ((t >> 5) & 63) * 60 + (t & 31) * 2;
    return s * 1000000;
}

static int a_fs_readdir(int fd, struct pin_dirent *o)
{
    struct prog_fd *f = fd_get(P(), fd);
    if (!f || !f->dir || !o) return PIN_E_BADF;
    FILINFO fi;
    for (;;) {
        FRESULT r = f_readdir(&f->d, &fi);
        if (r) return map_fr(r);
        f->dir_n++;
        if (!fi.fname[0]) return 0;
        if (!strcmp(fi.fname, ".verified")) continue;     // installer marker
        break;
    }
    memset(o, 0, sizeof *o);
    snprintf(o->name, sizeof o->name, "%s", fi.fname);
    o->size = fi.fsize;
    o->mtime_us = fat_time_us(fi.fdate, fi.ftime);
    o->type = (fi.fattrib & AM_DIR) ? PIN_FT_DIR : PIN_FT_FILE;
    return 1;
}

static int a_fs_stat(uint32_t root, const char *path, struct pin_stat *o)
{
    char fp[300];
    int e = mkpath(P(), root, path, fp, sizeof fp, 0);
    if (e) return e;
    if (!o) return PIN_E_INVAL;
    memset(o, 0, sizeof *o);
    if (!path[0]) { o->type = PIN_FT_DIR; return 0; }
    FILINFO fi;
    FRESULT r = f_stat(fp, &fi);
    if (r) return map_fr(r);
    o->size = fi.fsize;
    o->mtime_us = fat_time_us(fi.fdate, fi.ftime);
    o->type = (fi.fattrib & AM_DIR) ? PIN_FT_DIR : PIN_FT_FILE;
    return 0;
}

static int a_fs_rename(uint32_t root, const char *from, const char *to)
{
    char a[300], b[300];
    int e = mkpath(P(), root, from, a, sizeof a, 1);
    if (!e) e = mkpath(P(), root, to, b, sizeof b, 1);
    if (e) return e;
    if (!from[0] || !to[0]) return PIN_E_ACCES;
    if ((e = store_backup_before_store_mutation(a, b)) != 0) return e;
    FILINFO fi;
    if (f_stat(a, &fi) != FR_OK) return PIN_E_NOENT;
    // replace: FatFs can't rename over a file. (A crash in between leaves
    // only `from`; the SDK's atomic-save code recovers <name>.pin-tmp.)
    FRESULT r = f_unlink(b);
    if (r != FR_OK && r != FR_NO_FILE) return map_fr(r);
    r=f_rename(a,b);
    if(r==FR_OK){guest_theme_path_changed(a);guest_theme_path_changed(b);}
    return map_fr(r);
}

static int a_fs_remove(uint32_t root, const char *path)
{
    char fp[300];
    int e = mkpath(P(), root, path, fp, sizeof fp, 1);
    if (e) return e;
    if (!path[0]) return PIN_E_ACCES;
    if ((e = store_backup_before_store_mutation(fp, 0)) != 0) return e;
    FRESULT fr=f_unlink(fp);if(fr==FR_OK)guest_theme_path_changed(fp);
    return map_fr(fr);
}

static int a_fs_mkdir(uint32_t root, const char *path)
{
    char fp[300];
    int e = mkpath(P(), root, path, fp, sizeof fp, 1);
    if (e) return e;
    if (!path[0]) return PIN_E_EXIST;
    return map_fr(f_mkdir(fp));
}

static int a_fs_info(uint32_t root, struct pin_fs_info *o)
{
    if (!o || root > PIN_ROOT_LOCAL) return PIN_E_INVAL;
    if (root == PIN_ROOT_SYSTEM || root == PIN_ROOT_LOCAL) {      // (agent E) rc5/rc7: the system drive
        char fp[300];
        int e = mkpath(P(), root, "", fp, sizeof fp, 0);
        if (e) return e;
        memset(o, 0, sizeof *o);
        DWORD fre;
        FATFS *fs;
        if (f_getfree(SYSD_ROOT, &fre, &fs) != FR_OK) return PIN_E_IO;
        o->total_bytes = (uint64_t)(fs->n_fatent - 2) * fs->csize * 512;
        o->free_bytes = (uint64_t)fre * fs->csize * 512;
        return 0;
    }
    if (P()->card_gone || !storage_mounted()) return PIN_E_GONE;
    storage_info_t si;
    storage_info(&si);
    memset(o, 0, sizeof *o);
    o->total_bytes = si.size_bytes;
    DWORD fre;
    FATFS *fs;
    if (f_getfree("", &fre, &fs) == FR_OK) o->free_bytes = (uint64_t)fre * fs->csize * 512;
    if (root == PIN_ROOT_GAME || root == PIN_ROOT_APPS || root == PIN_ROOT_ENGINE || si.read_only) { o->flags = PIN_FS_READONLY; o->free_bytes = 0; }
    return 0;
}

// --------------------------------------------------------------- time ---
int nettime_source(void) __attribute__((weak));   // src/net/nettime.c (always built)
static uint64_t a_time_us(void) { return abi_prog_time_us(P()); }
static int a_time_utc(int64_t *us)
{
    int64_t t = st_wall_time();
    if (!us) return PIN_E_INVAL;
    if (!t) { *us = (int64_t)a_time_us(); return PIN_TIME_UNKNOWN; }
    *us = t * 1000000;
    return nettime_source && nettime_source() ? PIN_TIME_SYNCED : PIN_TIME_ESTIMATED;   // agent B: SNTP / store Date
}
static void a_time_sleep_us(uint64_t us)
{
    uint64_t start = read_cntpct(), end = start + us * read_cntfrq() / 1000000;
    if (liverun_is(P())) { liverun_sleep_until(P(), end); pump(P()); }   // agent D: the front program runs meanwhile
    while (read_cntpct() < end) {
        if (read_cntpct() < start) break;           // restored from a snapshot on a newer boot
        uint64_t step = read_cntpct() + read_cntfrq() / 100;
        uint64_t w0 = read_cntpct();
        unsigned d = fg_wait_begin();
        while (read_cntpct() < step && read_cntpct() < end) ;
        fg_wait_end(d);
        smp_idle_since(w0);                          // the sleep itself is idle (clock governor)
        pump(P());
    }
}

// -------------------------------------------------------------- audio ---
#if USE_AUDIO
// One stream per program (semantics: test/audio/abi_proposal.md). The
// kernel mixer resamples to 48 kHz; queue length = buffer_frames.
static struct { struct prog *p; int id; uint32_t cap, rate, ch; } astr[2] = { { 0, -1, 0, 0, 0 }, { 0, -1, 0, 0, 0 } };
static int astr_find(struct prog *p) { for (int i = 0; i < 2; i++) if (astr[i].p == p && astr[i].id >= 0) return i; return -1; }
static int a_audio_close(void)
{
    int i = astr_find(P());
    if (i < 0) return 0;
    audio_stream_close(astr[i].id);
    astr[i].id = -1; astr[i].p = 0;
    return 0;
}
static int a_audio_open(struct pin_audio_config *c)
{
    if (!c) return PIN_E_INVAL;
    if (!audio_hw_ok()) return PIN_E_NOSYS;
    if (c->format != PIN_AUDIO_S16 || c->channels < 1 || c->channels > 2 || c->rate < 4000 || c->rate > 192000)
        return PIN_E_INVAL;
    a_audio_close();
    int k = astr[0].id < 0 ? 0 : astr[1].id < 0 ? 1 : -1;
    if (k < 0) return PIN_E_NOMEM;
    int id = audio_stream_open(c->rate, c->channels);
    if (id < 0) return PIN_E_NOMEM;
    uint32_t cap = c->buffer_frames ? c->buffer_frames : c->rate / 10;
    if (cap < 256) cap = 256;
    if (cap > AUDIO_STREAM_FRAMES) cap = AUDIO_STREAM_FRAMES;
    c->buffer_frames = cap;
    astr[k].p = P(); astr[k].id = id; astr[k].cap = cap;
    audio_stream_set_paced(id, cap, P()->id);          // jitter buffer + drift (audio.c)
    audio_stream_set_filter_owner(id, P());            // the owner filter covers it (docs/audio-filter.md)
    astr[k].rate = c->rate; astr[k].ch = c->channels;
    return 0;
}
static int a_audio_write(const void *f, uint32_t n)
{
    int i = astr_find(P());
    if (i < 0) return PIN_E_INVAL;
    if (!f && n) return PIN_E_INVAL;
    int q = audio_stream_queued(astr[i].id);
    uint32_t room = q >= 0 && (uint32_t)q < astr[i].cap ? astr[i].cap - (uint32_t)q : 0;
    if (n > room) n = room;
    int r = n ? audio_stream_write(astr[i].id, f, n) : 0;
    audio_pump();
    return r;
}
static int a_audio_queued(void)
{
    int i = astr_find(P());
    return i < 0 ? PIN_E_INVAL : audio_stream_queued(astr[i].id);
}
#else
static int a_audio_open(struct pin_audio_config *c) { (void)c; return PIN_E_NOSYS; }
static int a_audio_write(const void *f, uint32_t n) { (void)f; (void)n; return PIN_E_NOSYS; }
static int a_audio_queued(void) { return PIN_E_NOSYS; }
static int a_audio_close(void) { return PIN_E_NOSYS; }
#endif

// --------------------------------------------------------- privileged ---
#define NEED(perm) do { if (!(P()->perms & (perm))) return PIN_E_ACCES; } while (0)

static uint64_t a_sys_permissions(void) { return P()->perms; }

static int a_card_info(struct pin_card_info *o)
{
    NEED(PIN_PERM_STORAGE_ALL);
    if (!o) return PIN_E_INVAL;
    uint32_t want = o->size;
    storage_info_t si;
    storage_info(&si);
    struct pin_card_info t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    t.state = (uint32_t)si.state;                    // same numbering as PIN_CARD_*
    t.fs = (uint32_t)si.fs;                          // CARD_FS_* == PIN_CARDFS_* values
    t.read_only = (uint32_t)si.read_only;
    t.size_bytes = si.size_bytes;
    t.free_bytes = si.free_bytes;
    t.generation = storage_generation();
    t.apps_revision = games_apps_revision();
    t.progress = storage_progress();
    t.format = si.format;
    memcpy(t.label, si.label, sizeof t.label);
    memcpy(t.volume_id, si.volume_id, sizeof t.volume_id);
    memcpy(t.error, si.error, sizeof t.error);
    memcpy(t.busy_text, si.busy_text, sizeof t.busy_text);
    if (want > sizeof t || want == 0) want = sizeof t;
    memcpy(o, &t, want);
    o->size = want;
    return 0;
}

static int a_card_format(uint32_t flags)
{
    (void)flags;
    NEED(PIN_PERM_STORAGE_ALL);
    if (storage_format_async()) return PIN_E_BUSY;
    P()->job_running = 1;
    return 0;
}
static int a_card_adopt(uint32_t flags)
{
    (void)flags;
    NEED(PIN_PERM_STORAGE_ALL);
    if (storage_adopt_async()) return PIN_E_BUSY;
    P()->job_running = 1;
    return 0;
}

static int a_app_scan(struct pin_app_entry *out, uint32_t max, uint32_t first)
{
    NEED(PIN_PERM_APPS_MANAGE);
    if (max && !out) return PIN_E_INVAL;
    if (first == 0) games_refresh();
    uint32_t n = 0;
    for (int i = (int)first; i < games_all_count() && n < max; i++) {
        game_info_t gi;
        int type = 0;
        uint64_t perms = 0;
        games_internal(i, &gi, 0, &type, &perms);
        struct pin_app_entry *e = &out[n++];
        memset(e, 0, sizeof *e);
        snprintf(e->id, sizeof e->id, "%s", gi.id);
        e->type = (uint8_t)(type == 1 ? PIN_APP_SHELL : type == 2 ? PIN_APP_ENGINE : type == 3 || type == 4 /* a store bridge: not a game, never playable; the shell reads its manifest */ ? PIN_APP_APP : PIN_APP_GAME);
        e->playable = (uint8_t)gi.playable;
#if USE_SMP >= 2 && (!defined(USE_APP_THREADS) || USE_APP_THREADS)
        e->duo = gi.duo && gi.playable;
#endif
        e->version = (uint32_t)gi.version;
        e->sdk_api = (uint32_t)gi.sdk_api;
        e->permissions = perms;
    }
    return (int)n;
}

// agent D: the shell hands over to what it asked for. Unloaded (and started
// again with the result) as always, unless it asked to stay: then it is
// parked inside this call, which returns 1 when the game is done.
static int shell_handover(struct prog *p)
{
    handover_t0_us = us_now(); liverun_front_us = 0;
    if (!loader_shell_stays(p)) prog_exit(p, 0);
    return loader_shell_park(p);
}

static int a_app_launch(const char *id, const char *args, uint32_t flags)
{
    (void)flags;
    struct prog *p = P();
    NEED(PIN_PERM_APPS_MANAGE);
    if (p->slot != SLOT_SHELL) return PIN_E_ACCES;   // only a running shell can hand over
    if (!id && (flags & 4u /* PIN_LAUNCH_F_STAY */))  // app_launch(NULL, "" | "off", STAY): stay loaded behind what I launch
        return loader_shell_stay(p, !(args && !strcmp(args, "off")));
    if (!id) return (flags & 2u) ? 0 : PIN_E_INVAL;   // app_launch(NULL, "", CHECK): the probe for the check (0 = supported)
    int gi = games_find(id);
    if (gi < 0) return PIN_E_NOENT;
    game_info_t g;
    int app_type;
    games_internal(gi, &g, 0, &app_type, 0);
    if (!g.playable) return PIN_E_NOSYS;
    int duo = (flags & PIN_LAUNCH_F_DUO) != 0;
    if (!duo && (flags & PIN_LAUNCH_F_DUO_ALT)) return PIN_E_INVAL;
    if (duo) {
#if USE_SMP < 2 || (defined(USE_APP_THREADS) && !USE_APP_THREADS)
        return PIN_E_NOSYS;
#endif
        if (app_type != 0 /* game */ || !g.duo) return PIN_E_NOSYS;
        if (duo_active() || loader_suspended_id() || suspend_exists(id)) return PIN_E_BUSY;
    }
    if (flags & 2u /* PIN_LAUNCH_F_CHECK (rc9) */) {     // every check, nothing launched (the store's remote launch)
        if (guest_is_modal(gi)) return 0;
        if (loader_request_pending()) return PIN_E_BUSY;
        int c = loader_make_room_check(id);
        if (c) return c;
        c = games_launch_check(id);
        if (c) st_log("launch check %s: %s", id, games_last_error());
        return c == 0 ? 0 : c == -4 ? PIN_E_NOSYS : c == -3 ? PIN_E_NOMEM : c == -2 ? PIN_E_INVAL : c == -5 ? PIN_E_IO : PIN_E_NOENT;
    }
    scrsave_wake_for_shell(p);                        // agent D: a screensaver parked under the shell's slice ends first
    if (guest_is_modal(gi)) return guest_modal_launch(p, gi, args);   // agent F: over the frozen dashboard, returns when it quits
    // a game still in RAM goes to the card first; if it can't, the shell
    // asks the player and calls again with PIN_LAUNCH_F_QUIT_OK (rc9 proposal)
    int sw = loader_make_room(id, flags & 1u /* PIN_LAUNCH_F_QUIT_OK */);
    if (sw) {
        show_planes(p);                               // the shell's display back after the progress card / quit
        if (sw < 0) return sw;
    }
    if (duo ? loader_request_pair(id, (flags & PIN_LAUNCH_F_DUO_ALT) ? 2 : 1)
             : loader_request_launch(id, args)) return PIN_E_BUSY;
    return shell_handover(p);                         // shell unloaded and relaunched with the result, or parked (resident)
}

static int a_app_suspended(char id[65])
{
    NEED(PIN_PERM_APPS_MANAGE);
    const char *s = loader_suspended_id();
    if (!s) return 0;
    if (id) snprintf(id, 65, "%s", s);
    return 1;
}

static int a_app_resume(void)
{
    struct prog *p = P();
    NEED(PIN_PERM_APPS_MANAGE);
    if (p->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (!loader_suspended_id()) return PIN_E_NOENT;
    scrsave_wake_for_shell(p);                        // agent D
    if (loader_request_resume()) return PIN_E_NOENT;
    return shell_handover(p);
}

static int a_app_quit_suspended(uint32_t grace_ms)
{
    struct prog *p = P();
    NEED(PIN_PERM_APPS_MANAGE);
    if (!loader_suspended_id()) return PIN_E_NOENT;
    scrsave_wake_for_shell(p);                        // agent D
    int code = loader_quit_suspended(grace_ms);
    show_planes(p);                                   // shell's display back
    return code;
}

// net: src/net/net_abi.c (agent B); handles belong to the calling program
// "multiplayer" games (no "net"): UDP anywhere; names and TCP only for the
// store their matchmaking token is from (social_mm_host), port 443. Kept per
// slot here, not in struct prog (suspend snapshots keep their layout).
#define NET_ANY (PIN_PERM_NET | PIN_PERM_MULTIPLAYER)
static struct { char id[72]; int res[4]; uint32_t ip[8]; unsigned nres, nip; } mpn[SLOT_COUNT];
static int mp_only(const struct prog *p) { return !(p->perms & PIN_PERM_NET) && (p->perms & PIN_PERM_MULTIPLAYER); }
static __typeof__(mpn[0]) *mp_state(const struct prog *p)
{
    if (p->slot < 0 || p->slot >= SLOT_COUNT) return 0;
    __typeof__(mpn[0]) *m = &mpn[p->slot];
    if (strcmp(m->id, p->id)) { memset(m, 0, sizeof *m); snprintf(m->id, sizeof m->id, "%s", p->id); }
    return m;
}
static int a_net_info(struct pin_net_info *o) { NEED(NET_ANY); return netabi_info(o); }
static int a_net_resolve_start(const char *n)
{
    struct prog *p = P();
    NEED(NET_ANY);
    if (!mp_only(p)) return netabi_resolve_start(p, n);
    char name[96], host[96];
    if (social_str(p, n, name, sizeof name)) return PIN_E_INVAL;
    for (char *c = name; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
    social_mm_host(p->id, host);
    if (!host[0] || strcmp(name, host)) return PIN_E_ACCES;     // only its store
    int h = netabi_resolve_start(p, name);
    __typeof__(mpn[0]) *m = mp_state(p);
    if (h >= 0 && m) m->res[m->nres++ % 4] = h + 1;
    return h;
}
static int a_net_resolve_result(int h, uint32_t *ip)
{
    struct prog *p = P();
    NEED(NET_ANY);
    int r = netabi_resolve_result(p, h, ip);
    __typeof__(mpn[0]) *m = mp_only(p) ? mp_state(p) : 0;
    if (m && r == 1 && ip)
        for (int i = 0; i < 4; i++) if (m->res[i] == h + 1) { m->ip[m->nip++ % 8] = *ip; m->res[i] = 0; }   // the store's address
    return r;
}
static void a_net_resolve_cancel(int h) { if (P()->perms & NET_ANY) netabi_resolve_cancel(P(), h); }
static int a_net_tcp_connect(uint32_t ip, uint16_t port)
{
    struct prog *p = P();
    NEED(NET_ANY);
    if (mp_only(p)) {
        __typeof__(mpn[0]) *m = mp_state(p);
        int ok = 0;
        char host[96];
        social_mm_host(p->id, host);
        for (unsigned i = 0; m && host[0] && i < 8 && i < m->nip; i++) if (m->ip[i] == ip) ok = 1;
        if (!ok || port != 443) return PIN_E_ACCES;
    }
    return netabi_tcp_connect(p, ip, port);
}
static int a_net_state(int h) { NEED(NET_ANY); return netabi_state(P(), h); }
static int64_t a_net_send(int h, const void *b, uint64_t n) { NEED(NET_ANY); return netabi_send(P(), h, b, n); }
static int64_t a_net_send_space(int h) { NEED(NET_ANY); return netabi_send_space(P(), h); }
static int64_t a_net_recv(int h, void *b, uint64_t n) { NEED(NET_ANY); return netabi_recv(P(), h, b, n); }
static int64_t a_net_recv_avail(int h) { NEED(NET_ANY); return netabi_recv_avail(P(), h); }
static int a_net_close(int h) { NEED(NET_ANY); return netabi_close(P(), h); }
static int a_net_abort(int h) { NEED(NET_ANY); return netabi_abort(P(), h); }
static int a_net_udp_open(uint16_t port) { NEED(NET_ANY); return netabi_udp_open(P(), port); }
static int64_t a_net_udp_sendto(int h, uint32_t ip, uint16_t port, const void *b, uint64_t n)
{ NEED(NET_ANY); return netabi_udp_sendto(P(), h, ip, port, b, n); }
static int64_t a_net_udp_recvfrom(int h, void *b, uint64_t n, uint32_t *ip, uint16_t *port)
{ NEED(NET_ANY); return netabi_udp_recvfrom(P(), h, b, n, ip, port); }
// rc9 UDP deep queues (entries 120..122; agent B's net_abi.c). struct pin_udp_msg
// = struct nsock_udp_msg, struct pin_udp_stats = struct netabi_udp_stats (both checked there).
static int64_t a_net_udp_set_queue(int h, uint32_t d) { NEED(NET_ANY); return netabi_udp_set_queue(P(), h, d); }
static int64_t a_net_udp_recv_batch(int h, void *m, uint32_t n)
{ NEED(NET_ANY); return netabi_udp_recv_batch(P(), h, (struct nsock_udp_msg *)m, n); }
static int a_net_udp_stats(int h, void *o) { NEED(NET_ANY); return netabi_udp_stats(P(), h, (struct netabi_udp_stats *)o); }

// settings: /pinstant/settings.json, a flat object of strings
#define SETTINGS_PATH PIN_DIR "/settings.json"
static int a_sys_setting_get(const char *key, char *value, uint32_t cap)
{
    NEED(PIN_PERM_SYSTEM);
    if (!key || (!value && cap)) return PIN_E_INVAL;
    if (!storage_mounted()) return PIN_E_NOENT;
    size_t n;
    char *js = st_read_file(SETTINGS_PATH, 65536, &n);
    if (!js) return PIN_E_NOENT;
    json_tok_t *t = malloc(sizeof(json_tok_t) * 1024);
    int r = PIN_E_NOENT;
    int nt = t ? json_parse(js, n, t, 1024) : -1;
    if (nt > 0) {
        int v = json_obj_get(js, t, nt, 0, key);
        if (v >= 0 && t[v].type == JSON_STR) r = json_str(js, &t[v], value, cap);
    }
    free(t);
    free(js);
    return r;
}
static int a_sys_setting_set(const char *key, const char *value)
{
    NEED(PIN_PERM_SYSTEM);
    if (!key || !value || strlen(key) > 64 || strlen(value) > 255) return PIN_E_INVAL;
    if (storage_state() != CARD_READY) return PIN_E_ACCES;
    size_t n = 0;
    char *js = st_read_file(SETTINGS_PATH, 65536, &n);
    json_tok_t *t = malloc(sizeof(json_tok_t) * 1024);
    char *o = malloc(70000);
    if (!t || !o) { free(js); free(t); free(o); return PIN_E_NOMEM; }
    size_t k = 0;
    char e1[140], e2[560];
    k += (size_t)snprintf(o + k, 70000 - k, "{");
    int nt = js ? json_parse(js, n, t, 1024) : -1;
    int first = 1;
    if (nt > 0 && t[0].type == JSON_OBJ) {
        int i = 1;
        for (int m = 0; m < t[0].size; m++) {
            int kk = i, vv = i + 1;
            i = json_next(t, nt, vv);
            if (json_streq(js, &t[kk], key) || t[vv].type != JSON_STR) continue;
            char kb[72], vb[260];
            json_str(js, &t[kk], kb, sizeof kb);
            json_str(js, &t[vv], vb, sizeof vb);
            json_escape(e1, sizeof e1, kb);
            json_escape(e2, sizeof e2, vb);
            k += (size_t)snprintf(o + k, 70000 - k, "%s\n %s: %s", first ? "" : ",", e1, e2);
            first = 0;
        }
    }
    json_escape(e1, sizeof e1, key);
    json_escape(e2, sizeof e2, value);
    k += (size_t)snprintf(o + k, 70000 - k, "%s\n %s: %s\n}\n", first ? "" : ",", e1, e2);
    int r = st_write_atomic(SETTINGS_PATH, o, k) == FR_OK ? 0 : PIN_E_IO;
    free(js); free(t); free(o);
    return r;
}

static void __attribute__((noreturn)) a_sys_reboot(uint32_t how)
{
    if (!(P()->perms & PIN_PERM_SYSTEM)) prog_exit(P(), PIN_E_ACCES);
    st_log("abi: reboot requested by %s", P()->id);
    scrsave_wake_for_shell(P());                      // agent D: a screensaver parked under the shell's slice goes first
    // The save-first stop (safestop.h): a game held in memory is written to
    // the card before the reset. It starts at this program's pause point.
    safestop_request_stop(how == PIN_REBOOT_POWEROFF ? SAFESTOP_POWEROFF : SAFESTOP_RESTART, 0);
    while (safestop_pending()) prog_pause_point(P());
    prog_exit(P(), 0);                                // "Go back" after a failed save: this call can't return, so the shell starts again
    for (;;) ;
}

static int a_time_set_utc(int64_t unix_us, int quality)
{
    (void)quality;
    NEED(PIN_PERM_SYSTEM);
    st_set_wall_time(unix_us / 1000000);
    return 0;
}

// -------------------------------------------------------- overlay tab ---
// Data side only (6c/6d): the kernel keeps a copy of the app's tab; the
// overlay that draws it and raises PIN_EV_OVERLAY_* comes later.
static void ov_copy_item(struct ov_item *d, const struct pin_overlay_item *s)
{
    d->id = s->id; d->kind = s->kind; d->flags = s->flags;
    d->value = s->value; d->min = s->min; d->max = s->max; d->step = s->step;
    snprintf(d->label, sizeof d->label, "%s", s->label ? s->label : "");
    snprintf(d->text, sizeof d->text, "%s", s->text ? s->text : "");
}

static int a_overlay_set(const char *title, const struct pin_overlay_item *items, uint32_t count)
{
    struct prog *p = P();
    if (count > PIN_OVERLAY_MAX_ITEMS || (count && !items)) return PIN_E_INVAL;
    for (uint32_t i = 0; i < count; i++) {
        if (items[i].id == 0 || items[i].id > 65535 || items[i].kind < PIN_OVI_BUTTON || items[i].kind > PIN_OVI_HEADER)
            return PIN_E_INVAL;
        if (items[i].kind == PIN_OVI_SLOTS && (items[i].max < 1 || items[i].max > 16)) return PIN_E_INVAL;
        for (uint32_t j = 0; j < i; j++) if (items[j].id == items[i].id) return PIN_E_INVAL;
    }
    struct ov_tab *t = p->ov;
    if (!count) { if (t) { for (int i = 0; i < PIN_OVERLAY_MAX_ITEMS * 16; i++) free(t->thumb[i]); free(t); p->ov = 0; } return 0; }
    if (!t && !(t = p->ov = calloc(1, sizeof *t))) return PIN_E_NOMEM;
    snprintf(t->title, sizeof t->title, "%s", title ? title : p->id);
    t->count = count;
    for (uint32_t i = 0; i < count; i++) ov_copy_item(&t->items[i], &items[i]);
    t->gen++;
    return 0;
}

static int a_overlay_update(const struct pin_overlay_item *item)
{
    struct ov_tab *t = P()->ov;
    if (!item) return PIN_E_INVAL;
    if (!t) return PIN_E_NOENT;
    for (uint32_t i = 0; i < t->count; i++)
        if (t->items[i].id == item->id) {
            if (item->kind != t->items[i].kind) return PIN_E_INVAL;
            ov_copy_item(&t->items[i], item);
            t->gen++;
            return 0;
        }
    return PIN_E_NOENT;
}

static int a_overlay_slot_image(uint32_t item_id, uint32_t slot, const void *px, uint32_t w, uint32_t h, uint32_t stride)
{
    struct ov_tab *t = P()->ov;
    if (!t) return PIN_E_NOENT;
    uint32_t i = 0;
    while (i < t->count && t->items[i].id != item_id) i++;
    if (i == t->count || t->items[i].kind != PIN_OVI_SLOTS) return PIN_E_NOENT;
    if (slot >= (uint32_t)t->items[i].max) return PIN_E_INVAL;
    uint32_t **th = &t->thumb[i * 16 + slot];
    free(*th); *th = 0;
    if (!px) { t->gen++; return 0; }
    if (!w || !h || w > 4096 || h > 4096 || stride < w * 4) return PIN_E_INVAL;
    // nearest-neighbour fit into 320x180 (aspect kept); header word = w | h << 16
    uint32_t tw = 320, tht = 180;
    if ((uint64_t)w * 180 > (uint64_t)h * 320) tht = (uint32_t)((uint64_t)h * 320 / w); else tw = (uint32_t)((uint64_t)w * 180 / h);
    if (!tw) tw = 1;
    if (!tht) tht = 1;
    uint32_t *o = malloc((1 + (size_t)tw * tht) * 4);
    if (!o) return PIN_E_NOMEM;
    o[0] = tw | tht << 16;
    for (uint32_t y = 0; y < tht; y++) {
        const uint32_t *row = (const uint32_t *)((const char *)px + (size_t)(y * h / tht) * stride);
        for (uint32_t x = 0; x < tw; x++) o[1 + y * tw + x] = row[x * w / tw] | 0xFF000000u;
    }
    *th = o;
    t->gen++;
    return 0;
}

// ------------------------------------------------ gamepads (rc4) ---
// (agent E, for agent F's rc4 entry 73: the table needs it before rc5's.)
static int a_input_pad(uint32_t slot, struct pin_pad_state *o)
{
    if (slot >= PIN_INPUT_PLAYERS || !o) return PIN_E_INVAL;
    memset(o, 0, sizeof *o);
    struct prog *p=P();
    if (p && live_overlay_input_owned(p)) return 0;
    if (!p || bgsched_is_bg(p) || (loader_front(0)!=p->slot && !duo_is(p)) || loader_overlay_active()) return PIN_E_ACCES;
    if (p->app_type != PIN_APP_SHELL) {
        poll_input(p);
        o->buttons=route(p)->buttons[slot] & ~OSKEY_PAD_MASK;
        memcpy(o->axis,route(p)->axis[slot],sizeof o->axis);
        if (p->input_flags & PIN_INPUT_F_PAD_DEADZONE) for (int i = 0; i < PIN_PAD_AXES; i++) o->axis[i] = (int16_t)pad_deadzone(p, (unsigned)i, o->axis[i]);
        o->kind=route(p)->kind[slot]; o->source=route(p)->source[slot];
        o->_pad[0]=(uint16_t)(slot+1); // logical player; no physical identity in game ABI
        return 0;
    }
#if USE_PADS
    struct pad_state ps;
    if (gamepad_state((int)slot, &ps) == 0) {
        o->buttons = ps.buttons & ~OSKEY_PAD_MASK;
        for (int i = 0; i < PIN_PAD_AXES; i++)
            o->axis[i] = (p->input_flags & PIN_INPUT_F_PAD_DEADZONE) ? (int16_t)pad_deadzone(p, (unsigned)i, ps.axis[i]) : ps.axis[i];
        o->kind = ps.kind; o->vid = ps.vid; o->pid = ps.pid;
        int src = gamepad_source((int)slot);              // PAD_SRC_* = PIN_DEV_SOURCE_*
        o->source = (uint16_t)(src < 0 ? 0 : src);
        o->_pad[0] = (uint16_t)inputdev_pad_player((int)slot);
        o->_pad[1] = (uint16_t)inputdev_pad_id((int)slot);
    }
#endif
    return 0;
}

// ---------------------------------------- music visualisers (rc18) ---
// Any program, any core: the analysis runs here, on the caller's core, from
// the tap's ring (audio_viz.c); the mixer is never waited for.
static int a_audio_viz_read(struct pin_audio_viz *out)
{
    struct prog *p = P();
    if (!p || !media_range_ok(p, out, sizeof *out) || out->size != sizeof *out) return PIN_E_INVAL;
    static uint64_t last_us;
    static struct audio_viz_result r;
    uint64_t now = us_now();
    double dt = last_us && now > last_us ? (double)(now - last_us) / 1e6 : 0;
    last_us = now;
    audio_viz_analyse(&r, dt);
    static uint64_t said_us;                         // a line every 10 s while read: what the tap sees
    if (now - said_us >= 10000000ULL) {
        said_us = now;
        st_log("audio_viz: %s read, tap %s, %llu frames stored, level %u/10000%s%s, master %d%s", p->id,
               audio_viz_active() ? "copying" : "idle", (unsigned long long)audio_viz_frames(), (unsigned)(r.level * 10000.0f),
               r.flags & AUDIO_VIZ_SILENT ? " silent" : "", r.flags & AUDIO_VIZ_STALE ? " stale" : "",
               audio_master(), audio_muted() ? " muted" : "");
    }
    struct pin_media_status st;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    int have = media_get(0, &st, now) == 0 && media_active_app();
    out->seq = r.seq;
    out->flags = r.flags | (have && st.state == PIN_MEDIA_PLAYING ? PIN_AUDIO_VIZ_PLAYING : 0);
    out->media_state = have ? st.state : 0;
    out->position_ms = have ? st.position_ms : 0;
    out->rate = VIZ_RATE;
    out->level = r.level;
    memcpy(out->fft, r.fft, sizeof out->fft);
    memcpy(out->wave, r.wave, sizeof out->wave);
    memset(out->_reserved, 0, sizeof out->_reserved);
    return 0;
}

// --------------------------------------------- remote tools (rc5) ---
static int a_input_player(uint32_t player, struct pin_player_state *out)
{
    struct prog *p = P();
    if (!p || bgsched_is_bg(p) || p->state != PROG_RUNNING ||
        (loader_front(0) != p->slot && !duo_is(p)) || (loader_overlay_active() && !live_overlay_input_owned(p))) return PIN_E_ACCES;
    if (player >= PIN_INPUT_PLAYERS || !prog_range_ok(p, out, sizeof *out) ||
        out->size < sizeof *out) return PIN_E_INVAL;
    if (live_overlay_input_owned(p)) {
        memset(out, 0, sizeof *out);
        out->size = sizeof *out;
        return 0;
    }
    if (p->app_type != PIN_APP_SHELL) poll_input(p);
    struct input_player_state snapshot;
    _Static_assert(sizeof snapshot == sizeof *out, "player backend wire size");
    int r;
    if (duo_is(p)) {                                 // a Duo copy: its player 0 is OS player (copy + 1); no others
        int os = duo_os_player(duo_player_base(p), player);
        if (os < 0) { memset(&snapshot, 0, sizeof snapshot); snapshot.size = sizeof snapshot; r = 0; }
        else r = inputdev_player((uint32_t)os, &snapshot);
    } else r = inputdev_player(player, &snapshot);
    if (!r) {
        if (p->app_type != PIN_APP_SHELL) legacy_input_visible(route(p),player,&snapshot,media_serial()!=0);
        oskey_strip_map(snapshot.keys);              // oskeys.h
        snapshot.buttons &= ~OSKEY_PAD_MASK;
        memcpy(out, &snapshot, sizeof *out);
    }
    return r;
}

// (agent E) The dashboard's Settings > Remote tools, over agent B's
// accessors in src/net/remote.c. Permission "system".
static int a_remote_status(struct pin_remote_status *o)
{
    NEED(PIN_PERM_SYSTEM);
    if (!o) return PIN_E_INVAL;
#if USE_REMOTE
    struct pin_remote_info ri;
    remote_shell_info(&ri);
    memset(o, 0, sizeof *o);
    o->size = sizeof *o;
    o->flags = (ri.enabled ? PIN_REMOTE_ENABLED : 0) | (ri.listening ? PIN_REMOTE_LISTENING : 0) |
               (remote_devmode_forced() ? PIN_REMOTE_FORCED : 0);       // (agent C) developer mode
    o->port = (uint16_t)ri.port;
    o->n_paired = (uint16_t)ri.n_paired;
    o->code_expires_s = ri.pairing_code[0] ? ri.code_expires_s : 0;
    memcpy(o->pairing_code, ri.pairing_code, sizeof o->pairing_code);
    o->pairing_code[7] = 0;
    unsigned a, b, c, d;
    if (sscanf(ri.ip, "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
        o->ipv4[0] = (uint8_t)a; o->ipv4[1] = (uint8_t)b; o->ipv4[2] = (uint8_t)c; o->ipv4[3] = (uint8_t)d;
    }
    return 0;
#else
    return PIN_E_NOSYS;
#endif
}
static int a_remote_set_enabled(uint32_t on)
{
    NEED(PIN_PERM_SYSTEM);
#if USE_REMOTE
    return remote_set_enabled(on != 0) == 0 ? 0 : PIN_E_IO;
#else
    (void)on;
    return PIN_E_NOSYS;
#endif
}
static int a_remote_client(uint32_t i, struct pin_remote_client *o)
{
    NEED(PIN_PERM_SYSTEM);
    if (!o) return PIN_E_INVAL;
#if USE_REMOTE
    struct pin_remote_pc pc;
    if (i > 1000 || remote_shell_pc((int)i, &pc)) return PIN_E_NOENT;
    memset(o, 0, sizeof *o);
    snprintf(o->id, sizeof o->id, "%s", pc.id);
    snprintf(o->name, sizeof o->name, "%s", pc.name);
    o->paired_unix_s = pc.paired;
    o->last_seen_unix_s = pc.last_seen;
    return 0;
#else
    (void)i;
    return PIN_E_NOSYS;
#endif
}
// rc7 (agent E): the BCM2711 hardware RNG (rng.c), any program.
static int a_sys_random(void *buf, uint32_t n)
{
    if (!buf || n > 65536) return PIN_E_INVAL;
    if (!n) return 0;
    int r = rng_read(buf, n);              // agent C: never waits for the warm-up after boot
    return r == RNG_NOT_READY ? PIN_E_AGAIN : r ? PIN_E_IO : (int)n;
}

// rc7 entries not implemented yet: suspend to disk (agent A,
// docs/suspend-design.md) and storage management (agent E). PIN_E_NOSYS
// until they land, so the table never holds NULL.
// suspend_mode (rc7, agent A): IMAGE / NONE now; STATE needs suspend_write
// (not yet), so it is refused and the kernel image stays in use.
static int a_suspend_mode(uint32_t m, uint32_t f)
{
    (void)f;
    struct prog *p = P();
    if (p->slot != SLOT_GAME) return PIN_E_ACCES;
    if (m == PIN_SUSPEND_IMAGE || m == PIN_SUSPEND_NONE) { p->susp_mode = (int)m; return 0; }
    if (m == PIN_SUSPEND_STATE) return PIN_E_NOSYS;
    return PIN_E_INVAL;
}
static int64_t a_suspend_write(const void *b, uint64_t n) { (void)b; (void)n; return PIN_E_NOSYS; }
static int a_suspend_thumb(const void *x, uint32_t w, uint32_t h, uint32_t st) { (void)x; (void)w; (void)h; (void)st; return PIN_E_NOSYS; }
static int a_suspend_done(int st) { (void)st; return PIN_E_NOSYS; }
static int64_t a_suspend_read(void *b, uint64_t n, uint64_t off) { (void)b; (void)n; (void)off; return PIN_E_NOSYS; }
static int a_suspend_info(struct pin_suspend_info *o) { (void)o; return PIN_E_NOSYS; }
extern struct prog progs[SLOT_COUNT];
// Every suspended game: the one held in RAM first, then the card's newest
// first (applife_suspend_list). -> total count; out may be 0 to count.
// (also core 0's, for a worker request: wreq_sys.c, with its own items and L_FS held)
int abi_suspend_list_fill(struct applife_susp *items, int cap, struct pin_suspend_entry *o, uint32_t max, uint32_t first)
{
    int n = suspend_scan(items, cap);
    const struct prog *g = &progs[SLOT_GAME];
    const char *ram = g->state == PROG_SUSPENDED ? suspend_key(g) : 0;
    int total = applife_suspend_list(items, n, ram, 0, 0, 0);   // merged and sorted in place
    for (uint32_t i = 0; i < max && first + i < (uint32_t)total; i++) {
        const struct applife_susp *s = &items[first + i];
        struct pin_suspend_entry *e = &o[i];
        memset(e, 0, sizeof *e);
        snprintf(e->id, sizeof e->id, "%s", s->id);
        e->kind = PIN_SUSPEND_IMAGE;
        e->valid = (uint32_t)s->valid;
        e->reason = (uint32_t)s->reason;
        e->in_ram = (uint32_t)s->in_ram;
        e->bytes = s->bytes;
        e->created_unix_us = s->created_us;
        e->_reserved[0] = s->saves_changed ? 1u : 0u;   // rc9 proposal: flags, PIN_SUSPEND_F_SAVES_CHANGED 1
        if (liveview_still_exists(s->id)) e->_reserved[0] |= PIN_SUSPEND_F_STILL;   // agent D: PLV1 still_read has its last frame
    }
    return total;
}
static int a_app_suspend_list(struct pin_suspend_entry *o, uint32_t max, uint32_t first)
{
    NEED(PIN_PERM_APPS_MANAGE);
    if (max && !o) return PIN_E_INVAL;
    static struct applife_susp items[ABI_SUSP_CAP + 1];   // + 1: the game held in RAM only
    return abi_suspend_list_fill(items, ABI_SUSP_CAP, o, max, first);
}
extern struct prog progs[SLOT_COUNT];
static int a_app_resume_id(const char *id)          // from RAM or the card; a game in the way goes to the card first
{
    struct prog *p = P();
    NEED(PIN_PERM_APPS_MANAGE);
    if (p->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (!id || !id[0] || strchr(id, '/') || strchr(id, '\\')) return PIN_E_INVAL;
    const struct prog *g = &progs[SLOT_GAME];
    int in_ram = g->state == PROG_SUSPENDED && !strcmp(suspend_key(g), id);
    if (!in_ram && !suspend_exists(id)) return PIN_E_NOENT;
    scrsave_wake_for_shell(p);                        // agent D
    if (in_ram) {
        if (loader_request_resume()) return PIN_E_BUSY;
        return shell_handover(p);
    }
    int sw = loader_make_room(id, 0);
    if (sw) {
        show_planes(p);
        if (sw < 0) return sw;
    }
    if (loader_request_launch(id, 0)) return PIN_E_BUSY;   // loader_run restores it from the card
    return shell_handover(p);
}
// The shell downloaded a cloud snapshot to <card>/pinstant/suspend/<id>/cloud.pss
// (PIN_ROOT_CARD, sha256 checked against the store): make it the game's card
// snapshot. 0, NOENT (no download / game not installed), BUSY (the game is in
// RAM or running), INVAL (damaged), NOSYS (another kernel build), NOSPC.
static int a_app_suspend_import(const char *id)
{
    NEED(PIN_PERM_APPS_MANAGE);
    if (!id || !id[0] || strchr(id, '/') || strchr(id, 92 /* backslash */) || strchr(id, ':')) return PIN_E_INVAL;
    if (games_find(id) < 0) return PIN_E_NOENT;
    const struct prog *g = &progs[SLOT_GAME];
    if (g->state != PROG_FREE && g->state != PROG_EXITED && (!strcmp(g->id, id) || !strcmp(suspend_key(g), id)))
        return PIN_E_BUSY;                           // its RAM copy or the running game would overwrite it
    int r = suspend_import(id);
    return r == 0 ? 0 : r == -1 ? PIN_E_NOENT : r == -3 ? PIN_E_NOSYS : r == -4 ? PIN_E_NOSPC : PIN_E_INVAL;
}

// rc7 storage management (agent E, appmgr.c): Settings > Storage.
extern struct prog progs[SLOT_COUNT];
int appmgr_app_in_use(const char *id)          // running in any slot, or suspended (RAM or card)
{
    for (int i = 0; i < SLOT_COUNT; i++) {
        const struct prog *q = &progs[i];
        if (q->state == PROG_FREE || q->state == PROG_EXITED) continue;
        if (!strcmp(q->id, id)) return 1;
        if (i == SLOT_GAME && q->state == PROG_SUSPENDED && !strcmp(suspend_key(q), id)) return 1;
    }
    return suspend_exists(id);
}
static int a_app_suspend_delete(const char *id)  // drops the RAM and the card snapshot
{
    NEED(PIN_PERM_APPS_MANAGE);
    if (!id || !id[0] || strchr(id, '/') || strchr(id, '\\')) return PIN_E_INVAL;
    int found = 0;
    const struct prog *g = &progs[SLOT_GAME];
    if (g->state == PROG_SUSPENDED && !strcmp(suspend_key(g), id)) { loader_kill_suspended(); found = 1; }
    char d[160];
    snprintf(d, sizeof d, SUSPEND_DIR "/%s", id);
    if (storage_mounted() && st_exists(d)) { suspend_delete(id); found = 1; }
    if (found) { appmgr_forget(id); st_log("abi: deleted the suspended %s", id); }
    return found ? 0 : PIN_E_NOENT;
}
// rc13: both privileges are required; never inspect an out pointer first.
static int migration_access(void)
{
    const struct prog *p = P();
    const uint64_t need = PIN_PERM_STORAGE_ALL | PIN_PERM_SYSTEM;
    return p && (p->perms & need) == need;
}
static int a_storage_migration_plan(uint32_t options, struct pin_storage_migration *out)
{
    if (!migration_access()) return PIN_E_ACCES;
    if (!prog_range_ok(P(), out, sizeof *out) || out->size < sizeof *out) return PIN_E_INVAL;
    return sdmigrate_plan(options, out);
}
static int a_storage_migration_start(uint64_t token, uint32_t flags)
{
    if (!migration_access()) return PIN_E_ACCES;
    return sdmigrate_start(token, flags);
}
static int a_storage_migration_status(struct pin_storage_migration *out)
{
    if (!migration_access()) return PIN_E_ACCES;
    if (!prog_range_ok(P(), out, sizeof *out) || out->size < sizeof *out) return PIN_E_INVAL;
    return sdmigrate_status(out);
}

static int a_storage_device(uint32_t i, struct pin_storage_device *o) { NEED(PIN_PERM_APPS_MANAGE); return appmgr_device(i, o); }
static int a_app_usage(const char *id, struct pin_app_usage *o) { NEED(PIN_PERM_APPS_MANAGE); return appmgr_usage(id, o); }
static int a_app_uninstall(const char *id, uint32_t f) { NEED(PIN_PERM_APPS_MANAGE); return appmgr_uninstall(id, f); }
static int a_app_move(const char *id, uint32_t d) { NEED(PIN_PERM_APPS_MANAGE); return appmgr_move(id, d); }
static int a_app_clear_saves(const char *id) { NEED(PIN_PERM_APPS_MANAGE); return appmgr_clear_saves(id); }
static int a_job_status(struct pin_job_status *o) { NEED(PIN_PERM_APPS_MANAGE); return appmgr_job(o); }
// rc7 screensavers (agent F's scrsave.c; entries merged by agent E).
static int a_screensaver_run(const char *id)
{
    struct prog *p = P();
    NEED(PIN_PERM_APPS_MANAGE);
    if (p->slot != SLOT_SHELL) return PIN_E_ACCES;
    return scrsave_run(p, id, 1);                     // returns once it has ended (as the idle launch)
}
static int a_screensaver_inhibit(uint32_t on)
{
    struct prog *p = P();
    if (p->slot != SLOT_SHELL) return PIN_E_ACCES;
    scrsave_inhibit(p, on != 0);
    return 0;
}
// rc7 (agent E): keyboard or pad used last, for button hints (usbhid.c).
static int a_input_last_device(int32_t *pad_kind)
{
    int k = 0, d = input_last_device(&k);
    if (pad_kind) *pad_kind = k;
    return d ? PIN_INPUT_PAD : PIN_INPUT_KEYBOARD;
}

#ifdef PIN_REQUEST_CHECK
// rc9 proposal (agent A, docs/app-lifecycle-abi.patch): the app asks to end
// or to be suspended, exactly like the mini-dash's Quit / Suspend (loader.c).
static int a_sys_request_quit(uint32_t flags) { return loader_app_request_quit(P(), flags); }
static int a_sys_request_suspend(uint32_t flags) { return loader_app_request_suspend(P(), flags); }
#endif
// "I'm loading": up to ms (capped at 30 s) without heartbeats is not a hang (watch.c).
static int a_sys_loading(uint32_t ms) { return (int)watch_loading(P(), ms); }
static int a_app_suspend_to_card(void)                 // the dashboard's "Suspend" for a game held in RAM
{
    struct prog *p = P();
    NEED(PIN_PERM_APPS_MANAGE);
    if (p->slot != SLOT_SHELL) return PIN_E_ACCES;
    scrsave_wake_for_shell(p);                        // agent D: the progress card needs the screen
    int r = loader_suspend_to_card();
    if (r != 1) show_planes(p);                       // the shell's display back after the progress card
    return r == 1 ? PIN_E_NOENT : r < 0 ? PIN_E_NOSUSPEND_K : 0;
}

// sys_open_page (rc6, any app): open agent G's mini-dash (sysui) on a page.
// Weak: a kernel without the mini-dash answers PIN_E_NOSYS. The program is
// told about the focus change. Blocking programs also pause.
// Wi-Fi opens as the panel's only page: Back returns to the program.
void sysui_overlay_open_page(int page) __attribute__((weak));

static int a_sys_open_page(uint32_t page)
{
    if (page != PIN_SYSPAGE_HOME && page != PIN_SYSPAGE_WIFI) return PIN_E_INVAL;
    if (!sysui_overlay_open_page) return PIN_E_NOSYS;
    sysui_overlay_open_page((int)page);
    return 0;
}
static int a_remote_revoke(const char *id)
{
    NEED(PIN_PERM_SYSTEM);
    if (!id) return PIN_E_INVAL;
#if USE_REMOTE
    return remote_revoke(id) == 0 ? 0 : PIN_E_NOENT;
#else
    return PIN_E_NOSYS;
#endif
}

// ---- entries 98..111 of the merged SDK header (rc8): the kernel's
// pin_abi.h keeps the rc7 layout, so they follow the struct in ext[], in
// the order of bgsched.h ABI_EXT_* (agent E; see the header's KERNEL COPY note).
static long a_ext_denied(void) { return PIN_E_ACCES; }
__attribute__((unused)) static long a_ext_nosys(void) { return PIN_E_NOSYS; }
#if USE_VDEC
// agent H: the HEVC decoder (rc9 116..119), src/kernel/vdec/vdec_abi.c
static int vdec_bo(void *prog, uint32_t h, uint64_t *phys, uint64_t *size)
{
    struct prog_bo *b = bo_get((struct prog *)prog, h);
    if (!b) return -1;
    *phys = b->bo.offset;
    *size = b->bo.size;
    return 0;
}
static int a_vdec_open(uint32_t codec, uint32_t w, uint32_t h) { return vdec_abi_open(P(), codec, w, h); }
static int a_vdec_close(void) { return vdec_abi_close(P()); }
static int a_vdec_submit(const struct pin_vdec_job *j) { return vdec_abi_submit(P(), j, vdec_bo); }
static int a_vdec_poll(uint32_t *p1, uint32_t *p2) { return vdec_abi_poll(P(), p1, p2); }
#endif
static int a_theme_get(void *t) { return guest_abi_theme_get(t); }
static int a_toast(const void *t) { return toast_abi(P(), t); }
static int a_route_take(char *route, uint32_t rn, char *arg, uint32_t an)
{
    if (P()->slot != SLOT_SHELL) return PIN_E_ACCES;
    return toast_abi_route_take(route, rn, arg, an);
}
static int a_req_quit(uint32_t flags) { return loader_app_request_quit(P(), flags); }
static int a_req_suspend(uint32_t flags) { return loader_app_request_suspend(P(), flags); }
// rc10 123..126: the AAC decoder (aacdec.c on faad2; agent E)
static int a_aac_open(const void *asc, uint32_t n, uint32_t flags, struct pin_aac_info *i) { return aac_abi_open(P(), asc, n, flags, i); }
static int64_t a_aac_decode(int h, const void *pk, uint32_t n, void *pcm, uint32_t cap, struct pin_aac_frame *o)
{ return aac_abi_decode(P(), h, pk, n, pcm, cap, o); }
static int a_aac_reset(int h) { return aac_abi_reset(P(), h); }
static int a_aac_close(int h) { return aac_abi_close(P(), h); }
// rc11 127..140: programs' sounds, voices and streams (audio.c ax_*; agent H,
// docs/audio-streams.md). PCM and rings are the program's own memory.
#if USE_AUDIO
static int in_prog(const struct prog *p, const void *m, uint64_t n)
{
    uint64_t a = (uint64_t)(uintptr_t)m;
    return m && a >= p->base && n <= p->size && a - p->base <= p->size - n;
}
static int a_ax_sound_load(const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f)
{
    if (!f || !in_prog(P(), pcm, bytes)) return PIN_E_INVAL;
    return ax_sound_load(P(), pcm, bytes, f);
}
static int a_ax_sound_load_file(const char *path, uint32_t flags)
{
    // Assets are read from the program's read-only game root, using the same
    // sandbox path validation as fs_open. Fully decode before publishing a sound.
    if (flags) return PIN_E_NOTSUP;
    char fp[300];
    int r = mkpath(P(), PIN_ROOT_GAME, path, fp, sizeof fp, 0);
    if (r) return r;
    FIL f;
    FRESULT fr = f_open(&f, fp, FA_READ);
    if (fr != FR_OK) return map_fr(fr);
    uint64_t n = f_size(&f);
    if (n < 12 || n > (16u << 20)) { f_close(&f); return PIN_E_INVAL; }
    void *data = malloc((size_t)n);
    if (!data) { f_close(&f); return PIN_E_NOMEM; }
    UINT got = 0;
    fr = f_read(&f, data, (UINT)n, &got);
    FRESULT cl = f_close(&f);
    if (fr != FR_OK || cl != FR_OK || got != n) r = PIN_E_IO;
    else r = ax_sound_load_file_memory(P(), data, (uint32_t)n);
    free(data);
    return r;
}
static int a_ax_sound_free(int s) { return ax_sound_free(P(), s); }
static int a_ax_play(int s, const struct pin_voice_cfg *c) { return ax_play(P(), s, c); }
static int a_ax_stream_create(const struct pin_stream_cfg *c)
{
    if (!c || !in_prog(P(), (const void *)(uintptr_t)c->ring, c->ring_bytes) || (c->ring & 15)) return PIN_E_INVAL;
    if (!audio_hw_ok()) return PIN_E_NOSYS;
    return ax_stream_create(P(), c);
}
static int64_t a_ax_stream_write(int v, const void *d, uint32_t n)
{
    if (n && !in_prog(P(), d, n)) return PIN_E_INVAL;
    return ax_stream_write(P(), v, d, n);
}
static int64_t a_ax_stream_queued(int v) { return ax_stream_queued(P(), v); }
static int a_ax_stream_end(int v) { return ax_stream_end(P(), v); }
static int a_ax_stream_flush(int v) { return ax_stream_flush(P(), v); }
static int a_ax_stream_play_buffer(const void *d, uint32_t n, const struct pin_audio_fmt *f, const struct pin_voice_cfg *c)
{
    if (!in_prog(P(), d, n) || ((uintptr_t)d & 3)) return PIN_E_INVAL;
    if (!audio_hw_ok()) return PIN_E_NOSYS;
    return ax_stream_play_buffer(P(), d, n, f, c);
}
static int a_ax_voice_ctl(int v, uint32_t op, int32_t value, uint32_t ramp_ms) { return ax_voice_ctl(P(), v, op, value, ramp_ms); }
static int a_ax_group_set(uint32_t group, uint32_t op, int32_t value, uint32_t ms) { return ax_group_set(P(), group, op, value, ms); }
static int a_ax_voice_state(int v, struct pin_voice_state *o) { return ax_voice_state(P(), v, o); }
static int a_ax_voice_destroy(int v) { return ax_voice_destroy(P(), v); }
static int a_ax_stream_mark(int v, uint32_t kind, uint32_t id) { return ax_stream_mark(P(), v, kind, id); }
// the mixer's flags for p's voices -> PIN_EV_AUDIO_NEED / _DRAINED / _MARK (at its pause points)
static void abi_audio_events(struct prog *p)
{
    struct ax_event e[16];
    int n = ax_take_events(p, e, 16);
    for (int i = 0; i < n; i++)
        abi_event_push_ex(p, e[i].type == AX_EV_NEED ? PIN_EV_AUDIO_NEED : e[i].type == AX_EV_MARK ? PIN_EV_AUDIO_MARK : PIN_EV_AUDIO_DRAINED,
                          e[i].voice & 0xFFFF, e[i].value, e[i].voice, 0);
}
#define AX_ENTRY(f) (void *)(f)
#else
#define AX_ENTRY(f) (void *)a_ext_nosys
#endif
#define ABI_V1_EXT 54                       // 98..151, frozen base98 plus appended entries
_Static_assert(PIN_ABI_SIZE_1_0 == 16 + 8 * 98, "kernel pin_abi.h: the rc7 layout + ext[] (see its KERNEL COPY note)");

// -------------------------------------------------------------- table ---
static const struct { struct pin_abi t; void *ext[ABI_V1_EXT]; } abi_v1x = { .t = {
    .abi_major = 1, .abi_minor = PIN_ABI_MINOR, .size = sizeof(struct pin_abi) + 8 * ABI_V1_EXT,
    .sys_log = a_sys_log, .sys_exit = a_sys_exit, .sys_info = a_sys_info, .sys_yield = a_sys_yield,
    .mem_region = a_mem_region, .mem_cache_clean = a_cache_clean,
    .mem_cache_invalidate = a_cache_inval, .mem_icache_sync = a_icache_sync,
    .gpu_get_param = a_gpu_get_param, .gpu_bo_create = a_gpu_bo_create, .gpu_bo_free = a_gpu_bo_free,
    .gpu_bo_info = a_gpu_bo_info, .gpu_submit_cl = a_gpu_submit_cl, .gpu_submit_tfu = a_gpu_submit_tfu,
    .gpu_submit_csd = a_gpu_submit_csd, .gpu_wait = a_gpu_wait, .gpu_wait_bo = a_gpu_wait_bo,
    .display_info = a_display_info, .display_commit = a_display_commit, .display_wait_vsync = a_display_wait_vsync,
    .event_poll = a_event_poll, .input_keys = a_input_keys,
    .fs_open = a_fs_open, .fs_read = a_fs_read, .fs_write = a_fs_write, .fs_seek = a_fs_seek,
    .fs_sync = a_fs_sync, .fs_close = a_fs_close, .fs_readdir = a_fs_readdir, .fs_stat = a_fs_stat,
    .fs_rename = a_fs_rename, .fs_remove = a_fs_remove, .fs_mkdir = a_fs_mkdir, .fs_info = a_fs_info,
    .time_us = a_time_us, .time_utc = a_time_utc, .time_sleep_us = a_time_sleep_us,
    .audio_open = a_audio_open, .audio_write = a_audio_write, .audio_queued = a_audio_queued,
    .audio_close = a_audio_close,
    .sys_permissions = a_sys_permissions,
    .card_info = a_card_info, .card_format = a_card_format, .card_adopt = a_card_adopt,
    .app_scan = a_app_scan, .app_launch = a_app_launch, .app_suspended = a_app_suspended,
    .app_resume = a_app_resume, .app_quit_suspended = a_app_quit_suspended,
    .net_info = a_net_info, .net_resolve_start = a_net_resolve_start, .net_resolve_result = a_net_resolve_result,
    .net_resolve_cancel = a_net_resolve_cancel, .net_tcp_connect = a_net_tcp_connect, .net_state = a_net_state,
    .net_send = a_net_send, .net_send_space = a_net_send_space, .net_recv = a_net_recv,
    .net_recv_avail = a_net_recv_avail, .net_close = a_net_close, .net_abort = a_net_abort,
    .net_udp_open = a_net_udp_open, .net_udp_sendto = a_net_udp_sendto, .net_udp_recvfrom = a_net_udp_recvfrom,
    .sys_setting_get = a_sys_setting_get, .sys_setting_set = a_sys_setting_set,
    .sys_reboot = a_sys_reboot, .time_set_utc = a_time_set_utc,
    .overlay_set = a_overlay_set, .overlay_update = a_overlay_update, .overlay_slot_image = a_overlay_slot_image,
    .input_pad = a_input_pad,                                                   // rc4
    .remote_status = a_remote_status, .remote_set_enabled = a_remote_set_enabled,  // rc5 (agent E)
    .remote_client = a_remote_client, .remote_revoke = a_remote_revoke,
    .sys_open_page = a_sys_open_page,
    // rc7
    .suspend_mode = a_suspend_mode, .suspend_write = a_suspend_write, .suspend_thumb = a_suspend_thumb,
    .suspend_done = a_suspend_done, .suspend_read = a_suspend_read, .suspend_info = a_suspend_info,
    .app_suspend_list = a_app_suspend_list, .app_resume_id = a_app_resume_id,
    .app_suspend_delete = a_app_suspend_delete, .app_suspend_import = a_app_suspend_import,
    .sys_random = a_sys_random,
    .storage_device = a_storage_device, .app_usage = a_app_usage, .app_uninstall = a_app_uninstall,
    .app_move = a_app_move, .app_clear_saves = a_app_clear_saves, .job_status = a_job_status,
    .input_last_device = a_input_last_device,
    .screensaver_run = a_screensaver_run, .screensaver_inhibit = a_screensaver_inhibit,
#ifdef PIN_REQUEST_CHECK
    .sys_request_quit = a_sys_request_quit, .sys_request_suspend = a_sys_request_suspend,
#endif
}, .ext = {
    (void *)a_theme_get,                      //  98 theme_get (any program)
    (void *)a_ext_denied,                     //  99 micro_badge: microapps only (guest.c)
    (void *)a_ext_denied,                     // 100 micro_notify_at: microapps only
    (void *)a_ext_denied,                     // 101 micro_background: background instances only (bgsched.c)
    (void *)a_toast,                          // 102 toast
    (void *)a_route_take,                     // 103 route_take: shells
    (void *)vinput_abi_create,                // 104..107 virtual input ("input.inject" checked inside)
    (void *)vinput_abi_push,
    (void *)vinput_abi_release,
    (void *)vinput_abi_destroy,
    (void *)a_req_quit,                       // 108 sys_request_quit
    (void *)a_req_suspend,                    // 109 sys_request_suspend
    (void *)a_sys_loading,                    // 110 sys_loading: the app watcher (watch.c)
    (void *)a_app_suspend_to_card,            // 111 app_suspend_to_card (loader.c)
    (void *)pointer_abi_show,                 // 112..115 the OS pointer (agent F, docs/pointer.md)
    (void *)pointer_abi_set_pos,
    (void *)pointer_abi_get,
    (void *)pointer_abi_config,
#if USE_VDEC
    (void *)a_vdec_open,                      // 116..119 vdec_open/close/submit/poll: agent H (src/kernel/vdec)
    (void *)a_vdec_close,
    (void *)a_vdec_submit,
    (void *)a_vdec_poll,
#else
    (void *)a_ext_nosys,                      // 116..119 vdec_*: kernels built without USE_VDEC
    (void *)a_ext_nosys,
    (void *)a_ext_nosys,
    (void *)a_ext_nosys,
#endif
    (void *)a_net_udp_set_queue,              // 120..122 UDP deep queues (net)
    (void *)a_net_udp_recv_batch,
    (void *)a_net_udp_stats,
    (void *)a_aac_open,                       // 123..126 aac_open/decode/reset/close (rc10, aacdec.c)
    (void *)a_aac_decode,
    (void *)a_aac_reset,
    (void *)a_aac_close,
    AX_ENTRY(a_ax_sound_load),                // 127..140 sounds / voices / streams (rc11, audio.c; agent H)
    AX_ENTRY(a_ax_sound_load_file),
    AX_ENTRY(a_ax_sound_free),
    AX_ENTRY(a_ax_play),
    AX_ENTRY(a_ax_stream_create),
    AX_ENTRY(a_ax_stream_write),
    AX_ENTRY(a_ax_stream_queued),
    AX_ENTRY(a_ax_stream_end),
    AX_ENTRY(a_ax_stream_flush),
    AX_ENTRY(a_ax_stream_play_buffer),
    AX_ENTRY(a_ax_voice_ctl),
    AX_ENTRY(a_ax_voice_state),
    AX_ENTRY(a_ax_voice_destroy),
    AX_ENTRY(a_ax_stream_mark),
    (void *)a_media_session_update,           // 141..145 the OS media session (rc12, media.c; agent H)
    (void *)a_media_session_end,
    (void *)a_media_session_get,
    (void *)a_media_command,
    (void *)a_media_command_take,
    (void *)a_storage_migration_plan,       // 146..148 confirmed migration, both privileges
    (void *)a_storage_migration_start,
    (void *)a_storage_migration_status,
    AX_ENTRY(a_ax_group_set),               // 149 per-program audio groups (rc14)
    (void *)a_input_player,                 // 150 foreground assigned-player input (rc15)
    (void *)a_audio_viz_read,               // 151 music visualiser spectrum + waveform (rc18)
} };
#define abi_v1 abi_v1x.t

// Every released major stays here forever (PLATFORM_PLAN.md 6a).
// ---- the same table through the foreground-lock stubs (agent D, fg.h) ----
// For programs once two cores run foreground code: identical layout, every
// slot a stub (abi_stubs.S, generated) that holds L_FG around the real
// function. Built on first use. Not handed to any program yet.
#include "abi_stubs.h"
_Static_assert(ABI_FG_SLOTS == 98 + ABI_V1_EXT, "abi_stubs.h is out of date: run tools/gen_abi_stubs.py");
_Static_assert(ABI_FG_HEAD_BYTES == 16, "the table's first slot is at byte 16");
void *abi_fg_real[ABI_FG_SLOTS];
static struct { struct pin_abi t; void *ext[ABI_V1_EXT]; } abi_v1x_fg;
const struct pin_abi *abi_fg_table(void)
{
    if (!abi_fg_real[0]) {
        void *const *real = (void *const *)((const char *)&abi_v1x + ABI_FG_HEAD_BYTES);
        void **stub = (void **)((char *)&abi_v1x_fg + ABI_FG_HEAD_BYTES);
        memcpy(&abi_v1x_fg, &abi_v1x, ABI_FG_HEAD_BYTES);
        for (int i = 0; i < ABI_FG_SLOTS; i++) { abi_fg_real[i] = real[i]; stub[i] = abi_fg_stubs[i]; }
    }
    return &abi_v1x_fg.t;
}

const struct pin_abi *abi_get_table(uint32_t major, uint32_t min_size)
{
    if (major == 1 && min_size <= sizeof abi_v1x) return duo_tables() ? abi_fg_table() : &abi_v1;   // Duo: every call under L_FG
    return 0;
}
static int debug_nav_shell(void)
{
    struct prog *p=P();
    return p&&p->slot==SLOT_SHELL&&(p->perms&PIN_PERM_SYSTEM)&&(p->perms&PIN_PERM_APPS_MANAGE)&&
        p->state==PROG_RUNNING&&loader_front(0)==SLOT_SHELL&&!loader_overlay_active();
}
static int a_debug_nav_take(struct pin_debug_nav_cmd *out)
{
    if(!debug_nav_shell())return PIN_E_ACCES;
    if(!prog_range_ok(P(),out,sizeof *out)||out->size<sizeof *out)return PIN_E_INVAL;
#if USE_REMOTE
    return remote_debug_nav_take(out);
#else
    return PIN_E_NOSYS;
#endif
}
static int a_debug_nav_report(uint32_t serial,int result)
{
    if(!debug_nav_shell())return PIN_E_ACCES;
#if USE_REMOTE
    return remote_debug_nav_report(serial,result);
#else
    (void)serial;(void)result;return PIN_E_NOSYS;
#endif
}
static const struct pin_debug_nav_api debug_nav_api={PIN_DEBUG_NAV_ABI,0,sizeof debug_nav_api,0,a_debug_nav_take,a_debug_nav_report};
/* PUI1 lives beside ABI1, not in its released table. The foreground app may
 * render semantic widgets into its own CPU buffer or scanout BO. Copy all
 * descriptors before drawing so another app thread cannot mutate the layout. */
_Static_assert(sizeof(struct pin_ui_item)==284,"PUI1 item wire layout");
_Static_assert(sizeof(struct pin_ui_frame)==40,"PUI1 frame wire layout");
_Static_assert(sizeof(struct pin_ui_text_request)==300,"PUI1 text request layout");
_Static_assert(sizeof(struct pin_ui_text_result)==132,"PUI1 text result layout");
static int native_ui_foreground(struct prog *p)
{
    if(!p||p->state!=PROG_RUNNING||bgsched_is_bg(p)||loader_front(0)!=p->slot)return 0;
    unsigned core=chore_core_id();
    return core<=1 && (!chore_moved||core==1);
}
static int native_ui_canvas_owned(struct prog *p,const void *mem,uint64_t n)
{
    if(!mem||((uintptr_t)mem&3)||!n)return 0;
    if(prog_range_ok(p,mem,n))return 1;
    if(!p->bos)return 0;
    uint64_t a=(uintptr_t)mem;
    for(int i=0;i<PROG_MAX_BOS;i++){
        const struct prog_bo *bo=&p->bos[i];uint64_t base=(uintptr_t)bo->bo.map;
        if(bo->handle&&(bo->flags&PIN_BO_SCANOUT)&&base&&a>=base&&n<=bo->bo.size&&a-base<=bo->bo.size-n)return 1;
    }
    return 0;
}
static struct pin_ui_item native_ui_items[PIN_UI_MAX_ITEMS];
static int native_ui_render_busy;
static int a_native_ui_render(const struct pin_ui_frame *in)
{
    struct prog *p=P();if(!native_ui_foreground(p))return PIN_E_ACCES;
    if(loader_overlay_active()||native_ui_render_busy)return PIN_E_BUSY;
    if(!prog_range_ok(p,in,sizeof *in))return PIN_E_INVAL;
    struct pin_ui_frame f=*in;
    if(f.size<sizeof f||!f.width||!f.height||f.width>PIN_UI_MAX_W||f.height>PIN_UI_MAX_H||
       f.stride<f.width||f.stride>PIN_UI_MAX_STRIDE||f.count>PIN_UI_MAX_ITEMS||f.flags&~PIN_UI_FRAME_CLEAR)return PIN_E_INVAL;
    if(!native_ui_canvas_owned(p,f.pixels,(uint64_t)f.stride*f.height*4))return PIN_E_INVAL;
    if(f.count&&!prog_range_ok(p,f.items,(uint64_t)f.count*sizeof *f.items))return PIN_E_INVAL;
    native_ui_render_busy=1;
    if(f.count)memcpy(native_ui_items,f.items,(size_t)f.count*sizeof *f.items);
    f.items=native_ui_items;
    struct guest_theme theme={.size=sizeof theme};
    int rc=guest_abi_theme_get(&theme);
    if(!rc)rc=native_ui_render_canvas(&f,&theme);
    native_ui_render_busy=0;return rc;
}
static int a_native_ui_text_open(const struct pin_ui_text_request *in)
{
    struct prog *p=P();if(!native_ui_foreground(p))return PIN_E_ACCES;
    if(!prog_range_ok(p,in,sizeof *in))return PIN_E_INVAL;
    struct pin_ui_text_request r=*in;
    int rc=PIN_E_INVAL;
    if(r.size>=sizeof r&&r.max_len&&r.max_len<=PIN_UI_TEXT_MAX&&!(r.flags&~(PIN_UI_TEXT_FORCE_KEYBOARD|PIN_UI_TEXT_SECRET))&&
       memchr(r.title,0,sizeof r.title)&&memchr(r.prompt,0,sizeof r.prompt)&&memchr(r.initial,0,sizeof r.initial)&&strlen(r.initial)<=r.max_len)
        rc=native_ui_text_open(p,&r);
    volatile unsigned char *wipe=(volatile unsigned char *)&r;for(size_t i=0;i<sizeof r;i++)wipe[i]=0;
    return rc;
}
static int a_native_ui_text_take(struct pin_ui_text_result *out)
{
    struct prog *p=P();if(!native_ui_foreground(p))return PIN_E_ACCES;
    if(!prog_range_ok(p,out,sizeof *out)||out->size<sizeof *out)return PIN_E_INVAL;
    struct pin_ui_text_result r={.size=sizeof r};int rc=native_ui_text_take(p,&r);
    if(rc>0)memcpy(out,&r,sizeof r);
    volatile unsigned char *wipe=(volatile unsigned char *)&r;for(size_t i=0;i<sizeof r;i++)wipe[i]=0;
    return rc;
}
static int a_native_ui_keyboard_present(void){return native_ui_foreground(P())?native_ui_keyboard_present():PIN_E_ACCES;}
static const struct pin_native_ui_api native_ui_api={PIN_NATIVE_UI_ABI,0,sizeof native_ui_api,0,a_native_ui_render,a_native_ui_text_open,a_native_ui_text_take,a_native_ui_keyboard_present};
/* PCT1 is independent of ABI1 and PUI1. All input/output memory is owned by
 * the current foreground SLOT_GAME main thread. The kernel model copies it. */
// ------------------------------------------------ live view (PLV1, agent D) ---
// pin_live_view.h: the shell's side table for a held game's picture (hvs.c's
// view set), its sound (the mixer's per-owner filter) and the last-frame
// stills of suspended games (liveview.c). docs/live-view.md.
static int live_id_ok(const char *id)
{
    return id && id[0] && strlen(id) < 72 && !strchr(id, '/') && !strchr(id, 92 /* backslash */) &&
           !strchr(id, ':') && strcmp(id, ".") && strcmp(id, "..");
}
static const struct prog *live_game(void)           // the game held in memory
{
    const struct prog *g = &progs[SLOT_GAME];
    return g->state == PROG_SUSPENDED ? g : 0;
}
static int a_live_info(struct pin_live_info *o)
{
    struct prog *p = P();
    if (!p || p->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (!o) return PIN_E_INVAL;
    uint32_t want = o->size;
    struct pin_live_info t;
    memset(&t, 0, sizeof t);
    const struct prog *g = live_game();
    if (g) {
        const char *key = suspend_key(g);
        t.state = liverun_is(g) ? PIN_LIVE_RUNNING : PIN_LIVE_FROZEN;
        snprintf(t.id, sizeof t.id, "%s", key);
        unsigned fw = 0, fh = 0;
        if (liverun_is(g)) {                         // running: its own planes are the view
            if (hvs_view_available() && liverun_view_planes(0) > 0) { fw = LIVEVIEW_FRAME_W; fh = LIVEVIEW_FRAME_H; }
        }
        else if (!(hvs_view_available() && liveview_frame(key, &fw, &fh))) fw = fh = 0;
        if (fw) {
            t.flags |= PIN_LIVE_F_VIEW;
            t.view_w = width; t.view_h = height;
            // one full-screen plane: it may shrink by HVSV_MAX_SHRINK; a margin for a scaled TV mode
            t.min_w = (fw + HVSV_MAX_SHRINK - 1) / HVSV_MAX_SHRINK * 5 / 4 + 1;
            t.min_h = (fh + HVSV_MAX_SHRINK - 1) / HVSV_MAX_SHRINK * 5 / 4 + 1;
        }
        if (liveview_still_exists(key)) t.flags |= PIN_LIVE_F_STILL;
    }
    if (!want || want > sizeof t) want = sizeof t;
    t.size = want;
    memcpy(o, &t, want);
    return 0;
}
static int a_live_place(const struct pin_live_place *pl)
{
    struct prog *p = P();
    if (!p || p->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (!pl || pl->size < sizeof *pl) return PIN_E_INVAL;
    if (pl->flags & ~(PIN_LIVE_PLACE_UNDER | PIN_LIVE_PLACE_REST)) return PIN_E_INVAL;
    if (!pl->w || !pl->h) { hvs_view_place(0, 0, 0); liverun_placed(0, 0, 0, 0); return 0; }
    const struct prog *g = live_game();
    if (g && liverun_is(g)) {
        // Running: its newest committed planes, laid out for the whole screen,
        // go into the rectangle; every commit of the game replaces them.
        const struct app_plane_hw *lp = 0;
        int ln = hvs_view_available() ? liverun_view_planes(&lp) : 0;
        if (ln <= 0) { hvs_view_place(0, 0, 0); liverun_placed(0, 0, 0, 0); return PIN_E_NOENT; }
        struct pin_live_info li = { .size = sizeof li };
        a_live_info(&li);
        if (pl->w < li.min_w || pl->h < li.min_h) return PIN_E_INVAL;
        hvs_view_set(lp, ln);
        struct hvs_view_rect lr = { pl->x, pl->y, pl->w, pl->h };
        if (hvs_view_place(&lr, pl->alpha > 255 ? 255 : pl->alpha, (pl->flags & PIN_LIVE_PLACE_UNDER) != 0)) {
            liverun_placed(0, 0, 0, 0);
            return PIN_E_INVAL;
        }
        liverun_placed(pl->w, pl->h, 1, (pl->flags & PIN_LIVE_PLACE_REST) != 0);
        return 0;
    }
    unsigned fw = 0, fh = 0;
    const void *frame = g && hvs_view_available() ? liveview_frame(suspend_key(g), &fw, &fh) : 0;
    if (!frame) { hvs_view_place(0, 0, 0); return PIN_E_NOENT; }
    struct pin_live_info inf = { .size = sizeof inf };
    a_live_info(&inf);
    if (pl->w < inf.min_w || pl->h < inf.min_h) return PIN_E_INVAL;
    // The held frame is the game's whole screen: one opaque plane laid out full screen.
    struct app_plane_hw v = { .addr = (uint64_t)(uintptr_t)frame, .sw = fw, .sh = fh, .pitch = fw * 4,
                              .x = 0, .y = 0, .dw = width, .dh = height, .a12 = 0xFFF };
    hvs_view_set(&v, 1);
    struct hvs_view_rect r = { pl->x, pl->y, pl->w, pl->h };
    return hvs_view_place(&r, pl->alpha > 255 ? 255 : pl->alpha, (pl->flags & PIN_LIVE_PLACE_UNDER) != 0) ? PIN_E_INVAL : 0;
}
static int a_live_audio(uint32_t mode, uint32_t ramp_ms)
{
    struct prog *p = P();
    if (!p || p->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (mode > PIN_LIVE_AUDIO_CLOSED) return PIN_E_INVAL;
    struct prog *g = &progs[SLOT_GAME];
    if (g->state == PROG_FREE || g->state == PROG_EXITED) return PIN_E_NOENT;
#if USE_AUDIO && defined(AX_HAS_OWNER_FILTER)
    return ax_owner_filter(g, mode, ramp_ms);        // agent F (audio.c): same values as PIN_LIVE_AUDIO_*
#else
    (void)ramp_ms;
    return PIN_E_NOSYS;
#endif
}
static int a_live_focus(uint32_t to_game) { (void)to_game; return PIN_E_NOSYS; }      // a game running under the dashboard: not yet
static int a_live_checkpoint(uint32_t flags) { (void)flags; return PIN_E_NOSYS; }
static int a_live_still_read(const char *id, void *xrgb, uint32_t cap, struct pin_live_still *out)
{
    struct prog *p = P();
    if (!p || p->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (!live_id_ok(id) || (!xrgb && cap)) return PIN_E_INVAL;
    return liveview_still_read(id, xrgb, xrgb ? cap : 0, out);
}
static int a_live_still_info(const char *id, struct pin_live_still *out) { return a_live_still_read(id, 0, 0, out); }
static int a_live_art_read(const char *id, void *xrgb, uint32_t cap, struct pin_live_still *out)
{
    struct prog *p = P();
    if (!p || p->slot != SLOT_SHELL) return PIN_E_ACCES;
    if (!live_id_ok(id) || (!xrgb && cap)) return PIN_E_INVAL;
    return liveview_art_read(id, xrgb, xrgb ? cap : 0, out);
}
static int a_surface_uif(uint32_t handle, uint32_t offset, uint32_t w, uint32_t h, uint32_t radius, uint64_t *serial)
{
    struct prog *p = P();
    if (!p || p!=cur || appthreads_context_owner() || p->slot!=SLOT_SHELL || p->state!=PROG_RUNNING)
        return PIN_E_ACCES;
    if (!serial || ((uintptr_t)serial&7) || !prog_range_ok(p,serial,sizeof *serial) ||
        w<32 || h<8 || w>960 || h>540 || radius>w/2 || radius>h/2 || (offset&4095)) return PIN_E_INVAL;
    // Only the main thread can free BOs. The producer cannot advance until
    // the next front wait. GPU submissions are ordered through the same FIFO.
    struct prog_bo *b = bo_get(p,handle);
    if (!b || b->scanned || offset>=b->bo.size || (uint64_t)w*h*4 > b->bo.size-offset)
        return PIN_E_INVAL;
    const struct app_plane_hw *q;
    int n = liverun_view_planes(&q);
    if (!n) return PIN_E_NOENT;
    uint64_t current = liverun_serial();
    int same = *serial == current;
    if (!same) {
        if (!mdgb_preview || !mdg_available || !mdg_available() ||
            mdgb_preview(q,n,width,height,b->bo.offset+offset,b->bo.size-offset,w,h,radius))
            return PIN_E_NOSYS;
        static int logged;
        if (!logged) { dbg_log("live: V3D direct preview"); logged = 1; }
        sysui_surface_updated();
    }
    *serial = current;
    hvs_view_place(0,0,0);
    liverun_placed(w,h,1,1);
    liverun_texture_ready();
    return same;
}

static const struct pin_live_surface_api surface_api = {
    PIN_LIVE_SURFACE_ABI, 0, sizeof surface_api, 0, a_surface_uif
};

static const struct pin_live_view_api live_view_api = {
    PIN_LIVE_VIEW_ABI, 1, sizeof live_view_api, 0,
    a_live_info, a_live_place, a_live_audio, a_live_focus, a_live_checkpoint, a_live_still_info, a_live_still_read,
    a_live_art_read,
};

// ------------------------------------------- engine settings (PES1) ---
// The game slot's main thread on the foreground core (file I/O): an engine
// (its manifest's "settings" and "dynamic_resolution"), or a game (only the
// standard settings its "dynamic_resolution" adds). Also an engine running a
// screensaver: read-only (it cannot open the mini-dash), read at each start.
static uint32_t engset_saver_starts,engset_saver_seen;
static struct prog *engset_caller(void)
{
    struct prog *p=P();
    // Duo players share the console's engine preferences. The secondary
    // has its own save roots and no native UI privileges on core 3.
    if (duo_secondary(p) && p->state == PROG_RUNNING && p == duo_core_prog()) {
        if (p->app_type == PIN_APP_ENGINE) engset_load(p->id, p->engine_dir);
        else engset_load_ex(p->id, p->game_dir, ENGSET_GAME);
        return p;
    }
    if(!native_ui_foreground(p))return 0;
    if(p->slot==SLOT_SAVER&&p->app_type==PIN_APP_ENGINE)return p;
    if(p->slot!=SLOT_GAME)return 0;
    if(p->app_type==PIN_APP_ENGINE)engset_load(p->id,p->engine_dir);   // once per engine; also after a resume from the card
    else engset_load_ex(p->id,p->game_dir,ENGSET_GAME);
    return p;
}
static int engset_read_value(const char *id,char *buf,uint32_t len)
{
    struct prog *p=engset_caller();if(!p)return PIN_E_ACCES;
    if(!prog_range_ok(p,id,1)||(len&&!prog_range_ok(p,buf,len)))return PIN_E_INVAL;
    char k[ENGSET_ID_MAX];size_t n=0;
    while(n<sizeof k&&prog_range_ok(p,id+n,1)&&id[n])n++;
    if(n==0||n>=sizeof k||!prog_range_ok(p,id+n,1))return PIN_E_NOENT;
    memcpy(k,id,n);k[n]=0;
    char v[ENGSET_ID_MAX];
    int r;
    if(p->slot==SLOT_SAVER){
        r=engset_get_ro(p->id,p->engine_dir,engset_saver_seen!=engset_saver_starts,k,v,sizeof v);
        engset_saver_seen=engset_saver_starts;
    }else r=engset_get(p->id,k,v,sizeof v);
    if(r<0)return r;
    if(len){size_t c=(size_t)r<len?(size_t)r:len-1;memcpy(buf,v,c);buf[c]=0;}
    return r;
}
// Extension tables bypass the base ABI stubs. Protect the shared
// engine settings cache just as those stubs protect the app table.
static int a_engset_get(const char *id,char *buf,uint32_t len)
{
    fg_enter();
    int r = engset_read_value(id,buf,len);
    fg_leave();
    return r;
}
static uint32_t a_engset_generation(void)
{
    fg_enter();
    struct prog *p = engset_caller();
    uint32_t r = p && (p->slot == SLOT_GAME || duo_secondary(p)) ? engset_generation() : 0;
    fg_leave();
    return r;
}
static const struct pin_engine_settings_api engset_api={PIN_ENGINE_SETTINGS_ABI,0,sizeof engset_api,0,a_engset_get,a_engset_generation};

// ----------------------------------- dynamic resolution report (PDR1) ---
// The game or screensaver on screen, from its foreground thread. Not native_ui_foreground:
// that one wants core 0 or 1, and a screensaver runs on core 3 (the system side), so a
// saver's reports and GPU time were refused.
static int dynres_caller(struct prog *p)
{
    return p&&p->state==PROG_RUNNING&&!bgsched_is_bg(p)&&loader_front(0)==p->slot&&
           (p->slot==SLOT_GAME||p->slot==SLOT_SAVER)&&appthreads_context()==0;
}
// The game or screensaver on screen tells the performance overlay its scale.
static int a_dynres_report3(uint32_t scale_x10,uint32_t w,uint32_t h,uint32_t min_x10,uint32_t gpu_x10,uint32_t flags)
{
    struct prog *p=P();
    if(!dynres_caller(p))return PIN_E_ACCES;
    if(scale_x10>1000||min_x10>1000||w>8192||h>8192||flags>PIN_DYNRES_F_CPU_BOUND)return PIN_E_INVAL;
    perf_overlay_dynres2(scale_x10,w,h,min_x10,gpu_x10>9999?9999:gpu_x10,flags);
    return 0;
}
static int a_dynres_report2(uint32_t scale_x10,uint32_t w,uint32_t h,uint32_t min_x10){return a_dynres_report3(scale_x10,w,h,min_x10,0,0);}
static int a_dynres_report(uint32_t scale_x10,uint32_t w,uint32_t h){return a_dynres_report3(scale_x10,w,h,0,0,0);}
static int a_dynres_gpu_us(uint64_t *us)
{
    struct prog *p=P();
    if(!dynres_caller(p))return PIN_E_ACCES;
    if(!media_range_ok(p,us,sizeof *us))return PIN_E_INVAL;
    uint64_t t[4],jobs;uint32_t used,size;
    if(!v3d_perf_counters(t,&jobs,&used,&size))return 0;
    *us=t[0]+t[1]+t[2]+t[3];
    return 1;
}
static const struct pin_dynres_api dynres_api={PIN_DYNRES_ABI,2,sizeof dynres_api,0,a_dynres_report,a_dynres_report2,a_dynres_report3,a_dynres_gpu_us};
_Static_assert(sizeof(struct pin_context_row)==140,"PCT1 row layout");
_Static_assert(sizeof(struct pin_context_tab)==2276,"PCT1 tab layout");
_Static_assert(sizeof(struct pin_context_event)==12,"PCT1 event layout");
static int context_tab_caller(struct prog *p){return native_ui_foreground(p)&&p->slot==SLOT_GAME;}
static int a_context_tab_publish(const struct pin_context_tab *in)
{
    struct prog *p=P();if(!context_tab_caller(p))return PIN_E_ACCES;
    if(loader_overlay_active()&&!context_tab_live(p))return PIN_E_BUSY;
    if(!prog_range_ok(p,in,sizeof *in))return PIN_E_INVAL;
    struct pin_context_tab q;memcpy(&q,in,sizeof q);
    /* A live overlay cannot be turned into a blocking one mid-frame. */
    if(loader_overlay_active()&&!(q.flags&PIN_CONTEXT_TAB_F_LIVE))return PIN_E_BUSY;
    return context_tab_publish(p,&q);
}
static int a_context_tab_take(struct pin_context_event *out)
{
    struct prog *p=P();if(!context_tab_caller(p))return PIN_E_ACCES;
    if(!prog_range_ok(p,out,sizeof *out)||out->size!=sizeof *out)return PIN_E_INVAL;
    if(loader_overlay_active())return 0;
    struct pin_context_event q={.size=sizeof q};int rc=context_tab_take(p,&q);
    if(rc==1)memcpy(out,&q,sizeof q);
    return rc;
}
static int a_context_tab_clear(void)
{
    struct prog *p=P();if(!context_tab_caller(p))return PIN_E_ACCES;
    if(loader_overlay_active())return PIN_E_BUSY;
    return context_tab_clear(p);
}
static int a_context_tab_is_open(void)
{
    struct prog *p=P();if(!context_tab_caller(p))return PIN_E_ACCES;
    return loader_overlay_active();
}
static const struct pin_context_tab_api context_tab_api={PIN_CONTEXT_TAB_ABI,1,sizeof context_tab_api,0,a_context_tab_publish,a_context_tab_take,a_context_tab_clear,a_context_tab_is_open};
// ------------------------------------------------------------- social (SOC1) ---
// Games read friends and queue invites; only the Social microapp (either of its
// instances) fills the table. Nothing here touches the network or the account.
static int social_app(const struct prog *p)
{
    return p && loader_first_party(p) && (p->slot == SLOT_MICRO || (p->slot >= SLOT_BG0 && p->slot < SLOT_COUNT)) &&
           !strcmp(p->id, SOCIAL_APP_ID);           // first-party only (appident.h): a sideload can't claim the id
}
static int social_game(const struct prog *p) { return p && p->slot == SLOT_GAME && !bgsched_is_bg(p); }
static int social_str(const struct prog *p, const char *s, char *out, size_t cap)   // copy a caller string, bounded
{
    size_t n = 0;
    if (!s) { out[0] = 0; return 0; }
    while (n + 1 < cap && media_range_ok(p, s + n, 1) && s[n]) { out[n] = s[n]; n++; }
    if (!media_range_ok(p, s + n, 1)) return PIN_E_INVAL;
    out[n] = 0;
    return 0;
}
static int a_social_status(uint32_t *gen)
{
    struct prog *p = P();
    if (gen && !media_range_ok(p, gen, sizeof *gen)) return PIN_E_INVAL;
    return social_status(gen);
}
static int a_social_friends(struct pin_social_friend *out, uint32_t max)
{
    struct prog *p = P();
    if (max > PIN_SOCIAL_FRIENDS_MAX) max = PIN_SOCIAL_FRIENDS_MAX;
    if (max && !media_range_ok(p, out, (uint64_t)max * sizeof *out)) return PIN_E_INVAL;
    return social_friends(out, max);
}
static int a_social_set_detail(const char *text)
{
    struct prog *p = P(); if (!social_game(p)) return PIN_E_ACCES;
    char t[PIN_SOCIAL_TITLE];
    if (social_str(p, text, t, sizeof t)) return PIN_E_INVAL;
    return social_set_detail(p->id, t);
}
static int a_social_invite(const char *name, const void *data, uint32_t len)
{
    struct prog *p = P(); if (!social_game(p)) return PIN_E_ACCES;
    char n[PIN_SOCIAL_NAME];
    if (!name || social_str(p, name, n, sizeof n)) return PIN_E_INVAL;
    if (len > PIN_SOCIAL_DATA || (len && !prog_range_ok(p, data, len))) return PIN_E_INVAL;
    return social_invite(p->id, n, data, len);
}
static int a_social_invite_take(struct pin_social_invite *out)
{
    struct prog *p = P(); if (!social_game(p)) return PIN_E_ACCES;
    if (!prog_range_ok(p, out, sizeof *out)) return PIN_E_INVAL;
    return social_invite_take(p->id, out, us_now());
}
static int a_social_publish(uint32_t status, const struct pin_social_friend *list, uint32_t n)
{
    struct prog *p = P(); if (!social_app(p)) return PIN_E_ACCES;
    if (n > PIN_SOCIAL_FRIENDS_MAX) n = PIN_SOCIAL_FRIENDS_MAX;
    if (n && !media_range_ok(p, list, (uint64_t)n * sizeof *list)) return PIN_E_INVAL;
    return social_publish(status, list, n);
}
static int a_social_outgoing_take(struct pin_social_outgoing *out)
{
    struct prog *p = P(); if (!social_app(p)) return PIN_E_ACCES;
    if (!media_range_ok(p, out, sizeof *out)) return PIN_E_INVAL;
    return social_outgoing_take(out);
}
static int a_social_deliver(const struct pin_social_invite *in)
{
    struct prog *p = P(); if (!social_app(p)) return PIN_E_ACCES;
    if (!media_range_ok(p, in, sizeof *in)) return PIN_E_INVAL;
    return social_deliver(in, us_now());
}
static int a_social_taken_take(char id[32])
{
    struct prog *p = P(); if (!social_app(p)) return PIN_E_ACCES;
    if (!media_range_ok(p, id, 32)) return PIN_E_INVAL;
    return social_taken_take(id);
}
static int a_social_playing(char game[PIN_SOCIAL_GAME], char detail[PIN_SOCIAL_TITLE]);
// It reads the loader's programs: from a loop on a worker core, on the foreground thread (fgrelay.c).
static int64_t r_social_playing(uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)a; (void)b; (void)c; (void)d; return a_social_playing((char *)(uintptr_t)a, (char *)(uintptr_t)b); }
static int a_social_playing(char game[PIN_SOCIAL_GAME], char detail[PIN_SOCIAL_TITLE])
{
    if (appthreads_context_owner()) return (int)fgrelay_call(appthreads_context_owner(), r_social_playing, (uint64_t)(uintptr_t)game, (uint64_t)(uintptr_t)detail, 0, 0);
    struct prog *p = P(); if (!social_app(p)) return PIN_E_ACCES;
    if (!media_range_ok(p, game, PIN_SOCIAL_GAME) || !media_range_ok(p, detail, PIN_SOCIAL_TITLE)) return PIN_E_INVAL;
    const struct prog *g = &progs[SLOT_GAME];
    if (g->state != PROG_RUNNING && g->state != PROG_PARKED) { game[0] = detail[0] = 0; return 0; }
    size_t n = strnlen(g->id, PIN_SOCIAL_GAME - 1);
    memcpy(game, g->id, n); game[n] = 0;
    social_detail(g->id, detail);
    return 1;
}
// Launch from an invite (docs/social.md, "Accepting an invite"). The Social app's
// UI accepts; the mini-dash closes when the app does (abi_social_after_micro);
// a game in front goes to the dashboard as on holding Home; the dashboard's
// next pause point makes room and starts the game (abi_social_shell_frame).
// Nothing is ever quit for an invite: if room can't be made a toast says so.
static struct { int pending, close; char game[PIN_SOCIAL_GAME]; uint64_t at; } SL;
#define SOCIAL_LAUNCH_ARGS "--social-join"
#define SOCIAL_LAUNCH_TTL_US (60ull * 1000000ull)        // the dashboard never came back: drop it
static int a_social_launch(const char *invite_id);
// It reads the loader's programs: from a loop on a worker core, on the foreground thread (fgrelay.c).
static int64_t r_social_launch(uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)a; (void)b; (void)c; (void)d; return a_social_launch((const char *)(uintptr_t)a); }
static int a_social_launch(const char *invite_id)
{
    if (appthreads_context_owner()) return (int)fgrelay_call(appthreads_context_owner(), r_social_launch, (uint64_t)(uintptr_t)invite_id, 0, 0, 0);
    struct prog *p = P();
    if (!social_app(p) || p->slot != SLOT_MICRO) return PIN_E_ACCES;   // the player's choice: the UI only
    char id[32];
    if (social_str(p, invite_id, id, sizeof id)) return PIN_E_INVAL;
    if (SL.pending || loader_request_pending()) return PIN_E_BUSY;
    const struct prog *g = &progs[SLOT_GAME];
    int front = g->state == PROG_RUNNING || g->state == PROG_PARKED;   // paused under the mini-dash
    char game[PIN_SOCIAL_GAME];
    int r = social_accept(id, game, us_now());
    if (r) return r;
    if (front && !strcmp(g->id, game)) { SL.close = 1; return 1; }      // it is running: it takes the invite
    int gi = games_find(game);
    if (gi < 0) return PIN_E_NOENT;
    game_info_t gi_;
    int type = 0;
    games_internal(gi, &gi_, 0, &type, 0);
    if (!gi_.playable || (type != PIN_APP_GAME && type != PIN_APP_APP)) return PIN_E_NOSYS;
    int c = games_launch_check(game);
    if (c) { st_log("social: can't start %s for an invite: %s", game, games_last_error()); return c == -4 ? PIN_E_NOSYS : PIN_E_BUSY; }
    if (front && (g->susp_mode == PIN_SUSPEND_NONE || !appthreads_suspendable(g))) return PIN_E_NOSUSPEND;
    snprintf(SL.game, sizeof SL.game, "%s", game);
    SL.at = us_now();
    SL.pending = SL.close = 1;
    st_log("social: invite accepted: starting %s%s", game, front ? " (the game in front goes to the dashboard first)" : "");
    return 0;
}
// sysui.c / guest.c, when a microapp opened from the mini-dash (or a toast) returns.
void abi_social_after_micro(void)
{
    if (!SL.close) return;
    SL.close = 0;
    if (sysui_active()) sysui_overlay_close();
    if (SL.pending && cur && cur->slot == SLOT_GAME) loader_home_hold();   // frozen in RAM; the shell makes room
}
// The dashboard's pause point (prog_frame): start the invited game.
static void abi_social_shell_frame(struct prog *shell)
{
    if (!SL.pending || shell->slot != SLOT_SHELL || bgsched_is_bg(shell)) return;
    if (us_now() - SL.at > SOCIAL_LAUNCH_TTL_US) { SL.pending = 0; st_log("social: launch of %s dropped (timed out)", SL.game); return; }
    if (sysui_active() || scrsave_running() || loader_request_pending() || storage_installing()) return;
    SL.pending = 0;
    int sw = loader_make_room(SL.game, 0);           // a game frozen in RAM goes to the card (progress card)
    if (sw) show_planes(shell);
    if (sw < 0) {
        st_log("social: can't start %s: the suspended game can't go to the card", SL.game);
        toast_post(SOCIAL_APP_ID, "Couldn't join", "The game you were playing can't be suspended. Quit it first, then accept again.",
                   0, TT_NONE, "");
        return;
    }
    if (loader_request_launch(SL.game, SOCIAL_LAUNCH_ARGS)) return;
    prog_exit(shell, 0);                             // as app_launch: the shell goes, the game starts, the shell comes back after
}
// Matchmaking tokens: the "multiplayer" game in front asks, the Social app fetches.
static int a_social_mm_token(struct pin_social_mm *out)
{
    struct prog *p = P();
    if (!social_game(p) || !(p->perms & PIN_PERM_MULTIPLAYER)) return PIN_E_ACCES;
    if (!media_range_ok(p, out, sizeof *out)) return PIN_E_INVAL;
    return social_mm_get(p->id, out, us_now());
}
static int a_social_mm_wanted(char game[PIN_SOCIAL_GAME]);
// It reads the loader's programs: from a loop on a worker core, on the foreground thread (fgrelay.c).
static int64_t r_social_mm_wanted(uint64_t a, uint64_t b, uint64_t c, uint64_t d) { (void)a; (void)b; (void)c; (void)d; return a_social_mm_wanted((char *)(uintptr_t)a); }
static int a_social_mm_wanted(char game[PIN_SOCIAL_GAME])
{
    if (appthreads_context_owner()) return (int)fgrelay_call(appthreads_context_owner(), r_social_mm_wanted, (uint64_t)(uintptr_t)game, 0, 0, 0);
    struct prog *p = P(); if (!social_app(p)) return PIN_E_ACCES;
    if (!media_range_ok(p, game, PIN_SOCIAL_GAME)) return PIN_E_INVAL;
    char g[PIN_SOCIAL_GAME];
    const struct prog *f = &progs[SLOT_GAME];
    while (social_mm_wanted(g))                       // only the game still in front, with the permission
        if (!strcmp(g, f->id) && (f->state == PROG_RUNNING || f->state == PROG_PARKED) && (f->perms & PIN_PERM_MULTIPLAYER)) {
            memcpy(game, g, PIN_SOCIAL_GAME);
            return 1;
        }
    return 0;
}
static int a_social_mm_put(const char *game, const struct pin_social_mm *in, uint32_t ttl_s)
{
    struct prog *p = P(); if (!social_app(p)) return PIN_E_ACCES;
    char g[PIN_SOCIAL_GAME];
    if (social_str(p, game, g, sizeof g) || !media_range_ok(p, in, sizeof *in)) return PIN_E_INVAL;
    if (strcmp(g, progs[SLOT_GAME].id) || !(progs[SLOT_GAME].perms & PIN_PERM_MULTIPLAYER)) return PIN_E_NOENT;
    return social_mm_put(g, in, ttl_s, us_now());
}
static const struct pin_social_api social_api = {PIN_SOCIAL_ABI, 0, sizeof social_api, 0,
    a_social_status, a_social_friends, a_social_set_detail, a_social_invite, a_social_invite_take,
    a_social_publish, a_social_outgoing_take, a_social_deliver, a_social_taken_take, a_social_playing,
    a_social_launch, a_social_mm_token, a_social_mm_wanted, a_social_mm_put};
const void *social_abi_table(uint32_t min_size) { return min_size <= sizeof social_api ? &social_api : 0; }
_Static_assert(sizeof(struct pin_social_friend) == 288, "SOC1 friend layout");
_Static_assert(sizeof(struct pin_social_invite) == 448, "SOC1 invite layout");
_Static_assert(sizeof(struct pin_social_outgoing) == 368, "SOC1 outgoing layout");
_Static_assert(sizeof(struct pin_social_mm) == 256, "SOC1 mm layout");
_Static_assert(sizeof(struct pin_social_api) == 16 + 8 * 14, "SOC1 table: 14 entries");
// ---- INP1: per-program input options (pin_input_abi.h, 7.2) ----------------
static int a_input_set_flags(uint32_t flags)
{
    struct prog *p = P(); if (!p) return PIN_E_ACCES;
    p->input_flags = flags & (PIN_INPUT_F_TEXT | PIN_INPUT_F_PAD_DEADZONE);
    memset(p->dz_last, 0, sizeof p->dz_last);
    return 0;
}
static int a_input_pad_deadzone(uint32_t stick, uint32_t trigger)
{
    struct prog *p = P(); if (!p) return PIN_E_ACCES;
    if (stick > 30000 || trigger > 30000) return PIN_E_INVAL;
    p->dz_stick = (uint16_t)(stick ? stick : PIN_INPUT_DEADZONE_STICK);
    p->dz_trig = (uint16_t)(trigger ? trigger : PIN_INPUT_DEADZONE_TRIGGER);
    return 0;
}
static const struct pin_input_api input_api = { PIN_INPUT_ABI, 0, sizeof input_api, 0, a_input_set_flags, a_input_pad_deadzone };

// ---- GDO1: the guide overlay (guide_ov.c, docs/guide-overlay.md) -----------
// Microapps pin a guide to the game under the mini-dash; games don't get it.
static int guide_caller(const struct prog *p) { return p && p->slot == SLOT_MICRO; }
static int guide_str(const struct prog *p, const char *s, char *out, size_t cap)   // copy a caller string, bounded
{
    size_t n = 0;
    if (!s) { out[0] = 0; return 0; }
    while (n + 1 < cap && media_range_ok(p, s + n, 1) && s[n]) { out[n] = s[n]; n++; }
    if (!media_range_ok(p, s + n, 1)) return PIN_E_INVAL;
    out[n] = 0;
    return 0;
}
static int a_guide_game(struct pin_guide_game *out)
{
    struct prog *p = P(); if (!guide_caller(p)) return PIN_E_ACCES;
    if (!media_range_ok(p, out, sizeof *out)) return PIN_E_INVAL;
    const struct prog *g = &progs[SLOT_GAME];
    memset(out, 0, sizeof *out);
    if (g->state != PROG_RUNNING && g->state != PROG_PARKED) return 0;
    snprintf(out->id, sizeof out->id, "%s", g->id);
    snprintf(out->title, sizeof out->title, "%s", su_title());
    return 1;
}
static int a_guide_pin(const struct pin_guide_doc *d)
{
    struct prog *p = P(); if (!guide_caller(p)) return PIN_E_ACCES;
    static char game[PIN_GUIDE_ID], title[PIN_GUIDE_TITLE], credit[PIN_GUIDE_CREDIT];
    if (!media_range_ok(p, d, sizeof *d) || d->size < sizeof *d || d->len > PIN_GUIDE_TEXT_MAX) return PIN_E_INVAL;
    if (guide_str(p, d->game, game, sizeof game) || guide_str(p, d->title, title, sizeof title) ||
        guide_str(p, d->credit, credit, sizeof credit) || !game[0]) return PIN_E_INVAL;
    if (d->len && !media_range_ok(p, d->text, d->len)) return PIN_E_INVAL;
    if (guide_ov_pin(game, title, credit, d->text, d->len, d->line, d->flags)) return PIN_E_INVAL;
    st_log("guide: %s pinned \"%s\" (%u bytes) to %s", p->id, title, d->len, game);
    return 0;
}
static int a_guide_unpin(void) { struct prog *p = P(); if (!guide_caller(p)) return PIN_E_ACCES; return guide_ov_unpin(); }
static int a_guide_where(struct pin_guide_where *out)
{
    struct prog *p = P(); if (!guide_caller(p)) return PIN_E_ACCES;
    if (!media_range_ok(p, out, sizeof *out)) return PIN_E_INVAL;
    return guide_ov_where(out);
}
static const struct pin_guide_api guide_api = { PIN_GUIDE_ABI, 0, sizeof guide_api, 0,
    a_guide_game, a_guide_pin, a_guide_unpin, a_guide_where };
const void *guide_abi_table(uint32_t min_size) { return min_size <= sizeof guide_api ? &guide_api : 0; }
_Static_assert(sizeof(struct pin_guide_doc) == 48, "GDO1 doc layout");
_Static_assert(sizeof(struct pin_guide_api) == 16 + 8 * 4, "GDO1 table: 4 entries");
// WFI1 is available to the foreground shell only. Check every call too,
// since a function pointer could outlive the shell that looked it up.
#include "pin_wifi.h"
#include "../net/net.h"
static int wifi_shell(void) { return P() && P()->slot == SLOT_SHELL; }
static int a_wifi_status(struct pin_wifi_status *out)
{
    if (!wifi_shell() || !media_range_ok(P(), out, sizeof *out)) return PIN_E_ACCES;
    struct wifi_status s;
    wifi_status(&s);
    struct pin_wifi_status result = {0};
    result.state = !wifi_enabled() ? PIN_WFI_DISABLED :
        s.state == WIFI_CONNECTED ? PIN_WFI_UP :
        s.state == WIFI_CONNECTING ? PIN_WFI_JOINING :
        wifi_scan_busy() ? PIN_WFI_SCANNING :
        s.state == WIFI_READY ? PIN_WFI_IDLE : PIN_WFI_UNAVAILABLE;
    result.count = wifi_scan_count();
    result.rssi = s.rssi;
    if (result.state == PIN_WFI_UP) {
        snprintf(result.ssid, sizeof result.ssid, "%s", s.ssid);
        struct net_status net = {0};
        net_status(&net);
        if (net.wifi_has_ip) net_ip_str(net.wifi_ip, result.address);
    }
    *out = result;
    return 0;
}
static int a_wifi_scan(void) { return wifi_shell() ? wifi_scan_start() : PIN_E_ACCES; }
static int a_wifi_get(uint32_t i, struct pin_wifi_ap *out)
{
    if (!wifi_shell() || !media_range_ok(P(), out, sizeof *out)) return PIN_E_ACCES;
    struct wifi_bss ap;
    if (i >= (uint32_t)wifi_scan_count() || wifi_scan_get((int)i, &ap)) return PIN_E_INVAL;
    struct pin_wifi_ap entry = {0};
    snprintf(entry.ssid, sizeof entry.ssid, "%s", ap.ssid);
    entry.rssi = ap.rssi;
    entry.channel = ap.channel;
    entry.security = ap.sec == WIFI_SEC_OPEN ? PIN_WFI_OPEN :
        (ap.sec == WIFI_SEC_WPA2 || ap.sec == WIFI_SEC_WPA2_WPA3) ? PIN_WFI_PSK : PIN_WFI_UNSUPPORTED;
    entry.saved = wifi_store_known(entry.ssid) == 1;
    *out = entry;
    return 0;
}
static int a_wifi_join(const char *ssid, const char *pass)
{
    if (!wifi_shell()) return PIN_E_ACCES;
    char name[34] = {0}, key[65] = {0};
    int rc = PIN_E_INVAL;
    if (guide_str(P(), ssid, name, sizeof name) || !name[0] || name[32]) return rc;
    if (!pass) return wifi_store_join(name);
    if (!guide_str(P(), pass, key, sizeof key) && !key[63] && (!key[0] || strlen(key) >= 8))
        rc = wifi_join(name, key);
    volatile char *p = key;
    for (unsigned i = 0; i < sizeof key; ++i) p[i] = 0;
    return rc;
}
static int a_wifi_leave(void)
{
    if (!wifi_shell()) return PIN_E_ACCES;
    wifi_leave();
    return 0;
}
static const struct pin_wifi_api wifi_api = {
    PIN_WIFI_ABI, 0, sizeof wifi_api, 0, a_wifi_status, a_wifi_scan, a_wifi_get, a_wifi_join, a_wifi_leave
};

// ---- OSK1: the on-screen keyboard (osk_ov.c, docs/on-screen-keyboard.md) ------
// Any program; the keyboard belongs to the one that opened it.
static int a_osk_open(const struct pin_osk_params *q)
{
    struct prog *p = P();
    if (!p || !q || !media_range_ok(p, q, sizeof q->size) || q->size < sizeof *q || !media_range_ok(p, q, sizeof *q))
        return PIN_E_INVAL;
    struct pin_osk_params c = *q;                   // the caller may change it under us
    static char title[PIN_OSK_TITLE_MAX], text[PIN_OSK_TEXT_MAX];
    if (guide_str(p, c.title, title, sizeof title) || guide_str(p, c.text, text, sizeof text)) return PIN_E_INVAL;
    int r = osk_ov_open(p, c.kind, c.flags, c.max_len, title, text, c.cursor);
    volatile char *z = text; for (size_t i = 0; i < sizeof text; i++) z[i] = 0;
    if (!r) st_log("osk: %s opened the keyboard (kind %u)", p->id, (unsigned)c.kind);   // (never the text)
    return r;
}
static int a_osk_poll(struct pin_osk_event *ev)
{
    struct prog *p = P();
    if (!p || !ev || !media_range_ok(p, ev, sizeof ev->size) || ev->size < sizeof *ev || !media_range_ok(p, ev, sizeof *ev))
        return PIN_E_INVAL;
    return osk_ov_poll(p, ev);
}
static int a_osk_close(void) { return osk_ov_close(P()); }
static int a_osk_set_text(const char *t, int32_t cursor)
{
    struct prog *p = P();
    static char text[PIN_OSK_TEXT_MAX];
    if (!p || guide_str(p, t, text, sizeof text)) return PIN_E_INVAL;
    int r = osk_ov_set_text(p, text, cursor);
    volatile char *z = text; for (size_t i = 0; i < sizeof text; i++) z[i] = 0;
    return r;
}
static const struct pin_osk_api osk_api = { PIN_OSK_ABI, 0, sizeof osk_api, 0,
    a_osk_open, a_osk_poll, a_osk_close, a_osk_set_text };
const void *osk_abi_table(uint32_t min_size) { return min_size <= sizeof osk_api ? &osk_api : 0; }
_Static_assert(sizeof(struct pin_osk_params) == 48, "OSK1 params layout");
_Static_assert(sizeof(struct pin_osk_event) == 32 + PIN_OSK_TEXT_MAX, "OSK1 event layout");
_Static_assert(sizeof(struct pin_osk_api) == 16 + 8 * 4, "OSK1 table: 4 entries");

// ------------------------------------------------------------- control hints (HNT1) ---
// The controller used last (inputhint.c), for any program's button hints.
static int a_input_hint(struct pin_input_hint *out)
{
    if (!out || !media_range_ok(P(), out, sizeof *out)) return PIN_E_INVAL;
    return inputhint_get(out);
}
static const struct pin_hints_api hints_api = {PIN_HINTS_ABI, 0, sizeof hints_api, 0, a_input_hint};
const void *inputhint_abi_table(uint32_t min_size) { return min_size <= sizeof hints_api ? &hints_api : 0; }
// ------------------------------------------------------------- transfers (PXF1) ---
// pin_transfer.h: any program reports its downloads / installs for the
// transfer card (xfer.c). Keyed by the program's id and its own number.
static int a_xfer_report(uint32_t id, const struct pin_xfer *x)
{
    struct prog *p = P();
    if (!p) return PIN_E_ACCES;
    if (!x || !media_range_ok(p, x, sizeof *x) || x->size < sizeof *x) return PIN_E_INVAL;
    struct pin_xfer c = *x;                          // one copy: the program may change it meanwhile
    c.title[sizeof c.title - 1] = 0;
    c.detail[sizeof c.detail - 1] = 0;
    if (c.kind > PIN_XFER_TASK || c.state > PIN_XFER_GONE) return PIN_E_INVAL;
    return xfer_report(p->id, id, c.kind, c.state, c.flags, c.done, c.total, c.title, c.detail) == XFER_E_FULL ? PIN_E_NOSPC : 0;
}
static const struct pin_transfer_api xfer_api = { PIN_TRANSFER_ABI, 0, sizeof xfer_api, 0, a_xfer_report };
_Static_assert(sizeof(struct pin_xfer) == 144, "PXF1 pin_xfer layout");
_Static_assert(sizeof(struct pin_transfer_api) == 16 + 8 * 1, "PXF1 table: 1 entry");
// ------------------------------------------------------ worker requests (WRQ1) ---
// wreq_sys.c carries a worker's file ops out on core 0 for the owner: the
// same sandbox paths, errors and times as the fs_* calls above.
int abi_req_path(struct prog *p, uint32_t root, const char *path, char *out, size_t outsz, int write)
{ return mkpath(p, root, path, out, outsz, write); }
int abi_req_fr(int fr) { return map_fr((FRESULT)fr); }
int64_t abi_req_fat_time(uint16_t d, uint16_t t) { return fat_time_us(d, t); }
static int duo_call(unsigned op, void *buf, unsigned size)
{
    fg_enter();
    struct prog *p = P();
    int r = PIN_E_ACCES;
    if (duo_is(p)) {
        int data = op == PIN_DUO_SEND || op == PIN_DUO_FAST || op == PIN_DUO_RECV;
        if (!data || (size && size <= PIN_DUO_MAX && prog_range_ok(p, buf, size)))
            r = duo_link_call(duo_player_base(p), op, buf, size);
        else r = PIN_E_INVAL;
    }
    fg_leave();
    return r;
}
static const struct pin_duo_link duo_link = { PIN_DUO_LINK_ABI, 0, sizeof duo_link, 0, duo_call };

const struct pin_abi *abi_get_abi(uint32_t major, uint32_t min_size)
{
    if (major == PIN_DUO_LINK_ABI)
        return duo_is(P()) && min_size <= sizeof duo_link ? (const struct pin_abi *)&duo_link : 0;
    if (major == PIN_REQ_ABI) return (const struct pin_abi *)wreq_table(min_size);
    if (major == PIN_TRANSFER_ABI) return min_size <= sizeof xfer_api ? (const struct pin_abi *)&xfer_api : 0;
    if (major == PIN_SOCIAL_ABI) return min_size <= sizeof social_api ? (const struct pin_abi *)&social_api : 0;
    if (major == PIN_GUIDE_ABI) return (const struct pin_abi *)guide_abi_table(min_size);
    if (major == PIN_HINTS_ABI) return (const struct pin_abi *)inputhint_abi_table(min_size);
    if (major == PIN_INPUT_ABI) return min_size <= sizeof input_api ? (const struct pin_abi *)&input_api : 0;
    if (major == PIN_WIFI_ABI)
        return wifi_shell() && min_size <= sizeof wifi_api ? (const struct pin_abi *)&wifi_api : 0;
    if (major == PIN_OSK_ABI) return (const struct pin_abi *)osk_abi_table(min_size);
    if(major==PIN_ENGINE_SETTINGS_ABI)return min_size<=sizeof engset_api?(const struct pin_abi *)&engset_api:0;
    if(major==PIN_DYNRES_ABI)return min_size<=sizeof dynres_api?(const struct pin_abi *)&dynres_api:0;
    if(major==PIN_CONTEXT_TAB_ABI)return min_size<=sizeof context_tab_api?(const struct pin_abi *)&context_tab_api:0;
    if (major == PIN_LIVE_SURFACE_ABI)
        return P() && P()->slot == SLOT_SHELL && min_size <= sizeof surface_api ? (const struct pin_abi *)&surface_api : 0;
    if (major == PIN_LIVE_VIEW_ABI)                  // agent D: shells only; anything else is told it does not exist
        return P() && P()->slot == SLOT_SHELL && min_size <= sizeof live_view_api ? (const struct pin_abi *)&live_view_api : 0;
    if(major==PIN_NATIVE_UI_ABI)return min_size<=sizeof native_ui_api?(const struct pin_abi *)&native_ui_api:0;
    if(major==PIN_DEBUG_NAV_ABI)return min_size<=sizeof debug_nav_api?(const struct pin_abi *)&debug_nav_api:0;
    if (major == PIN_THREADS_ABI)
        return (const struct pin_abi *)appthreads_table(min_size);
    if (major == PIN_LOADING_ABI)
        return (const struct pin_abi *)appthreads_loading_table(min_size);
    const struct pin_abi *t = abi_get_table(major, min_size);
    if (!t) st_log("abi: program asked for ABI %u size %u: not served", major, min_size);
    return t;
}

// ------------------------------------------------- program setup/teardown ---
void abi_prog_init(struct prog *p)
{
    if(p->slot==SLOT_SAVER)engset_saver_starts++;    // a screensaver's engine settings are read again
    if(p->slot==SLOT_GAME||p->slot==SLOT_SAVER)perf_overlay_dynres(0,0,0,0);   // the last program's scale is gone
#if USE_REMOTE
    if(p->slot==SLOT_SHELL)remote_debug_nav_reset();
#endif
    legacy_input_reset(route(p));
    if (!bgsched_is_bg(p)) inputdev_clear_taps(); // launching input belongs to the previous foreground
    p->fds = calloc(PROG_MAX_FDS, sizeof(struct prog_fd));
    p->bos = calloc(PROG_MAX_BOS, sizeof(struct prog_bo));
    usbhid_poll(p->hid_prev);                         // keys already held don't become events
#if USE_PADS
    pad_cur = gamepad_cursor();                       // no stale pad events / guide presses
    padmedia_reset();                                 // agent H: nothing held back for the old program
    gamepad_guide_taken();
#endif
    if (p->app_type == PIN_APP_SHELL)
        for (int i = 2; i < 8; i++) if (p->hid_prev[i] >= 4 && !oskey_kbd(p->hid_prev[i])) set_key(p, p->hid_prev[i], 1);
    p->input_flags = 0; p->dz_stick = PIN_INPUT_DEADZONE_STICK; p->dz_trig = PIN_INPUT_DEADZONE_TRIGGER;   // INP1: off until asked
    memset(p->dz_last, 0, sizeof p->dz_last);
}

// ------------------------------------------ suspend to disk (suspend.c) ---
// Kernel-side resources of a frozen program, written into / read from the
// snapshot stream (docs/suspend-design.md 3.6). The struct prog itself
// (planes, events, ids, boot block, context) is saved by suspend.c.
struct snap_fd { uint32_t idx, dir, root, oflags, dir_n, _pad; uint64_t pos, size; char path[300]; uint32_t _pad2; };
struct snap_bo { uint32_t idx, handle, flags, offset, size, _pad; };
struct snap_audio { uint32_t open, rate, ch, cap; };

int abi_snapshot_save(struct prog *p)
{
    if(gpu_drain_prog(p,UINT64_MAX))return PIN_E_GPU_HUNG;
    uint32_t n = 0;
    for (int i = 0; p->fds && i < PROG_MAX_FDS; i++) if (p->fds[i].used && !p->fds[i].stale) n++;
    if (snap_put(&n, 4)) return -1;
    for (int i = 0; p->fds && i < PROG_MAX_FDS; i++) {
        struct prog_fd *f = &p->fds[i];
        if (!f->used || f->stale) continue;
        struct snap_fd r;
        memset(&r, 0, sizeof r);
        r.idx = (uint32_t)i; r.dir = (uint32_t)f->dir; r.root = f->root; r.oflags = f->oflags; r.dir_n = f->dir_n;
        if (!f->dir) {
            if (f->f.flag & FA_WRITE) f_sync(&f->f);     // its data is on the card before the freeze
            r.pos = f_tell(&f->f); r.size = f_size(&f->f);
        }
        memcpy(r.path, f->path, sizeof r.path);
        if (snap_put(&r, sizeof r)) return -1;
    }
    n = 0;
    for (int i = 0; p->bos && i < PROG_MAX_BOS; i++) if (p->bos[i].handle) n++;
    if (snap_put(&n, 4)) return -1;
    for (int i = 0; p->bos && i < PROG_MAX_BOS; i++) {
        struct prog_bo *b = &p->bos[i];
        if (!b->handle) continue;
        struct snap_bo r = { (uint32_t)i, b->handle, b->flags, b->bo.offset, b->bo.size, 0 };
        if (snap_put(&r, sizeof r) || snap_put(b->bo.map, b->bo.size)) return -1;
    }
    struct snap_audio a = { 0, 0, 0, 0 };
#if USE_AUDIO
    int ai = astr_find(p);
    if (ai >= 0) { a.open = 1; a.rate = astr[ai].rate; a.ch = astr[ai].ch; a.cap = astr[ai].cap; }
#endif
    if (snap_put(&a, sizeof a)) return -1;
#if USE_AUDIO
    if (ax_snapshot(p, snap_put)) return -1;          // agent H: its sounds, voices and streams (rc11)
#endif
    uint32_t has_ov = p->ov != 0;
    if (snap_put(&has_ov, 4)) return -1;
    if (p->ov) {
        if (snap_put(p->ov->title, sizeof p->ov->title) || snap_put(&p->ov->count, 4) ||
            snap_put(p->ov->items, sizeof p->ov->items)) return -1;
        for (int i = 0; i < PIN_OVERLAY_MAX_ITEMS * 16; i++) {
            uint32_t *t = p->ov->thumb[i];
            uint32_t words = t ? 1 + (t[0] & 0xFFFF) * (t[0] >> 16) : 0;
            if (snap_put(&words, 4) || (words && snap_put(t, (uint64_t)words * 4))) return -1;
        }
    }
    return 0;
}

int abi_snapshot_load(struct prog *p)
{
    p->fds = calloc(PROG_MAX_FDS, sizeof(struct prog_fd));
    p->bos = calloc(PROG_MAX_BOS, sizeof(struct prog_bo));
    p->ov = 0;
    if (!p->fds || !p->bos) return -1;
    uint32_t n;
    if (snap_get(&n, 4) || n > PROG_MAX_FDS) return -1;
    for (uint32_t k = 0; k < n; k++) {
        struct snap_fd r;
        if (snap_get(&r, sizeof r) || r.idx >= PROG_MAX_FDS) return -1;
        r.path[sizeof r.path - 1] = 0;
        struct prog_fd *f = &p->fds[r.idx];
        memset(f, 0, sizeof *f);
        f->used = 1; f->dir = (int)r.dir; f->root = r.root; f->oflags = r.oflags;
        memcpy(f->path, r.path, sizeof f->path);
        if (r.dir) {
            FILINFO fi;
            if (f_opendir(&f->d, f->path)) { f->stale = 1; continue; }
            for (uint32_t j = 0; j < r.dir_n; j++) if (f_readdir(&f->d, &fi) || !fi.fname[0]) break;
            f->dir_n = r.dir_n;
            continue;
        }
        BYTE mode = FA_READ;
        if (r.oflags & (PIN_O_WRITE | PIN_O_APPEND | PIN_O_TRUNC | PIN_O_CREATE)) mode |= FA_WRITE;
        if (f_open(&f->f, f->path, mode)) { f->stale = 1; continue; }
        // a file written to must be exactly as it was; a read-only one at least long enough
        if (((mode & FA_WRITE) && f_size(&f->f) != r.size) || f_size(&f->f) < r.pos || f_lseek(&f->f, r.pos)) {
            f_close(&f->f);
            f->stale = 1;
            st_log("abi: restore: %s changed since the suspend: fd %u is stale", f->path, r.idx);
        }
    }
    if (snap_get(&n, 4) || n > PROG_MAX_BOS) return -1;
    for (uint32_t k = 0; k < n; k++) {
        struct snap_bo r;
        if (snap_get(&r, sizeof r) || r.idx >= PROG_MAX_BOS) return -1;
        struct prog_bo *b = &p->bos[r.idx];
        if (v3d_bo_create_at(&b->bo, r.offset, r.size)) {
            st_log("abi: restore: GPU range %08x+%x is in use", r.offset, r.size);
            return -2;
        }
        b->handle = r.handle; b->flags = r.flags;
        if (snap_get(b->bo.map, b->bo.size)) return -1;
    }
    v3d_invalidate_caches();
    struct snap_audio a;
    if (snap_get(&a, sizeof a)) return -1;
#if USE_AUDIO
    if (a.open && audio_hw_ok()) {
        int k = astr[0].id < 0 ? 0 : astr[1].id < 0 ? 1 : -1;
        int id = k >= 0 ? audio_stream_open(a.rate, a.ch) : -1;
        if (id >= 0) { astr[k].p = p; astr[k].id = id; astr[k].cap = a.cap; astr[k].rate = a.rate; astr[k].ch = a.ch; audio_stream_set_filter_owner(id, p); }
    }
    {   // agent H: rc11 voices and sounds (same slots, held until the resume)
        int lost = ax_restore(p, snap_get);
        if (lost < 0) return -1;
        if (lost) st_log("abi: restore: %d audio voices / sounds could not come back (stale handles)", lost);
    }
#endif
    uint32_t has_ov;
    if (snap_get(&has_ov, 4)) return -1;
    if (has_ov) {
        struct ov_tab *t = calloc(1, sizeof *t);
        if (!t) return -1;
        p->ov = t;
        if (snap_get(t->title, sizeof t->title) || snap_get(&t->count, 4) || snap_get(t->items, sizeof t->items)) return -1;
        t->gen++;
        for (int i = 0; i < PIN_OVERLAY_MAX_ITEMS * 16; i++) {
            uint32_t words;
            if (snap_get(&words, 4) || words > 1 + 320 * 180) return -1;
            if (!words) continue;
            t->thumb[i] = malloc((size_t)words * 4);
            if (!t->thumb[i] || snap_get(t->thumb[i], (uint64_t)words * 4)) return -1;
        }
    }
    legacy_input_reset(route(p));
    inputdev_clear_taps();
    // Input starts clean: whatever was held at the suspend is released.
    for (unsigned u = 0; u < 256; u++)
        if (p->keys[u >> 3] & (1u << (u & 7))) abi_event_push(p, PIN_EV_KEY_UP, (int)u, 0);
    memset(p->keys, 0, sizeof p->keys);
    usbhid_poll(p->hid_prev);
#if USE_PADS
    pad_cur = gamepad_cursor();
    gamepad_guide_taken();
#endif
    if (p->app_type == PIN_APP_SHELL)
        for (int i = 2; i < 8; i++) if (p->hid_prev[i] >= 4 && p->hid_prev[i] != HID_HOME) set_key(p, p->hid_prev[i], 1);
    return 0;
}

void abi_teardown(struct prog *p)
{
    // Retire hardware jobs before returning any BO or image memory.
    gpu_drain_prog(p,UINT64_MAX);
    if(live_overlay_owner==p && sysui_active())sysui_overlay_close();
    context_tab_owner_gone(p);
    xfer_owner_gone(p->id);                       // its running transfers leave the transfer card
    live_overlay_end(p);
    native_ui_text_owner_gone(p);
    legacy_input_reset(route(p));
#if USE_PADS
    if(pad_route_owner==p) { pad_route_owner=0; padmedia_reset(); }
#endif
    appthreads_stop(p);
    toast_loading_frame(NULL);                    // retire the owner's system loading card
    launch_cover_abort(p);                        // failed/cancelled launch never leaves artwork backing live
    int nf = 0, nb = 0;
#if USE_AUDIO
    for (int i = 0; i < 2; i++)
        if (astr[i].p == p && astr[i].id >= 0) { audio_stream_close(astr[i].id); astr[i].id = -1; astr[i].p = 0; }
    ax_owner_gone(p);                                 // agent H: its sounds, voices and streams
#endif
    media_owner_gone(p);                              // agent H: its media session ends
    if (p->fds) {
        for (int i = 0; i < PROG_MAX_FDS; i++)
            if (p->fds[i].used) {
                if (!p->card_gone) { if (p->fds[i].dir) f_closedir(&p->fds[i].d); else f_close(&p->fds[i].f); }
                p->fds[i].used = 0;
                nf++;
            }
        free(p->fds);
        p->fds = 0;
    }
    release_main_display(p);                         // only the displayed owner's BOs require a main-plane detach
    p->n_planes = 0;
    if (p->bos) {
        for (int i = 0; i < PROG_MAX_BOS; i++)
            if (p->bos[i].handle) { v3d_bo_free(&p->bos[i].bo); p->bos[i].handle = 0; nb++; }
        free(p->bos);
        p->bos = 0;
    }
    p->evh = p->evt = 0;
    free(p->emanifest); p->emanifest = 0;
    if (p->slot == SLOT_GAME && p->app_type == PIN_APP_ENGINE) engset_unload();   // writes a change still pending
    if (p->ov) { for (int i = 0; i < PIN_OVERLAY_MAX_ITEMS * 16; i++) free(p->ov->thumb[i]); free(p->ov); p->ov = 0; }
    wreq_owner_gone(p);                               // worker requests: cancelled, their files closed
    netabi_release(p);                                // sockets + lookups it left open
    aac_abi_release(p);                               // AAC decoders it left open (agent E)
#if USE_VDEC
    vdec_abi_release(p);                              // agent H: the HEVC decoder if it held it
#endif
    st_log("abi: %s torn down", p->id);
    st_log("abi: slot %u pool %uK used after teardown; %d BOs %d files",
           (unsigned)p->slot, v3d_pool_used() >> 10, nb, nf);
}

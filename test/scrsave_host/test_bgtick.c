// test_bgtick.c - host test of the screensaver background tick (agent D):
// src/kernel/scrsave.c's kernel part with a fake loader on ucontext. The
// "saver" is a coroutine that calls its pause point every frame; the "shell"
// runs on main(). Checks that an idle screensaver steps aside every
// SCRSAVE_TICK_MS, the shell gets PIN_EV_BG_TICK and returns from its pause
// point, the slice ends at its frame commit (or after SCRSAVE_SLICE_MAX_MS),
// input wakes as before, and a launch / inhibit / shell exit in the slice ends
// the screensaver cleanly. run.sh builds it with a host kernel.h.
// GPL-2.0-or-later (this project).
#define _XOPEN_SOURCE 700
#include <ucontext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "scrsave.h"
#include "loader.h"
#include "loader_int.h"
#include "storage_int.h"
#include "games.h"
#include "sysui.h"
#include "wifi.h"
#include "../net/net.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ------------------------------------------------------------ clock (kernel.h shim)
uint64_t host_us;                                   // read by the shim's read_cntpct (1 MHz)

// ------------------------------------------------------------ fake kernel
struct prog *cur;
static struct prog shell_p, saver_p;
static int quiet = 1;
void st_log(const char *fmt, ...)
{
    if (quiet) return;
    va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); printf("\n");
}
uint64_t st_ms(void) { return host_us / 1000; }
int st_mkdir_p(const char *path) { (void)path; return 0; }
void *st_read_file(const char *path, size_t max, size_t *n)
{
    (void)path; (void)max;
    const char *js = "{\"timeout_min\": 1, \"choice\": \"random\"}";
    char *b = malloc(strlen(js) + 1);
    strcpy(b, js);
    *n = strlen(js);
    return b;
}
int storage_mounted(void) { return 1; }
int games_all_count(void) { return 1; }
int games_find(const char *id) { return strcmp(id, "org.test.saver") ? -1 : 0; }
int games_saver_engine(int i, const char **run_id, const char **entry) { (void)i; (void)run_id; (void)entry; return 0; }
int games_internal(int i, game_info_t *info, const char **entry, int *type, uint64_t *perms)
{
    (void)perms;
    if (i != 0) return -1;
    if (info) { memset(info, 0, sizeof *info); strcpy(info->id, "org.test.saver"); info->playable = 1; strcpy(info->category, "Screen savers"); }
    if (entry) *entry = "game.elf";
    if (type) *type = 3;
    return 0;
}
int sysui_active(void) { return 0; }
void guest_frame(struct prog *p) { (void)p; }
void wifi_kernel_frame(void) { }
void net_status(struct net_status *s) { memset(s, 0, sizeof *s); }
void audio_mute(int on) { (void)on; }

static int shown_shell;                              // abi_display_restore(shell) calls
void abi_display_restore(struct prog *p) { if (p == &shell_p) shown_shell++; }

// the shell's event queue
static int ev_tick, ev_resumed, ev_other;
void abi_event_push(struct prog *p, int type, int code, int value)
{
    (void)code; (void)value;
    if (p != &shell_p) return;
    if (type == SCRSAVE_EV_BG_TICK) ev_tick++;
    else if (type == 35) ev_resumed++;               // PIN_EV_RESUMED
    else ev_other++;
}

// ------------------------------------------------------------ fake loader (ucontext)
static ucontext_t saver_ctx, *ret_ctx;
static char saver_stack[256 * 1024];
static int saver_exit_code, saver_frames, saver_teardowns;
static int key_at_frame = -1;                         // the saver "polls" a key at this frame
static int remote_wake_at_frame = -1;                 // an fg_call (remote launch) runs at this saver frame

static void saver_exit(int code)
{
    saver_exit_code = code;
    saver_p.state = PROG_EXITED;
    setcontext(ret_ctx);
}
// the saver's ABI pause point: abi.c pump -> scrsave_frame, then prog_pause_point
static void saver_pause(void)
{
    host_us += 16000;
    saver_frames++;
    if (key_at_frame >= 0 && saver_frames >= key_at_frame) {   // poll_input: a key -> event_push -> scrsave_event
        key_at_frame = -1;
        scrsave_event(&saver_p, 1 /* KEY_DOWN */, 0, 0);
    }
    if (remote_wake_at_frame >= 0 && saver_frames >= remote_wake_at_frame) {
        remote_wake_at_frame = -1;
        scrsave_wake_any("remote launch");
    }
    scrsave_frame(&saver_p);
    if (saver_p.kill_req) saver_exit(-9);
}
static void saver_main(void)
{
    for (;;) saver_pause();
}

void prog_park(struct prog *p)
{
    p->state = PROG_PARKED;
    swapcontext(&saver_ctx, ret_ctx);
    p->state = PROG_RUNNING;
    cur = p;
}

static int run_saver(void)
{
    ucontext_t here;
    ucontext_t *prev_ret = ret_ctx;
    struct prog *prev = cur;
    ret_ctx = &here;
    cur = &saver_p;
    saver_p.state = PROG_RUNNING;
    swapcontext(&here, &saver_ctx);
    ret_ctx = prev_ret;
    cur = prev;
    if (saver_p.state == PROG_PARKED) return LOADER_PARKED;
    saver_teardowns++;
    saver_p.state = PROG_FREE;
    return saver_exit_code;
}

int loader_run_saver(const char *id, const char *dir, const char *save_dir, const char *entry,
                     const char *args, struct prog **out, char *err, size_t es)
{
    (void)id; (void)dir; (void)save_dir; (void)entry; (void)args; (void)err; (void)es;
    memset(&saver_p, 0, sizeof saver_p);
    saver_p.slot = SLOT_SAVER;
    strcpy(saver_p.id, "org.test.saver");
    getcontext(&saver_ctx);
    saver_ctx.uc_stack.ss_sp = saver_stack;
    saver_ctx.uc_stack.ss_size = sizeof saver_stack;
    saver_ctx.uc_link = 0;
    makecontext(&saver_ctx, saver_main, 0);
    saver_frames = 0;
    *out = &saver_p;
    return run_saver();
}
int loader_guest_continue(struct prog *p) { (void)p; return run_saver(); }

// ------------------------------------------------------------ the shell
// One shell frame: its event poll, then (in a slice) the BG_TICK work and a
// display commit, else a normal frame. Its pause point = scrsave_frame.
static int slice_frames;                              // shell pause points inside slices
static void shell_pause(int commit)
{
    host_us += commit ? 16000 : 1000;
    if (commit) scrsave_slice_done(&shell_p);        // a_display_commit / wait_vsync
    if (scrsave_covers(&shell_p)) slice_frames++;
    scrsave_frame(&shell_p);
}

static void reset(void)
{
    memset(&shell_p, 0, sizeof shell_p);
    shell_p.slot = SLOT_SHELL;
    shell_p.state = PROG_RUNNING;
    strcpy(shell_p.id, "org.pinstant.dashboard");
    cur = &shell_p;
    ev_tick = ev_resumed = ev_other = 0;
    shown_shell = 0;
    saver_teardowns = 0;
    key_at_frame = -1;
    remote_wake_at_frame = -1;
    scrsave_event(&shell_p, 1, 0, 0);                // the user was just here
}

// Run the shell until the screensaver starts (timeout 1 min).
static int idle_until_saver(void)
{
    for (int i = 0; i < 100000; i++) {
        shell_pause(1);
        if (scrsave_running()) return 1;
    }
    return 0;
}

int main(void)
{
    host_us = 5000000;

    // 1. idle start, slices every second, the shell keeps getting control
    reset();
    CHECK(idle_until_saver(), "the screensaver never started");
    CHECK(scrsave_covers(&shell_p), "after the first tick the shell should be in its slice");
    CHECK(ev_tick == 1, "one BG_TICK, got %d", ev_tick);
    CHECK(shown_shell == 0, "the shell's display must stay hidden in its slice");
    {
        uint64_t t0 = host_us;
        int ticks0 = ev_tick;
        for (int i = 0; i < 10; i++) {               // ten slices: the shell polls, then commits
            CHECK(scrsave_covers(&shell_p), "slice %d: shell not in a slice", i);
            shell_pause(0);                          // a yield (pin_input_update): the slice goes on
            CHECK(scrsave_covers(&shell_p), "slice %d: a yield must not end the slice", i);
            shell_pause(1);                          // its frame commit: the screensaver runs ~1 s, parks again
        }
        double secs = (double)(host_us - t0) / 1e6;
        CHECK(ev_tick - ticks0 == 10, "10 more ticks, got %d", ev_tick - ticks0);
        CHECK(secs > 9.5 && secs < 11.5, "about 1 s per slice, took %.2f s for 10", secs);
        CHECK(saver_frames > 500, "the screensaver kept running (%d frames)", saver_frames);
        CHECK(ev_resumed == 0 && shown_shell == 0, "no RESUMED / display while it runs");
    }

    // 2. a slice that never commits ends after SCRSAVE_SLICE_MAX_MS of yields
    {
        int t = ev_tick;
        uint64_t t0 = host_us;
        while (scrsave_covers(&shell_p) && host_us - t0 < 1000000) shell_pause(0);
        CHECK(host_us - t0 >= SCRSAVE_SLICE_MAX_MS * 1000ULL && host_us - t0 < (SCRSAVE_SLICE_MAX_MS + 1100) * 1000ULL,
              "slice of yields lasted %llu ms", (unsigned long long)((host_us - t0) / 1000));
        CHECK(ev_tick == t + 1, "the screensaver ran on and parked again");
    }

    // 3. a key while the screensaver runs wakes it (as before)
    key_at_frame = saver_frames + 5;
    shell_pause(1);                                   // slice over -> the saver polls the key
    CHECK(!scrsave_running(), "a key must wake the screensaver");
    CHECK(!scrsave_covers(&shell_p), "no slice after the wake");
    CHECK(ev_resumed == 1, "RESUMED once, got %d", ev_resumed);
    CHECK(shown_shell >= 1, "the shell's display is back");
    CHECK(saver_teardowns == 1, "torn down once, got %d", saver_teardowns);
    CHECK(cur == &shell_p, "cur is the shell again");

    // 4. a launch in the slice (app_launch -> scrsave_wake_for_shell) ends it at once
    reset();
    CHECK(idle_until_saver(), "second start");
    CHECK(scrsave_covers(&shell_p), "in a slice");
    scrsave_wake_for_shell(&shell_p);
    CHECK(!scrsave_running() && !scrsave_covers(&shell_p), "ended by the shell");
    CHECK(ev_resumed == 1 && shown_shell >= 1 && saver_teardowns == 1, "woke cleanly (resumed %d shown %d torn %d)",
          ev_resumed, shown_shell, saver_teardowns);
    CHECK(cur == &shell_p, "cur is the shell");
    shell_pause(1);
    CHECK(!scrsave_running(), "not straight back on (idle was reset)");

    // 5. screensaver_inhibit(1) in the slice ends it too; inhibit(0) lets it come back later
    reset();
    CHECK(idle_until_saver(), "third start");
    scrsave_inhibit(&shell_p, 1);
    CHECK(!scrsave_running() && saver_teardowns == 1, "inhibit(1) ends a parked screensaver");
    for (int i = 0; i < 6000; i++) shell_pause(1);  // 96 s
    CHECK(!scrsave_running(), "inhibited: no screensaver");
    scrsave_inhibit(&shell_p, 0);
    CHECK(idle_until_saver(), "back after inhibit(0)");

    // 6. the shell ends in its slice (crash, exit, watcher): the screensaver goes, no display / events
    int r0 = ev_resumed, s0 = shown_shell, t0 = saver_teardowns;
    CHECK(scrsave_covers(&shell_p), "in a slice before the shell goes");
    scrsave_shell_gone();
    CHECK(!scrsave_running() && saver_teardowns == t0 + 1, "torn down with the shell");
    CHECK(ev_resumed == r0 && shown_shell == s0, "nothing sent to a shell that's gone");

    // 6b. an outside request (remote launch): parked -> ended now; running -> killed at its next pause point
    reset();
    CHECK(idle_until_saver() && scrsave_covers(&shell_p), "fourth start, in a slice");
    scrsave_wake_any("remote launch");
    CHECK(!scrsave_running() && ev_resumed == 1 && saver_teardowns == 1, "wake_any while parked");
    reset();
    CHECK(idle_until_saver(), "fifth start");
    shell_pause(1);                                   // slice over: the saver runs (and parks again)
    remote_wake_at_frame = saver_frames + 3;         // fg_call at the saver's own pause point
    shell_pause(1);
    CHECK(!scrsave_running() && ev_resumed == 1 && saver_teardowns == 1, "wake_any while running (resumed %d torn %d)",
          ev_resumed, saver_teardowns);
    scrsave_wake_any("nothing");
    CHECK(!scrsave_running(), "wake_any with no screensaver: no-op");

    // 7. a wake call outside a slice changes nothing
    reset();
    scrsave_wake_for_shell(&shell_p);
    scrsave_shell_gone();
    CHECK(!scrsave_running() && ev_resumed == 0, "no-op without a screensaver");

    // 8. Preview: the shell's own call waits for the end, no slices
    reset();
    key_at_frame = 200;                               // ~3 s in, longer than a tick
    int code = scrsave_run(&shell_p, "org.test.saver", 1);
    CHECK(code == -9, "preview woken by a key returns -9, got %d", code);
    CHECK(ev_tick == 0, "no ticks in a preview, got %d", ev_tick);
    CHECK(ev_resumed == 1 && !scrsave_running(), "preview ended");

    printf("scrsave bgtick: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

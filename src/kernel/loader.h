// loader.h - load and run programs (games, later the shell) built with the
// Pinstant SDK: static-PIE AArch64 ELF + the kernel ABI (pin_abi.h).
// PLATFORM_PLAN.md sections 6, 6a-6c. GPL-2.0-or-later.
//
// Memory: two program slots, so a suspended game can stay resident while the
// shell (dashboard) runs:
//   game slot   0x80000000 .. 0xC0000000  (1 GB: image, entry stack, heap)
//   shell slot  0xC0000000 .. 0xEC000000  (704 MB)
//   saver slot  0xEC000000 .. 0xFC000000  (256 MB: a screensaver, run over
//               the frozen shell; scrsave.c)
// (the kernel's own heap is 0x40000000 .. 0x80000000, the kernel image
// below 256 MB). Each slot's image and heap are within 2 GB of each other.
//
// Each program runs on its own context (registers + stack): sys_exit, a
// suspend or a force-kill switch back to the kernel context, so the kernel
// never depends on the program returning.
#ifndef LOADER_H
#define LOADER_H

#include <stddef.h>
#include <stdint.h>

struct prog;

enum { SLOT_GAME = 0, SLOT_SHELL = 1, SLOT_SAVER = 2, SLOT_MICRO = 3, SLOT_DUO = 4, SLOT_BG0 = 5, SLOT_BG_LAST = 12, SLOT_COUNT };   // DUO: copy 2 of a Duo pair (duo.c)   // BG: resident background microapps (bgsched.c: 8 records, memory from its pool)   // SAVER: screensavers and modal apps (guest.c)

#define LOADER_SUSPENDED 0x10000   // loader_run/resume result: program frozen, not exited
#define LOADER_HUNG      (-10)     // exit code of a program the watcher closed (watch.c)
#define LOADER_PARKED    0x10001   // agent D: a guest parked itself (prog_park), resume with loader_guest_continue

// 1 if this kernel implements ABI major `major` (manifest "sdk_api").
int loader_abi_supported(int major);

// Load <game_dir>/<entry> (FatFs paths) into the game slot and run it with
// the game folder read-only and <save_dir> read-write; return when it exits
// (exit code >= 0), is suspended (LOADER_SUSPENDED), or fails to start
// (< 0, err filled): -2 bad ELF, -3 out of memory, -4 ABI not supported,
// -5 I/O error, -6 a suspended game must be quit first.
int loader_run(const char *id, const char *game_dir, const char *save_dir,
               const char *entry, int abi_major, char *err, size_t errsz);

// Suspended game: the one frozen in RAM, else the newest snapshot on the
// card (suspend.c); its game id or NULL. Resume it (same results as
// loader_run); or tear the RAM copy down without running it again.
const char *loader_suspended_id(void);
const char *loader_cur_describe(int *slot);   // the panic log: the running program's id (0 = none) and slot
int  loader_resume(void);
// 1 if launching `id` must wait: another game is suspended in RAM only (a
// game also on the card is simply freed; the same game just continues).
int  loader_launch_blocked(const char *id);
#define PIN_E_NOSUSPEND_K (-24)   // = PIN_E_NOSUSPEND (rc9 proposal, docs/app-lifecycle-abi.patch)
int loader_make_room(const char *id, int quit_ok);
int loader_suspend_to_card(void);
int loader_make_room_check(const char *id);
int loader_request_pending(void);           // a launch / resume already requested   // 0 or PIN_E_NOSUSPEND_K (PIN_LAUNCH_F_CHECK)
int loader_check_elf(const char *path, char *err, size_t es);   // 0 = load_elf would accept it         // 0 ok, 1 nothing in RAM, -1 can't
void loader_kill_suspended(void);
// (agent E, /v1/status) The program on screen: its slot (SLOT_*) and id, or
// -1. A screensaver / modal app is in front of a running game, a game in
// front of the shell; microapps count as in front while they run.
int loader_front(const char **id);
// The programs loaded behind it (running or suspended, not the front one):
// up to max ids with their slots and states (PROG_* in loader_int.h:
// 1 running, 2 suspended, 5 parked); returns how many.
int loader_behind(const char **ids, int *slots, int *states, int max);

// Engine-run game (6d): set engine_req before loader_run(engine_id,
// game_dir, game_save_dir, engine_entry, ...) to start the engine ELF from
// engine_dir with this launch info. Consumed (cleared) by the next start.
struct loader_engine_req {
    int duo;  // the selected engine opted in
    const char *engine_dir, *engine_save_dir;
    const char *format;
    uint32_t format_api;
    const char *game_id;
    uint32_t game_version;
    int n_content;
    const char *content[16];
};
extern const struct loader_engine_req *engine_req;

// Shell mode (PLATFORM_PLAN.md 6b): run the installed shell `shell_id`
// in the shell slot; app_launch()/app_resume() from the shell run the app in
// the game slot, then the shell starts again with the result. Returns when
// the shell exits by itself (its code), or < 0 if it can't run / crashed 3
// times in a row (caller falls back to the built-in dashboard).
int loader_shell_session(const char *shell_id, char *err, size_t errsz);
// Same, for a shell outside the card registry (system drive, 3a; agent E):
// its folder (read-only GAME root), save folder (SAVE root), entry ELF and
// granted permissions come from the caller (sysboot.c verified the manifest).
int loader_shell_session_dir(const char *shell_id, const char *dir, const char *save_dir,
                             const char *entry, uint64_t perms, char *err, size_t errsz);

// Screensaver (scrsave.c): start <dir>/<entry> in the saver slot with argv[1]
// = args and run it on the CALLER's context (the shell's pause point) until
// it exits or is killed. *out = its program (valid until the next start).
// Exit code, or < 0 if it could not start (err filled).
int loader_run_saver(const char *id, const char *dir, const char *save_dir, const char *entry,
                     const char *args, struct prog **out, char *err, size_t errsz);
// Run a guest program (guest.c, scrsave.c) nested in the current pause
// point: SLOT_SAVER (screensaver / modal app over the frozen shell) or
// SLOT_MICRO (microapp over the mini-dash). hid = the key report held now
// (no KEY_DOWN for it), or 0. Returns its exit code; *out = the program.
int loader_run_guest(int slot, const char *id, const char *dir, const char *save_dir, const char *entry,
                     const char *args, uint32_t reason, const unsigned char hid[8], struct prog **out,
                     char *err, size_t es);
// agent D (screensaver background tick): run a parked guest again from where
// it parked, on the caller's context. Returns its exit code (torn down),
// or LOADER_PARKED if it parked again.
int loader_guest_continue(struct prog *p);

// Background microapp (bgsched.c): load <dir>/<entry> into slot (SLOT_BG0..)
// at [base, base+size) (its granules of the background pool) and set up its
// context WITHOUT running it; it gets get_abi as its table.
int loader_start_bg(int slot, uint64_t base, uint64_t size, const char *id, const char *dir, const char *save_dir, const char *entry,
                    uint32_t reason, const void *(*get_abi)(uint32_t, uint32_t), struct prog **out,
                    char *err, size_t es);

// ---- hooks for the system overlay (PLATFORM_PLAN.md 6c; overlay itself is
// built later). Called by the kernel input layer / overlay code.
void loader_overlay_toggle(void);          // Home key (HID 0x4A) pressed
int  loader_overlay_active(void);
void loader_request_quit(void);            // QUIT_REQUEST event + 5 s grace, then force
void loader_request_suspend(void);         // freeze at the next pause point
void loader_request_suspend_ram(void);     // ... in RAM only, no snapshot to the card (hold Home)
void loader_home_hold(void);               // Home / Guide held (homekey.c): go to the dashboard
void loader_request_kill(void);            // force-kill at the next kernel entry
// The running program p itself asks to end / to be suspended (pin_abi
// sys_request_quit / sys_request_suspend, rc9 proposal): 0 = accepted
// (QUIT_REQUEST / SUSPENDING follow), else PIN_E_*. flags & 1
// (PIN_REQUEST_CHECK) = only say whether it would be accepted now.
int  loader_app_request_quit(struct prog *p, uint32_t flags);
int  loader_app_request_suspend(struct prog *p, uint32_t flags);

#endif

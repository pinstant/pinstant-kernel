// loader_int.h - shared between loader.c and abi.c. GPL-2.0-or-later.
#ifndef LOADER_INT_H
#define LOADER_INT_H

#include <stdint.h>
#include "pin_abi.h"
#include "v3d.h"
#include "../fatfs/ff.h"

// Event codes proposed to the SDK (PLATFORM_PLAN.md 6c); until pin_abi.h has
// them: PAUSED/RESUMED reuse FOCUS_LOST/GAINED, SUSPENDING = 36,
// SESSION_* reserved 48..63.
#ifndef PIN_EV_PAUSED
#define PIN_EV_PAUSED_DRAFT     34
#define PIN_EV_RESUMED_DRAFT    35
#define PIN_EV_SUSPENDING_DRAFT 36
#else
#define PIN_EV_PAUSED_DRAFT     PIN_EV_PAUSED
#define PIN_EV_RESUMED_DRAFT    PIN_EV_RESUMED
#define PIN_EV_SUSPENDING_DRAFT PIN_EV_SUSPENDING
#endif

// Screensaver launch reason (docs/screensaver-rc7-abi.patch); argv[1] carries
// "tz=<IANA> store=<url> [preview=1]".
#ifndef PIN_LAUNCH_SCREENSAVER
#define PIN_LAUNCH_SCREENSAVER_DRAFT 6
#else
#define PIN_LAUNCH_SCREENSAVER_DRAFT PIN_LAUNCH_SCREENSAVER
#endif

struct ctx {
    uint64_t x[12];          // x19..x30
    uint64_t sp;
    uint64_t d[8];           // d8..d15
};

enum { PROG_FREE = 0, PROG_RUNNING, PROG_SUSPENDED, PROG_EXITED, PROG_HUNG, PROG_PARKED };   // HUNG: stopped by the watcher (watch.c); PARKED: a guest gave the shell a slice (agent D, scrsave.c)

#define PROG_MAX_FDS 32
// Vulkan pipelines and map resources can exceed 4096 small BOs before the
// shared byte pool is full. Handles remain bounded, per-program and reusable.
#define PROG_MAX_BOS 16384
#define PROG_EVQ     128

struct prog_fd {
    int used, dir;
    FIL f;
    DIR d;
    // for re-opening after a restore from a suspend snapshot (suspend.c)
    int stale;                   // could not be re-opened: every call fails, close frees it
    uint32_t root, oflags;       // as passed to fs_open
    uint32_t dir_n;              // f_readdir calls so far (directories)
    char path[300];              // FatFs path
};

struct prog_bo {
    uint32_t handle;         // 0 = free
    uint32_t flags;
    struct v3d_bo bo;
    uint64_t gpu_ticket;     // last global FIFO ticket whose handle list named this BO (0 = none): WAIT_BO waits for it
    uint32_t scanned;        // has been in a committed plane set: may still be on screen behind a NOWAIT commit
};

struct ov_item {
    uint32_t id; uint16_t kind, flags;
    int32_t value, min, max, step;
    char label[64];
    char text[256];
};
struct ov_tab {                          // an app's overlay tab (kernel copy)
    char title[48];
    uint32_t count, gen;
    struct ov_item items[PIN_OVERLAY_MAX_ITEMS];
    uint32_t *thumb[PIN_OVERLAY_MAX_ITEMS * 16];   // [0] = w | h << 16, then XRGB
};

struct prog {
    int state, slot;
    char id[72];
    char game_dir[128], save_dir[128];
    uint64_t base, size, image_size;
    uint64_t entry, stack_top, heap_base, heap_size;
    uint32_t abi_major;
    struct ctx ctx;
    struct ctx *ret;                     // context exit/suspend switch back to
    struct pin_boot boot;
    uint64_t perms;                      // PIN_PERM_* granted
    char engine_dir[128];                // PIN_ROOT_ENGINE (engines only)
    char engine_save_dir[128];           // PIN_ROOT_ENGINE_SAVE
    struct pin_engine_launch elaunch;    // boot.engine when an engine runs a game
    const char *econtent[17];
    char econtent_buf[16][96];
    char eformat[33], egame_id[72];
    char *emanifest;                     // malloc'd, freed at teardown
    struct ov_tab *ov;                   // overlay tab or NULL
    int app_type;                        // PIN_APP_*
    char *argv_store[4];
    char args[128];
    char last_app[72];
    int exit_code;
    // lifecycle requests
    volatile int suspend_req, kill_req;
    uint64_t quit_deadline;
    // two-phase suspend (docs/suspend-design.md 3.1): SUSPENDING is pushed,
    // the program runs until it has taken the event and finished a frame
    // (or the grace time ends), then it is frozen.
    int susp_phase;                      // 0 none, 1 event queued, 2 event taken
    int susp_ram;                        // this suspend stays in RAM (hold Home -> dashboard): no card write
    int susp_evidx;                      // evq index of SUSPENDING, -1 = not queued
    uint64_t susp_deadline, susp_vbl, susp_start;
    // suspend to disk (suspend.c): program time = counter time + t_off_us
    int64_t t_off_us;
    uint64_t t_frozen_us;                // program time at the freeze
    int32_t resumed_value;               // RESUMED event value after a restore (us suspended)
    int persisted;                       // the RAM-frozen copy is also on the card
    int susp_mode;                       // PIN_SUSPEND_*: manifest "suspend", or suspend_mode()
    uint64_t last_input_ms;              // st_ms() of the last key / button press (requests)
    char elf_path[200];                  // the ELF that runs (engine's for engine-run games)
    // ABI resources (abi.c)
    struct prog_fd *fds;                 // PROG_MAX_FDS
    struct prog_bo *bos;                 // PROG_MAX_BOS
    uint32_t next_bo;
    int64_t fence_submitted, fence_done;
    struct pin_plane planes[4];
    uint32_t n_planes;
    struct pin_event evq[PROG_EVQ];
    int evh, evt;
    uint8_t hid_prev[8];
    uint8_t keys[32];
    char logbuf[160];
    int loglen;
    int card_gone;
    uint32_t card_gen;
    int job_running;
    uint32_t input_flags;                // INP1 PIN_INPUT_F_* (pin_input_abi.h); 0 at start
    uint16_t dz_stick, dz_trig;          // INP1 pad deadzone
    int16_t dz_last[4][6];               // the last processed axis value sent (deadzone on)
};

extern struct prog *cur;
int loader_live_game(const struct prog *p);
int loader_live_panel(const struct prog *p);

// loader.c
int  loader_run_prog(struct prog *p);
int  loader_request_pair(const char *id, int mode);
int  loader_request_launch(const char *id, const char *args);   // shell app_launch
int  loader_request_resume(void);
int  loader_quit_suspended(uint32_t grace_ms);
extern const char *launch_args;          // argv[1] for the next games_launch
    // run until exit/suspend (nests: a shell can run a game)
void prog_exit(struct prog *p, int code) __attribute__((noreturn));
void prog_pause_point(struct prog *p);
// agent D: from p's own pause point: leave p as it is and return to whoever
// ran it (loader_run_prog returns LOADER_PARKED); returns when it is run again.
void prog_park(struct prog *p);
void cache_clean_range(const void *p, size_t n);
void cache_invalidate_range(void *p, size_t n);
void cache_sync_code(const void *p, size_t n);

// abi.c
const struct pin_abi *abi_get_table(uint32_t major, uint32_t min_size);
const struct pin_abi *abi_get_abi(uint32_t major, uint32_t min_size);   // pin_boot.get_abi
void abi_prog_init(struct prog *p);
int  loader_first_party(const struct prog *p);   // appident.h: a real org.pinstant.* package (loader.c)
void abi_teardown(struct prog *p);           // free BOs, close files, display back to the kernel
// agent D: the resident shell (loader.c)
int  loader_shell_stay(struct prog *p, int on);
int  loader_shell_stays(const struct prog *p);
int  loader_shell_parked(void);
int  loader_shell_park(struct prog *p);
int  loader_shell_evict(void);
void abi_display_save_and_release(struct prog *p);
void abi_display_park(struct prog *p);           // agent D: a resident shell parked for a live game: no copy
void abi_display_unpark(struct prog *p);         // ... the copy after all, before its memory goes
void abi_display_restore(struct prog *p);
void abi_display_reveal(struct prog *p);    // planes only, no game lifecycle transition
int  abi_display_owned(const struct prog *p);       // agent D: p's planes are what the main plane shows
void abi_event_push(struct prog *p, int type, int code, int value);
void abi_event_push_ex(struct prog *p, int type, int code, int value, int value2, int device);
uint64_t abi_vblanks(void);                  // frames presented so far (display_commit / wait_vsync)
uint64_t abi_prog_time_us(struct prog *p);   // time_us() as program p sees it
// suspend to disk: kernel-side resources of p into / out of the open
// snapshot (suspend.c snap_put / snap_get). 0 = ok.
int  abi_snapshot_save(struct prog *p);
int  abi_snapshot_load(struct prog *p);      // p is the restored struct; re-creates fds, BOs, audio, overlay

// suspend.c
int  snap_put(const void *data, uint64_t n);
int  snap_get(void *data, uint64_t n);

#endif

// sysboot.h - boot flow on the system drive: shell selection from
// system/shell.json, OS tryboot A/B + promotion, system/update.log.
// PLATFORM_PLAN.md 3a. GPL-2.0-or-later (this project).
#ifndef SYSBOOT_H
#define SYSBOOT_H

#include <stdint.h>

typedef struct {
    char id[80];
    long version;
    char dir[200];             // "1:/system/shells/<id>/<version>"
    char entry[64];
    uint64_t perms;            // PIN_PERM_* from the manifest
} sysboot_shell_t;

// ---- recovery (PLATFORM_PLAN 3a v1.9c) -------------------------------
// The boot screen only launches the configured dashboard from the system
// drive. When none can run, sysboot_run() calls recovery_run() (agent D's
// recovery screen). Until that lands, a weak default returns
// SYSREC_GIVE_UP and the kernel main loop shows its built-in dashboard.
enum {
    SYSREC_NO_DRIVE = 1,       // no PINSTANTSYS drive
    SYSREC_NO_CONFIG,          // system/shell.json missing / unreadable / bad id
    SYSREC_NOT_INSTALLED,      // no version of the shell installed
    SYSREC_VERIFY_FAILED,      // installed, but no version passes sha256
    SYSREC_CRASHED,            // crashed 3x in a row (loader) or failed to start
    SYSREC_USER,               // Esc held / tapped during the boot wait
};
typedef struct {
    int  reason;               // SYSREC_*
    char shell_id[80];         // from shell.json ("" if unknown)
    long failed_version;       // the version that crashed / was asked for, -1 = none
    char detail[96];           // one line for the screen, e.g. the verify error
    int  n_prev;               // other installed versions that verify, newest first
    long prev[8];
} sysboot_recovery_t;
#define SYSREC_RETRY    1      // recovery changed something: pick + launch again
#define SYSREC_GIVE_UP  0      // stop (kernel main loop)
int  recovery_run(const sysboot_recovery_t *rc);   // weak default in sysboot.c

// For the recovery screen:
// "try previous version": shell.json = {id, version v, pinned true}. 0 / < 0.
int  sysboot_use_version(const char *id, long version);
// Install the newest dashboard from the default store into
// system/shells/<id>/<v>/ and point shell.json at it ("latest", unpinned).
// progress(pct 0..100) is called all the time while it works (draw a frame
// + pump the network there). 0 = ok, < 0 = PIN_E_*: PIN_E_NOTCONN = no
// address / DNS / connect failure (retry later), PIN_E_NOENT = the store has
// no such shell, PIN_E_NOSPC = drive full. Implemented in sysupdate.c.
int  sysboot_install_latest(const char *id, void (*progress)(int pct, void *ctx), void *ctx);

// Boot: wait for the system drive (boot logo keeps animating), log the OS
// slot, run the selected shell; if it can't run, recovery_run(). Returns
// only when recovery gives up (the kernel main loop then runs).
void sysboot_run(void);
// 0 = ELF shell in *out; otherwise SYSREC_* with *rc filled.
int  sysboot_prepare(sysboot_shell_t *out, sysboot_recovery_t *rc);

void sysboot_frame(void);       // per frame / ABI pump: tryboot health -> promote
void sysboot_health_arm(void);  // the dashboard is up: healthy in 30 s
// Boot timeline (fast-boot work): sysboot_mark() records a milestone with
// the counter value (counts from SoC reset, so "entry" = firmware time);
// the first frame a shell commits logs the timeline to system/update.log.
void sysboot_mark_at(const char *what, uint64_t ticks);
void sysboot_shell_frame(void);
int sysboot_app_display_seen(void);
#define sysboot_mark(w) sysboot_mark_at((w), 0)
int  sysboot_is_tryboot(void);
// Reboot into os/next once (firmware tryboot). Returns < 0 if not possible
// (no system drive, no os/next/kernel8.img); does not return otherwise.
int  sysboot_tryboot(void);
// remote.c: a kernel is being deployed to os/<slot>: cancel this tryboot's promotion.
void sysboot_os_replaced(const char *slot);
#if USE_BOOTIMG
void sysboot_img_plain_deploy(void);   // boot.img A/B: a plain kernel deploy drops a stale tryboot.img
#endif
// remote.c: a PC asked for a tryboot (call before the reboot): the new
// kernel is promoted only after sysboot_confirm() (POST /v1/os/confirm),
// else it reboots into os/current after 5 minutes.
void sysboot_mark_remote_tryboot(void);
int  sysboot_confirm(void);    // 1 = confirmed now, 2 = already / promoting, 0 = nothing to confirm
uint32_t sysboot_set_tryboot_flag(void);   // perfboot.c: the next boot reads tryboot.txt (an overclock trial)
void sysboot_before_reboot(void);   // pi_reboot: finish (or run) a confirmed promotion first
// Recovery: is there an os/previous (its version in v)? Start it with
// tryboot (copied to os/next; no return on success, < 0 failed).
int  sysboot_previous_os(char *v, size_t n);
int  sysboot_try_previous_os(void);
// Append a line to system/update.log (and the debug log).
void sysboot_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// routine line: kept in RAM, written with the next sysboot_log() line
void sysboot_logq(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif

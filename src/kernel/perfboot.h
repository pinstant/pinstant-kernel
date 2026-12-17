// perfboot.h - overclock ceilings on the system drive (perfboot.c,
// docs/performance.md). GPL-2.0-or-later.
#ifndef PERFBOOT_H
#define PERFBOOT_H
// sysboot_prepare, the drive up: the trial / crash-guard bookkeeping.
// 1 = this firmware tryboot is an overclock trial (not an OS update's).
int  perfboot_early(int fw_tryboot);
// sysboot_frame: perf.json (re)read; once healthy and may_write, the ceilings' writes.
void perfboot_frame(int healthy, int may_write);
// A file was written or renamed (abi.c, storage.c): perf.json changed?
void perfboot_path_changed(const char *path);
// pi_reboot (a restart, not a halt): an armed trial runs on this restart.
void perfboot_before_restart(void);
// sysboot_tryboot (an OS update's tryboot): undo an armed trial first.
void perfboot_cancel_trial(void);
#endif

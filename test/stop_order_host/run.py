#!/usr/bin/env python3
"""Every stop ends the same way: finish a tryboot promotion, stop taking
writes to the system drive, flush what is queued, and only then reset.

Runs the real pi_stop_prepare and pi_reboot (cut out of kernel.c) against a
small model of the drive, and checks in the sources that every route to a
reset (the safe stop, an unattended update restart, Ctrl+Alt+Del, a second
Ctrl+Alt+Del, "Start again" after a halt) goes through them."""
import os, re, subprocess, tempfile
from pathlib import Path
root = Path(__file__).resolve().parents[2]
def src(p): return (root / p).read_text(encoding='utf-8', errors='replace').replace('\r\n', '\n')
def body(text, head):
    a = text.index(head); b = text.index('\n}\n', a) + 3
    return text[a:b]
kernel = src('src/kernel/kernel.c')
prepare = body(kernel, 'void pi_stop_prepare(void)')
reboot = body(kernel, 'void pi_reboot(void)')
harness = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static jmp_buf reset_done;
#define KLOG_F_REBOOT 1
// ---- a model of the system drive: FatFs accepts a write only while the
// volume is registered; an accepted write is queued in RAM; the flush puts
// the queue on the key; a reset with sectors still queued has lost them.
static int registered = 1, queued, on_key, refused, lost_at_reset = -1;
static char order[32]; static int n;
static void mark(char c) { assert(n < 31); order[n++] = c; order[n] = 0; }
static int fs_write(void) { if (!registered) { refused++; return -1; } queued++; return 0; }
static int promotion_steps, late_writer;
void sysboot_before_reboot(void) { mark('P'); for (int i = 0; i < promotion_steps; i++) assert(fs_write() == 0); }
void sysdrive_freeze(void) { mark('Z'); registered = 0; }
int sysdrive_flush(uint32_t stall_ms) { assert(stall_ms == 15000); mark('F'); on_key += queued; queued = 0; return 1; }
static void (*perfboot_before_restart)(void);
static void watchdog_arm_raw(unsigned ticks) { assert(ticks == (2u << 16)); mark('w'); }
static void pi_watchdog_emergency(void) { mark('R'); lost_at_reset = queued; longjmp(reset_done, 1); }
static void dbg_log(const char *s) { (void)s; if (late_writer) fs_write(); }      // another core writing a log line now
static void klog_mark(uint32_t f, uint64_t t) { (void)f; (void)t; }
static void console_flush(int ms) { (void)ms; if (late_writer) fs_write(); }       // up to a second: plenty of time for a writer
static uint64_t read_cntpct(void) { return 0; }
static uint64_t read_cntfrq(void) { return 1; }
static int stop_prepared;
''' + prepare + reboot + r'''
static void fresh(void) { registered = 1; queued = on_key = refused = 0; lost_at_reset = -1; n = 0; order[0] = 0; stop_prepared = 0; promotion_steps = late_writer = 0; }
int main(void)
{
    // 1. a restart with a promotion to finish and writes already queued
    fresh(); promotion_steps = 3; queued = 5;
    if (!setjmp(reset_done)) pi_reboot();
    assert(!strcmp(order, "PZFwR"));                 // promotion, freeze, flush, (watchdog guard), reset
    assert(on_key == 8 && lost_at_reset == 0);       // the promotion's writes were accepted and are all on the key

    // 2. a writer on another core between the flush and the reset: refused, not queued and lost
    fresh(); late_writer = 1; queued = 2;
    if (!setjmp(reset_done)) pi_reboot();
    assert(!strcmp(order, "PZFwR") && lost_at_reset == 0 && refused == 2 && on_key == 2);

    // 3. shut down: the halt prepares without resetting; "Start again" resets later.
    //    The promotion runs once; the flush still comes before the reset.
    fresh(); promotion_steps = 1; queued = 1;
    pi_stop_prepare();
    assert(!strcmp(order, "PZF") && on_key == 2 && queued == 0 && !registered);
    assert(fs_write() < 0);                          // halted: nothing is written from here on
    if (!setjmp(reset_done)) pi_reboot();
    assert(!strcmp(order, "PZFZFwR") && lost_at_reset == 0 && on_key == 2);

    // 4. a second reset request while the first is flushing (Ctrl+Alt+Del twice):
    //    no second promotion, and again nothing queued at the reset
    fresh(); queued = 4;
    pi_stop_prepare();
    if (!setjmp(reset_done)) pi_reboot();
    assert(order[0] == 'P' && !strchr(order + 1, 'P') && lost_at_reset == 0 && on_key == 4);
    puts("stop order: promotion, freeze, flush, reset on every route; late writers refused; nothing queued at the reset");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='stop-order-') as t:
    c = Path(t) / 't.c'; exe = Path(t) / 't'; c.write_text(harness)
    subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-address',
                    '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

# ---- the routes, in the sources ---------------------------------------------------
def order(text, *parts):
    at = -1
    for p in parts:
        i = text.find(p, at + 1)
        assert i > at, f'missing or out of order: {p!r}'
        at = i
# Ordinary restarts commit the terminal reset after the drive and console drain.
order(reboot, 'pi_stop_prepare();', 'watchdog_arm_raw(2 << 16)', 'klog_mark(KLOG_F_REBOOT',
      'console_flush(1000)', 'pi_watchdog_emergency();')
assert 'pi_watchdog_arm(' not in reboot
order(prepare, 'sysboot_before_reboot()', 'sysdrive_freeze()', 'sysdrive_flush(15000)')
# the freeze is FatFs's unmount of the system volume, and nothing else
drive = src('src/kernel/sysdrive.c')
assert re.search(r'void sysdrive_freeze\(void\)\s*\{\s*f_mount\(0, SYS_DRV, 0\);\s*\}', drive)
# ...which writes nothing: flushing is sysdrive_flush's job (the premise of the order above)
ff = src('src/fatfs/ff.c'); fm = ff[ff.index('FRESULT f_mount ('):]; fm = fm[:fm.index('\n}\n')]
assert 'sync' not in fm and 'disk_write' not in fm and 'disk_ioctl' not in fm
# the safe stop: the game card is flushed, then a restart goes through pi_reboot and a halt through pi_stop_prepare
ss = src('src/kernel/safestop_sys.c'); fin = body(ss, 'static void __attribute__((noreturn)) finish(void)')
order(fin, 'storage_write_flush(15000)', 'pi_reboot();', 'pi_stop_prepare();', 'pi_reboot();')
order(fin, 'pi_stop_prepare();', 'pi_poweroff_attempt();')   # a power-off attempt, if ever enabled, comes after it too
req = body(ss, 'void safestop_request_stop(int how, int flags)')
order(req, 'SAFESTOP_F_FORCE', 'pi_reboot();')            # asked again while stopping: reset now, through pi_reboot
assert 'finish();' in req
for f in ('src/kernel/safestop_sys.c', 'src/kernel/safestop.c', 'src/kernel/sysboot.c', 'src/kernel/usbhid.c', 'src/kernel/bootimg.c'):
    if (root / f).exists():
        t = src(f)   # the 15 s keep-alive while it works is allowed; a short timeout (a reset) is not
        assert all(m == '15 << 16' for m in re.findall(r'pi_watchdog_arm\(([^)]*)\)', t)), f + ' resets by itself'
        assert 'watchdog_arm_raw' not in t and 'PM_RSTC' not in t and 'pi_poweroff_attempt' not in t.replace('if (SAFESTOP_TRY_POWEROFF) pi_poweroff_attempt();', ''), f + ' resets by itself'
# Ctrl+Alt+Del: the save-first restart, forced on the second press; without the safe stop, pi_reboot
hk = body(src('src/kernel/usbhid.c'), 'static void stop_hotkey(void)')
order(hk, 'safestop_request_stop(1', '2 /* SAFESTOP_F_FORCE */', 'else pi_reboot();')
# an OS deploy: the marker and the one-shot flag are written, then the stop is asked for; the drive
# is not unmounted here (a game's saves go to it while the stop waits), and never reset directly
sb = src('src/kernel/sysboot.c'); tb = body(sb, 'int sysboot_tryboot(void)')
order(tb, 'st_write_atomic(TRY_MARKER', 'mb_reboot_flags(1, 1)', 'safestop_request_stop(SAFESTOP_RESTART')
assert 'f_mount(' not in tb and 'pi_reboot' not in tb and 'SAFESTOP_F_UNATTENDED' in tb
order(body(sb, 'void sysboot_frame(void)'), 'act == TRY_REVERT', 'mb_reboot_flags(1, 0)',
      'safestop_request_stop(SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED | SAFESTOP_F_TIMEOUT)')
print('stop routes: safe stop, unattended update, Ctrl+Alt+Del (once and twice), halt then start again all end in pi_stop_prepare')

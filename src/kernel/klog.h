// klog.h - the kernel log ring: everything written to the console UART
// (uart_puts: dbg_log lines, st_log, printf) is also kept here, so the remote
// service (src/net/remote.c) can serve and stream it.
//
// The ring sits in RAM that survives a warm reset (klog.c), so the next
// boot can show and save the previous boot's log: after a crash, a hang
// (watchdog reset) or a requested reboot.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef KLOG_H
#define KLOG_H

#include <stdint.h>
#include <stddef.h>

#define KLOG_SIZE (256 * 1024)      // bytes kept (power of two)

void klog_putc(char c);
void klog_puts(const char *s);

// Bytes ever written (a cursor: position of the next byte).
uint64_t klog_head(void);
// Oldest cursor still in the ring.
uint64_t klog_tail(void);
// Copy up to n bytes starting at *cursor (moved up to the oldest kept byte
// if it fell out of the ring); advances *cursor. Returns bytes copied.
size_t klog_read(uint64_t *cursor, char *out, size_t n);

// How this boot ends, recorded for the next boot (and written to RAM now).
#define KLOG_F_REBOOT 1u            // pi_reboot (asked for: pinctl, update, Ctrl+Alt+Del)
#define KLOG_F_PANIC  2u            // CPU exception (crash)
void klog_mark(uint32_t flags, uint64_t uptime_ms);

// The previous boot's log, if this boot followed a warm reset. 0 = none
// (power-up). flags = KLOG_F_* it recorded; neither set = it hung or was
// reset by the watchdog / reset line.
int    klog_prev_info(uint64_t *head, uint32_t *flags, uint32_t *boot_seq, uint64_t *end_ms);
size_t klog_prev_read(uint64_t *cursor, char *out, size_t n);   // like klog_read
uint32_t klog_boot_seq(void);       // warm boots since power-up (0 = first)

#endif

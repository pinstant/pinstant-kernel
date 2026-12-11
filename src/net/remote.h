// remote.h - remote control / debug service (PLATFORM_PLAN.md §3a).
//
// HTTP/1.1 + JSON on TCP 7800 (plus a WebSocket for the log stream), served
// from the kernel main loop inside the network's per-frame time slice. Off
// unless developer mode is on: system/remote.json {"enabled": true}, the
// system/devmode key file, or -DREMOTE_FORCE_ON=1 (devmode.h). LAN sources only; every request but
// /v1/hello and pairing needs "Authorization: Bearer <token>". The PC CLI is
// PinstantSDK/tools/pinctl; the protocol is in PinstantSDK/docs/remote-tools.md.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef REMOTE_H
#define REMOTE_H

#include <stdint.h>

#define REMOTE_PORT 7800

void remote_init(void);                 // after net_init; cheap if disabled
void remote_poll(uint64_t end_ticks);   // do pending work until CNTPCT >= end_ticks
void remote_poll_ingame(uint64_t end_ticks);   // same, while a program runs (launch waits)
// Foreground only, before input polling and in idle/wait loops. Drains
// fg_calls without L_NET held; idle=1 only in the kernel's launch-safe loop.
void remote_foreground_poll(int idle);
int  remote_busy(void);                 // 1 while a transfer or stream wants time

// For the dashboard (Settings > System > Remote tools) via the shell ABI.
int  remote_enabled(void);
int  remote_set_enabled(int on);        // persists to system/remote.json; 0 ok
// Developer mode (agent C, devmode.h) is this service being on. Forced on by
// system/devmode on the system drive (recovery override) or a REMOTE_FORCE
// kernel: then remote_set_enabled(0) is stored but the service keeps running.
int  remote_devmode_forced(void);
// Start pairing (shows a 6-digit code). Normally the PC asks for it.
void remote_pair_begin(void);
// 1 and the code + ms left while a pairing code is showing, else 0.
int  remote_pair_code(char code[7], uint32_t *ms_left);
struct remote_token_info { char id[12]; char name[40]; char created[24]; };
int  remote_tokens(struct remote_token_info *out, int max);   // count
int  remote_revoke(const char *id);     // 0 ok, -1 unknown id
// pin_shell_remote() / pin_shell_remote_pc() bodies (src/ui/pin_shell.h).
struct pin_remote_info;
struct pin_remote_pc;
void remote_shell_info(struct pin_remote_info *out);
int  remote_shell_pc(int i, struct pin_remote_pc *out);
// Private optional dashboard debug navigation; foreground shell only via ABI.
struct pin_debug_nav_cmd;
int remote_debug_nav_take(struct pin_debug_nav_cmd *out);
int remote_debug_nav_report(uint32_t serial,int result);
void remote_debug_nav_reset(void);

// 1 when the system drive (PINSTANTSYS) is mounted, as FatFs
// drive remote_sysdrive_number() (1).
int remote_sysdrive_ready(void);
int remote_sysdrive_number(void);

#endif

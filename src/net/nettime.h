// nettime.h - wall-clock time from the network (SNTP, store Date fallback).
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef NET_NETTIME_H
#define NET_NETTIME_H

#include <stdint.h>

#define NETTIME_SRC_NONE 0
#define NETTIME_SRC_SNTP 1
#define NETTIME_SRC_HTTP 2           // the default store's Date header

void        nettime_poll(void);      // cheap; call every frame (kernel UI and in programs)
int         nettime_source(void);    // NETTIME_SRC_*
int64_t     nettime_last_sync(void); // Unix seconds of the last sync, 0 = none
const char *nettime_timezone(void);  // IANA name from system/config/time.json, "UTC" default
const char *nettime_timezone_now(void);   // the same, loading time.json now if not yet

#endif

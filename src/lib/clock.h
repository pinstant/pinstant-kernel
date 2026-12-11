// clock.h - wall-clock time for a console without an RTC.
//
// Copyright (C) 2026 The Pinstant authors.
// SPDX-License-Identifier: MIT
// (Portable: no kernel dependencies; the platform supplies the uptime source.)
//
// The best known UTC time is "last anchor + time since that anchor". Anchors:
//   - every HTTP response's Date header (http.c calls clock_observe_http_date)
//   - at boot, the last known server time saved in state.json
//     (clock_seed_estimate) - a lower bound, flagged as an estimate.
// Times are Unix seconds (int64, UTC). -1 means unknown.
#ifndef LIB_CLOCK_H
#define LIB_CLOCK_H

#include <stdint.h>

int64_t  clock_now_utc(void);            // -1 if never anchored
int      clock_source(void);             // 0 unknown, 1 estimate (saved), 2 server
uint64_t clock_uptime_ms(void);          // ms since boot, from the uptime source
void     clock_set_uptime_source(uint64_t (*ms_since_boot)(void));   // call once at start-up

void clock_set_utc(int64_t unix_s);      // authoritative anchor (server)
void clock_seed_estimate(int64_t unix_s);// saved "last known" time; ignored once server-anchored
int  clock_observe_http_date(const char *date);   // 0 ok (anchor set), -1 unparsable

// Parsers (-1 on error): RFC 7231 IMF-fixdate ("Sun, 06 Nov 1994 08:49:37 GMT"),
// obsolete RFC 850 ("Sunday, 06-Nov-94 08:49:37 GMT") and asctime
// ("Sun Nov  6 08:49:37 1994"); ISO 8601 "2026-12-05T11:33:00Z" (also with
// fractional seconds and +hh:mm offsets).
int64_t clock_parse_http_date(const char *s);
int64_t clock_parse_iso8601(const char *s);

// Formatting (buffers: http 30 bytes, iso 21 bytes incl. NUL).
void clock_format_http(int64_t t, char *out);    // "Sun, 06 Nov 1994 08:49:37 GMT"
void clock_format_iso8601(int64_t t, char *out); // "1994-11-06T08:49:37Z"

struct clock_tm { int year, mon, mday, hour, min, sec, wday; };   // mon 1-12, wday 0=Sun
void    clock_civil(int64_t t, struct clock_tm *tm);
int64_t clock_from_civil(int year, int mon, int mday, int hour, int min, int sec);

#endif

// clock.c - wall-clock time for a console without an RTC (see clock.h).
//
// Copyright (C) 2026 The Pinstant authors.
// SPDX-License-Identifier: MIT
//
// Date algorithms: days_from_civil / civil_from_days by Howard Hinnant
// (public domain, http://howardhinnant.github.io/date_algorithms.html).

#include "clock.h"
#include <string.h>

static uint64_t (*uptime_src)(void);
void clock_set_uptime_source(uint64_t (*ms_since_boot)(void)) { uptime_src = ms_since_boot; }

#ifdef CLOCK_HOST
#include <time.h>
static uint64_t host_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
#endif

uint64_t clock_uptime_ms(void)
{
#ifdef CLOCK_HOST
    if (!uptime_src) uptime_src = host_ms;
#endif
    return uptime_src ? uptime_src() : 0;
}

static int64_t  anchor_utc = -1;      // Unix seconds at anchor_ms
static uint64_t anchor_ms;
static int      source;

int64_t clock_now_utc(void)
{
    if (anchor_utc < 0) return -1;
    return anchor_utc + (int64_t)((clock_uptime_ms() - anchor_ms) / 1000);
}
int clock_source(void) { return source; }

void clock_set_utc(int64_t t)
{
    if (t < 0) return;
    anchor_utc = t;
    anchor_ms = clock_uptime_ms();
    source = 2;
}

void clock_seed_estimate(int64_t t)
{
    if (source == 2 || t < 0) return;
    if (t > clock_now_utc()) { anchor_utc = t; anchor_ms = clock_uptime_ms(); source = 1; }
}

int clock_observe_http_date(const char *d)
{
    int64_t t = clock_parse_http_date(d);
    if (t < 0) return -1;
    clock_set_utc(t);
    return 0;
}

// ---- civil <-> days ----
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

int64_t clock_from_civil(int year, int mon, int mday, int hour, int min, int sec)
{
    if (mon < 1 || mon > 12 || mday < 1 || mday > 31 || hour < 0 || hour > 23 ||
        min < 0 || min > 59 || sec < 0 || sec > 60)
        return -1;
    return days_from_civil(year, (unsigned)mon, (unsigned)mday) * 86400 + hour * 3600 + min * 60 + sec;
}

void clock_civil(int64_t t, struct clock_tm *tm)
{
    int64_t z = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int64_t secs = t - z * 86400;
    tm->hour = (int)(secs / 3600); tm->min = (int)(secs / 60 % 60); tm->sec = (int)(secs % 60);
    tm->wday = (int)((z % 7 + 11) % 7);          // 1970-01-01 was a Thursday
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    tm->mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    tm->mon = (int)(mp < 10 ? mp + 3 : mp - 9);
    tm->year = (int)(y + (tm->mon <= 2));
}

// ---- parsing ----
static const char *MON = "JanFebMarAprMayJunJulAugSepOctNovDec";
static const char *WDAY = "SunMonTueWedThuFriSat";

static int month_of(const char *s)
{
    for (int i = 0; i < 12; i++)
        if ((s[0] | 32) == (MON[i * 3] | 32) && (s[1] | 32) == MON[i * 3 + 1] && (s[2] | 32) == MON[i * 3 + 2])
            return i + 1;
    return 0;
}
static const char *skip_sp(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }
static const char *num(const char *s, int *v, int maxd)
{
    int n = 0, d = 0;
    while (*s >= '0' && *s <= '9' && d < maxd) { n = n * 10 + (*s++ - '0'); d++; }
    if (!d) return 0;
    *v = n;
    return s;
}
static const char *hms(const char *s, int *h, int *m, int *sec)
{
    if (!(s = num(s, h, 2)) || *s++ != ':') return 0;
    if (!(s = num(s, m, 2)) || *s++ != ':') return 0;
    return num(s, sec, 2);
}

int64_t clock_parse_http_date(const char *s)
{
    if (!s) return -1;
    s = skip_sp(s);
    const char *comma = 0;
    for (const char *p = s; *p && p - s < 12; p++) if (*p == ',') { comma = p; break; }
    int d, mo, y, h, mi, se;
    if (comma) {
        s = skip_sp(comma + 1);
        if (!(s = num(s, &d, 2))) return -1;
        if (*s == ' ') {                                   // IMF-fixdate
            s++;
            if (!(mo = month_of(s))) return -1;
            s = skip_sp(s + 3);
            if (!(s = num(s, &y, 4))) return -1;
        } else if (*s == '-') {                            // RFC 850
            if (!(mo = month_of(s + 1)) || s[4] != '-') return -1;
            if (!(s = num(s + 5, &y, 4))) return -1;
            if (y < 100) y += y < 70 ? 2000 : 1900;
        } else return -1;
        s = skip_sp(s);
        if (!(s = hms(s, &h, &mi, &se))) return -1;
    } else {                                               // asctime
        s = skip_sp(s + 3);
        if (!(mo = month_of(s))) return -1;
        s = skip_sp(s + 3);
        if (!(s = num(s, &d, 2))) return -1;
        s = skip_sp(s);
        if (!(s = hms(s, &h, &mi, &se))) return -1;
        s = skip_sp(s);
        if (!(s = num(s, &y, 4))) return -1;
    }
    return clock_from_civil(y, mo, d, h, mi, se);
}

int64_t clock_parse_iso8601(const char *s)
{
    int y, mo, d, h = 0, mi = 0, se = 0;
    if (!s || !(s = num(skip_sp(s), &y, 4)) || *s++ != '-') return -1;
    if (!(s = num(s, &mo, 2)) || *s++ != '-') return -1;
    if (!(s = num(s, &d, 2))) return -1;
    int64_t off = 0;
    if (*s == 'T' || *s == 't' || *s == ' ') {
        s++;
        if (!(s = num(s, &h, 2)) || *s++ != ':') return -1;
        if (!(s = num(s, &mi, 2))) return -1;
        if (*s == ':' && !(s = num(s + 1, &se, 2))) return -1;
        if (*s == '.' || *s == ',') { s++; while (*s >= '0' && *s <= '9') s++; }
        if (*s == '+' || *s == '-') {
            int sign = *s == '-' ? -1 : 1, oh, om = 0;
            if (!(s = num(s + 1, &oh, 2))) return -1;
            if (*s == ':') s++;
            if (*s >= '0' && *s <= '9' && !(s = num(s, &om, 2))) return -1;
            off = sign * (oh * 3600 + om * 60);
        }
    }
    int64_t t = clock_from_civil(y, mo, d, h, mi, se);
    return t < 0 ? -1 : t - off;
}

// ---- formatting ----
static void two(char *o, int v) { o[0] = (char)('0' + v / 10 % 10); o[1] = (char)('0' + v % 10); }

void clock_format_http(int64_t t, char *o)
{
    struct clock_tm tm;
    clock_civil(t, &tm);
    memcpy(o, WDAY + tm.wday * 3, 3); o[3] = ','; o[4] = ' ';
    two(o + 5, tm.mday); o[7] = ' ';
    memcpy(o + 8, MON + (tm.mon - 1) * 3, 3); o[11] = ' ';
    two(o + 12, tm.year / 100); two(o + 14, tm.year % 100); o[16] = ' ';
    two(o + 17, tm.hour); o[19] = ':'; two(o + 20, tm.min); o[22] = ':'; two(o + 23, tm.sec);
    memcpy(o + 25, " GMT", 5);
}

void clock_format_iso8601(int64_t t, char *o)
{
    struct clock_tm tm;
    clock_civil(t, &tm);
    two(o, tm.year / 100); two(o + 2, tm.year % 100); o[4] = '-';
    two(o + 5, tm.mon); o[7] = '-'; two(o + 8, tm.mday); o[10] = 'T';
    two(o + 11, tm.hour); o[13] = ':'; two(o + 14, tm.min); o[16] = ':'; two(o + 17, tm.sec);
    o[19] = 'Z'; o[20] = 0;
}

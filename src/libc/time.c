// time.c - freestanding libc: gmtime_r (GPL-2.0-or-later).
#include <time.h>

// Days since 1970-01-01 -> civil date (Howard Hinnant's algorithm).
struct tm *gmtime_r(const time_t *t, struct tm *o)
{
    long long s = *t, days = s / 86400, rem = s % 86400;
    if (rem < 0) { rem += 86400; days--; }
    o->tm_hour = (int)(rem / 3600);
    o->tm_min = (int)(rem / 60 % 60);
    o->tm_sec = (int)(rem % 60);
    o->tm_wday = (int)((days % 7 + 11) % 7);             // 1970-01-01 was a Thursday
    long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    o->tm_year = (int)(y - 1900);
    o->tm_mon = (int)(m - 1);
    o->tm_mday = (int)d;
    static const short cum[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    o->tm_yday = cum[o->tm_mon] + (int)d - 1 + (leap && o->tm_mon > 1);
    o->tm_isdst = 0;
    return o;
}

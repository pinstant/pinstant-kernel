// semver.h - Semantic Versioning 2.0.0 comparison for version names
// ("7.0.0", "32.0.0-dev.11n+d6c49b8"). Package ordering stays the integer
// `version`; this orders two names of the same integer (a prerelease comes
// before its release; build metadata after '+' is ignored).
// Pure, header-only: sysupdate.c and test/semver_host. GPL-2.0-or-later.
#ifndef SEMVER_H
#define SEMVER_H

#include <string.h>

// Digits only, no leading zero (except "0"). Advances *s; -1 if not a number.
static inline long semver_num_(const char **s)
{
    const char *p = *s;
    if (*p < '0' || *p > '9') return -1;
    if (p[0] == '0' && p[1] >= '0' && p[1] <= '9') return -1;
    long v = 0;
    while (*p >= '0' && *p <= '9') { if (v > 100000000L) return -1; v = v * 10 + (*p++ - '0'); }
    *s = p;
    return v;
}

// 1 if s is a semver name. Fills the core numbers and where the prerelease
// starts (NULL = none; ends at '+' or the end).
static inline int semver_parse(const char *s, long core[3], const char **pre)
{
    if (!s) return 0;
    for (int i = 0; i < 3; i++) {
        if ((core[i] = semver_num_(&s)) < 0) return 0;
        if (i < 2 && *s++ != '.') return 0;
    }
    *pre = 0;
    if (*s == '-') {
        *pre = ++s;
        int len = 0;
        for (; *s && *s != '+'; s++, len++) {
            char c = *s;
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.')) return 0;
            if (c == '.' && (len == 0 || s[1] == '.' || s[1] == '+' || !s[1])) return 0;
        }
        if (!len) return 0;
    }
    if (*s == '+') { s++; if (!*s) return 0; while (*s) s++; }
    return *s == 0;
}

static inline int semver_is(const char *s) { long c[3]; const char *p; return semver_parse(s, c, &p); }

// One prerelease identifier [a, a+n): numeric ones compare as numbers and
// sort before alphanumeric ones.
static inline int semver_ident_cmp_(const char *a, int na, const char *b, int nb)
{
    int da = na > 0, db = nb > 0;
    for (int i = 0; i < na; i++) if (a[i] < '0' || a[i] > '9') da = 0;
    for (int i = 0; i < nb; i++) if (b[i] < '0' || b[i] > '9') db = 0;
    if (da && db) {
        if (na != nb) return na < nb ? -1 : 1;           // no leading zeros: longer = bigger
        int c = memcmp(a, b, (size_t)na);
        return c < 0 ? -1 : c > 0;
    }
    if (da != db) return da ? -1 : 1;
    int c = memcmp(a, b, (size_t)(na < nb ? na : nb));
    if (c) return c < 0 ? -1 : 1;
    return na == nb ? 0 : na < nb ? -1 : 1;
}

// -1, 0, 1; -2 if either is not a semver name.
static inline int semver_cmp(const char *a, const char *b)
{
    long ca[3], cb[3];
    const char *pa, *pb;
    if (!semver_parse(a, ca, &pa) || !semver_parse(b, cb, &pb)) return -2;
    for (int i = 0; i < 3; i++) if (ca[i] != cb[i]) return ca[i] < cb[i] ? -1 : 1;
    if (!pa || !pb) return !pa && !pb ? 0 : pa ? -1 : 1;  // a prerelease comes before its release
    for (;;) {
        int na = 0, nb = 0;
        while (pa[na] && pa[na] != '.' && pa[na] != '+') na++;
        while (pb[nb] && pb[nb] != '.' && pb[nb] != '+') nb++;
        int c = semver_ident_cmp_(pa, na, pb, nb);
        if (c) return c;
        int ea = pa[na] != '.', eb = pb[nb] != '.';
        if (ea || eb) return ea && eb ? 0 : ea ? -1 : 1;  // fewer identifiers = earlier
        pa += na + 1; pb += nb + 1;
    }
}

// Is (v, name) newer than (have, have_name)? The integers decide; with the
// same integer, two semver names decide.
static inline int semver_newer(long v, const char *name, long have, const char *have_name)
{
    if (v != have) return v > have;
    return semver_cmp(name, have_name) == 1;
}

#endif

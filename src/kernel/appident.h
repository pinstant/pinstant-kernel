// appident.h - first-party app ids (docs/app-identity.md). Pure logic, shared
// by loader.c / abi.c and the host test (test/appident_host).
//
// Ids under "org.pinstant." are reserved for Pinstant's own packages. A
// program with such an id is FIRST-PARTY only if it really came from us:
//   - it runs from the system drive ("1:", put there by the OS), or
//   - its origin record (/pinstant/games/<id>.origin.json, written by the
//     dashboard when it installs from a store) names the default store, or
//   - developer mode is on (the owner chose to run their own builds).
// A sideloaded or other-store program that claims a reserved id is refused
// (shells excepted: the shell slot is chosen by sysboot, not by id).
// First-party programs with "net" may use the store sign-ins (syspolicy.h)
// and the Social app's side of SOC1.
#ifndef APPIDENT_H
#define APPIDENT_H

#include <stddef.h>
#include <string.h>

#define APPIDENT_PREFIX "org.pinstant."
#define APPIDENT_DEFAULT_STORE "https://pinstant.ezmuze.co.uk"   // = SYSUPDATE_DEFAULT_STORE

static inline int appident_reserved(const char *id)
{
    return id && !strncmp(id, APPIDENT_PREFIX, sizeof APPIDENT_PREFIX - 1);
}

// "https://Host/" and "https://host" are the same store; nothing else is.
static inline int appident_default_store(const char *url)
{
    if (!url) return 0;
    const char *d = APPIDENT_DEFAULT_STORE;
    size_t n = strlen(d), m = strlen(url);
    while (m > n && url[m - 1] == '/') m--;
    if (m != n) return 0;
    for (size_t i = 0; i < n; i++) {
        char a = url[i], b = d[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

// 1 = a first-party program (see above). Ids outside the prefix never are.
static inline int appident_first_party(const char *id, int on_system_drive, const char *origin_url, int devmode)
{
    if (!appident_reserved(id)) return 0;
    return on_system_drive || appident_default_store(origin_url) || devmode;
}

// 0 = may run; 1 = a reserved id that is not first-party (refuse it).
static inline int appident_refuse(const char *id, int is_shell, int first_party)
{
    return !is_shell && appident_reserved(id) && !first_party;
}

#endif

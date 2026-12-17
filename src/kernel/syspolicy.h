// syspolicy.h - which PIN_ROOT_SYSTEM paths a program without the "system"
// permission may reach. Pure logic, shared by abi.c (mkpath) and its host
// test (test/syspolicy_host).
//
// The per-store sign-ins, stores.json (and the stores.json.pin-tmp of an
// atomic save), hold every store's account token: only shells ("saves.all")
// and FIRST-PARTY programs with "net" (appident.h: org.pinstant.* from the
// system drive or the default store) may read or write them. A sideloaded or
// third-party app with "net" may not (it could steal the account).
// "net" programs also READ certs/cacert.pem, the Mozilla root bundle the OS
// update keeps current, so the SDK's libpinhttp (pinstant-sdk docs/https.md)
// verifies TLS against fresher roots than the ones compiled into the app.
// Never writable: a program that could change it could make every other
// app trust its own CA.
#ifndef SYSPOLICY_H
#define SYSPOLICY_H

#include <stdint.h>
#include <string.h>
#include "pin_abi.h"

#define SYSPOLICY_CA_BUNDLE "certs/cacert.pem"

// 1 if a program with `perms` may use `path` (relative to the system
// folder) on PIN_ROOT_SYSTEM; `write` is any change (write/create/trunc/
// append open, rename, remove, mkdir).
// `first_party`: appident_first_party() of the program.
static inline int syspolicy_allowed(uint64_t perms, const char *path, int write, int first_party)
{
    if (perms & PIN_PERM_SYSTEM) return 1;
    if (!path) return 0;
    if (((perms & PIN_PERM_SAVES_ALL) || ((perms & PIN_PERM_NET) && first_party)) &&
        (!strcmp(path, "stores.json") || !strcmp(path, "stores.json.pin-tmp"))) return 1;
    if ((perms & (PIN_PERM_NET | PIN_PERM_MULTIPLAYER)) && !write && !strcmp(path, SYSPOLICY_CA_BUNDLE)) return 1;   // HTTPS to the store too
    return 0;
}

#endif

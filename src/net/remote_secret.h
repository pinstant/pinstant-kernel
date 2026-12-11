// remote_secret.h - credential files and the local store checkpoint that
// remote tools never read, list or write on either volume. Protected names
// and their dotted temp/backup aliases are refused as any path component,
// compared the way FatFs matches names:
// case-insensitive, '/' or '\' separators, trailing dots/spaces ignored.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef REMOTE_SECRET_H
#define REMOTE_SECRET_H

#include <stddef.h>

// One name (no separators), n bytes.
static inline int remote_secret_name_n(const char *s, size_t n)
{
    static const char *const names[] = {
        "wifi.json", "stores.json", "remote.json", "account.json", "store-migration-backup"
    };
    while (n && (s[n - 1] == '.' || s[n - 1] == ' ')) n--;
    for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
        size_t len = 0; while (names[k][len]) len++;
        if (n < len) continue;
        size_t i;
        for (i = 0; i < len; i++) {
            char ch = s[i]; if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            if (ch != names[k][i]) break;
        }
        if (i == len && (n == len || s[len] == '.')) return 1;
    }
    return 0;
}

static inline int remote_secret_name(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return remote_secret_name_n(s, n);
}

// A path relative to the system drive root ("system/wifi.json", "/a\\b").
static inline int remote_secret_path(const char *p)
{
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        const char *s = p;
        while (*p && *p != '/' && *p != '\\') p++;
        if (p > s && remote_secret_name_n(s, (size_t)(p - s))) return 1;
    }
    return 0;
}

#endif

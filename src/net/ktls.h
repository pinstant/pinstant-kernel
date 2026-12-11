// ktls.h - verified HTTPS for the kernel's HTTP client (src/lib/http.c):
// the system updater, OS/shell installs, recovery and the time fallback.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// ktls_transport() is an http_transport for plain TCP and TLS 1.2/1.3
// (mbedTLS 3.6, src/mbedtls) over nsock. Certificates are always verified:
// chain to a trusted root, host name (SNI), validity dates against the
// kernel's wall clock. Trusted roots: the built-in ISRG Root X1/X2
// (ktls_roots.h, the default store's CA) plus sys:/system/certs/cacert.pem
// (Mozilla's roots, installed by OS updates) when present. Keys come only
// from the hardware RNG (rng.c). Everything a TLS connection needs is set
// up lazily by its first state() call (the "prepare" step): while the
// clock, the RNG or the roots are not ready, state() says CONNECTING; a
// final failure is a KTLS_F_* code (<= HTTP_T_FATAL), so the request ends
// with HTTP_ERR_TLS and http_req.terr holds the reason (ktls_strerror).
// Buffers and contexts live on the heap (~60-100 KB per TLS connection
// while it is open; the parsed roots stay loaded).
#ifndef NET_KTLS_H
#define NET_KTLS_H

#include <stdint.h>
#include <stddef.h>
#include "../lib/http.h"

#define KTLS_F_HANDSHAKE  (-1001)   // TLS handshake failed (protocol, alert, no common suite)
#define KTLS_F_UNTRUSTED  (-1002)   // certificate does not chain to a trusted root
#define KTLS_F_HOSTNAME   (-1003)   // certificate is for another host
#define KTLS_F_EXPIRED    (-1004)
#define KTLS_F_FUTURE     (-1005)   // not valid yet
#define KTLS_F_CERT       (-1006)   // other certificate problem
#define KTLS_F_TIME       (-1007)   // no usable clock: dates can't be checked
#define KTLS_F_ENTROPY    (-1008)   // the hardware RNG does not deliver
#define KTLS_F_NOMEM      (-1009)
#define KTLS_F_TRUST      (-1010)   // no trusted roots could be loaded

const struct http_transport *ktls_transport(void);
const char *ktls_strerror(int terr);     // KTLS_F_* (http_req.terr) -> text
// Forget the loaded roots and saved sessions (e.g. after an OS update
// installed a new system/certs/cacert.pem); reloaded on the next TLS use.
void ktls_reload_roots(void);

struct ktls_stats {
    uint32_t roots, handshakes, open, hs_ms_last, hs_ms_max;
    uint32_t setup_ms;                   // roots + RNG seeding, the last time they ran
};
void ktls_stats(struct ktls_stats *o);

// ---- platform (kernel: ktls.c; host tests provide their own) ----
uint64_t ktls_plat_now_us(void);
int      ktls_plat_time(int64_t *unix_s);          // 0 unknown, 1 estimated, 2 synced
int      ktls_plat_random(void *buf, size_t n);    // 0 ok, 1 not ready yet (warm-up), < 0 failed
void    *ktls_plat_read_bundle(size_t *len);       // sys:/system/certs/cacert.pem (malloc'd) or 0

#endif

// ktls.c - verified TLS for the kernel's HTTP client (see ktls.h).
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from the SDK's runtime/libpinhttp/pin_tls.c (MIT, same authors) for
// the kernel: nsock instead of the pin_abi net calls, the kernel's RNG and
// wall clock, roots from ktls_roots.h + the system bundle.
//
// Work per call: the handshake runs in steps (mbedtls_ssl_handshake_step)
// until the slice budget (KTLS_SLICE_US) is spent; TLS 1.2 ECDHE-ECDSA also
// slices its ECC (MBEDTLS_ECP_RESTARTABLE). Root loading and RNG seeding run
// once, on the first TLS connection.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ktls.h"
#include "ktls_roots.h"
#include "nsock.h"

#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#define NT            12          // http.c has 8 connections; spares for closing ones
#define KTLS_SLICE_US 2000        // work per transport call
#ifndef TIME_WAIT_MS
#define TIME_WAIT_MS  15000       // no clock at all: wait this long for SNTP, then KTLS_F_TIME
#endif
#ifndef RNG_WAIT_MS
#define RNG_WAIT_MS   5000        // the RNG warms up for ~2 s after boot
#endif

#define BIO_RESET   (-0x0050)     // mbedTLS's net_sockets values (that module is not built)
#define BIO_SEND    (-0x004E)

// ------------------------------------------------------------- platform --
#ifndef KTLS_HOST
#include "../kernel/kernel.h"
#include "../kernel/rng.h"
#include "../kernel/sysdrive.h"
#include "../kernel/storage_int.h"
int64_t st_wall_time(void) __attribute__((weak));
int nettime_source(void) __attribute__((weak));

uint64_t ktls_plat_now_us(void) { return read_cntpct() * 1000000ull / read_cntfrq(); }
int ktls_plat_time(int64_t *unix_s)
{
    int64_t t = st_wall_time ? st_wall_time() : 0;
    *unix_s = t;
    if (t <= 0) return 0;
    return nettime_source && nettime_source() ? 2 : 1;
}
int ktls_plat_random(void *buf, size_t n)
{
    int r = rng_read(buf, n);
    return r == 0 ? 0 : r == RNG_NOT_READY ? 1 : -1;
}
void *ktls_plat_read_bundle(size_t *len)
{
    return st_read_file(SYS_DRV "/system/certs/cacert.pem", 2u << 20, len);
}
#endif

// ---------------------------------------------------------------- budget --
static uint64_t deadline_us;
static uint64_t now_us(void) { return ktls_plat_now_us(); }
static uint32_t now_ms(void) { return (uint32_t)(now_us() / 1000); }
static void budget_start(void) { deadline_us = now_us() + KTLS_SLICE_US; }
static int budget_left(void) { return now_us() < deadline_us; }

// ------------------------------------------------------- mbedTLS hooks --
int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen)
{
    (void)data;
    *olen = 0;
    if (ktls_plat_random(out, len) != 0) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = len;
    return 0;
}

mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)(now_us() / 1000); }

struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt, struct tm *tm_buf)
{
    time_t t = (time_t)*tt;
    return gmtime_r(&t, tm_buf);
}

static mbedtls_time_t tls_time(mbedtls_time_t *t)
{
    int64_t s = 0;
    ktls_plat_time(&s);
    if (t) *t = (mbedtls_time_t)s;
    return (mbedtls_time_t)s;
}

// ------------------------------------------------------------ global TLS --
enum { G_NONE, G_ROOTS, G_PROBE, G_SEED, G_PSA, G_CONF, G_READY };
static int g_stage = G_NONE;
static int g_platform;
static mbedtls_x509_crt g_roots;
static uint32_t g_nroots;
static mbedtls_entropy_context g_ent;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_ssl_config g_conf;
static uint32_t ent_start_ms, setup_t0_ms, setup_ms;
static int ent_trying;
static uint32_t n_handshakes, hs_ms_last, hs_ms_max, n_open;

static const int suites[] = {               // no AES instructions on the A72: ChaCha first
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
    MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
    MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
    0
};
static const uint16_t groups[] = {
    MBEDTLS_SSL_IANA_TLS_GROUP_X25519,
    MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1,
    MBEDTLS_SSL_IANA_TLS_GROUP_SECP384R1,
    MBEDTLS_SSL_IANA_TLS_GROUP_NONE
};
static const char *alpn[] = { "http/1.1", 0 };

static void global_free(void)
{
    if (g_stage > G_CONF) mbedtls_ssl_config_free(&g_conf);
    if (g_stage > G_PSA) mbedtls_psa_crypto_free();
    if (g_stage > G_SEED) { mbedtls_ctr_drbg_free(&g_drbg); mbedtls_entropy_free(&g_ent); }
    if (g_stage > G_ROOTS) mbedtls_x509_crt_free(&g_roots);
    g_nroots = 0;
    g_stage = G_NONE;
}

// Roots: the built-in ones, then the system bundle (a bad entry in it is
// skipped; mbedtls_x509_crt_parse returns how many failed).
static int load_roots(void)
{
    mbedtls_x509_crt_init(&g_roots);
    if (mbedtls_x509_crt_parse(&g_roots, (const unsigned char *)ktls_builtin_roots, sizeof ktls_builtin_roots) < 0) {
        mbedtls_x509_crt_free(&g_roots);
        return KTLS_F_TRUST;
    }
    size_t len = 0;
    char *b = ktls_plat_read_bundle(&len);
    if (b && len) {
        char *z = realloc(b, len + 1);              // PEM parsing wants the terminating NUL counted
        if (z) { b = z; b[len] = 0; mbedtls_x509_crt_parse(&g_roots, (const unsigned char *)b, len + 1); }
    }
    free(b);
    g_nroots = 0;
    for (mbedtls_x509_crt *c = &g_roots; c && c->raw.len; c = c->next) g_nroots++;
    return 0;
}

// 1 ready, 0 not yet (call again), < 0 KTLS_F_*
static int global_setup(void)
{
    if (!g_platform) {
        g_platform = 1;
        mbedtls_platform_set_time(tls_time);
    }
    while (g_stage != G_READY) {
        if (!budget_left()) return 0;
        switch (g_stage) {
        case G_NONE:
            setup_t0_ms = now_ms();
            g_stage = G_ROOTS;
            break;
        case G_ROOTS: {
            int r = load_roots();
            if (r) { g_stage = G_NONE; return r; }
            g_stage = G_PROBE;
            break;
        }
        case G_PROBE: {
            uint32_t t = now_ms();
            if (!ent_trying) { ent_trying = 1; ent_start_ms = t; }
            unsigned char probe[32];
            int r = ktls_plat_random(probe, sizeof probe);
            mbedtls_platform_zeroize(probe, sizeof probe);
            if (r) {
                if (r > 0 && t - ent_start_ms < RNG_WAIT_MS) return 0;
                ent_trying = 0;
                return KTLS_F_ENTROPY;
            }
            ent_trying = 0;
            g_stage = G_SEED;
            break;
        }
        case G_SEED: {
            static const unsigned char pers[] = "pinstant-kernel-tls";
            mbedtls_entropy_init(&g_ent);
            mbedtls_ctr_drbg_init(&g_drbg);
            if (mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_ent, pers, sizeof pers - 1)) {
                mbedtls_ctr_drbg_free(&g_drbg); mbedtls_entropy_free(&g_ent);
                g_stage = G_PROBE;
                return KTLS_F_ENTROPY;
            }
            g_stage = G_PSA;
            break;
        }
        case G_PSA:
            if (psa_crypto_init() != PSA_SUCCESS) {
                mbedtls_ctr_drbg_free(&g_drbg); mbedtls_entropy_free(&g_ent);
                g_stage = G_PROBE;
                return KTLS_F_ENTROPY;
            }
            g_stage = G_CONF;
            break;
        case G_CONF: {
            mbedtls_ssl_config *c = &g_conf;
            mbedtls_ssl_config_init(c);
            if (mbedtls_ssl_config_defaults(c, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                            MBEDTLS_SSL_PRESET_DEFAULT)) {
                mbedtls_ssl_config_free(c);
                return KTLS_F_NOMEM;
            }
            mbedtls_ssl_conf_authmode(c, MBEDTLS_SSL_VERIFY_REQUIRED);
            mbedtls_ssl_conf_rng(c, mbedtls_ctr_drbg_random, &g_drbg);
            mbedtls_ssl_conf_min_tls_version(c, MBEDTLS_SSL_VERSION_TLS1_2);
            mbedtls_ssl_conf_max_tls_version(c, MBEDTLS_SSL_VERSION_TLS1_3);
            mbedtls_ssl_conf_ciphersuites(c, suites);
            mbedtls_ssl_conf_groups(c, groups);
            mbedtls_ssl_conf_alpn_protocols(c, alpn);
            mbedtls_ssl_conf_ca_chain(c, &g_roots, 0);
#ifdef MBEDTLS_SSL_SESSION_TICKETS
            mbedtls_ssl_conf_session_tickets(c, MBEDTLS_SSL_SESSION_TICKETS_DISABLED);
#if defined(MBEDTLS_SSL_PROTO_TLS1_3)
            mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(c, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_DISABLED);
#endif
#endif
            mbedtls_ecp_set_max_ops(400);
            g_stage = G_READY;
            setup_ms = now_ms() - setup_t0_ms;
            break;
        }
        }
    }
    return 1;
}

void ktls_reload_roots(void)
{
    if (n_open) return;                          // never under a live connection; the next idle call
    global_free();
}

// ----------------------------------------------------------- connections --
enum { P_FREE, P_PREPARE, P_TCP, P_HANDSHAKE, P_OPEN, P_FAILED };
struct tconn {
    int phase, sock, tls, err, ssl_live;
    uint32_t ip, t_start_ms;
    uint16_t port;
    uint64_t t_hs_us;
    mbedtls_ssl_context ssl;
    char host[256];
};
static struct tconn *tc[NT];                     // heap: allocated on connect, freed on close

static int bio_send(void *ctx, const unsigned char *p, size_t n)
{
    struct tconn *c = ctx;
    long k = nsock_send(c->sock, p, n);
    if (k == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (k < 0) return BIO_SEND;
    return (int)k;
}

static int bio_recv(void *ctx, unsigned char *p, size_t n)
{
    struct tconn *c = ctx;
    long k = nsock_recv(c->sock, p, n);
    if (k == 0) return MBEDTLS_ERR_SSL_WANT_READ;
    if (k == NSOCK_E_EOF) return 0;
    if (k < 0) return BIO_RESET;
    return (int)k;
}

static int cert_error(uint32_t f)
{
    if (f & (MBEDTLS_X509_BADCERT_NOT_TRUSTED | MBEDTLS_X509_BADCERT_MISSING)) return KTLS_F_UNTRUSTED;
    if (f & MBEDTLS_X509_BADCERT_CN_MISMATCH) return KTLS_F_HOSTNAME;
    if (f & MBEDTLS_X509_BADCERT_EXPIRED) return KTLS_F_EXPIRED;
    if (f & MBEDTLS_X509_BADCERT_FUTURE) return KTLS_F_FUTURE;
    return KTLS_F_CERT;
}

static int fail_conn(struct tconn *c, int e) { c->phase = P_FAILED; return c->err = e; }

// TLS: the prepare step (clock, roots, RNG), then TCP + the TLS context.
static int prepare(struct tconn *c)
{
    int64_t s;
    if (ktls_plat_time(&s) == 0) {
        if (now_ms() - c->t_start_ms < TIME_WAIT_MS) return 0;
        return fail_conn(c, KTLS_F_TIME);
    }
    int g = global_setup();
    if (g < 0) return fail_conn(c, g);
    if (g == 0) return 0;
    c->sock = nsock_tcp_connect(c->ip, c->port);
    if (c->sock < 0) { c->sock = -1; return fail_conn(c, -1); }   // -1: http.c may retry
    mbedtls_ssl_init(&c->ssl);
    c->ssl_live = 1;
    n_open++;
    if (mbedtls_ssl_setup(&c->ssl, &g_conf) || mbedtls_ssl_set_hostname(&c->ssl, c->host))
        return fail_conn(c, KTLS_F_NOMEM);
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, 0);
    c->phase = P_TCP;
    return 1;
}

static int handshake(struct tconn *c)
{
    for (;;) {
        if (mbedtls_ssl_is_handshake_over(&c->ssl)) {
            c->phase = P_OPEN;
            hs_ms_last = (uint32_t)((now_us() - c->t_hs_us) / 1000);
            if (hs_ms_last > hs_ms_max) hs_ms_max = hs_ms_last;
            n_handshakes++;
            return HTTP_T_OPEN;
        }
        if (!budget_left()) return HTTP_T_CONNECTING;
        int r = mbedtls_ssl_handshake_step(&c->ssl);
        if (r == 0 || r == MBEDTLS_ERR_SSL_CRYPTO_IN_PROGRESS) continue;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return HTTP_T_CONNECTING;
#ifdef MBEDTLS_SSL_SESSION_TICKETS
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
        if (r == BIO_RESET || r == BIO_SEND || r == MBEDTLS_ERR_SSL_CONN_EOF) return fail_conn(c, -2);
        if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) return fail_conn(c, cert_error(mbedtls_ssl_get_verify_result(&c->ssl)));
        if (r == MBEDTLS_ERR_SSL_ALLOC_FAILED) return fail_conn(c, KTLS_F_NOMEM);
        return fail_conn(c, KTLS_F_HANDSHAKE);
    }
}

static int t_resolve_start(void *x, const char *host) { (void)x; return nsock_resolve_start(host); }
static int t_resolve_result(void *x, int h, uint32_t *ip) { (void)x; return nsock_resolve_result(h, ip); }
static void t_resolve_cancel(void *x, int h) { (void)x; nsock_resolve_cancel(h); }
static uint32_t t_now(void *x) { (void)x; return now_ms(); }

static struct tconn *get(int h) { return h >= 0 && h < NT ? tc[h] : 0; }

static int t_connect(void *x, uint32_t ip, uint16_t port, int tls, const char *host)
{
    (void)x;
    int i = 0;
    while (i < NT && tc[i]) i++;
    if (i == NT) return -1;
    if (!tls) {                                  // plain: straight to nsock
        int s = nsock_tcp_connect(ip, port);
        if (s < 0) return -1;
        struct tconn *c = calloc(1, offsetof(struct tconn, ssl));   // no TLS state needed
        if (!c) { nsock_abort(s); return -1; }
        c->phase = P_TCP; c->sock = s;
        tc[i] = c;
        return i;
    }
    struct tconn *c = calloc(1, sizeof *c);
    if (!c) return -1;
    c->phase = P_PREPARE; c->sock = -1; c->tls = 1; c->ip = ip; c->port = port;
    c->t_start_ms = now_ms();
    snprintf(c->host, sizeof c->host, "%s", host ? host : "");
    tc[i] = c;
    return i;
}

static int t_state(void *x, int h)
{
    (void)x;
    struct tconn *c = get(h);
    if (!c) return -1;
    budget_start();
    if (c->phase == P_FAILED) return c->err;
    if (c->phase == P_PREPARE) {
        int p = prepare(c);
        if (p == 0) return HTTP_T_CONNECTING;
        if (p < 0) return p;
    }
    int st = nsock_state(c->sock);
    if (st < 0) return st == NSOCK_E_EOF ? HTTP_T_PEER_CLOSED : -1;
    if (c->phase == P_TCP) {
        if (st == NSOCK_S_CONNECTING) return HTTP_T_CONNECTING;
        if (!c->tls) { c->phase = P_OPEN; return st; }
        int64_t s;
        if (ktls_plat_time(&s) == 0) return fail_conn(c, KTLS_F_TIME);   // the clock was lost meanwhile
        c->phase = P_HANDSHAKE;
        c->t_hs_us = now_us();
    }
    if (c->phase == P_HANDSHAKE) {
        int r = handshake(c);
        if (r != HTTP_T_OPEN) return r;
    }
    if (st == NSOCK_S_PEER_CLOSED) return HTTP_T_PEER_CLOSED;
    return HTTP_T_OPEN;
}

static long t_send(void *x, int h, const void *p, size_t n)
{
    (void)x;
    struct tconn *c = get(h);
    if (!c) return -1;
    if (!c->tls) return nsock_send(c->sock, p, n);
    if (c->phase != P_OPEN) return -1;
    int r = mbedtls_ssl_write(&c->ssl, p, n);
    if (r >= 0) return r;
    if (r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_WANT_READ) return 0;
    return -1;
}

static long t_recv(void *x, int h, void *p, size_t n)
{
    (void)x;
    struct tconn *c = get(h);
    if (!c) return -1;
    if (!c->tls) return nsock_recv(c->sock, p, n);
    if (c->phase != P_OPEN) return -1;
    for (;;) {
        int r = mbedtls_ssl_read(&c->ssl, p, n);
        if (r > 0) return r;
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
#ifdef MBEDTLS_SSL_SESSION_TICKETS
        if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
        if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == MBEDTLS_ERR_SSL_CONN_EOF) return HTTP_T_EOF;
        return -1;
    }
}

static void t_close(void *x, int h, int abort)
{
    (void)x;
    struct tconn *c = get(h);
    if (!c) return;
    if (c->ssl_live) {
        if (!abort && c->phase == P_OPEN) mbedtls_ssl_close_notify(&c->ssl);   // best effort, no wait
        mbedtls_ssl_free(&c->ssl);
        n_open--;
    }
    if (c->sock >= 0) { if (abort) nsock_abort(c->sock); else nsock_close(c->sock); }
    free(c);
    tc[h] = 0;
}

static const struct http_transport transport = {
    0, t_resolve_start, t_resolve_result, t_resolve_cancel, t_connect, t_state, t_send, t_recv, t_close, t_now,
};
const struct http_transport *ktls_transport(void) { return &transport; }

const char *ktls_strerror(int e)
{
    switch (e) {
    case KTLS_F_HANDSHAKE: return "TLS handshake failed";
    case KTLS_F_UNTRUSTED: return "certificate not trusted";
    case KTLS_F_HOSTNAME: return "certificate is for another host";
    case KTLS_F_EXPIRED: return "certificate expired";
    case KTLS_F_FUTURE: return "certificate not valid yet";
    case KTLS_F_CERT: return "certificate rejected";
    case KTLS_F_TIME: return "clock not set: certificate dates can't be checked";
    case KTLS_F_ENTROPY: return "no random numbers (hardware RNG)";
    case KTLS_F_NOMEM: return "out of memory";
    case KTLS_F_TRUST: return "trusted roots could not be loaded";
    }
    return "network error";
}

void ktls_stats(struct ktls_stats *o)
{
    memset(o, 0, sizeof *o);
    o->roots = g_nroots;
    o->handshakes = n_handshakes;
    o->open = n_open;
    o->hs_ms_last = hs_ms_last;
    o->hs_ms_max = hs_ms_max;
    o->setup_ms = setup_ms;
}

// test_ktls.c - host tests for the kernel's HTTPS transport (src/net/ktls.c)
// with the kernel's HTTP client (src/lib/http.c) over POSIX sockets standing
// in for nsock, against the SDK's tests/host/https/server.py and its TEST-ONLY
// certificates. Run by test/ktls_host/run.py (WSL / Linux, gcc).
//
//   ./t BASEPORT CERTDIR            the local tests
//   ./t live URL...                 real servers, built-in roots only
// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "../../src/net/nsock.h"
#include "../../src/net/ktls.h"
#include "../../src/lib/http.h"
#include "../../src/lib/sha256.h"

#define TEST_UTC 1796515200LL                   // 2026-12-06 00:00:00 UTC (the certificates' window)

// ------------------------------------------------------------ platform --
static int time_quality = 2, rng_mode, live_clock;   // live: the real date          // rng_mode: 0 ok, 1 warm-up until rng_ready_ms, 2 failing
static uint64_t rng_ready_ms;
static char *bundle;
static size_t bundle_len;
static int bundle_reads;

uint64_t ktls_plat_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}
static uint64_t ms(void) { return ktls_plat_now_us() / 1000; }
int ktls_plat_time(int64_t *s)
{
    *s = !time_quality ? 0 : live_clock ? (int64_t)time(0) : TEST_UTC + (int64_t)(ms() / 1000 % 1000);
    return time_quality;
}
int ktls_plat_random(void *b, size_t n)
{
    if (rng_mode == 2) return -1;
    if (rng_mode == 1 && ms() < rng_ready_ms) return 1;
    FILE *f = fopen("/dev/urandom", "rb");
    size_t k = fread(b, 1, n, f);
    fclose(f);
    return k == n ? 0 : -1;
}
void *ktls_plat_read_bundle(size_t *len)
{
    bundle_reads++;
    if (!bundle) return 0;
    char *c = malloc(bundle_len);
    memcpy(c, bundle, bundle_len);
    *len = bundle_len;
    return c;
}

// ---------------------------------------------- nsock over POSIX sockets --
static struct { int used, fd, connected; } sk[NSOCK_MAX];
static int open_socks;

int nsock_tcp_connect(uint32_t ip_be, uint16_t port)
{
    int i = 0;
    while (i < NSOCK_MAX && sk[i].used) i++;
    if (i == NSOCK_MAX) return NSOCK_E_NOMEM;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = ip_be;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 && errno != EINPROGRESS) { close(fd); return NSOCK_E_REFUSED; }
    sk[i].used = 1; sk[i].fd = fd; sk[i].connected = 0;
    open_socks++;
    return i;
}
int nsock_state(int h)
{
    if (h < 0 || h >= NSOCK_MAX || !sk[h].used) return NSOCK_E_BADF;
    if (!sk[h].connected) {
        struct pollfd p = { sk[h].fd, POLLOUT, 0 };
        if (poll(&p, 1, 0) <= 0) return NSOCK_S_CONNECTING;
        int e = 0; socklen_t l = sizeof e;
        getsockopt(sk[h].fd, SOL_SOCKET, SO_ERROR, &e, &l);
        if (e) return NSOCK_E_REFUSED;
        sk[h].connected = 1;
    }
    return NSOCK_S_OPEN;
}
long nsock_send(int h, const void *p, size_t n)
{
    long k = send(sk[h].fd, p, n, MSG_NOSIGNAL);
    if (k < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : NSOCK_E_RESET;
    return k;
}
long nsock_recv(int h, void *p, size_t n)
{
    long k = recv(sk[h].fd, p, n, 0);
    if (k == 0) return NSOCK_E_EOF;
    if (k < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? 0 : NSOCK_E_RESET;
    return k;
}
static int sclose(int h)
{
    if (h < 0 || h >= NSOCK_MAX || !sk[h].used) return NSOCK_E_BADF;
    close(sk[h].fd);
    sk[h].used = 0;
    open_socks--;
    return 0;
}
int nsock_close(int h) { return sclose(h); }
int nsock_abort(int h) { return sclose(h); }
static struct { int used; uint32_t ip; int ok; } rs[8];
int nsock_resolve_start(const char *name)
{
    int i = 0;
    while (i < 8 && rs[i].used) i++;
    if (i == 8) return NSOCK_E_NOMEM;
    struct addrinfo hint = { 0 }, *res = 0;
    hint.ai_family = AF_INET;
    rs[i].used = 1;
    rs[i].ok = getaddrinfo(name, 0, &hint, &res) == 0 && res;
    if (rs[i].ok) rs[i].ip = ((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
    if (res) freeaddrinfo(res);
    return i;
}
int nsock_resolve_result(int h, uint32_t *ip)
{
    rs[h].used = 0;
    if (!rs[h].ok) return NSOCK_E_NOTFOUND;
    *ip = rs[h].ip;
    return 1;
}
void nsock_resolve_cancel(int h) { rs[h].used = 0; }

// ----------------------------------------------------------------- tests --
static int fails, checks, base;
static void check(int ok, const char *what)
{
    checks++;
    printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

struct res { int done, err, terr, status; uint64_t n; sha256_ctx sha; char body[512]; uint32_t ms; };
static int on_data(http_req *r, const void *d, size_t n)
{
    struct res *x = r->user;
    if (x->n < sizeof x->body - 1) {
        size_t c = n < sizeof x->body - 1 - x->n ? n : sizeof x->body - 1 - x->n;
        memcpy(x->body + x->n, d, c);
    }
    sha256_update(&x->sha, d, n);
    x->n += n;
    return 0;
}
static void on_done(http_req *r, int err) { struct res *x = r->user; x->done = 1; x->err = err; x->terr = r->terr; x->status = r->status; }

static struct res get(const char *url, uint32_t max_ms)
{
    static http_req r;
    struct res x;
    memset(&x, 0, sizeof x);
    sha256_init(&x.sha);
    http_req_init(&r, "GET", url);
    r.on_data = on_data; r.on_done = on_done; r.user = &x;
    r.timeout_ms = max_ms;
    uint64_t t0 = ms();
    if (http_request(&r) != HTTP_OK) { x.err = -99; return x; }
    while (!x.done && ms() - t0 < max_ms + 5000) {
        http_poll();
        usleep(200);
    }
    if (!x.done) { http_cancel(&r); x.err = -98; }
    x.ms = (uint32_t)(ms() - t0);
    return x;
}

static void u(char *o, int off, const char *path, int tls)
{
    sprintf(o, "%s://localhost:%d%s", tls ? "https" : "http", base + off, path);
}

static void expect_tls(int off, int terr, const char *what)
{
    char url[128];
    u(url, off, "/json", 1);
    struct res x = get(url, 5000);
    char w[200];
    snprintf(w, sizeof w, "%s -> HTTP_ERR_TLS \"%s\"", what, ktls_strerror(terr));
    check(x.err == HTTP_ERR_TLS && x.terr == terr, w);
    if (x.err != HTTP_ERR_TLS || x.terr != terr) printf("       got err %d terr %d (%s)\n", x.err, x.terr, ktls_strerror(x.terr));
}

static uint8_t pat(uint64_t i) { return (uint8_t)((i * 31 + 7) % 251); }

static int live(int n, char **urls)
{
    int bad = 0;
    for (int i = 0; i < n; i++) {
        struct res x = get(urls[i], 15000);
        struct ktls_stats st;
        ktls_stats(&st);
        printf("%s: err %d (%s) HTTP %d, %llu bytes in %u ms, handshake %u ms, roots %u\n  %.120s\n", urls[i], x.err,
               x.err == HTTP_ERR_TLS ? ktls_strerror(x.terr) : "", x.status, (unsigned long long)x.n, x.ms,
               st.hs_ms_last, st.roots, x.body);
        bad += x.err != 0 || x.status != 200;
    }
    return bad != 0;
}

int main(int argc, char **argv)
{
    http_set_transport(ktls_transport());
    if (argc >= 2 && !strcmp(argv[1], "live")) { live_clock = 1; return live(argc - 2, argv + 2); }
    if (argc < 3) { fprintf(stderr, "usage: t BASEPORT CERTDIR | t live URL...\n"); return 2; }
    base = atoi(argv[1]);
    char p[600];
    snprintf(p, sizeof p, "%s/root.pem", argv[2]);
    FILE *f = fopen(p, "rb");
    if (!f) { fprintf(stderr, "no %s\n", p); return 2; }
    fseek(f, 0, SEEK_END); bundle_len = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    bundle = malloc(bundle_len);
    if (fread(bundle, 1, bundle_len, f) != bundle_len) return 2;
    fclose(f);
    char url[160];
    struct ktls_stats st;

    printf("1. verified GET (test root as the system bundle)\n");
    u(url, 0, "/json", 1);
    struct res x = get(url, 5000);
    check(x.err == 0 && x.status == 200 && strstr(x.body, "\"hello\": \"pinstant\""), "GET https://localhost/json: 200 + body");
    ktls_stats(&st);
    check(st.roots == 3, "roots: ISRG X1 + X2 built in + the bundle's one");
    printf("       setup %u ms, handshake %u ms\n", st.setup_ms, st.hs_ms_last);
    x = get(url, 5000);
    struct ktls_stats st2;
    ktls_stats(&st2);
    check(x.err == 0 && x.status == 200 && st2.handshakes == st.handshakes, "second GET reuses the connection (no new handshake)");
    u(url, 5, "/json", 1);
    x = get(url, 5000);
    check(x.err == 0 && x.status == 200, "RSA server certificate");
    u(url, 6, "/json", 0);
    x = get(url, 5000);
    check(x.err == 0 && x.status == 200, "plain http:// on the same transport");

    printf("2. refusals (final: no retries)\n");
    expect_tls(1, KTLS_F_HOSTNAME, "certificate for another host");
    expect_tls(2, KTLS_F_EXPIRED, "expired certificate");
    expect_tls(3, KTLS_F_FUTURE, "not yet valid certificate");
    expect_tls(4, KTLS_F_UNTRUSTED, "untrusted issuer");

    printf("3. 4 MB download\n");
    u(url, 0, "/big?n=4000000", 1);
    x = get(url, 20000);
    uint8_t d[32], e[32];
    sha256_final(&x.sha, d);
    {
        sha256_ctx c;
        sha256_init(&c);
        uint8_t blk[4096];
        for (uint64_t i = 0; i < 4000000; i += sizeof blk) {
            size_t k = 4000000 - i < sizeof blk ? (size_t)(4000000 - i) : sizeof blk;
            for (size_t j = 0; j < k; j++) blk[j] = pat(i + j);
            sha256_update(&c, blk, k);
        }
        sha256_final(&c, e);
    }
    check(x.err == 0 && x.status == 200 && x.n == 4000000 && !memcmp(d, e, 32), "4 MB intact (sha256)");
    printf("       %u ms (%.1f MB/s)\n", x.ms, x.ms ? 4000.0 / x.ms : 0);

    printf("4. clock, RNG, roots\n");
    http_close_idle();
    time_quality = 0;
    u(url, 0, "/json", 1);
    x = get(url, 5000);
    check(x.err == HTTP_ERR_TLS && x.terr == KTLS_F_TIME && x.ms >= 400, "no clock: waits, then KTLS_F_TIME");
    printf("       after %u ms\n", x.ms);
    time_quality = 1;
    x = get(url, 5000);
    check(x.err == 0 && x.status == 200, "estimated clock (saved time) is accepted");
    time_quality = 2;
    http_close_idle();
    ktls_reload_roots();
    rng_mode = 1; rng_ready_ms = ms() + 300;
    x = get(url, 5000);
    check(x.err == 0 && x.status == 200 && x.ms >= 250, "RNG warming up: the request waits for it");
    printf("       after %u ms\n", x.ms);
    http_close_idle();
    ktls_reload_roots();
    rng_mode = 2;
    x = get(url, 5000);
    check(x.err == HTTP_ERR_TLS && x.terr == KTLS_F_ENTROPY, "RNG failing: KTLS_F_ENTROPY (no weaker fallback)");
    rng_mode = 0;
    http_close_idle();
    ktls_reload_roots();
    char *keep = bundle;
    bundle = 0;
    int reads = bundle_reads;
    expect_tls(0, KTLS_F_UNTRUSTED, "no system bundle: only the built-in roots");
    check(bundle_reads == reads + 1, "roots reloaded after ktls_reload_roots()");
    ktls_stats(&st);
    check(st.roots == 2, "built-in roots alone: 2");
    bundle = keep;
    http_close_idle();
    ktls_reload_roots();
    x = get(url, 5000);
    check(x.err == 0 && x.status == 200, "bundle back: trusted again");

    printf("5. cancel mid-handshake, no leaks\n");
    for (int i = 0; i < 20; i++) {
        static http_req r;
        struct res y;
        memset(&y, 0, sizeof y);
        sha256_init(&y.sha);
        http_close_idle();
        u(url, i % 2 ? 5 : 0, "/big?n=200000", 1);
        http_req_init(&r, "GET", url);
        r.on_data = on_data; r.on_done = on_done; r.user = &y;
        http_request(&r);
        int steps = i * 3;
        for (int k = 0; k < steps && !y.done; k++) { http_poll(); usleep(300); }
        if (!y.done) http_cancel(&r);
    }
    http_close_idle();
    ktls_stats(&st);
    check(st.open == 0, "no TLS connection left open");
    check(open_socks == 0, "no socket left open");
    printf("%d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

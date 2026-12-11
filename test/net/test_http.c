// test_http.c - host tests for src/net (lwIP + HTTP client), src/lib/tar.c,
// src/lib/clock.c and the vendored zstd decoder. Runs lwIP on a TAP device
// against test/net/server.py. See test/net/run.sh.
#include "../../src/net/net.h"
#include "../../src/lib/http.h"
#include "../../src/net/nsock.h"
#include "../../src/lib/clock.h"
#include "../../src/lib/tar.h"
#include "../../src/lib/sha256.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "../../src/lib/zstd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern int tap_drop_every;
static const char *SRV = "http://10.0.0.1:8000";
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void pump(void) { net_poll(); http_poll(); }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static uint8_t pat(uint64_t i) { return (uint8_t)((i * 7 + (i >> 11)) & 255); }

struct ctx { uint64_t base, bad, n; int done, err; char body[512]; size_t blen; sha256_ctx sha; };

static int on_data_pat(http_req *r, const void *d, size_t n)
{
    struct ctx *c = r->user;
    const uint8_t *p = d;
    for (size_t i = 0; i < n; i++) if (p[i] != pat(c->base + c->n + i)) { c->bad++; }
    c->n += n;
    return 0;
}
static int on_data_keep(http_req *r, const void *d, size_t n)
{
    struct ctx *c = r->user;
    size_t k = n; if (c->blen + k >= sizeof c->body) k = sizeof c->body - 1 - c->blen;
    memcpy(c->body + c->blen, d, k); c->blen += k; c->body[c->blen] = 0;
    sha256_update(&c->sha, d, n);
    c->n += n;
    return 0;
}
static void on_done(http_req *r, int err) { struct ctx *c = r->user; c->done = 1; c->err = err; }

static void run(struct ctx *c, double max_s)
{
    double t0 = now_s();
    while (!c->done && now_s() - t0 < max_s) pump();
}

static void prep(const char *path, struct ctx *c, http_req *r, int (*cb)(http_req *, const void *, size_t))
{
    static char url[256];
    snprintf(url, sizeof url, "%s%s", SRV, path);
    memset(c, 0, sizeof *c);
    sha256_init(&c->sha);
    http_req_init(r, "GET", url);
    r->on_data = cb; r->on_done = on_done; r->user = c;
}
static int get(const char *path, struct ctx *c, http_req *r, int (*cb)(http_req *, const void *, size_t))
{
    prep(path, c, r, cb);
    return http_request(r);
}

static void test_basic(void)
{
    printf("[file 20 MB + keep-alive]\n");
    struct ctx c; http_req r;
    for (int k = 0; k < 2; k++) {
        double t0 = now_s();
        CHECK(get("/file?size=20000000", &c, &r, on_data_pat) == 0, "start");
        run(&c, 60);
        double dt = now_s() - t0;
        CHECK(c.done && c.err == 0, "done=%d err=%d", c.done, c.err);
        CHECK(r.status == 200 && c.n == 20000000 && !c.bad, "status %d n %llu bad %llu", r.status, (unsigned long long)c.n, (unsigned long long)c.bad);
        CHECK(r.content_length == 20000000 && r.total_size == 20000000, "len %lld", (long long)r.content_length);
        CHECK(!strcmp(r.etag, "\"f20000000\""), "etag %s", r.etag);
        if (k == 1) CHECK(r.reused, "second request should reuse the connection");
        printf("  %.1f MB/s (reused=%d)\n", c.n / dt / 1e6, r.reused);
    }
}

static void test_chunked(void)
{
    printf("[chunked]\n");
    struct ctx c; http_req r;
    get("/chunked?size=3000001", &c, &r, on_data_pat);
    run(&c, 30);
    CHECK(c.done && c.err == 0 && c.n == 3000001 && !c.bad && r.content_length == -1, "err %d n %llu bad %llu", c.err, (unsigned long long)c.n, (unsigned long long)c.bad);
}

static void test_close_delimited(void)
{
    printf("[close-delimited]\n");
    struct ctx c; http_req r;
    get("/close?size=777777", &c, &r, on_data_pat);
    run(&c, 30);
    CHECK(c.done && c.err == 0 && c.n == 777777 && !c.bad, "err %d n %llu", c.err, (unsigned long long)c.n);
}

static void test_resume(void)
{
    printf("[drop + Range resume]\n");
    struct ctx c; http_req r;
    get("/drop?size=4000000&at=1500000", &c, &r, on_data_pat);
    run(&c, 30);
    CHECK(c.done && c.err == 0 && c.n == 4000000 && !c.bad, "err %d n %llu bad %llu", c.err, (unsigned long long)c.n, (unsigned long long)c.bad);
    CHECK(r.attempts == 2, "attempts %d", r.attempts);
}

static void test_range(void)
{
    printf("[explicit Range]\n");
    struct ctx c; http_req r;
    prep("/file?size=100000", &c, &r, on_data_pat);
    r.range_from = 1000; r.range_to = 1999;
    c.base = 1000;
    http_request(&r);
    run(&c, 10);
    CHECK(c.done && !c.err && r.status == 206 && c.n == 1000 && !c.bad && r.range_start == 1000 && r.total_size == 100000,
          "status %d n %llu start %lld total %lld", r.status, (unsigned long long)c.n, (long long)r.range_start, (long long)r.total_size);
}

static uint8_t up[300000];
static long body_read(http_req *r, uint64_t off, void *buf, size_t max)
{
    (void)r;
    size_t k = sizeof up - off; if (k > max) k = max;
    memcpy(buf, up + off, k);
    return (long)k;
}
static void test_put(void)
{
    printf("[PUT streamed body + POST + DELETE]\n");
    for (size_t i = 0; i < sizeof up; i++) up[i] = (uint8_t)(i * 13 + 5);
    uint8_t d[32]; char hex[65];
    sha256(up, sizeof up, d); sha256_hex(d, hex);
    struct ctx c; http_req r;
    prep("/echo", &c, &r, on_data_keep);
    r.method = "PUT"; r.body_read = body_read; r.body_len = sizeof up;
    r.headers = "If-Match: \"3\"\r\n"; r.bearer = "tok123"; r.content_type = "application/octet-stream";
    http_request(&r);
    run(&c, 20);
    char want[128]; snprintf(want, sizeof want, "len=%zu sha256=%s", sizeof up, hex);
    CHECK(c.done && !c.err && r.status == 201 && !strcmp(c.body, want), "status %d body '%s'", r.status, c.body);
    prep("/echo", &c, &r, on_data_keep);
    r.method = "POST"; r.body = "{\"a\":1}"; r.body_len = 7; r.content_type = "application/json";
    http_request(&r);
    run(&c, 10);
    CHECK(c.done && !c.err && r.status == 201 && strstr(c.body, "len=7 "), "post: %d %s", r.status, c.body);
    prep("/anything", &c, &r, on_data_keep);
    r.method = "DELETE";
    http_request(&r);
    run(&c, 10);
    CHECK(c.done && !c.err && r.status == 204, "delete: %d", r.status);
}

static void test_timeout(void)
{
    printf("[timeout]\n");
    struct ctx c; http_req r;
    prep("/slow", &c, &r, on_data_pat);
    r.timeout_ms = 1500; r.max_retries = -1;
    http_request(&r);
    run(&c, 10);
    CHECK(c.done && c.err == HTTP_ERR_TIMEOUT, "err %d", c.err);
}

static void test_errors(void)
{
    printf("[errors: refused port, 404, bad url, cancel]\n");
    struct ctx c; http_req r;
    memset(&c, 0, sizeof c);
    http_req_init(&r, "GET", "http://10.0.0.1:1/x");
    r.on_done = on_done; r.user = &c; r.max_retries = 1;
    http_request(&r);
    run(&c, 10);
    CHECK(c.done && c.err == HTTP_ERR_CONNECT && r.attempts == 2, "refused: err %d attempts %d", c.err, r.attempts);
    get("/nope", &c, &r, on_data_keep);
    run(&c, 10);
    CHECK(c.done && !c.err && r.status == 404, "404: %d %d", c.err, r.status);
    memset(&c, 0, sizeof c);
    http_req_init(&r, "GET", "https://10.0.0.1/"); r.on_done = on_done; r.user = &c; r.max_retries = -1;
    http_request(&r); run(&c, 5);
    CHECK(c.done && c.err == HTTP_ERR_CONNECT, "https without TLS transport: %d", c.err);
    http_req_init(&r, "GET", "ftp://x/");
    CHECK(http_request(&r) == HTTP_ERR_URL, "bad scheme");
    get("/file?size=50000000", &c, &r, on_data_pat);
    double t0 = now_s();
    while (c.n < 1000000 && now_s() - t0 < 10) pump();
    http_cancel(&r);
    for (int i = 0; i < 1000; i++) pump();
    CHECK(!c.done && !r.running, "cancel");
    get("/file?size=1000", &c, &r, on_data_pat);     // still usable after a cancel
    run(&c, 10);
    CHECK(c.done && !c.err && c.n == 1000, "after cancel: %d", c.err);
}

static void test_loss(void)
{
    printf("[5%% packet loss, 8 MB]\n");
    tap_drop_every = 20;
    struct ctx c; http_req r;
    double t0 = now_s();
    get("/file?size=8000000", &c, &r, on_data_pat);
    run(&c, 120);
    tap_drop_every = 0;
    CHECK(c.done && !c.err && c.n == 8000000 && !c.bad, "err %d n %llu bad %llu", c.err, (unsigned long long)c.n, (unsigned long long)c.bad);
    printf("  %.1f MB/s under loss\n", c.n / (now_s() - t0) / 1e6);
}

// Frame-paced download, as on the console: per 16.7 ms frame one small
// http_poll_budget, then a time slice of pumping, then the rest of the frame
// "rendering" (sleeping). Throughput must scale with the slice.
static void test_paced(void)
{
    printf("[frame-paced 20 MB]\n");
    static const int slices_us[] = { 300, 2000, 8000 };
    for (int k = 0; k < 3; k++) {
        struct ctx c; http_req r;
        CHECK(get("/file?size=20000000", &c, &r, on_data_pat) == 0, "start");
        double t0 = now_s();
        int frames = 0;
        while (!c.done && now_s() - t0 < 60) {
            double f0 = now_s();
            net_poll(); http_poll_budget(8192);
            while (!c.done && now_s() - f0 < slices_us[k] / 1e6) { net_poll(); http_poll_budget(8192); }
            double left = 0.016667 - (now_s() - f0);
            if (left > 0) { struct timespec ts = { 0, (long)(left * 1e9) }; nanosleep(&ts, 0); }
            frames++;
        }
        double dt = now_s() - t0;
        CHECK(c.done && c.err == 0 && c.n == 20000000 && !c.bad, "err %d n %llu", c.err, (unsigned long long)c.n);
        printf("  slice %d us: %.1f MB/s, %.0f KB/frame\n", slices_us[k], c.n / dt / 1e6, c.n / 1024.0 / frames);
    }
}

static void test_clock(void)
{
    printf("[clock]\n");
    CHECK(clock_source() == 2, "anchored from Date: %d", clock_source());
    long long d = clock_now_utc() - (long long)time(0);
    CHECK(d >= -2 && d <= 2, "clock off by %lld s", d);
    CHECK(clock_parse_http_date("Sun, 06 Nov 1994 08:49:37 GMT") == 784111777, "imf");
    CHECK(clock_parse_http_date("Sunday, 06-Nov-94 08:49:37 GMT") == 784111777, "rfc850");
    CHECK(clock_parse_http_date("Sun Nov  6 08:49:37 1994") == 784111777, "asctime");
    CHECK(clock_parse_iso8601("1994-11-06T08:49:37Z") == 784111777, "iso");
    CHECK(clock_parse_iso8601("1994-11-06T10:49:37.123+02:00") == 784111777, "iso offset");
    char b[32];
    clock_format_http(784111777, b); CHECK(!strcmp(b, "Sun, 06 Nov 1994 08:49:37 GMT"), "%s", b);
    clock_format_iso8601(1796470380, b); CHECK(!strcmp(b, "2026-12-05T11:33:00Z"), "%s", b);
    clock_format_iso8601(951782400, b); CHECK(!strcmp(b, "2000-02-29T00:00:00Z"), "%s", b);
}

// ---- zstd + tar streamed straight from HTTP ----
struct pkg { ZSTD_DCtx *z; tar_reader t; uint8_t out[1 << 17]; int tres; int files; sha256_ctx s; char names[8][64]; char shas[8][65]; int done, err; const void *prefix; size_t prefix_len; sha256_ctx raw; uint64_t rawn; };
static int t_entry(void *u, const char *path, uint64_t size, int type)
{
    struct pkg *p = u; (void)size;
    if (type == TAR_FILE && p->files < 8) { snprintf(p->names[p->files], 64, "%s", path); sha256_init(&p->s); }
    return 0;
}
static int t_data(void *u, const void *d, size_t n) { struct pkg *p = u; sha256_update(&p->s, d, n); return 0; }
static int t_end(void *u)
{
    struct pkg *p = u;
    if (p->files < 8 && p->names[p->files][0]) { uint8_t d[32]; sha256_final(&p->s, d); sha256_hex(d, p->shas[p->files]); p->files++; }
    return 0;
}
static int z_data(http_req *r, const void *d, size_t n)
{
    struct pkg *p = r->user;
    ZSTD_inBuffer in = { d, n, 0 };
    while (in.pos < in.size) {
        ZSTD_outBuffer o = { p->out, sizeof p->out, 0 };
        size_t e = ZSTD_decompressStream(p->z, &o, &in);
        if (ZSTD_isError(e)) { printf("  zstd: %s\n", ZSTD_getErrorName(e)); return -1; }
        sha256_update(&p->raw, p->out, o.pos); p->rawn += o.pos;
        if (o.pos && !p->prefix && p->tres == 0) { p->tres = tar_feed(&p->t, p->out, o.pos); if (p->tres < 0) return -1; }
    }
    return 0;
}
static void z_done(http_req *r, int err) { struct pkg *p = r->user; p->done = 1; p->err = err; }

static void test_pkg(void)
{
    printf("[tar.zst streamed through zstd + tar]\n");
    static struct pkg p; memset(&p, 0, sizeof p);
    p.z = ZSTD_createDCtx();
    ZSTD_DCtx_setParameter(p.z, ZSTD_d_windowLogMax, 27);
    p.t.on_entry = t_entry; p.t.on_data = t_data; p.t.on_end = t_end; p.t.u = &p;
    tar_init(&p.t);
    sha256_init(&p.raw);
    http_req r; static char url[128];
    snprintf(url, sizeof url, "%s/static/pkg.tar.zst", SRV);
    http_req_init(&r, "GET", url); r.on_data = z_data; r.on_done = z_done; r.user = &p;
    http_request(&r);
    double t0 = now_s(); while (!p.done && now_s() - t0 < 60) pump();
    CHECK(p.done && !p.err && p.tres == TAR_END, "err %d tres %d", p.err, p.tres);
    FILE *f = fopen("pkg.sums", "r");
    char line[256]; int k = 0;
    while (f && fgets(line, sizeof line, f)) {
        char sha[65], name[128];
        if (sscanf(line, "%64s %127s", sha, name) != 2) continue;
        const char *nm = name; if (nm[0] == '.' && nm[1] == '/') nm += 2;
        int found = 0;
        for (int i = 0; i < p.files; i++) if (!strcmp(p.names[i], nm) || strstr(p.names[i], nm)) { found = 1; CHECK(!strcmp(p.shas[i], sha), "sha %s", nm); }
        CHECK(found, "missing %s", nm);
        k++;
    }
    if (f) fclose(f);
    CHECK(k >= 3 && p.files == k, "files %d sums %d", p.files, k);
    printf("  %d files verified\n", p.files);
    ZSTD_freeDCtx(p.z);
}

// --patch-from: decode patch.zst with old.bin as the reference prefix.
static void test_patch(void)
{
    printf("[zstd --patch-from (reference prefix, long window)]\n");
    FILE *f = fopen("old.bin", "rb");
    if (!f) { CHECK(0, "no old.bin"); return; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    void *old = malloc((size_t)n); if (fread(old, 1, (size_t)n, f) != (size_t)n) n = 0; fclose(f);
    static struct pkg p; memset(&p, 0, sizeof p);
    p.z = ZSTD_createDCtx();
    ZSTD_DCtx_setParameter(p.z, ZSTD_d_windowLogMax, 27);
    size_t e = ZSTD_DCtx_refPrefix(p.z, old, (size_t)n);
    CHECK(!ZSTD_isError(e), "refPrefix");
    p.prefix = old;
    sha256_init(&p.raw);
    http_req r; static char url[128];
    snprintf(url, sizeof url, "%s/static/patch.zst", SRV);
    http_req_init(&r, "GET", url); r.on_data = z_data; r.on_done = z_done; r.user = &p;
    http_request(&r);
    double t0 = now_s(); while (!p.done && now_s() - t0 < 60) pump();
    uint8_t d[32]; char hex[65]; sha256_final(&p.raw, d); sha256_hex(d, hex);
    char want[80] = ""; f = fopen("new.sum", "r"); if (f) { if (fscanf(f, "%64s", want) != 1) want[0] = 0; fclose(f); }
    CHECK(p.done && !p.err && !strcmp(hex, want), "patched sha %s want %s (err %d, %llu bytes, patch %llu bytes)", hex, want, p.err, (unsigned long long)p.rawn, (unsigned long long)r.received);
    printf("  patch %llu bytes -> %llu bytes\n", (unsigned long long)r.received, (unsigned long long)p.rawn);
    ZSTD_freeDCtx(p.z); free(old);
}

static void res_cb(const char *name, int ok, uint32_t ip, void *arg) { (void)name; int *d = arg; d[0] = 1; d[1] = ok; d[2] = (int)ip; }

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (net_init()) return 1;
    http_set_transport(nsock_http_transport());
    net_set_static(0x0200000A /*10.0.0.2*/, 0x00FFFFFF, 0x0100000A, 0);
    double t0 = now_s(); while (now_s() - t0 < 2.0) pump();
    int d[3] = {0};
    net_resolve_async("10.0.0.1", res_cb, d);
    CHECK(d[0] && d[1] && d[2] == 0x0100000A, "literal resolve");
    test_basic();
    test_paced();
    test_clock();
    test_chunked();
    test_close_delimited();
    test_resume();
    test_range();
    test_put();
    test_timeout();
    test_errors();
    test_pkg();
    test_patch();
    test_loss();
    struct net_status st; net_status(&st);
    printf("rx %u tx %u no_pbuf %u\n", st.rx_frames, st.tx_frames, st.rx_no_pbuf);
    printf(fails ? "\n%d FAILURES\n" : "\nALL PASS\n", fails);
    return fails ? 1 : 0;
}

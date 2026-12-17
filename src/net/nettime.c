// nettime.c - wall-clock time from the network: SNTP (pool servers), with the
// default store's HTTP Date header as the fallback. Never blocks: a small
// state machine stepped from the network poll. Results go into lib/clock
// (clock_set_utc, also fed by every http.c Date header) and from there into
// the kernel's wall clock (storage.c st_set_wall_time), which the time ABI
// (time_utc), the dashboard clock, FatFs timestamps and remote status use.
//
// Settings: sys:/system/config/time.json (written with defaults if missing):
//   {"timezone": "UTC", "ntp": "pool.ntp.org"}
// The kernel keeps time in UTC; "timezone" (IANA name, the user's choice in
// Settings later) is for the dashboard to show local time.
// SPDX-License-Identifier: GPL-2.0-or-later


#include "nettime.h"
#include "net.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"
#include "../lib/sntp_proto.h"
#include "../lib/clock.h"
#include "../lib/http.h"
#if !defined(NET_HOST)
#include "../fatfs/ff.h"
#include "../lib/json.h"
#include "../kernel/sysdrive.h"
#include "../kernel/sysupdate.h"
#define NT_FILES 1
#else
#define NT_FILES 0
#endif
#include <stdio.h>
#include <string.h>

#define NT_TIMEOUT_MS   2000         // per SNTP query
#define NT_RESYNC_MS    (60u * 60 * 1000)
#define NT_BACKOFF_MAX  (5u * 60 * 1000)
#define NT_HTTP_AFTER   2            // failed SNTP rounds before asking the store

enum { T_WAIT_IP, T_RESOLVE, T_QUERY, T_IDLE };

static int st = T_WAIT_IP, round_fail, server_i, http_tried;
static uint32_t t_next, t_sent, backoff = 4000;
static uint32_t server_ip;
static int resolved;                 // 0 pending, 1 ok, -1 failed
static uint64_t nonce;
static struct udp_pcb *pcb;
static char tz[48] = "UTC", cfg_server[64];
static int cfg_loaded;
static int source;                   // NETTIME_SRC_*
static int64_t last_sync;
static http_req hreq;
static int hreq_running;
static char hurl[96];

uint32_t net_rand(void);             // net.c

// Weak: storage.c's wall clock (absent in builds without storage).
void st_set_wall_time(int64_t t) __attribute__((weak));
int64_t st_wall_time(void) __attribute__((weak));

// One round: time.json's "ntp" (if set), the public pool servers, then the
// router (the DHCP gateway: many home routers answer SNTP), so the clock
// does not depend on the store (whose https needs the time first).
#define ROUTER "router"
static int n_servers(void) { return (cfg_server[0] ? 1 : 0) + 4; }
static const char *server_name(int i)
{
    static const char *pool[] = { "pool.ntp.org", "time.cloudflare.com", "time.google.com", ROUTER };
    i %= n_servers();
    if (cfg_server[0]) { if (i == 0) return cfg_server; i--; }
    return pool[i];
}
static void on_resolved(const char *name, int ok, uint32_t ip, void *arg);
static void resolve_server(void)
{
    resolved = 0;
    const char *n = server_name(server_i);
    if (!strcmp(n, ROUTER)) {                      // no DNS: the gateway's address
        struct net_status ns;
        net_status(&ns);
        resolved = ns.gw ? 1 : -1;
        server_ip = ns.gw;
        return;
    }
    net_resolve_async(n, on_resolved, 0);
}

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    char b[120];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    __builtin_va_end(ap);
    net_log(b);
}

// ------------------------------------------------------------- settings --
#if NT_FILES
static void cfg_load(void)
{
    if (cfg_loaded || !sysdrive_mounted()) return;
    cfg_loaded = 1;
    static const char *path = "1:/system/config/time.json";
    FIL f;
    UINT n = 0;
    char js[1024];
    json_tok_t t[32];
    if (f_open(&f, path, FA_READ) == FR_OK) {
        f_read(&f, js, sizeof js - 1, &n);
        f_close(&f);
        js[n] = 0;
        int nt = json_parse(js, n, t, 32);
        if (nt > 0) {
            char v[48];
            if (json_get_str(js, t, nt, 0, "timezone", v, sizeof v) >= 0 && v[0]) snprintf(tz, sizeof tz, "%s", v);
            json_get_str(js, t, nt, 0, "ntp", cfg_server, sizeof cfg_server);
            if (!strcmp(cfg_server, "pool.ntp.org")) cfg_server[0] = 0;   // the default list starts there
        }
        return;
    }
    f_mkdir("1:/system");
    f_mkdir("1:/system/config");
    if (f_open(&f, path, FA_WRITE | FA_CREATE_NEW) == FR_OK) {          // defaults, for the user to see
        static const char def[] = "{\n  \"timezone\": \"UTC\",\n  \"ntp\": \"pool.ntp.org\"\n}\n";
        UINT w;
        f_write(&f, def, sizeof def - 1, &w);
        f_close(&f);
    }
}
static void store_url(char *out, size_t n) { sysupdate_store_url(out, n); }
#else
static void cfg_load(void) { cfg_loaded = 1; }
static void store_url(char *out, size_t n) { snprintf(out, n, "%s", "https://pinstant.ezmuze.co.uk"); }
#endif

const char *nettime_timezone(void) { return tz; }
// The same, reading time.json first if the poll has not yet (the Wi-Fi
// bring-up, core 0 like the poll, picks its default country from it).
const char *nettime_timezone_now(void) { if (!cfg_loaded) cfg_load(); return tz; }
int nettime_source(void) { return source; }
int64_t nettime_last_sync(void) { return last_sync; }

// --------------------------------------------------------------- SNTP ----
static void fail(const char *why);
static void on_reply(void *arg, struct udp_pcb *p, struct pbuf *b, const ip_addr_t *addr, u16_t port)
{
    (void)arg; (void)p; (void)addr;
    uint8_t m[SNTP_PACKET_LEN];
    int len = pbuf_copy_partial(b, m, sizeof m, 0);
    pbuf_free(b);
    if (st != T_QUERY || port != SNTP_PORT) return;
    int64_t s;
    int ms;
    int r = sntp_parse_reply(m, len, nonce, &s, &ms);
    if (r == -2 || r == -1) return;                 // not ours: keep waiting
    if (r) { fail(r == -4 ? "bad time" : "refused (unsynchronised / kiss-o'-death)"); return; }
    uint32_t rtt = net_now_ms() - t_sent;
    if (ms + (int)(rtt / 2) >= 500) s++;            // clock.c keeps whole seconds
    clock_set_utc(s);
    source = NETTIME_SRC_SNTP;
    last_sync = s;
    char iso[24];
    clock_format_iso8601(s, iso);
    logf_("time: %s via SNTP %s (rtt %u ms)", iso, server_name(server_i), (unsigned)rtt);
    st = T_IDLE;
    round_fail = 0;
    backoff = 4000;
    t_next = net_now_ms() + NT_RESYNC_MS;
}

static void on_resolved(const char *name, int ok, uint32_t ip, void *arg)
{
    (void)name; (void)arg;
    resolved = ok ? 1 : -1;
    server_ip = ip;
}

static void send_query(void)
{
    if (!pcb) {
        pcb = udp_new();
        if (!pcb) return;
        udp_bind(pcb, IP4_ADDR_ANY, 0);
        udp_recv(pcb, on_reply, 0);
    }
    nonce = (uint64_t)net_rand() << 32 | net_rand();
    struct pbuf *b = pbuf_alloc(PBUF_TRANSPORT, SNTP_PACKET_LEN, PBUF_RAM);
    if (!b) return;
    sntp_build_request((uint8_t *)b->payload, nonce);
    ip_addr_t dst;
    ip_addr_set_ip4_u32_val(dst, server_ip);
    udp_sendto(pcb, b, &dst, SNTP_PORT);
    pbuf_free(b);
    t_sent = net_now_ms();
    st = T_QUERY;
}

static void fail(const char *why)
{
    logf_("time: %s: %s", server_name(server_i), why);
    server_i++;
    if (server_i % n_servers() == 0) {              // a full round of servers failed
        round_fail++;
        t_next = net_now_ms() + backoff;
        backoff = backoff * 2 > NT_BACKOFF_MAX ? NT_BACKOFF_MAX : backoff * 2;
        st = T_IDLE;
    } else {
        st = T_RESOLVE;
        resolve_server();
    }
}

// ------------------------------------------------------- HTTP fallback ---
static void http_done(http_req *r, int err)
{
    (void)r;
    hreq_running = 0;
    if (err == HTTP_OK && clock_source() == 2 && source != NETTIME_SRC_SNTP) {
        source = NETTIME_SRC_HTTP;
        last_sync = clock_now_utc();
        logf_("time: from the store's Date header (%s)", hreq.date);
    } else if (err != HTTP_OK) {
        logf_("time: store Date fallback failed (%d)", err);
    }
}

static void http_fallback(void)
{
    if (hreq_running || http_tried >= 3) return;
    http_tried++;
    char base[80];
    store_url(base, sizeof base);
    // Over plain http even for an https store: certificate dates can't be
    // checked before there is a time, and a Date header is no more trusted
    // than SNTP either way (an https store's http redirect carries one too).
    const char *hp = !strncmp(base, "https://", 8) ? base + 8 : !strncmp(base, "http://", 7) ? base + 7 : base;
    snprintf(hurl, sizeof hurl, "http://%s/api/v1/store", hp);
    http_req_init(&hreq, "HEAD", hurl);
    hreq.timeout_ms = 5000;
    hreq.max_retries = 0;
    hreq.on_done = http_done;
    if (http_request(&hreq) == HTTP_OK) hreq_running = 1;
}

// ---------------------------------------------------------------- poll ---
static void sync_wall_clock(void)
{
    if (!st_set_wall_time || !st_wall_time) return;
    int64_t c = clock_now_utc(), w = st_wall_time();
    if (c < 0) {
        if (w > 0) clock_seed_estimate(w);           // a program set it (time_set_utc)
        return;
    }
    if (clock_source() == 2 && (w == 0 || w - c > 1 || c - w > 1)) st_set_wall_time(c);
}

void nettime_poll(void)
{
    uint32_t now = net_now_ms();
    sync_wall_clock();
    if (!cfg_loaded) cfg_load();
    struct net_status ns;
    switch (st) {
    case T_WAIT_IP:
        net_status(&ns);
        if (!ns.has_ip) return;
        st = T_RESOLVE;
        resolve_server();
        return;
    case T_RESOLVE:
        if (resolved > 0) send_query();
        else if (resolved < 0) fail("no address");
        return;
    case T_QUERY:
        if ((uint32_t)(now - t_sent) >= NT_TIMEOUT_MS) fail("no reply");
        return;
    case T_IDLE:
        if (round_fail >= NT_HTTP_AFTER && clock_source() != 2) http_fallback();
        if ((int32_t)(now - t_next) < 0) return;
        net_status(&ns);
        if (!ns.has_ip) { st = T_WAIT_IP; return; }
        st = T_RESOLVE;
        resolve_server();
        return;
    }
}


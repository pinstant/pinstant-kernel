// http.c - portable, non-blocking HTTP/1.1 client (see http.h).
//
// Copyright (C) 2026 The Pinstant authors.
// SPDX-License-Identifier: MIT

#include "http.h"
#include "clock.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

#define NCONN        8
#define NREQ         16
#define IDLE_MAX_MS  30000            // drop kept-alive connections idle this long
#define POLL_BUDGET  (8u << 20)       // default max response bytes per request per http_poll

enum { C_FREE, C_RESOLVING, C_CONNECTING, C_ACTIVE, C_IDLE };
enum { S_STATUS, S_HEADERS, S_BODY_LEN, S_BODY_EOF, S_CHUNK_SIZE, S_CHUNK_DATA,
       S_CHUNK_CRLF, S_TRAILER, S_DONE };

struct http_conn {
    int state;
    int sock, rh;
    char host[64];
    uint16_t port;
    int tls;
    http_req *req;
    uint32_t t_idle;
    int got_bytes;                    // any response byte for the current request
};

static const struct http_transport *T;
static struct http_conn conns[NCONN];
static http_req *active[NREQ];
static uint8_t rxbuf[16384];
static uint8_t stage[16384];          // body_read staging
static uint32_t poll_budget = POLL_BUDGET;

void http_set_transport(const struct http_transport *t) { T = t; }
static uint32_t now(void) { return T->now_ms(T->ctx); }

// ------------------------------------------------------------ connections --
static void conn_free(struct http_conn *c, int abort)
{
    // handles are only meaningful in the states that own them
    if (c->state == C_RESOLVING && c->rh >= 0) T->resolve_cancel(T->ctx, c->rh);
    if ((c->state == C_CONNECTING || c->state == C_ACTIVE || c->state == C_IDLE) && c->sock >= 0)
        T->close(T->ctx, c->sock, abort);
    if (c->req) c->req->conn = 0;
    memset(c, 0, sizeof *c);
    c->sock = c->rh = -1;
    c->state = C_FREE;
}

static struct http_conn *conn_alloc(void)
{
    struct http_conn *old = 0;
    for (int i = 0; i < NCONN; i++) {
        if (conns[i].state == C_FREE) { conn_free(&conns[i], 0); return &conns[i]; }
        if (conns[i].state == C_IDLE && (!old || (int32_t)(conns[i].t_idle - old->t_idle) < 0)) old = &conns[i];
    }
    if (old) { conn_free(old, 0); return old; }      // evict the oldest idle one
    return 0;
}

void http_close_idle(void)
{
    for (int i = 0; i < NCONN; i++) if (conns[i].state == C_IDLE) conn_free(&conns[i], 0);
}

// ------------------------------------------------------------- completion --
static void finish(http_req *r, int err)
{
    if (!r->running) return;
    if (r->conn) conn_free(r->conn, 1);
    r->running = 0;
    r->err = err;
    r->t_retry = 0;
    if (r->slot >= 0 && r->slot < NREQ && active[r->slot] == r) active[r->slot] = 0;
    if (r->on_done) r->on_done(r, err);
}

static int is_idempotent(const char *m)
{
    return !strcmp(m, "GET") || !strcmp(m, "HEAD") || !strcmp(m, "PUT") || !strcmp(m, "DELETE") || !strcmp(m, "OPTIONS");
}

// Transport-level failure of the current attempt: retry if allowed.
static void fail(http_req *r, int err, int stale_reuse)
{
    if (r->conn) conn_free(r->conn, 1);
    int can = 0;
    if (stale_reuse) can = 1;            // the server had dropped an idle keep-alive connection
    else if (r->max_retries >= 0 && r->attempts <= r->max_retries) {
        if (r->received == 0 && r->state <= S_HEADERS) can = is_idempotent(r->method);
        else can = !strcmp(r->method, "GET") && r->resumable;
    }
    if (!can) { finish(r, err); return; }
    uint32_t backoff = stale_reuse ? 0 : 250u << (r->attempts > 5 ? 5 : r->attempts - 1);
    r->t_retry = now() + backoff;
    if (!r->t_retry) r->t_retry = 1;
}

// ---------------------------------------------------------------- request --
static int build_head(http_req *r)
{
    char *h = r->hdr;
    size_t cap = sizeof r->hdr;
    int n = 0;
    #define ADD(...) do { int k_ = snprintf(h + n, cap - (size_t)n, __VA_ARGS__); if (k_ < 0 || k_ >= (int)cap - n) return -1; n += k_; } while (0)
    ADD("%s %s HTTP/1.1\r\n", r->method, r->path);
    if (r->port != (r->tls ? 443 : 80)) ADD("Host: %s:%u\r\n", r->host, r->port); else ADD("Host: %s\r\n", r->host);
    ADD("User-Agent: pinstant/1\r\nAccept-Encoding: identity\r\n");
    int64_t from = r->range_from;
    if (r->received) from = (from < 0 ? 0 : from) + (int64_t)r->received;     // resume
    if (from >= 0) {
        if (r->range_to >= 0) ADD("Range: bytes=%lld-%lld\r\n", (long long)from, (long long)r->range_to);
        else ADD("Range: bytes=%lld-\r\n", (long long)from);
        if (r->received && r->etag[0]) ADD("If-Range: %s\r\n", r->etag);
    }
    if (r->bearer && r->bearer[0]) ADD("Authorization: Bearer %s\r\n", r->bearer);
    if (r->body || r->body_read || !strcmp(r->method, "POST") || !strcmp(r->method, "PUT")) {
        if (r->content_type) ADD("Content-Type: %s\r\n", r->content_type);
        ADD("Content-Length: %llu\r\n", (unsigned long long)r->body_len);
    }
    if (r->headers) ADD("%s", r->headers);
    ADD("\r\n");
    #undef ADD
    r->hdr_len = (uint16_t)n;
    r->hdr_sent = 0;
    r->sent = 0;
    r->state = S_STATUS;
    r->line_len = 0;
    r->chunked = 0; r->conn_close = 0; r->resp_has_len = 0;
    return 0;
}

// Push request bytes. 0 ok (maybe partial), <0 error code.
static int pump_send(http_req *r)
{
    struct http_conn *c = r->conn;
    while (r->hdr_sent < r->hdr_len) {
        long k = T->send(T->ctx, c->sock, r->hdr + r->hdr_sent, r->hdr_len - r->hdr_sent);
        if (k < 0) return HTTP_ERR_CLOSED;
        if (k == 0) return 0;
        r->hdr_sent += (uint16_t)k;
        r->t_last = now();
    }
    while (r->sent < r->body_len) {
        uint64_t want = r->body_len - r->sent;
        const void *src;
        if (r->body) {
            src = (const uint8_t *)r->body + r->sent;
            if (want > 65536) want = 65536;
        } else if (r->body_read) {
            if (want > sizeof stage) want = sizeof stage;
            long got = r->body_read(r, r->sent, stage, (size_t)want);
            if (got < 0) return HTTP_ERR_ABORTED;
            if (got == 0) return HTTP_ERR_PROTO;          // body shorter than body_len
            want = (uint64_t)got;
            src = stage;
        } else return HTTP_ERR_PROTO;
        long k = T->send(T->ctx, c->sock, src, (size_t)want);
        if (k < 0) return HTTP_ERR_CLOSED;
        if (k == 0) return 0;
        r->sent += (uint64_t)k;
        r->t_last = now();
    }
    return 0;
}

// --------------------------------------------------------------- parsing --
static int header(http_req *r, char *name, char *val)
{
    if (!strcasecmp(name, "Content-Length")) {
        r->content_length = (int64_t)strtoul(val, 0, 10);
        r->resp_has_len = 1;
    } else if (!strcasecmp(name, "Transfer-Encoding")) {
        for (char *p = val; *p; p++) if (!strncasecmp(p, "chunked", 7)) r->chunked = 1;
    } else if (!strcasecmp(name, "Connection")) {
        if (!strncasecmp(val, "close", 5)) r->conn_close = 1;
    } else if (!strcasecmp(name, "Content-Range")) {          // "bytes a-b/total"
        char *p = val;
        while (*p && (*p < '0' || *p > '9')) p++;
        r->range_start = (int64_t)strtoul(p, 0, 10);
        char *sl = strchr(val, '/');
        if (sl && sl[1] != '*') r->total_size = (int64_t)strtoul(sl + 1, 0, 10);
        r->resumable = 1;
    } else if (!strcasecmp(name, "Accept-Ranges")) {
        if (!strncasecmp(val, "bytes", 5)) r->resumable = 1;
    } else if (!strcasecmp(name, "ETag")) {
        snprintf(r->etag, sizeof r->etag, "%s", val);
    } else if (!strcasecmp(name, "Date")) {
        snprintf(r->date, sizeof r->date, "%s", val);
        clock_observe_http_date(val);
    } else if (!strcasecmp(name, "Content-Type")) {
        snprintf(r->content_type_out, sizeof r->content_type_out, "%s", val);
    }
    if (r->on_header && r->on_header(r, name, val) < 0) return HTTP_ERR_ABORTED;
    return 0;
}

// Headers complete. <0 error, 1 response complete (no body), 0 body follows.
static int headers_done(http_req *r)
{
    if (r->status >= 100 && r->status < 200) { r->state = S_STATUS; return 0; }   // 100 Continue
    if (r->received) {                                   // resumed transfer
        int64_t want = (r->range_from >= 0 ? r->range_from : 0) + (int64_t)r->received;
        if (r->status != 206 || r->range_start != want) return HTTP_ERR_RANGE;
    } else {
        if (r->status != 206) r->range_start = 0;
        if (!r->resp_has_len || r->chunked) r->content_length = -1;
        if (r->total_size < 0 && r->status == 200 && r->content_length >= 0) r->total_size = r->content_length;
        if (r->on_headers && r->on_headers(r) < 0) return HTTP_ERR_ABORTED;
    }
    if (!strcmp(r->method, "HEAD") || r->status == 204 || r->status == 304) { r->state = S_DONE; return 1; }
    if (r->chunked) { r->state = S_CHUNK_SIZE; return 0; }
    if (r->resp_has_len) {
        r->remaining = (uint64_t)r->content_length;
        if (!r->remaining) { r->state = S_DONE; return 1; }
        r->state = S_BODY_LEN;
        return 0;
    }
    r->conn_close = 1;
    r->state = S_BODY_EOF;
    return 0;
}

static int deliver(http_req *r, const uint8_t *p, size_t n)
{
    if (!n) return 0;
    if (r->on_data && r->on_data(r, p, n) < 0) return HTTP_ERR_ABORTED;
    r->received += n;
    return 0;
}

// Feed response bytes: 0 need more, 1 complete, <0 error.
static int feed(http_req *r, const uint8_t *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (r->state == S_BODY_LEN || r->state == S_CHUNK_DATA) {
            size_t k = n - i;
            if (k > r->remaining) k = (size_t)r->remaining;
            int e = deliver(r, p + i, k);
            if (e) return e;
            i += k; r->remaining -= k;
            if (!r->remaining) {
                if (r->state == S_BODY_LEN) { r->state = S_DONE; return 1; }
                r->state = S_CHUNK_CRLF;
            }
            continue;
        }
        if (r->state == S_BODY_EOF) return deliver(r, p + i, n - i);
        if (r->state == S_DONE) return 1;
        char ch = (char)p[i++];                           // line-oriented states
        if (ch != '\n') {
            if (r->line_len >= sizeof r->line - 1) return HTTP_ERR_PROTO;
            r->line[r->line_len++] = ch;
            continue;
        }
        if (r->line_len && r->line[r->line_len - 1] == '\r') r->line_len--;
        r->line[r->line_len] = 0;
        r->line_len = 0;
        char *L = r->line;
        switch (r->state) {
        case S_STATUS:
            if (!*L) break;                                // stray CRLF
            if (strncmp(L, "HTTP/1.", 7) || strlen(L) < 12) return HTTP_ERR_PROTO;
            r->status = atoi(L + 9);
            if (L[7] == '0') r->conn_close = 1;            // HTTP/1.0
            r->state = S_HEADERS;
            break;
        case S_HEADERS: {
            if (!*L) {
                int e = headers_done(r);
                if (e) return e;
                break;
            }
            char *colon = strchr(L, ':');
            if (!colon) return HTTP_ERR_PROTO;
            *colon = 0;
            char *v = colon + 1;
            while (*v == ' ' || *v == '\t') v++;
            char *end = v + strlen(v);
            while (end > v && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
            int e = header(r, L, v);
            if (e) return e;
            break;
        }
        case S_CHUNK_SIZE: {
            char *endp;
            unsigned long long sz = strtoul(L, &endp, 16);
            if (endp == L) return HTTP_ERR_PROTO;
            if (sz == 0) r->state = S_TRAILER;
            else { r->remaining = sz; r->state = S_CHUNK_DATA; }
            break;
        }
        case S_CHUNK_CRLF:
            if (*L) return HTTP_ERR_PROTO;
            r->state = S_CHUNK_SIZE;
            break;
        case S_TRAILER:
            if (!*L) { r->state = S_DONE; return 1; }
            break;
        }
    }
    return 0;
}

static void response_complete(http_req *r)
{
    struct http_conn *c = r->conn;
    if (r->conn_close) conn_free(c, 0);
    else { c->req = 0; r->conn = 0; c->state = C_IDLE; c->t_idle = now(); }
    finish(r, HTTP_OK);
}

// -------------------------------------------------------------- attempts --
static int parse_url(http_req *r)
{
    const char *u = r->url;
    if (!u) return -1;
    if (!strncasecmp(u, "http://", 7)) { u += 7; r->tls = 0; r->port = 80; }
    else if (!strncasecmp(u, "https://", 8)) { u += 8; r->tls = 1; r->port = 443; }
    else return -1;
    const char *hs = u;
    while (*u && *u != ':' && *u != '/' && *u != '?') u++;
    size_t hl = (size_t)(u - hs);
    if (!hl || hl >= sizeof r->host) return -1;
    memcpy(r->host, hs, hl); r->host[hl] = 0;
    if (*u == ':') {
        char *e;
        unsigned long p = strtoul(u + 1, &e, 10);
        if (!p || p > 65535) return -1;
        r->port = (uint16_t)p;
        u = e;
    }
    size_t pl = strlen(u);
    if (pl + 2 > sizeof r->path) return -1;
    if (!*u) strcpy(r->path, "/");
    else if (*u == '?') { r->path[0] = '/'; strcpy(r->path + 1, u); }
    else if (*u == '/') strcpy(r->path, u);
    else return -1;
    return 0;
}

static void start_attempt(http_req *r)
{
    r->attempts++;
    r->state = S_STATUS;
    r->t_last = now();
    for (int i = 0; i < NCONN; i++) {                    // reuse a kept-alive connection
        struct http_conn *c = &conns[i];
        if (c->state == C_IDLE && c->port == r->port && c->tls == r->tls && !strcasecmp(c->host, r->host)) {
            c->state = C_ACTIVE; c->req = r; c->got_bytes = 0; r->conn = c;
            if (r->attempts == 1) r->reused = 1;
            if (build_head(r)) { finish(r, HTTP_ERR_URL); return; }
            return;
        }
    }
    if (r->attempts > 1) r->reused = 0;
    struct http_conn *c = conn_alloc();
    if (!c) { finish(r, HTTP_ERR_MEM); return; }
    snprintf(c->host, sizeof c->host, "%s", r->host);
    c->port = r->port; c->tls = r->tls;
    c->req = r; r->conn = c;
    c->rh = T->resolve_start(T->ctx, r->host);
    if (c->rh < 0) { c->rh = -1; fail(r, HTTP_ERR_DNS, 0); return; }
    c->state = C_RESOLVING;
}

// Drive one request. Called from http_poll only.
static void step(http_req *r)
{
    if (r->t_retry) {
        if ((int32_t)(now() - r->t_retry) < 0) return;
        r->t_retry = 0;
        start_attempt(r);
        if (!r->running || !r->conn) return;
    }
    struct http_conn *c = r->conn;
    if (!c) return;
    if (c->state == C_RESOLVING) {
        uint32_t ip;
        int e = T->resolve_result(T->ctx, c->rh, &ip);
        if (e == 0) goto timeout;
        c->rh = -1;
        if (e < 0) { fail(r, HTTP_ERR_DNS, 0); return; }
        c->sock = T->connect(T->ctx, ip, c->port, c->tls, c->host);
        if (c->sock < 0) { c->sock = -1; fail(r, HTTP_ERR_CONNECT, 0); return; }
        c->state = C_CONNECTING;
        r->t_last = now();
    }
    if (c->state == C_CONNECTING) {
        int st = T->state(T->ctx, c->sock);
        if (st == HTTP_T_CONNECTING) goto timeout;
        if (st != HTTP_T_OPEN) {
            if (st < 0) r->terr = st;
            if (st <= HTTP_T_FATAL) finish(r, HTTP_ERR_TLS);     // certificate, time...: retrying won't help
            else fail(r, HTTP_ERR_CONNECT, 0);
            return;
        }
        c->state = C_ACTIVE;
        r->t_last = now();
        if (build_head(r)) { finish(r, HTTP_ERR_URL); return; }
    }
    // C_ACTIVE: send what is pending, then read what has arrived.
    int e = pump_send(r);
    if (e) {
        int stale = r->reused && r->attempts == 1 && !c->got_bytes && e == HTTP_ERR_CLOSED;
        if (e == HTTP_ERR_CLOSED) fail(r, e, stale); else finish(r, e);
        return;
    }
    uint32_t budget = poll_budget;
    while (budget) {
        size_t want = budget < sizeof rxbuf ? budget : sizeof rxbuf;   // never more than the budget
        long n = T->recv(T->ctx, c->sock, rxbuf, want);
        if (n == 0) break;
        if (n < 0) {
            if (n == HTTP_T_EOF && r->state == S_BODY_EOF) { r->state = S_DONE; response_complete(r); return; }
            int stale = r->reused && r->attempts == 1 && !c->got_bytes;
            fail(r, HTTP_ERR_CLOSED, stale);
            return;
        }
        c->got_bytes = 1;
        r->t_last = now();
        int res = feed(r, rxbuf, (size_t)n);
        if (!r->running) return;                          // cancelled from a callback
        if (res == 1) { response_complete(r); return; }
        if (res < 0) {
            if (res == HTTP_ERR_ABORTED || res == HTTP_ERR_PROTO || res == HTTP_ERR_RANGE) finish(r, res);
            else fail(r, res, 0);
            return;
        }
        budget = (uint32_t)n < budget ? budget - (uint32_t)n : 0;
    }
timeout:
    if (r->running && r->conn && (uint32_t)(now() - r->t_last) > r->timeout_ms)
        fail(r, HTTP_ERR_TIMEOUT, 0);
}

// ------------------------------------------------------------------- API --
void http_req_init(http_req *r, const char *method, const char *url)
{
    memset(r, 0, sizeof *r);
    r->method = method;
    r->url = url;
    r->range_from = -1;
    r->range_to = -1;
    r->slot = -1;
}

int http_request(http_req *r)
{
    if (!T) return HTTP_ERR_NOTRANSPORT;
    if (r->running) return HTTP_ERR_BUSY;
    if (!r->method) r->method = "GET";
    if (!r->timeout_ms) r->timeout_ms = 15000;
    if (!r->max_retries) r->max_retries = 3;
    if (parse_url(r)) return HTTP_ERR_URL;
    r->status = 0; r->content_length = -1; r->total_size = -1; r->range_start = 0;
    r->received = 0; r->etag[0] = 0; r->date[0] = 0; r->content_type_out[0] = 0;
    r->err = 0; r->attempts = 0; r->reused = 0; r->resumable = 0; r->t_retry = 0; r->conn = 0; r->terr = 0;
    r->slot = -1;
    for (int i = 0; i < NREQ; i++) if (!active[i]) { active[i] = r; r->slot = i; break; }
    if (r->slot < 0) return HTTP_ERR_MEM;
    r->running = 1;
    start_attempt(r);
    return HTTP_OK;
}

void http_cancel(http_req *r)
{
    if (!r->running) return;
    void (*cb)(http_req *, int) = r->on_done;
    r->on_done = 0;
    finish(r, HTTP_ERR_CANCEL);
    r->on_done = cb;
}

int http_poll_budget(uint32_t max_bytes)
{
    uint32_t save = poll_budget;
    poll_budget = max_bytes ? max_bytes : 1;
    int n = http_poll();
    poll_budget = save;
    return n;
}

int http_poll(void)
{
    if (!T) return 0;
    int running = 0;
    for (int i = 0; i < NREQ; i++) {
        http_req *r = active[i];
        if (!r) continue;
        step(r);
        if (active[i]) running++;
    }
    // kept-alive connections: drop when the server closed them or they aged out
    uint32_t t = now();
    for (int i = 0; i < NCONN; i++) {
        struct http_conn *c = &conns[i];
        if (c->state != C_IDLE) continue;
        int st = T->state(T->ctx, c->sock);
        if (st != HTTP_T_OPEN || (uint32_t)(t - c->t_idle) > IDLE_MAX_MS) conn_free(c, 0);
    }
    return running;
}

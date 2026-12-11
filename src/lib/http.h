// http.h - portable, non-blocking HTTP/1.1 client.
//
// Copyright (C) 2026 The Pinstant authors.
// SPDX-License-Identifier: MIT
// (Own code, no GPL-derived parts; meant to move into the MIT SDK library
// libpinsys unchanged. Depends only on libc string functions and clock.h.)
//
// The client never blocks and owns no thread: call http_poll() every frame
// (after the network stack has been polled). All callbacks run from inside
// http_poll(). Sockets come from a transport (struct http_transport): on the
// console it wraps the kernel's nsock_* / pin_abi net calls; in host tests
// it wraps POSIX sockets. https:// is passed to the transport (tls = 1): in the
// kernel that is src/net/ktls.c (verified TLS, mbedTLS); a plain transport
// refuses it (connect fails).
//
// Features: any method (GET/HEAD/PUT/POST/DELETE...), extra headers,
// Authorization: Bearer, Range (+ transparent resume of interrupted GETs with
// Range/If-Range), chunked decoding, keep-alive (idle connections reused per
// host:port), connect/inactivity timeouts, retries with backoff, streaming
// request and response bodies (no whole-file buffers). Every response's Date
// header is fed to clock.c.
//
// Lifetime: the caller owns struct http_req and keeps it alive until on_done
// ran or http_cancel() returned.
#ifndef LIB_HTTP_H
#define LIB_HTTP_H

#include <stdint.h>
#include <stddef.h>

// ---- transport: non-blocking stream sockets + name resolution ----
// Return conventions match the kernel's nsock / pin_abi net group:
#define HTTP_T_CONNECTING   1
#define HTTP_T_OPEN         2
#define HTTP_T_PEER_CLOSED  3       // FIN received, buffered data still readable
#define HTTP_T_EOF        (-21)     // recv: peer closed and everything read
// state() codes <= HTTP_T_FATAL are final (TLS/certificate/time/entropy
// failures, src/net/ktls.c): the request ends with HTTP_ERR_TLS at once, no
// retry; the code itself is kept in http_req.terr (ktls_strerror).
#define HTTP_T_FATAL      (-1000)

struct http_transport {
    void *ctx;
    int      (*resolve_start)(void *ctx, const char *host);            // handle >= 0, <0 error
    int      (*resolve_result)(void *ctx, int h, uint32_t *ip_be);     // 0 pending, 1 ok, <0 failed
    void     (*resolve_cancel)(void *ctx, int h);
    int      (*connect)(void *ctx, uint32_t ip_be, uint16_t port, int tls, const char *host); // handle
    int      (*state)(void *ctx, int h);                               // HTTP_T_* or <0 error
    long     (*send)(void *ctx, int h, const void *p, size_t n);       // bytes taken, 0 = full, <0 err
    long     (*recv)(void *ctx, int h, void *p, size_t n);             // >0, 0 = none yet, <0 err/EOF
    void     (*close)(void *ctx, int h, int abort);
    uint32_t (*now_ms)(void *ctx);
};
void http_set_transport(const struct http_transport *t);

// ---- requests ----
enum {
    HTTP_OK          = 0,
    HTTP_ERR_URL     = -1,   // bad / unsupported URL (https without TLS transport)
    HTTP_ERR_DNS     = -2,   // name did not resolve
    HTTP_ERR_CONNECT = -3,   // TCP connect failed / refused / network down
    HTTP_ERR_TIMEOUT = -4,   // no progress for timeout_ms
    HTTP_ERR_CLOSED  = -5,   // connection reset/closed mid-response
    HTTP_ERR_PROTO   = -6,   // malformed response
    HTTP_ERR_ABORTED = -7,   // a callback returned < 0
    HTTP_ERR_CANCEL  = -8,   // http_cancel()
    HTTP_ERR_MEM     = -9,   // out of connection slots / request slots
    HTTP_ERR_RANGE   = -10,  // resume impossible (server ignored Range / file changed)
    HTTP_ERR_BUSY    = -11,  // request already running
    HTTP_ERR_NOTRANSPORT = -12,
    HTTP_ERR_TLS     = -13,  // the transport reported a final error (<= HTTP_T_FATAL) in terr
};

typedef struct http_req http_req;
struct http_conn;

struct http_req {
    // ---- inputs (set between http_req_init and http_request) ----
    const char *method;          // default "GET"
    const char *url;             // "http://host[:port]/path?query"
    const char *headers;         // extra raw header lines, each ending "\r\n"
    const char *bearer;          // -> "Authorization: Bearer <token>"
    const char *content_type;    // for request bodies
    const void *body;            // request body in memory, body_len bytes ...
    uint64_t    body_len;
    // ... or streamed: fill up to max bytes from offset off; return bytes
    // (> 0 until body_len is reached), < 0 to abort.
    long      (*body_read)(http_req *r, uint64_t off, void *buf, size_t max);
    int64_t     range_from;      // >= 0 -> "Range: bytes=from-[to]"
    int64_t     range_to;        // inclusive end, -1 = open-ended
    uint32_t    timeout_ms;      // connect + inactivity timeout, default 15000
    int         max_retries;     // transport-error retries, default 3; -1 = none

    // ---- callbacks (optional; run from http_poll) ----
    int  (*on_header)(http_req *r, const char *name, const char *value);
    int  (*on_headers)(http_req *r);                          // status + headers parsed
    int  (*on_data)(http_req *r, const void *data, size_t len); // body bytes (de-chunked), in order
    void (*on_done)(http_req *r, int err);                    // HTTP_OK (any status) or HTTP_ERR_*
    void *user;

    // ---- outputs ----
    int      status;
    int64_t  content_length;     // -1 if unknown (chunked / close-delimited)
    int64_t  total_size;         // Content-Range ".../total", else content_length on 200
    int64_t  range_start;        // offset of the first body byte
    uint64_t received;           // body bytes delivered to on_data
    char     etag[96];
    char     date[40];
    char     content_type_out[64];
    int      err;
    int      attempts;           // connections used (1 = no retry)
    int      reused;             // the first attempt used a kept-alive connection

    // ---- private ----
    struct http_conn *conn;
    int      running, slot;
    int      state, chunked, conn_close, resp_has_len, resumable, tls;
    int      terr;               // last transport state() error (HTTP_ERR_TLS: the reason)
    uint64_t remaining, sent;
    uint32_t t_last, t_retry;
    uint16_t port, hdr_len, hdr_sent, line_len;
    char     host[64];
    char     path[512];
    char     hdr[1536];          // request head being sent
    char     line[1024];
};

void http_req_init(http_req *r, const char *method, const char *url);
int  http_request(http_req *r);   // HTTP_OK = started (on_done follows), else HTTP_ERR_* now
void http_cancel(http_req *r);    // stop without calling on_done
int  http_poll(void);             // drive everything; returns the number of running requests
// Same, but handle at most max_bytes of response data per request (the rest
// waits in the socket, and TCP flow control holds the sender back). Lets a
// frame loop slice the work: e.g. 64 KB at a time until its deadline.
int  http_poll_budget(uint32_t max_bytes);
void http_close_idle(void);       // drop kept-alive connections

#endif

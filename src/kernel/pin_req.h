/* SPDX-License-Identifier: MIT
 * Worker requests (WRQ1): file, socket and a few system calls for worker
 * threads (pin_threads.h). A worker may not call the ordinary ABI: the
 * kernel is not re-entrant across cores. Instead it posts a request here;
 * the console carries it out on its system core (core 0's chore loop),
 * with the program's own permissions and sandbox, as if the program had
 * made the call, and the worker collects the answer. The worker blocks
 * only itself: the program's main thread never runs the call (unlike
 * pin_threads_api.main_call). docs/worker-requests.md.
 *
 * An optional side table, separate from ABI 1 and PTH1:
 *
 *     const struct pin_req_api *rq =
 *         (const void *)boot->get_abi(PIN_REQ_ABI, sizeof *rq);
 *
 * NULL on a console without it (or without worker threads).
 *
 * Lifetime: the request is copied at submit (path, host name and the bytes
 * to write or send included), and the answer waits in kernel memory until
 * finish() copies it out. The kernel never keeps a pointer into the
 * program. A ticket belongs to the context (main or worker) that
 * submitted it; when that worker ends, or the program exits, its tickets
 * are cancelled. Files and sockets opened through requests belong to the
 * program: any of its contexts may use them through requests, and they are
 * closed when it exits. */
#ifndef PIN_REQ_H
#define PIN_REQ_H
#include <stdint.h>
#define PIN_REQ_ABI UINT32_C(0x31515257)   /* "WRQ1" */

/* pin_req.op. "->" is the result finish() returns (>= 0) and what it copies
 * to out; any op may instead return a PIN_E_* error. */
#define PIN_REQ_FILE_OPEN    1u   /* a=root (PIN_ROOT_*), b=PIN_O_* flags, str=path -> file handle */
#define PIN_REQ_FILE_CLOSE   2u   /* a=handle -> 0 */
#define PIN_REQ_FILE_READ    3u   /* a=handle, len=most bytes -> bytes read (0 = end); out: the bytes */
#define PIN_REQ_FILE_WRITE   4u   /* a=handle, data/len -> bytes written */
#define PIN_REQ_FILE_SEEK    5u   /* a=handle, b=offset, c=PIN_SEEK_* -> new position */
#define PIN_REQ_FILE_STAT    6u   /* a=root, str=path -> 0; out: struct pin_stat */
#define PIN_REQ_DIR_READ     7u   /* a=handle (opened with PIN_O_DIRECTORY) -> 1 entry, 0 end; out: struct pin_dirent */
#define PIN_REQ_NET_RESOLVE 16u   /* str=host name -> 1; out: uint32_t IPv4, network order.
                                   * Waits for the answer up to timeout_us (0 = 10 s): PIN_E_TIMEDOUT */
#define PIN_REQ_NET_CONNECT 17u   /* a=IPv4 (network order), b=port -> socket handle, still connecting */
#define PIN_REQ_NET_STATE   18u   /* a=socket -> PIN_NET_S_*; waits while CONNECTING */
#define PIN_REQ_NET_SEND    19u   /* a=socket, data/len -> bytes taken; waits while 0 (send buffer full) */
#define PIN_REQ_NET_RECV    20u   /* a=socket, len=most bytes -> bytes (out: them), PIN_E_EOF; waits while 0 */
#define PIN_REQ_NET_CLOSE   21u   /* a=socket, b=1 abort (RST) instead of close -> 0 */
#define PIN_REQ_TIME_UTC    32u   /* -> PIN_TIME_* quality; out: int64_t microseconds since 1970 */
#define PIN_REQ_RANDOM      33u   /* len=bytes (<= 4096) -> bytes; out: hardware random bytes (PIN_E_AGAIN: warming up) */
#define PIN_REQ_SUSPEND_LIST 48u  /* a=first, len=bytes of out (whole struct pin_suspend_entry, <= 48) -> total
                                   * count, as app_suspend_list; out: the entries. Needs "apps_manage" (7.1.1+) */

/* "waits": the kernel keeps a would-block answer (connecting, nothing to
 * read, no send space) for up to timeout_us, finishing early as soon as
 * there is progress, an error or the end. 0 = answer at once. */

#define PIN_REQ_MAX_DATA   65536u   /* most bytes one READ/WRITE/SEND/RECV moves */
#define PIN_REQ_MAX_STR    255u     /* most bytes of str (path or host name) */

struct pin_req {
    uint32_t size;               /* sizeof(struct pin_req) */
    uint32_t op;                 /* PIN_REQ_* */
    uint32_t flags;              /* 0 */
    uint32_t reserved;           /* 0 */
    int64_t  a, b, c;            /* arguments, per op */
    const char *str;             /* path or host name, copied at submit */
    const void *data;            /* WRITE/SEND: the bytes, copied at submit */
    uint64_t len;                /* WRITE/SEND: bytes in data; READ/RECV/RANDOM: most bytes wanted */
    uint64_t timeout_us;         /* would-block ops: how long the kernel may wait for progress */
};

struct pin_req_caps {
    uint32_t size;               /* sizeof(struct pin_req_caps) */
    uint32_t flags;              /* 0 */
    uint32_t max_pending;        /* tickets one program may hold at once */
    uint32_t max_data;           /* PIN_REQ_MAX_DATA */
};

struct pin_req_api {
    uint32_t abi_major, abi_minor, size, reserved;
    int (*query)(struct pin_req_caps *caps);
    /* Post a request. A ticket > 0, or PIN_E_INVAL (bad request or
     * pointer), PIN_E_AGAIN (this program holds max_pending tickets, or
     * the console's queue is full: finish some first), PIN_E_NOMEM,
     * PIN_E_ACCES (not a worker or the program in front). */
    int64_t (*submit)(const struct pin_req *req);
    /* Sleep until the ticket's answer is ready: 0, PIN_E_TIMEDOUT, or
     * PIN_E_NOENT (not this context's ticket). 0 polls; UINT64_MAX waits
     * as long as it takes. A cooperative checkpoint: pause, resume and
     * cancellation are handled inside, as in pin_threads_api.yield. */
    int (*wait)(int64_t ticket, uint64_t timeout_us);
    /* Collect a ready answer: copies the op's output (see the ops) into out
     * and frees the ticket, returning the op's result. PIN_E_AGAIN: not
     * ready yet (the ticket stays). PIN_E_INVAL: out is too small for the
     * output (the ticket stays). PIN_E_NOENT: not this context's ticket. */
    int64_t (*finish)(int64_t ticket, void *out, uint64_t out_cap);
    /* Give the ticket up: its answer is thrown away. An op already being
     * carried out still completes (a file written, a socket opened: the
     * program closes those as usual). 0 or PIN_E_NOENT. */
    int (*cancel)(int64_t ticket);
};
#endif

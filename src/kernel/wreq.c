// wreq.c - the worker request queue (WRQ1; wreq.h, docs/worker-requests.md). GPL-2.0-or-later.
//
// Slots move FREE -> QUEUED (submit, the program's context) -> RUNNING
// (core 0, one op at a time, no lock held) -> QUEUED again (more to do or
// would block) or DONE -> COLLECT -> FREE (finish, the program's context).
// A cancelled slot is an orphan: core 0 drops what its op left behind (a
// name lookup) and frees it. Teardown frees everything of the owner at once
// and waits only for an op core 0 is carrying out right now.
#include "wreq.h"
#include "appthreads.h"
#include <stdlib.h>
#include <string.h>

static struct wreq_slot slots[WREQ_SLOTS];
static uint32_t lock_word, active, generation;
static unsigned rr;
static struct prog *volatile exec_owner;      // the owner of the op core 0 runs now

static uint64_t lock(void)
{
    uint64_t irq = appthreads_irq_save();
    while (__atomic_exchange_n(&lock_word, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&lock_word, __ATOMIC_RELAXED)) ;
    return irq;
}
static void unlock(uint64_t irq)
{
    __atomic_store_n(&lock_word, 0, __ATOMIC_RELEASE);
    appthreads_irq_restore(irq);
}

uint32_t wreq_active(void) { return __atomic_load_n(&active, __ATOMIC_ACQUIRE); }

// Under the lock. The buffer is handed back for freeing after unlock.
static uint8_t *release(struct wreq_slot *s)
{
    uint8_t *b = s->buf;
    if (s->state == WREQ_QUEUED || s->state == WREQ_RUNNING) __atomic_sub_fetch(&active, 1, __ATOMIC_RELEASE);
    s->buf = 0;
    s->state = WREQ_FREE;
    s->owner = 0;
    s->orphan = s->owner_dead = s->sleeping = 0;
    return b;
}

static int64_t ticket_of(unsigned i) { return ((int64_t)slots[i].gen << 8) | (int64_t)(i + 1); }

// Under the lock: the caller's live slot for this ticket.
static struct wreq_slot *find(int64_t t, const struct prog *p, unsigned c)
{
    if (t <= 0) return 0;
    unsigned i = (unsigned)(t & 0xff);
    if (!i || i > WREQ_SLOTS) return 0;
    struct wreq_slot *s = &slots[i - 1];
    if (s->state == WREQ_FREE || s->orphan || s->owner != p || s->ctx != c || (int64_t)s->gen != (t >> 8)) return 0;
    return s;
}

static int caller(struct prog **p, unsigned *c)
{
    if (!appthreads_available()) return PIN_E_NOSYS;
    *c = appthreads_context();
    if (*c > PIN_THREAD_MAX_WORKERS) return PIN_E_ACCES;
    *p = appthreads_caller();
    return *p ? 0 : PIN_E_ACCES;
}

// ---------------------------------------------------------------- table --
static int query(struct pin_req_caps *caps)
{
    struct prog *p; unsigned c;
    int e = caller(&p, &c);
    if (e) return e;
    if (!caps || !appthreads_range(caps, sizeof *caps, 0) || caps->size != sizeof *caps) return PIN_E_INVAL;
    *caps = (struct pin_req_caps){ sizeof *caps, 0, WREQ_PER_OWNER, PIN_REQ_MAX_DATA };
    return 0;
}

// The op's input/output shape: 1 = needs str, 2 = data in, 4 = data out.
static int shape(uint32_t op)
{
    switch (op) {
    case PIN_REQ_FILE_OPEN: case PIN_REQ_FILE_STAT: case PIN_REQ_NET_RESOLVE: return 1;
    case PIN_REQ_FILE_WRITE: case PIN_REQ_NET_SEND: return 2;
    case PIN_REQ_FILE_READ: case PIN_REQ_NET_RECV: case PIN_REQ_RANDOM: case PIN_REQ_SUSPEND_LIST: return 4;
    case PIN_REQ_FILE_CLOSE: case PIN_REQ_FILE_SEEK: case PIN_REQ_DIR_READ: case PIN_REQ_NET_CONNECT:
    case PIN_REQ_NET_STATE: case PIN_REQ_NET_CLOSE: case PIN_REQ_TIME_UTC: return 0;
    default: return -1;
    }
}

// Copy a NUL-terminated string out of the program, checking every byte is its own.
static int copy_str(const char *src, char *dst)
{
    if (!src) return PIN_E_INVAL;
    size_t n = 0;
    int whole = appthreads_range(src, PIN_REQ_MAX_STR + 1, 0);
    for (;;) {
        if (!whole && !appthreads_range(src + n, 1, 0)) return PIN_E_INVAL;
        char ch = src[n];
        dst[n] = ch;
        if (!ch) return 0;
        if (++n > PIN_REQ_MAX_STR) return PIN_E_NAMETOOLONG;
    }
}

static int64_t submit(const struct pin_req *req)
{
    struct prog *p; unsigned c;
    int e = caller(&p, &c);
    if (e) return e;
    if (!req || !appthreads_range(req, sizeof *req, 0)) return PIN_E_INVAL;
    struct pin_req r = *req;                          // one read: the program may change it meanwhile
    int sh = shape(r.op);
    if (r.size != sizeof r || r.flags || r.reserved || sh < 0) return PIN_E_INVAL;
    if (r.len > PIN_REQ_MAX_DATA || (r.op == PIN_REQ_RANDOM && r.len > WREQ_RANDOM_MAX)) return PIN_E_INVAL;
    if (r.op == PIN_REQ_SUSPEND_LIST && (r.len % sizeof(struct pin_suspend_entry) || r.a < 0 ||
                                         r.len > WREQ_SUSP_MAX * sizeof(struct pin_suspend_entry))) return PIN_E_INVAL;
    if (!(sh & 6)) r.len = 0;
    char str[PIN_REQ_MAX_STR + 1];
    str[0] = 0;
    if ((sh & 1) && (e = copy_str(r.str, str)) != 0) return e;
    if ((sh & 2) && r.len && (!r.data || !appthreads_range(r.data, r.len, 0))) return PIN_E_INVAL;
    uint8_t *buf = 0;
    if (r.len) {
        buf = malloc((size_t)r.len);
        if (!buf) return PIN_E_NOMEM;
        if (sh & 2) memcpy(buf, r.data, (size_t)r.len);
    }
    r.str = 0; r.data = 0;
    uint64_t now = appthreads_clock();
    uint64_t wait = r.timeout_us ? r.timeout_us : r.op == PIN_REQ_NET_RESOLVE ? WREQ_RESOLVE_US : 0;
    uint64_t irq = lock();
    unsigned mine = 0, free_i = WREQ_SLOTS;
    for (unsigned i = 0; i < WREQ_SLOTS; i++) {
        if (slots[i].state == WREQ_FREE) { if (free_i == WREQ_SLOTS) free_i = i; }
        else if (slots[i].owner == p && !slots[i].owner_dead) mine++;
    }
    if (mine >= WREQ_PER_OWNER || free_i == WREQ_SLOTS || generation >= 0x7fffffffu) {
        unlock(irq);
        free(buf);
        return PIN_E_AGAIN;
    }
    struct wreq_slot *s = &slots[free_i];
    memset(s, 0, sizeof *s);
    s->gen = ++generation;
    s->owner = p;
    s->ctx = c;
    s->r = r;
    memcpy(s->str, str, sizeof str);
    s->buf = buf;
    s->deadline = wait > UINT64_MAX - now ? UINT64_MAX : now + wait;
    __atomic_add_fetch(&active, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s->state, WREQ_QUEUED, __ATOMIC_RELEASE);
    int64_t t = ticket_of(free_i);
    unlock(irq);
    wreq_kick();
    return t;
}

static int wait(int64_t t, uint64_t timeout)
{
    struct prog *p; unsigned c;
    int e = caller(&p, &c);
    if (e) return e;
    uint64_t start = appthreads_clock();
    for (;;) {
        // Lifecycle first: a pause parks the worker here, a cancellation
        // ends it (its tickets then go: wreq_context_gone).
        if (c) { e = appthreads_checkpoint(); if (e) return e; }
        else appthreads_poll();
        uint64_t irq = lock();
        struct wreq_slot *s = find(t, p, c);
        if (!s) { unlock(irq); return PIN_E_NOENT; }
        if (s->state == WREQ_DONE) { s->sleeping = 0; unlock(irq); return 0; }
        uint64_t now = appthreads_clock(), spent = now - start;
        if (timeout != UINT64_MAX && spent >= timeout) { s->sleeping = 0; unlock(irq); return PIN_E_TIMEDOUT; }
        if (c) {
            // Sleep until core 0 wakes us (DONE), a lifecycle notification,
            // or a short slice: even a notification lost to a race costs at
            // most WREQ_WAIT_SLICE, never the 2 s pause acknowledgment.
            uint64_t left = timeout == UINT64_MAX ? UINT64_MAX : timeout - spent;
            s->sleeping = 1;
            appthreads_wait_begin(c, now, left < WREQ_WAIT_SLICE ? left : WREQ_WAIT_SLICE);
        }
        unlock(irq);
        appthreads_relax();
    }
}

static int64_t finish(int64_t t, void *out, uint64_t cap)
{
    struct prog *p; unsigned c;
    int e = caller(&p, &c);
    if (e) return e;
    uint64_t irq = lock();
    struct wreq_slot *s = find(t, p, c);
    if (!s) { unlock(irq); return PIN_E_NOENT; }
    if (s->state != WREQ_DONE) { unlock(irq); return PIN_E_AGAIN; }
    uint32_t n = s->out_len;
    if (n && (!out || cap < n || !appthreads_range(out, n, 0))) { unlock(irq); return PIN_E_INVAL; }
    s->state = WREQ_COLLECT;                          // ours alone now: copy without the lock
    unlock(irq);
    if (n) memcpy(out, s->buf ? (const void *)s->buf : (const void *)&s->out, n);
    int64_t result = s->result;
    irq = lock();
    uint8_t *b = release(s);
    unlock(irq);
    free(b);
    return result;
}

static int cancel(int64_t t)
{
    struct prog *p; unsigned c;
    int e = caller(&p, &c);
    if (e) return e;
    uint8_t *b = 0;
    uint64_t irq = lock();
    struct wreq_slot *s = find(t, p, c);
    if (!s) { unlock(irq); return PIN_E_NOENT; }
    if (s->state == WREQ_DONE) b = release(s);
    else s->orphan = 1;                               // core 0 drops it (queued or running)
    unlock(irq);
    free(b);
    if (!b) wreq_kick();
    return 0;
}

static const struct pin_req_api api = { PIN_REQ_ABI, 0, sizeof api, 0, query, submit, wait, finish, cancel };
const struct pin_req_api *wreq_table(uint32_t size)
{
    return appthreads_available() && size <= sizeof api ? &api : 0;
}

// --------------------------------------------------------------- core 0 --
void wreq_chore(void)
{
    if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) return;     // the idle cost: this load
    uint64_t t0 = appthreads_clock();
    unsigned start = rr;
    rr = (rr + 1) % WREQ_SLOTS;                                    // round robin: nobody starves
    for (unsigned k = 0; k < WREQ_SLOTS; k++) {
        struct wreq_slot *s = &slots[(start + k) % WREQ_SLOTS];
        uint64_t now = appthreads_clock();
        uint64_t irq = lock();
        if (s->state != WREQ_QUEUED || (!s->orphan && now < s->next_try)) { unlock(irq); continue; }
        int orphan = (int)s->orphan;
        s->state = WREQ_RUNNING;
        exec_owner = s->owner;
        unlock(irq);
        int x = orphan ? wreq_drop(s) : wreq_exec(s, now);
        uint8_t *b = 0;
        irq = lock();
        if (s->owner_dead || (s->orphan && orphan && x != WREQ_X_BUSY)) b = release(s);
        else if (s->orphan) { s->state = WREQ_QUEUED; s->next_try = 0; }   // dropped next pass
        else if (x == WREQ_X_DONE || (x == WREQ_X_BLOCKED && now >= s->deadline)) {
            s->state = WREQ_DONE;
            __atomic_sub_fetch(&active, 1, __ATOMIC_RELEASE);
            if (s->sleeping) appthreads_wake(s->ctx);
        } else {
            s->state = WREQ_QUEUED;
            s->next_try = x == WREQ_X_BLOCKED ? now + WREQ_RETRY_US : 0;
        }
        exec_owner = 0;
        unlock(irq);
        free(b);
        if (appthreads_clock() - t0 >= WREQ_BUDGET_US) break;
    }
}

// ----------------------------------------------------------- lifetimes --
void wreq_context_gone(unsigned ctx)
{
    struct prog *p = appthreads_caller();
    uint8_t *b[WREQ_SLOTS];
    unsigned n = 0;
    uint64_t irq = lock();
    for (unsigned i = 0; i < WREQ_SLOTS; i++) {
        struct wreq_slot *s = &slots[i];
        if (s->state == WREQ_FREE || s->owner != p || s->ctx != ctx) continue;
        if (s->state == WREQ_DONE || s->state == WREQ_COLLECT) b[n++] = release(s);
        else s->orphan = 1;
    }
    unlock(irq);
    for (unsigned i = 0; i < n; i++) free(b[i]);
    wreq_kick();
}

void wreq_owner_gone(struct prog *p)
{
    if (!p) return;
    uint8_t *b[WREQ_SLOTS];
    unsigned n = 0;
    uint64_t irq = lock();
    for (unsigned i = 0; i < WREQ_SLOTS; i++) {
        struct wreq_slot *s = &slots[i];
        if (s->state == WREQ_FREE || s->owner != p) continue;
        // Core 0 is carrying this one out right now: it frees it when done.
        // Its lookups and sockets are the owner's (netabi_release ends them).
        if (s->state == WREQ_RUNNING) s->owner_dead = 1;
        else b[n++] = release(s);
    }
    unlock(irq);
    for (unsigned i = 0; i < n; i++) free(b[i]);
    // One op at most, and core 0 never waits for the foreground inside one.
    while (__atomic_load_n((struct prog **)&exec_owner, __ATOMIC_ACQUIRE) == p) appthreads_relax();
    wreq_sys_owner_gone(p);
}

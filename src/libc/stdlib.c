// stdlib.c - freestanding libc: heap, conversions, qsort, rand (GPL-2.0-or-later).
//
// Heap: one big region of cached ARM RAM (default 1 GB .. 2 GB physical,
// identity mapped write-back by mmu.c; the Pi 400 has 4 GB), managed with
// boundary tags: each block has a 16-byte header {size|used, prev size},
// free blocks are on a doubly linked list, first fit, split on allocate,
// coalesce with both neighbours on free. Allocations are 16-byte aligned.

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>

#ifndef LIBC_HEAP_BASE
#define LIBC_HEAP_BASE 0x40000000UL
#endif
#ifndef LIBC_HEAP_SIZE
#define LIBC_HEAP_SIZE 0x40000000UL
#endif

typedef struct blk {
    size_t size;            // whole block incl. header; bit 0 = in use
    size_t prev_size;       // size of the physically previous block (0 = first)
    struct blk *next, *prev;  // free list links (free blocks only)
} blk;

#define HDR       16
#define USED      1UL
#define BSIZE(b)  ((b)->size & ~(size_t)15)
#define MINBLK    32

static uint8_t *heap_lo, *heap_hi;
static blk *free_head;
static size_t heap_used;

static void fl_remove(blk *b)
{
    if (b->prev) b->prev->next = b->next; else free_head = b->next;
    if (b->next) b->next->prev = b->prev;
}
static void fl_insert(blk *b)
{
    b->prev = 0;
    b->next = free_head;
    if (free_head) free_head->prev = b;
    free_head = b;
}

void libc_heap_init(void *base, size_t size)
{
    heap_lo = (uint8_t *)(((uintptr_t)base + 15) & ~(uintptr_t)15);
    size = (size - (size_t)(heap_lo - (uint8_t *)base)) & ~(size_t)15;
    heap_hi = heap_lo + size;
    // sentinel "used" block at the end so coalescing stops there
    blk *b = (blk *)heap_lo;
    b->size = size - HDR;
    b->prev_size = 0;
    blk *end = (blk *)(heap_hi - HDR);
    end->size = USED;               // size 0, used
    end->prev_size = b->size;
    free_head = 0;
    fl_insert(b);
    heap_used = 0;
}

// agent F hook (SMP stage 2, docs/smp.md "Locking rules"): the kernel's
// spin.c gives the strong versions (L_HEAP, IRQs masked on the calling core);
// these weak no-ops keep the libc free of kernel headers and single-core
// builds unchanged.
__attribute__((weak)) unsigned long libc_heap_lock(void) { return 0; }
__attribute__((weak)) void libc_heap_unlock(unsigned long s) { (void)s; }

static void lazy_init(void)
{
    if (!heap_lo) libc_heap_init((void *)LIBC_HEAP_BASE, LIBC_HEAP_SIZE);
}

static blk *next_blk(blk *b) { return (blk *)((uint8_t *)b + BSIZE(b)); }

static void *malloc_locked(size_t n);
void *malloc(size_t n)
{
    unsigned long s = libc_heap_lock();          // agent F hook (SMP stage 2)
    void *p = malloc_locked(n);
    libc_heap_unlock(s);
    return p;
}

static void *malloc_locked(size_t n)
{
    lazy_init();
    size_t need = (n + HDR + 15) & ~(size_t)15;
    if (need < MINBLK) need = MINBLK;
    for (blk *b = free_head; b; b = b->next) {
        size_t bs = BSIZE(b);
        if (bs < need) continue;
        fl_remove(b);
        if (bs - need >= MINBLK) {       // split: tail stays free
            blk *t = (blk *)((uint8_t *)b + need);
            t->size = bs - need;
            t->prev_size = need;
            next_blk(t)->prev_size = t->size;
            fl_insert(t);
            bs = need;
        }
        b->size = bs | USED;
        heap_used += bs;
        return (uint8_t *)b + HDR;
    }
    return 0;
}

static void free_locked(void *p);
void free(void *p)
{
    if (!p) return;
    unsigned long s = libc_heap_lock();          // agent F hook (SMP stage 2)
    free_locked(p);
    libc_heap_unlock(s);
}

static void free_locked(void *p)
{
    blk *b = (blk *)((uint8_t *)p - HDR);
    size_t bs = BSIZE(b);
    heap_used -= bs;
    blk *n = next_blk(b);
    if (!(n->size & USED)) {            // merge with the next block
        fl_remove(n);
        bs += BSIZE(n);
    }
    if (b->prev_size) {                 // merge with the previous block
        blk *pv = (blk *)((uint8_t *)b - b->prev_size);
        if (!(pv->size & USED)) {
            fl_remove(pv);
            bs += BSIZE(pv);
            b = pv;
        }
    }
    b->size = bs;
    next_blk(b)->prev_size = bs;
    fl_insert(b);
}

void *calloc(size_t n, size_t m)
{
    size_t t = n * m;
    void *p = malloc(t);
    if (p) memset(p, 0, t);
    return p;
}

void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    if (!n) { free(p); return 0; }
    blk *b = (blk *)((uint8_t *)p - HDR);
    size_t have = BSIZE(b) - HDR;
    if (have >= n) return p;
    void *q = malloc(n);
    if (!q) return 0;
    memcpy(q, p, have);
    free(p);
    return q;
}

size_t libc_heap_used(void) { return heap_used; }
size_t libc_heap_size(void) { lazy_init(); return (size_t)(heap_hi - heap_lo); }

// --- conversions ---
unsigned long strtoul(const char *s, char **end, int base)
{
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { p += 2; base = 16; }
    else if (base == 0 && p[0] == '0') base = 8;
    else if (base == 0) base = 10;
    unsigned long v = 0;
    const char *start = p;
    for (;; p++) {
        int c = (unsigned char)*p, d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = c - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * (unsigned long)base + (unsigned long)d;
    }
    if (end) *end = (char *)(p == start ? s : p);
    return neg ? (unsigned long)-(long)v : v;
}
long strtol(const char *s, char **end, int base) { return (long)strtoul(s, end, base); }
int  atoi(const char *s) { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }

double strtod(const char *s, char **end)
{
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    double v = 0;
    int any = 0;
    while (isdigit((unsigned char)*p)) { v = v * 10 + (*p++ - '0'); any = 1; }
    if (*p == '.') {
        p++;
        double f = 0.1;
        while (isdigit((unsigned char)*p)) { v += (*p++ - '0') * f; f *= 0.1; any = 1; }
    }
    if (any && (*p == 'e' || *p == 'E')) {
        const char *q = p + 1;
        int eneg = 0, e = 0;
        if (*q == '+' || *q == '-') eneg = *q++ == '-';
        if (isdigit((unsigned char)*q)) {
            while (isdigit((unsigned char)*q)) e = e * 10 + (*q++ - '0');
            double m = 1;
            while (e--) m *= 10;
            v = eneg ? v / m : v * m;
            p = q;
        }
    }
    if (end) *end = (char *)(any ? p : s);
    return neg ? -v : v;
}
float  strtof(const char *s, char **end) { return (float)strtod(s, end); }
double atof(const char *s) { return strtod(s, 0); }

// --- qsort: introsort-free quicksort (median of three) + insertion sort ---
static void swapb(uint8_t *a, uint8_t *b, size_t n)
{
    while (n--) { uint8_t t = *a; *a++ = *b; *b++ = t; }
}
static void qs(uint8_t *b, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    while (n > 8) {
        uint8_t *lo = b, *mid = b + (n / 2) * sz, *hi = b + (n - 1) * sz;
        if (cmp(mid, lo) < 0) swapb(mid, lo, sz);
        if (cmp(hi, mid) < 0) { swapb(hi, mid, sz); if (cmp(mid, lo) < 0) swapb(mid, lo, sz); }
        swapb(mid, hi - sz, sz);            // pivot at hi-1
        uint8_t *pv = hi - sz, *i = lo, *j = pv;
        for (;;) {
            do i += sz; while (cmp(i, pv) < 0);
            do j -= sz; while (cmp(j, pv) > 0);
            if (i >= j) break;
            swapb(i, j, sz);
        }
        swapb(i, pv, sz);
        size_t left = (size_t)(i - b) / sz, right = n - left - 1;
        if (left < right) { qs(b, left, sz, cmp); b = i + sz; n = right; }
        else { qs(i + sz, right, sz, cmp); n = left; }
    }
    for (size_t k = 1; k < n; k++)
        for (uint8_t *x = b + k * sz; x > b && cmp(x - sz, x) > 0; x -= sz)
            swapb(x - sz, x, sz);
}
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    if (n > 1) qs(base, n, sz, cmp);
}

static unsigned long rnd = 1;
int  rand(void) { rnd = rnd * 1103515245UL + 12345UL; return (int)((rnd >> 16) & RAND_MAX); }
void srand(unsigned s) { rnd = s; }
int  abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
char *getenv(const char *name) { (void)name; return 0; }

void (*libc_exit_hook)(int code);
void exit(int code)
{
    if (libc_exit_hook) libc_exit_hook(code);
#ifdef __aarch64__
    for (;;) __asm__ volatile("wfe");
#else
    for (;;) ;
#endif
}
void abort(void) { exit(134); }

int errno;

// klog.c - kernel log ring (see klog.h).
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The ring lives in RAM that boot does not clear (PLATFORM_PLAN.md 1a:
// 0x2C00_0000), not in .bss, so it survives a warm reset (pi_reboot, a
// watchdog reset after a hang, the reset after a crash). The first log
// call of a boot finds the last boot's ring there (magic + sane head),
// copies it aside as the "previous" log, then starts a new ring. Each
// line end cleans its cache lines to RAM, so a hang loses at most the
// line being written. A power cut clears DRAM: no previous log then.

#include <string.h>
#include "klog.h"
#include "kernel.h"

#ifndef KLOG_PERSIST_ADDR
#define KLOG_PERSIST_ADDR 0x2C000000UL       // PLATFORM_PLAN.md 1a
#endif
#define KLOG_MAGIC 0x4B4C4F4750494E31ULL     // "KLOGPIN1"

struct klog_area {
    uint64_t magic;
    uint64_t head;                           // bytes ever written this boot
    uint32_t boot_seq;                       // counts warm boots since power-up
    uint32_t flags;                          // KLOG_F_*
    uint64_t end_ms;                         // uptime of the last update (ms)
    uint64_t _pad[4];
    char ring[KLOG_SIZE];
};
// this boot's ring at KLOG_PERSIST_ADDR, the previous boot's copy after it
#define CUR  ((struct klog_area *)KLOG_PERSIST_ADDR)
#define PREV ((struct klog_area *)(KLOG_PERSIST_ADDR + ((sizeof(struct klog_area) + 0xFFFFF) & ~0xFFFFFUL)))

void dcache_clean_range(const void *p, unsigned long n);   // fb.c

static int ready;
static int prev_ok;
static uint64_t line_start;                  // head at the start of the current line

static void klog_boot(void)
{
    ready = 1;
    struct klog_area *c = CUR;
    prev_ok = c->magic == KLOG_MAGIC && c->head > 0 && c->head < (1ULL << 40);
    uint32_t seq = 0;
    if (prev_ok) {
        memcpy(PREV, c, sizeof *c);
        seq = c->boot_seq + 1;
        // Keystroke lines ("key: slot ..", usbhid.c) can hold typed passwords:
        // blank their codes before the previous log can reach the key.
        static const char pat[] = "key: slot ";
        char *r = PREV->ring;
        for (size_t i = 0; i < KLOG_SIZE; i++) {
            size_t k = 0;
            while (k < sizeof pat - 1 && r[(i + k) % KLOG_SIZE] == pat[k]) k++;
            if (k < sizeof pat - 1) continue;
            for (size_t j = i + k; j < i + k + 64 && r[j % KLOG_SIZE] != 10; j++) r[j % KLOG_SIZE] = 'x';
        }
    } else {
        PREV->magic = 0;
    }
    memset(c, 0, offsetof(struct klog_area, ring));
    c->magic = KLOG_MAGIC;
    c->boot_seq = seq;
    dcache_clean_range(c, offsetof(struct klog_area, ring));
}

static void clean_tail(uint64_t from)
{
    struct klog_area *c = CUR;
    uint64_t to = c->head;
    if (to - from >= KLOG_SIZE) { dcache_clean_range(c->ring, KLOG_SIZE); }
    else {
        uint64_t a = from & (KLOG_SIZE - 1), b = to & (KLOG_SIZE - 1);
        if (a <= b) dcache_clean_range(c->ring + a, b - a + 1);
        else { dcache_clean_range(c->ring + a, KLOG_SIZE - a); dcache_clean_range(c->ring, b + 1); }
    }
    dcache_clean_range(c, offsetof(struct klog_area, ring));
}

void klog_putc(char c)
{
    if (!ready) klog_boot();
    struct klog_area *a = CUR;
    a->ring[a->head & (KLOG_SIZE - 1)] = c;
    a->head++;
    if (c == '\n') {                         // a whole line: time it, push it out to RAM
        a->end_ms = read_cntpct() * 1000 / read_cntfrq();
        clean_tail(line_start);
        line_start = a->head;
    }
}

void klog_puts(const char *s)
{
    while (*s) klog_putc(*s++);
}

uint64_t klog_head(void) { if (!ready) klog_boot(); return CUR->head; }
uint64_t klog_tail(void) { uint64_t h = klog_head(); return h > KLOG_SIZE ? h - KLOG_SIZE : 0; }

static size_t read_area(const struct klog_area *a, uint64_t *cursor, char *out, size_t n)
{
    uint64_t head = a->head, tail = head > KLOG_SIZE ? head - KLOG_SIZE : 0;
    uint64_t c = *cursor;
    if (c < tail) c = tail;
    if (c > head) c = head;
    size_t k = 0;
    while (k < n && c < head) out[k++] = a->ring[c++ & (KLOG_SIZE - 1)];
    *cursor = c;
    return k;
}

size_t klog_read(uint64_t *cursor, char *out, size_t n)
{
    if (!ready) klog_boot();
    return read_area(CUR, cursor, out, n);
}

void klog_mark(uint32_t flags, uint64_t uptime_ms)
{
    if (!ready) klog_boot();
    CUR->flags |= flags;
    CUR->end_ms = uptime_ms;
    clean_tail(line_start);
}

int klog_prev_info(uint64_t *head, uint32_t *flags, uint32_t *boot_seq, uint64_t *end_ms)
{
    if (!ready) klog_boot();
    if (!prev_ok) return 0;
    if (head) *head = PREV->head;
    if (flags) *flags = PREV->flags;
    if (boot_seq) *boot_seq = PREV->boot_seq;
    if (end_ms) *end_ms = PREV->end_ms;
    return 1;
}

size_t klog_prev_read(uint64_t *cursor, char *out, size_t n)
{
    if (!ready) klog_boot();
    return prev_ok ? read_area(PREV, cursor, out, n) : 0;
}

uint32_t klog_boot_seq(void) { if (!ready) klog_boot(); return CUR->boot_seq; }

// string.c - freestanding libc: memory and string functions (GPL-2.0-or-later).
//
// Used by the kernel and by ported games (Quake). memcpy/memset only use
// wide accesses when the pointers are suitably aligned, so they are also
// safe on Device memory (MMIO) and before the MMU is on (strict alignment).
// Built with -fno-builtin so the compiler cannot turn these loops back into
// calls to themselves.

#include <string.h>
#include <stdint.h>
#include <stdlib.h>

void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *dd = d;
    const unsigned char *ss = s;
    if ((((uintptr_t)dd | (uintptr_t)ss) & 7) == 0) {
        while (n >= 32) {
            uint64_t a = ((const uint64_t *)ss)[0], b = ((const uint64_t *)ss)[1];
            uint64_t c = ((const uint64_t *)ss)[2], e = ((const uint64_t *)ss)[3];
            ((uint64_t *)dd)[0] = a; ((uint64_t *)dd)[1] = b;
            ((uint64_t *)dd)[2] = c; ((uint64_t *)dd)[3] = e;
            dd += 32; ss += 32; n -= 32;
        }
        while (n >= 8) { *(uint64_t *)dd = *(const uint64_t *)ss; dd += 8; ss += 8; n -= 8; }
    } else if ((((uintptr_t)dd | (uintptr_t)ss) & 3) == 0) {
        while (n >= 4) { *(uint32_t *)dd = *(const uint32_t *)ss; dd += 4; ss += 4; n -= 4; }
    }
    while (n--) *dd++ = *ss++;
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    unsigned char *dd = d;
    const unsigned char *ss = s;
    if (dd == ss || n == 0) return d;
    if (dd < ss || dd >= ss + n) return memcpy(d, s, n);
    dd += n; ss += n;
    if ((((uintptr_t)dd | (uintptr_t)ss) & 7) == 0)
        while (n >= 8) { dd -= 8; ss -= 8; *(uint64_t *)dd = *(const uint64_t *)ss; n -= 8; }
    while (n--) *--dd = *--ss;
    return d;
}

void *memset(void *d, int c, size_t n)
{
    unsigned char *dd = d;
    while (n && ((uintptr_t)dd & 7)) { *dd++ = (unsigned char)c; n--; }
    if (n >= 8) {
        uint64_t v = (unsigned char)c;
        v |= v << 8; v |= v << 16; v |= v << 32;
        while (n >= 32) {
            ((uint64_t *)dd)[0] = v; ((uint64_t *)dd)[1] = v;
            ((uint64_t *)dd)[2] = v; ((uint64_t *)dd)[3] = v;
            dd += 32; n -= 32;
        }
        while (n >= 8) { *(uint64_t *)dd = v; dd += 8; n -= 8; }
    }
    while (n--) *dd++ = (unsigned char)c;
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y) return *x - *y;
    return 0;
}

void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;
    for (; n; n--, p++)
        if (*p == (unsigned char)c) return (void *)p;
    return 0;
}

size_t strlen(const char *s) { const char *p = s; while (*p) p++; return (size_t)(p - s); }
size_t strnlen(const char *s, size_t n) { size_t i = 0; while (i < n && s[i]) i++; return i; }

char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++) != 0)
        continue;
    return r;
}

char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }

char *strncat(char *d, const char *s, size_t n)
{
    char *p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) return 0;
    }
    return 0;
}

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int strcasecmp(const char *a, const char *b)
{
    while (*a && lc((unsigned char)*a) == lc((unsigned char)*b)) { a++; b++; }
    return lc((unsigned char)*a) - lc((unsigned char)*b);
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int x = lc((unsigned char)*a), y = lc((unsigned char)*b);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return 0;
    }
}

size_t strspn(const char *s, const char *a)
{
    size_t n = 0;
    while (s[n] && strchr(a, s[n])) n++;
    return n;
}

size_t strcspn(const char *s, const char *r)
{
    size_t n = 0;
    while (s[n] && !strchr(r, s[n])) n++;
    return n;
}

char *strrchr(const char *s, int c)
{
    const char *r = 0;
    for (;; s++) {
        if (*s == (char)c) r = s;
        if (!*s) return (char *)r;
    }
}

char *strstr(const char *h, const char *n)
{
    size_t l = strlen(n);
    if (!l) return (char *)h;
    for (; *h; h++)
        if (*h == *n && !strncmp(h, n, l)) return (char *)h;
    return 0;
}

char *strdup(const char *s)
{
    size_t l = strlen(s) + 1;
    char *d = malloc(l);
    if (d) memcpy(d, s, l);
    return d;
}

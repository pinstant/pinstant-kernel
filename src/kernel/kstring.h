#ifndef KSTRING_H
#define KSTRING_H

// Tiny freestanding string helpers (no <string.h> on the bare-metal target).
// static inline so each TU that includes it gets its own copy; -O2 inlines.

static inline void *kmemcpy(void *d, const void *s, unsigned long n)
{
    unsigned char *dd = (unsigned char *)d;
    const unsigned char *ss = (const unsigned char *)s;
    while (n--) *dd++ = *ss++;
    return d;
}

static inline unsigned long kstrlen(const char *s)
{
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static inline void *kmemset(void *d, int c, unsigned long n)
{
    unsigned char *dd = (unsigned char *)d;
    while (n--) *dd++ = (unsigned char)c;
    return d;
}

#endif

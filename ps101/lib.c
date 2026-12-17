#include <string.h>
void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *p=d;
    const unsigned char *q=s;
    while (n--) *p++=*q++;
    return d;
}
void *memset(void *d, int c, size_t n) {
    unsigned char *p=d;
    while (n--) *p++=c;
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *p=a, *q=b;
    for (;n--;p++,q++) if (*p!=*q) return *p-*q;
    return 0;
}
char *strchr(const char *p, int c) {
    do { if (*p==(char)c) return (char *)p; } while (*p++);
    return NULL;
}

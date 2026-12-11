/* libc shim for the doomgeneric engine (bare-metal). */
#ifndef SHIM_STDLIB_H
#define SHIM_STDLIB_H

#ifdef HOST
#include_next <stdlib.h>
#else

#include <stddef.h>

void   *malloc(size_t n);
void    free(void *p);
void   *calloc(size_t nmemb, size_t size);
void   *realloc(void *p, size_t n);
int     abs(int x);
long    labs(long x);
int     atoi(const char *s);
long    atol(const char *s);
double  atof(const char *s);
long    strtol(const char *s, char **end, int base);
unsigned strtoul(const char *s, char **end, int base);
void    exit(int code);
int     atexit(void (*func)(void));
char   *getenv(const char *name);
int     rand(void);
void    srand(unsigned seed);
void   *aligned_alloc(size_t align, size_t n);
void    qsort(void *base, size_t nmemb, size_t size,
              int (*cmp)(const void *, const void *));
int     absi(int x);

#endif
#endif

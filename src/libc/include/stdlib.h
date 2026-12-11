// stdlib.h - freestanding libc subset (GPL-2.0-or-later).
#ifndef _STDLIB_H
#define _STDLIB_H
#include <stddef.h>
#define RAND_MAX 0x7fffffff
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
void  *malloc(size_t n);
void  *calloc(size_t n, size_t m);
void  *realloc(void *p, size_t n);
void   free(void *p);
int    atoi(const char *s);
long   atol(const char *s);
double atof(const char *s);
long   strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
double strtod(const char *s, char **end);
float  strtof(const char *s, char **end);
void   qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
int    rand(void);
void   srand(unsigned s);
int    abs(int x);
long   labs(long x);
char  *getenv(const char *name);
void   exit(int code) __attribute__((noreturn));
void   abort(void) __attribute__((noreturn));
// heap statistics (libc extension)
size_t libc_heap_used(void);
size_t libc_heap_size(void);
#endif

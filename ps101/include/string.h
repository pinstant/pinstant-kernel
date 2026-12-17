#pragma once
#include <stddef.h>
size_t strlen(const char *);
void *memmove(void *,const void *,size_t);
void *memcpy(void *, const void *, size_t);
void *memset(void *, int, size_t);
int memcmp(const void *, const void *, size_t);
char *strchr(const char *, int);

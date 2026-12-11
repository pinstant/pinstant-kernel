// stdio.h - freestanding libc subset (GPL-2.0-or-later). Files live in a RAM file
// system (libc/stdio.c): read-only blobs registered by the kernel (e.g. the
// Quake pak loaded by the firmware) plus files created at run time (saves,
// config), which are lost at reboot.
#ifndef _STDIO_H
#define _STDIO_H
#include <stddef.h>
#include <stdarg.h>
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
typedef struct libc_file FILE;
extern FILE *stdin, *stdout, *stderr;
int   printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int   sprintf(char *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int   snprintf(char *s, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int   vsprintf(char *s, const char *fmt, va_list ap);
int   vsnprintf(char *s, size_t n, const char *fmt, va_list ap);
int   vprintf(const char *fmt, va_list ap);
int   fprintf(FILE *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int   vfprintf(FILE *f, const char *fmt, va_list ap);
int   sscanf(const char *s, const char *fmt, ...);
int   fscanf(FILE *f, const char *fmt, ...);
FILE *fopen(const char *name, const char *mode);
int   fclose(FILE *f);
size_t fread(void *p, size_t sz, size_t n, FILE *f);
size_t fwrite(const void *p, size_t sz, size_t n, FILE *f);
int   fseek(FILE *f, long off, int whence);
long  ftell(FILE *f);
int   fgetc(FILE *f);
int   getc(FILE *f);
int   ungetc(int c, FILE *f);
char *fgets(char *s, int n, FILE *f);
int   fputc(int c, FILE *f);
int   fputs(const char *s, FILE *f);
int   puts(const char *s);
int   putchar(int c);
int   fflush(FILE *f);
int   feof(FILE *f);
int   remove(const char *name);
int   rename(const char *a, const char *b);
// RAM file system (libc extension)
int   ramfs_add(const char *name, void *data, size_t size);   // read-only blob
long  ramfs_size(const char *name);                           // -1 if missing
// where printf/stdout/stderr text goes (default: nowhere)
extern void (*libc_console_hook)(const char *s);
#endif

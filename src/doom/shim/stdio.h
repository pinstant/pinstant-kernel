/* libc shim for the doomgeneric engine (bare-metal).
 * On a host build (-DHOST) we just pull in the real <stdio.h>. */
#ifndef SHIM_STDIO_H
#define SHIM_STDIO_H

#ifdef HOST
#include_next <stdio.h>
#else

#include <stddef.h>
#include <stdarg.h>

typedef struct {
    const unsigned char *base;   /* in-memory backing store (WAD) */
    unsigned long len;           /* total length */
    unsigned long pos;           /* current offset */
    int eof;
} FILE;

extern FILE *dooom_mem_file;     /* the one in-memory file (the WAD) */

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

FILE   *fopen(const char *name, const char *mode);
int     fclose(FILE *f);
size_t  fread(void *ptr, size_t size, size_t nmemb, FILE *f);
size_t  fwrite(const void *ptr, size_t size, size_t nmemb, FILE *f);
int     fseek(FILE *f, long offset, int whence);
long    ftell(FILE *f);
int     feof(FILE *f);
int     ferror(FILE *f);
void    rewind(FILE *f);
int     fgetc(FILE *f);
int     fputc(int c, FILE *f);
int     getc(FILE *f);
int     putc(int c, FILE *f);
int     getchar(void);
int     putchar(int c);
int     printf(const char *fmt, ...);
int     fprintf(FILE *f, const char *fmt, ...);
int     vfprintf(FILE *f, const char *fmt, va_list ap);
int     vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int     snprintf(char *buf, size_t n, const char *fmt, ...);
int     sprintf(char *buf, const char *fmt, ...);
int     puts(const char *s);
char   *fgets(char *s, int size, FILE *f);
int     fflush(FILE *f);
int     remove(const char *name);
int     system(const char *cmd);

#endif
#endif

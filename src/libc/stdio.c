// stdio.c - freestanding libc: printf family, scanf subset, RAM files (GPL-2.0-or-later).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>

void (*libc_console_hook)(const char *s);

// ---------------------------------------------------------------- printf
struct out { char *buf; size_t cap, len; };

static void put(struct out *o, char c)
{
    if (o->len + 1 < o->cap) o->buf[o->len] = c;
    o->len++;
}
static void puts_n(struct out *o, const char *s, size_t n) { while (n--) put(o, *s++); }

static void pad(struct out *o, char c, int n) { while (n-- > 0) put(o, c); }

// Emit a formatted field: sign/prefix, then digits, honouring width and flags.
static void field(struct out *o, const char *pre, const char *body, size_t blen,
                  int width, int left, int zero)
{
    int plen = (int)strlen(pre), total = plen + (int)blen;
    if (!left && !zero) pad(o, ' ', width - total);
    puts_n(o, pre, (size_t)plen);
    if (!left && zero) pad(o, '0', width - total);
    puts_n(o, body, blen);
    if (left) pad(o, ' ', width - total);
}

static int utoa_buf(char *t, unsigned long long v, int base, int upper)
{
    const char *dg = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char r[32];
    int k = 0, n = 0;
    do { r[k++] = dg[v % (unsigned)base]; v /= (unsigned)base; } while (v);
    while (k) t[n++] = r[--k];
    return n;
}

// %f body for |x| (no sign), prec digits after the point
static int ftoa_f(char *t, double x, int prec)
{
    if (prec > 17) prec = 17;
    if (x >= 1e18) {                     // too big for the integer path
        int e = 0;
        while (x >= 1e18) { x /= 10; e++; }
        int n = utoa_buf(t, (unsigned long long)x, 10, 0);
        while (e-- && n < 300) t[n++] = '0';
        if (prec) { t[n++] = '.'; while (prec--) t[n++] = '0'; }
        return n;
    }
    double scale = 1;
    for (int i = 0; i < prec; i++) scale *= 10;
    unsigned long long ip = (unsigned long long)x;
    double frac = x - (double)ip;
    unsigned long long fp = (unsigned long long)(frac * scale + 0.5);
    if ((double)fp >= scale) { ip++; fp -= (unsigned long long)scale; }
    int n = utoa_buf(t, ip, 10, 0);
    if (prec) {
        t[n++] = '.';
        char r[24];
        int k = utoa_buf(r, fp, 10, 0);
        for (int i = k; i < prec; i++) t[n++] = '0';
        memcpy(t + n, r, (size_t)k);
        n += k;
    }
    return n;
}

static int ftoa_e(char *t, double x, int prec, int upper)
{
    int e = 0;
    if (x != 0) {
        while (x >= 10) { x /= 10; e++; }
        while (x < 1) { x *= 10; e--; }
    }
    int n = ftoa_f(t, x, prec);
    if (t[0] == '1' && t[1] == '0' && (n == 2 || t[2] == '.')) {   // rounded up to 10
        n = ftoa_f(t, x / 10, prec);
        e++;
    }
    t[n++] = upper ? 'E' : 'e';
    t[n++] = e < 0 ? '-' : '+';
    if (e < 0) e = -e;
    if (e < 10) t[n++] = '0';
    n += utoa_buf(t + n, (unsigned)e, 10, 0);
    return n;
}

int vsnprintf(char *s, size_t cap, const char *f, va_list ap)
{
    struct out o = { s, cap, 0 };
    char t[340];
    for (; *f; f++) {
        if (*f != '%') { put(&o, *f); continue; }
        f++;
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0;
        for (;; f++) {
            if (*f == '-') left = 1;
            else if (*f == '0') zero = 1;
            else if (*f == '+') plus = 1;
            else if (*f == ' ') space = 1;
            else if (*f == '#') alt = 1;
            else break;
        }
        int width = 0, prec = -1;
        if (*f == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } f++; }
        else while (isdigit((unsigned char)*f)) width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            f++; prec = 0;
            if (*f == '*') { prec = va_arg(ap, int); f++; }
            else while (isdigit((unsigned char)*f)) prec = prec * 10 + (*f++ - '0');
        }
        int lng = 0;
        for (;; f++) {
            if (*f == 'l') lng++;
            else if (*f == 'z' || *f == 'j' || *f == 't') lng = 2;
            else if (*f == 'h') ;
            else break;
        }
        if (left) zero = 0;
        char c = *f;
        const char *pre = "";
        int n;
        switch (c) {
        case 'd': case 'i': {
            long long v = lng >= 2 ? va_arg(ap, long long) : lng == 1 ? va_arg(ap, long) : va_arg(ap, int);
            unsigned long long u = v < 0 ? (unsigned long long)-v : (unsigned long long)v;
            pre = v < 0 ? "-" : plus ? "+" : space ? " " : "";
            n = utoa_buf(t, u, 10, 0);
            if (prec >= 0) { zero = 0; if (prec == 0 && u == 0) n = 0;
                if (n < prec) { memmove(t + prec - n, t, (size_t)n); memset(t, '0', (size_t)(prec - n)); n = prec; } }
            field(&o, pre, t, (size_t)n, width, left, zero);
            break;
        }
        case 'u': case 'x': case 'X': case 'o': case 'p': {
            unsigned long long u;
            int base = c == 'o' ? 8 : c == 'u' ? 10 : 16;
            if (c == 'p') { u = (uintptr_t)va_arg(ap, void *); pre = "0x"; }
            else u = lng >= 2 ? va_arg(ap, unsigned long long) : lng == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            if (alt && u && base == 16) pre = c == 'X' ? "0X" : "0x";
            n = utoa_buf(t, u, base, c == 'X');
            if (prec >= 0) { zero = 0;
                if (n < prec) { memmove(t + prec - n, t, (size_t)n); memset(t, '0', (size_t)(prec - n)); n = prec; } }
            field(&o, pre, t, (size_t)n, width, left, zero);
            break;
        }
        case 'c':
            t[0] = (char)va_arg(ap, int);
            field(&o, "", t, 1, width, left, 0);
            break;
        case 's': {
            const char *str = va_arg(ap, const char *);
            if (!str) str = "(null)";
            size_t l = prec >= 0 ? strnlen(str, (size_t)prec) : strlen(str);
            field(&o, "", str, l, width, left, 0);
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': {
            double v = va_arg(ap, double);
            if (prec < 0) prec = 6;
            int neg = v < 0 || (v == 0 && 1 / v < 0);
            if (neg) v = -v;
            pre = neg ? "-" : plus ? "+" : space ? " " : "";
            if (v != v) { n = 3; memcpy(t, "nan", 3); zero = 0; }
            else if (v > 1.7976931348623157e308) { n = 3; memcpy(t, "inf", 3); zero = 0; }
            else if (c == 'f' || c == 'F') n = ftoa_f(t, v, prec);
            else if (c == 'e' || c == 'E') n = ftoa_e(t, v, prec, c == 'E');
            else {
                if (prec == 0) prec = 1;
                int e = 0;
                double w = v;
                if (w != 0) { while (w >= 10) { w /= 10; e++; } while (w < 1) { w *= 10; e--; } }
                if (e < -4 || e >= prec) n = ftoa_e(t, v, prec - 1, c == 'G');
                else n = ftoa_f(t, v, prec - 1 - e);
                if (!alt) {                     // strip trailing zeros
                    char *ep = memchr(t, 'e', (size_t)n);
                    if (!ep) ep = memchr(t, 'E', (size_t)n);
                    int mant = ep ? (int)(ep - t) : n;
                    if (memchr(t, '.', (size_t)mant)) {
                        int m = mant;
                        while (m > 0 && t[m - 1] == '0') m--;
                        if (m > 0 && t[m - 1] == '.') m--;
                        memmove(t + m, t + mant, (size_t)(n - mant));
                        n -= mant - m;
                    }
                }
            }
            field(&o, pre, t, (size_t)n, width, left, zero);
            break;
        }
        case '%': put(&o, '%'); break;
        case 0: f--; break;
        default: put(&o, '%'); put(&o, c); break;
        }
    }
    if (cap) o.buf[o.len < cap ? o.len : cap - 1] = 0;
    return (int)o.len;
}

int vsprintf(char *s, const char *f, va_list ap) { return vsnprintf(s, (size_t)1 << 30, f, ap); }
int snprintf(char *s, size_t n, const char *f, ...) { va_list ap; va_start(ap, f); int r = vsnprintf(s, n, f, ap); va_end(ap); return r; }
int sprintf(char *s, const char *f, ...) { va_list ap; va_start(ap, f); int r = vsprintf(s, f, ap); va_end(ap); return r; }

int vprintf(const char *f, va_list ap)
{
    char b[1024];
    int r = vsnprintf(b, sizeof b, f, ap);
    if (libc_console_hook) libc_console_hook(b);
    return r;
}
int printf(const char *f, ...) { va_list ap; va_start(ap, f); int r = vprintf(f, ap); va_end(ap); return r; }
int puts(const char *s) { if (libc_console_hook) { libc_console_hook(s); libc_console_hook("\n"); } return 0; }
int putchar(int c) { char b[2] = { (char)c, 0 }; if (libc_console_hook) libc_console_hook(b); return c; }

// ---------------------------------------------------------------- RAM files
#define RAMFS_MAX 128
struct ramfile {
    char name[64];
    uint8_t *data;
    size_t size, cap;
    int readonly, used;
};
static struct ramfile files[RAMFS_MAX];

struct libc_file {
    struct ramfile *rf;     // 0 for the std streams
    size_t pos;
    int write, eof, ungot;
};
static FILE std_streams[3] = { { 0, 0, 0, 0, -1 }, { 0, 0, 1, 0, -1 }, { 0, 0, 1, 0, -1 } };
FILE *stdin = &std_streams[0], *stdout = &std_streams[1], *stderr = &std_streams[2];

static const char *norm(const char *n)
{
    while (n[0] == '.' && n[1] == '/') n += 2;
    while (n[0] == '/') n++;
    return n;
}
static struct ramfile *find(const char *name)
{
    name = norm(name);
    for (int i = 0; i < RAMFS_MAX; i++)
        if (files[i].used && !strcasecmp(files[i].name, name)) return &files[i];
    return 0;
}
static struct ramfile *create(const char *name)
{
    name = norm(name);
    for (int i = 0; i < RAMFS_MAX; i++)
        if (!files[i].used) {
            struct ramfile *f = &files[i];
            memset(f, 0, sizeof *f);
            strncpy(f->name, name, sizeof f->name - 1);
            f->used = 1;
            return f;
        }
    return 0;
}

int ramfs_add(const char *name, void *data, size_t size)
{
    struct ramfile *f = find(name);
    if (!f) f = create(name);
    if (!f) return -1;
    f->data = data; f->size = size; f->cap = size; f->readonly = 1;
    return 0;
}
long ramfs_size(const char *name) { struct ramfile *f = find(name); return f ? (long)f->size : -1; }

FILE *fopen(const char *name, const char *mode)
{
    struct ramfile *rf = find(name);
    int w = mode[0] == 'w', a = mode[0] == 'a';
    if (!rf) {
        if (!w && !a) return 0;
        rf = create(name);
        if (!rf) return 0;
    }
    if ((w || a) && rf->readonly) return 0;
    if (w) rf->size = 0;
    FILE *f = calloc(1, sizeof *f);
    if (!f) return 0;
    f->rf = rf;
    f->write = w || a || strchr(mode, '+') != 0;
    f->pos = a ? rf->size : 0;
    f->ungot = -1;
    return f;
}

int fclose(FILE *f)
{
    if (f && f->rf) free(f);
    return 0;
}

size_t fread(void *p, size_t sz, size_t n, FILE *f)
{
    if (!f || !f->rf || !sz) return 0;
    size_t want = sz * n, got = 0;
    uint8_t *d = p;
    if (f->ungot >= 0 && want) { d[got++] = (uint8_t)f->ungot; f->ungot = -1; }
    size_t avail = f->pos < f->rf->size ? f->rf->size - f->pos : 0;
    size_t k = want - got < avail ? want - got : avail;
    memcpy(d + got, f->rf->data + f->pos, k);
    f->pos += k;
    got += k;
    if (got < want) f->eof = 1;
    return got / sz;
}

static int grow(struct ramfile *rf, size_t need)
{
    if (need <= rf->cap) return 0;
    size_t c = rf->cap ? rf->cap : 4096;
    while (c < need) c *= 2;
    uint8_t *d = realloc(rf->data, c);
    if (!d) return -1;
    rf->data = d;
    rf->cap = c;
    return 0;
}

size_t fwrite(const void *p, size_t sz, size_t n, FILE *f)
{
    if (!f || !sz) return 0;
    size_t len = sz * n;
    if (!f->rf) {                        // stdout / stderr
        char b[256];
        const char *s = p;
        while (len) {
            size_t k = len < sizeof b - 1 ? len : sizeof b - 1;
            memcpy(b, s, k); b[k] = 0;
            if (libc_console_hook) libc_console_hook(b);
            s += k; len -= k;
        }
        return n;
    }
    if (f->rf->readonly || grow(f->rf, f->pos + len)) return 0;
    memcpy(f->rf->data + f->pos, p, len);
    f->pos += len;
    if (f->pos > f->rf->size) f->rf->size = f->pos;
    return n;
}

int fseek(FILE *f, long off, int wh)
{
    if (!f || !f->rf) return -1;
    long base = wh == SEEK_SET ? 0 : wh == SEEK_CUR ? (long)f->pos : (long)f->rf->size;
    if (base + off < 0) return -1;
    f->pos = (size_t)(base + off);
    f->eof = 0;
    f->ungot = -1;
    return 0;
}
long ftell(FILE *f) { return f && f->rf ? (long)f->pos - (f->ungot >= 0) : -1; }
int  feof(FILE *f) { return f ? f->eof : 1; }
int  fflush(FILE *f) { (void)f; return 0; }

int fgetc(FILE *f)
{
    if (!f || !f->rf) return EOF;
    if (f->ungot >= 0) { int c = f->ungot; f->ungot = -1; return c; }
    if (f->pos >= f->rf->size) { f->eof = 1; return EOF; }
    return f->rf->data[f->pos++];
}
int getc(FILE *f) { return fgetc(f); }
int ungetc(int c, FILE *f) { if (f && c != EOF) { f->ungot = c; f->eof = 0; } return c; }

char *fgets(char *s, int n, FILE *f)
{
    int i = 0;
    while (i < n - 1) {
        int c = fgetc(f);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (!i) return 0;
    s[i] = 0;
    return s;
}

int fputc(int c, FILE *f) { char ch = (char)c; return fwrite(&ch, 1, 1, f) ? c : EOF; }
int fputs(const char *s, FILE *f) { return fwrite(s, 1, strlen(s), f) ? 0 : EOF; }

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    va_list aq;
    va_copy(aq, ap);
    int n = vsnprintf(0, 0, fmt, aq);
    va_end(aq);
    char sb[512], *b = n < (int)sizeof sb ? sb : malloc((size_t)n + 1);
    if (!b) return -1;
    vsnprintf(b, (size_t)n + 1, fmt, ap);
    fwrite(b, 1, (size_t)n, f);
    if (b != sb) free(b);
    return n;
}
int fprintf(FILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(f, fmt, ap); va_end(ap); return r; }

int remove(const char *name) { struct ramfile *f = find(name); if (!f || f->readonly) return -1; free(f->data); f->used = 0; return 0; }
int rename(const char *a, const char *b)
{
    struct ramfile *f = find(a);
    if (!f) return -1;
    remove(b);
    strncpy(f->name, norm(b), sizeof f->name - 1);
    return 0;
}

// ---------------------------------------------------------------- scanf
// Subset: %d %i %u %x %f %g %e %s %c %[...] not supported; %*  and widths
// supported; whitespace in the format skips any whitespace.
struct src { int (*get)(void *); void (*unget)(int, void *); void *ctx; int count; };

static int s_get(void *c) { const char **p = c; return **p ? (unsigned char)*(*p)++ : EOF; }
static void s_unget(int ch, void *c) { const char **p = c; if (ch != EOF) (*p)--; }
static int f_get(void *c) { return fgetc((FILE *)c); }
static void f_unget(int ch, void *c) { ungetc(ch, (FILE *)c); }

static int vscan(struct src *s, const char *f, va_list ap)
{
    int assigned = 0, ch;
    for (; *f; f++) {
        if (isspace((unsigned char)*f)) {
            while ((ch = s->get(s->ctx)) != EOF && isspace(ch)) ;
            s->unget(ch, s->ctx);
            continue;
        }
        if (*f != '%') {
            ch = s->get(s->ctx);
            if (ch != (unsigned char)*f) { s->unget(ch, s->ctx); return assigned; }
            continue;
        }
        f++;
        int skip = 0, width = 0, lng = 0;
        if (*f == '*') { skip = 1; f++; }
        while (isdigit((unsigned char)*f)) width = width * 10 + (*f++ - '0');
        while (*f == 'l' || *f == 'h') { if (*f == 'l') lng++; f++; }
        char c = *f;
        if (c != 'c') {
            while ((ch = s->get(s->ctx)) != EOF && isspace(ch)) ;
            s->unget(ch, s->ctx);
        }
        char tok[256];
        int n = 0, max = width ? width : (int)sizeof tok - 1;
        if (max > (int)sizeof tok - 1) max = (int)sizeof tok - 1;
        if (c == 'c') {
            if (!width) max = 1;
            while (n < max && (ch = s->get(s->ctx)) != EOF) tok[n++] = (char)ch;
            if (n < max) return assigned ? assigned : EOF;
            if (!skip) { memcpy(va_arg(ap, char *), tok, (size_t)n); assigned++; }
            continue;
        }
        if (c == '%') {
            ch = s->get(s->ctx);
            if (ch != '%') { s->unget(ch, s->ctx); return assigned; }
            continue;
        }
        while (n < max && (ch = s->get(s->ctx)) != EOF && !isspace(ch)) {
            if (c != 's') {                  // numeric: stop at junk
                int ok = isdigit(ch) || ch == '-' || ch == '+' ||
                         ((c == 'x' || c == 'i') && (isxdigit(ch) || ch == 'x' || ch == 'X')) ||
                         ((c == 'f' || c == 'g' || c == 'e') && (ch == '.' || ch == 'e' || ch == 'E'));
                if (!ok) break;
            }
            tok[n++] = (char)ch;
        }
        if (n < max) s->unget(ch, s->ctx);
        tok[n] = 0;
        if (!n) return assigned ? assigned : (ch == EOF ? EOF : 0);
        if (skip) continue;
        switch (c) {
        case 'd': case 'i': case 'u': case 'x': {
            long v = strtol(tok, 0, c == 'x' ? 16 : c == 'i' ? 0 : 10);
            if (lng) *va_arg(ap, long *) = v; else *va_arg(ap, int *) = (int)v;
            break;
        }
        case 'f': case 'g': case 'e': {
            double v = strtod(tok, 0);
            if (lng) *va_arg(ap, double *) = v; else *va_arg(ap, float *) = (float)v;
            break;
        }
        case 's': memcpy(va_arg(ap, char *), tok, (size_t)n + 1); break;
        default: return assigned;
        }
        assigned++;
    }
    return assigned;
}

int sscanf(const char *str, const char *fmt, ...)
{
    const char *p = str;
    struct src s = { s_get, s_unget, &p, 0 };
    va_list ap; va_start(ap, fmt);
    int r = vscan(&s, fmt, ap);
    va_end(ap);
    return r;
}
int fscanf(FILE *f, const char *fmt, ...)
{
    struct src s = { f_get, f_unget, f, 0 };
    va_list ap; va_start(ap, fmt);
    int r = vscan(&s, fmt, ap);
    va_end(ap);
    return r;
}

long time(long *t) { if (t) *t = 0; return 0; }
int unlink(const char *name) { return remove(name); }

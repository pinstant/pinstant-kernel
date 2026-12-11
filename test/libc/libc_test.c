// libc_test.c - host check of src/libc (WSL x86-64: freestanding, raw syscalls).
//   gcc -O1 -ffreestanding -fno-builtin -nostdlib -nostdinc -isystem $(gcc -print-file-name=include) \
//       -I../../src/libc/include -DLIBC_HEAP_BASE='(unsigned long)heap' ... (see run.sh)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <setjmp.h>

static long sys3(long n, long a, long b, long c)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}
static void out(const char *s) { sys3(1, 1, (long)s, (long)strlen(s)); }
static int fails;
static void chk(const char *got, const char *want, const char *what)
{
    if (strcmp(got, want)) { char b[512]; snprintf(b, sizeof b, "FAIL %s: got [%s] want [%s]\n", what, got, want); out(b); fails++; }
}
static void chkf(double got, double want, double tol, const char *what)
{
    if (!(fabs(got - want) <= tol)) { char b[256]; snprintf(b, sizeof b, "FAIL %s: got %.17g want %.17g\n", what, got, want); out(b); fails++; }
}
static int cmpi(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
unsigned char heap[64 << 20];
void libc_heap_init(void *, unsigned long);
static jmp_buf jb;

void _start(void)
{
    __asm__ volatile("and $-16, %rsp");
    libc_heap_init(heap, sizeof heap);
    char b[256];
    sprintf(b, "%d %i %5d|%-5d|%05d %u %x %X %#x %c %s %.3s %%", -42, 7, 3, 3, -3, 4000000000u, 255, 255, 255, 'q', "hey", "abcdef"); chk(b, "-42 7     3|3    |-0003 4000000000 ff FF 0xff q hey abc %", "ints");
    sprintf(b, "%f %.1f %5.1f %4.2f %.0f %f", 3.14159, 2.25, -1.04, 0.005, 2.5, -0.0); chk(b, "3.141590 2.3  -1.0 0.01 3 -0.000000", "floats");
    sprintf(b, "%g %g %g %g %e", 100.0, 0.0001, 1234567.0, 0.5, 12345.678); chk(b, "100 0.0001 1.23457e+06 0.5 1.234568e+04", "g/e");
    sprintf(b, "%ld %lld %p %s", -1L, 1LL << 40, (void *)0x1234, (char *)0); chk(b, "-1 1099511627776 0x1234 (null)", "longs");
    sprintf(b, "%8.3f|%-8.2f|", 1.5, 2.0); chk(b, "   1.500|2.00    |", "fwidth");
    chkf(sin(1.0), 0.8414709848078965, 1e-15, "sin1"); chkf(cos(1.0), 0.5403023058681398, 1e-15, "cos1");
    chkf(sin(100.0), -0.5063656411097588, 1e-13, "sin100"); chkf(cos(-3.0), -0.9899924966004454, 1e-15, "cos-3");
    chkf(tan(0.5), 0.5463024898437905, 1e-15, "tan"); chkf(atan(0.3), 0.2914567944778671, 1e-15, "atan.3");
    chkf(atan(5.0), 1.373400766945016, 1e-15, "atan5"); chkf(atan(-1.0), -0.7853981633974483, 1e-15, "atan-1");
    chkf(atan2(1, -1), 2.356194490192345, 1e-15, "atan2"); chkf(atan2(-1, -1), -2.356194490192345, 1e-15, "atan2b");
    chkf(asin(0.5), 0.5235987755982989, 1e-15, "asin"); chkf(exp(1), 2.718281828459045, 1e-15, "exp");
    chkf(exp(-10), 4.539992976248485e-05, 1e-19, "exp-10"); chkf(log(10), 2.302585092994046, 1e-15, "log");
    chkf(pow(2, 10), 1024, 1e-12, "pow"); chkf(pow(0.8, 2.2), 0.6120655998656239, 1e-14, "pow2"); chkf(sqrt(2), 1.4142135623730951, 0, "sqrt");
    chkf(floor(-1.5), -2, 0, "floor"); chkf(ceil(1.2), 2, 0, "ceil"); chkf(fmod(7.5, 2), 1.5, 1e-15, "fmod");
    chkf(atof("3.25"), 3.25, 0, "atof"); chkf(atof("-1e3"), -1000, 0, "atofe"); if (atoi("  -123x") != -123) { out("FAIL atoi\n"); fails++; }
    if (strtol("0x1f", 0, 0) != 31) { out("FAIL strtol\n"); fails++; }
    int a[100]; for (int i = 0; i < 100; i++) a[i] = (i * 37) % 101; qsort(a, 100, sizeof a[0], cmpi);
    for (int i = 1; i < 100; i++) if (a[i - 1] > a[i]) { out("FAIL qsort\n"); fails++; break; }
    void *p[200]; for (int r = 0; r < 5; r++) { for (int i = 0; i < 200; i++) { p[i] = malloc((size_t)(i * 97 % 5000) + 1); memset(p[i], i, (size_t)(i * 97 % 5000) + 1); } for (int i = 0; i < 200; i += 2) free(p[i]); for (int i = 1; i < 200; i += 2) free(p[i]); }
    if (libc_heap_used() != 0) { out("FAIL heap leak accounting\n"); fails++; }
    void *big = malloc(60 << 20); if (!big) { out("FAIL big malloc after frees (coalesce)\n"); fails++; } free(big);
    FILE *f = fopen("./id1/test.cfg", "w"); fprintf(f, "%d %f\nname %s\n", 5, 1.5, "player"); fclose(f);
    f = fopen("id1/test.cfg", "r"); int iv = 0; float fv = 0; char sv[32] = "";
    int nr = fscanf(f, "%i %f\n", &iv, &fv); fscanf(f, "name %s", sv); fclose(f);
    if (nr != 2 || iv != 5 || fv != 1.5f || strcmp(sv, "player")) { out("FAIL fscanf\n"); fails++; }
    static char blob[] = "PACKdata"; ramfs_add("id1/pak0.pak", blob, 8); f = fopen("./id1/pak0.pak", "rb"); char rb[8]; fseek(f, 4, SEEK_SET);
    if (fread(rb, 1, 8, f) != 4 || memcmp(rb, "data", 4) || ftell(f) != 8) { out("FAIL fread\n"); fails++; }
    volatile int k = 0; if (setjmp(jb) == 0) { k = 1; longjmp(jb, 7); } else if (k != 1) { out("FAIL setjmp\n"); fails++; }
    char mm[64]; for (int i = 0; i < 64; i++) mm[i] = (char)i; memmove(mm + 3, mm, 40); if (mm[3] != 0 || mm[42] != 39) { out("FAIL memmove\n"); fails++; }
    out(fails ? "SOME FAILED\n" : "ALL OK\n");
    sys3(60, fails, 0, 0);
}

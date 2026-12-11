// host_plat.c - run the Quake port headless on an x86-64 Linux host (WSL)
// with the project's own libc and the pgl software back-end. Frames are
// dumped as PPM. Time is simulated (1/30 s per frame) so runs are repeatable.
//
//   host_quake <pak0.pak> <outdir> <frames> <dump_every> [quake args...]
// GPL-2.0-or-later.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../src/quake/pi_platform.h"

void libc_heap_init(void *base, unsigned long size);
void quake_main(void);
extern uint32_t *soft_color;
int pgl_width(void);
int pgl_height(void);

static long sc(long n, long a, long b, long c)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}
static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    long r;
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return r;
}
static void wr(int fd, const char *s, long n) { sc(1, fd, (long)s, n); }
static void hook(const char *s) { wr(1, s, (long)strlen(s)); }
static void die(int code) { sc(60, code, 0, 0); for (;;) ; }

static double now;
static int frame, max_frames, dump_every;
static const char *outdir;
static char cmdline[1024];

double plat_time(void) { return now; }
void plat_print(const char *s) { hook(s); }
int plat_key_event(int *key, int *down) { (void)key; (void)down; return 0; }
int plat_mouse(int *dx, int *dy) { *dx = *dy = 0; return 0; }
void plat_quit(void) { hook("plat_quit\n"); die(0); }
void plat_error(const char *m) { hook("Sys_Error: "); hook(m); hook("\n"); die(1); }
int plat_render_size(int *w, int *h) { *w = 640; *h = 360; return 0; }
const char *plat_cmdline(void) { return cmdline; }

static void dump(void)
{
    char name[256];
    snprintf(name, sizeof name, "%s/frame_%04d.ppm", outdir, frame);
    int fd = (int)sc(2, (long)name, 0x241 /* O_WRONLY|O_CREAT|O_TRUNC */, 0644);
    if (fd < 0) return;
    int w = pgl_width(), h = pgl_height();
    char hdr[64];
    int n = snprintf(hdr, sizeof hdr, "P6\n%d %d\n255\n", w, h);
    wr(fd, hdr, n);
    unsigned char *row = malloc((size_t)w * 3);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t p = soft_color[y * w + x];
            row[x * 3] = p & 255; row[x * 3 + 1] = (p >> 8) & 255; row[x * 3 + 2] = (p >> 16) & 255;
        }
        wr(fd, (char *)row, w * 3);
    }
    free(row);
    sc(3, fd, 0, 0);
}

void plat_frame(void)
{
    if (frame > 0 && dump_every && frame % dump_every == 0) dump();
    if (frame >= max_frames) { char b[64]; snprintf(b, sizeof b, "done after %d frames\n", frame); hook(b); die(0); }
    frame++;
    now += 1.0 / 30;
}

void host_main(long *sp)
{
    int argc = (int)sp[0];
    char **argv = (char **)(sp + 1);
    libc_console_hook = hook;
    void *heap = (void *)sc6(9, 0, 1L << 30, 3, 0x22, -1, 0);   // mmap 1 GB anon
    libc_heap_init(heap, 1UL << 30);
    if (argc < 5) { hook("usage: host_quake pak outdir frames dump_every [args]\n"); die(2); }
    outdir = argv[2];
    max_frames = atoi(argv[3]);
    dump_every = atoi(argv[4]);
    for (int i = 5; i < argc; i++) { strcat(cmdline, argv[i]); strcat(cmdline, " "); }
    int fd = (int)sc(2, (long)argv[1], 0, 0);
    if (fd < 0) { hook("cannot open pak\n"); die(2); }
    long size = sc(8, fd, 0, 2);
    sc(8, fd, 0, 0);
    char *pak = malloc((size_t)size);
    long got = 0;
    while (got < size) { long r = sc(0, fd, (long)pak + got, size - got); if (r <= 0) break; got += r; }
    ramfs_add("id1/pak0.pak", pak, (size_t)size);
    quake_main();
}

__asm__(".global _start\n_start:\n mov %rsp, %rdi\n and $-16, %rsp\n call host_main\n hlt\n");

// render_test.c - host-side harness for the CPU-drawn screens: the boot logo
// and the recovery screen (src/kernel/logo.c, recovery.c), on a fake
// framebuffer, so they can be checked without a Pi.
// Build + run (from the repo root):
//   gcc -O2 -Isrc/kernel -Isrc/font -o build/render_test test/render_test.c
//       src/kernel/logo.c src/kernel/recovery.c src/kernel/draw.c
//       src/font/font.c src/font/font2.c -lm      (one line; then ./build/render_test)
// Writes build/logo_*.ppm and build/recovery_*.ppm.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/kernel/fb.h"
#include "../src/kernel/logo.h"
#include "../src/kernel/recovery.h"
#include "../src/kernel/kbd.h"
#include "../src/ui/pin_shell.h"

// Framebuffer globals normally owned by fb.c (mailbox-backed on the Pi).
unsigned int width  = 1920;
unsigned int height = 1080;
unsigned int pitch  = 1920 * 4;
unsigned char *fb;

static void dump_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return; }
    fprintf(f, "P6\n%d %d\n255\n", width, height);
    for (unsigned int i = 0; i < width * height; i++) {
        fputc(fb[i*4+2], f); fputc(fb[i*4+1], f); fputc(fb[i*4+0], f);
    }
    fclose(f);
    printf("  wrote %s\n", path);
}

// Test data for the remote-tools card (the kernel reads remote.c's state).
extern void (*recovery_remote_info)(struct pin_remote_info *);
static int remote_mode;
static void fake_remote(struct pin_remote_info *o) {
    memset(o, 0, sizeof *o);
    o->port = 7800;
    strcpy(o->ip, "192.168.0.10");
    if (remote_mode >= 1) o->enabled = 1;
    if (remote_mode >= 2) strcpy(o->pairing_code, "482915");
}

int main(void) {
    fb = (unsigned char*)calloc(width * height, 4);

    struct { long t; int progress; const char *name; } logo[] = {
        {   0,     0, "logo_0000" },
        {  300,   150, "logo_0300" },
        { 1500,   600, "logo_1500" },
        { 3500,  1000, "logo_3500" },
    };
    for (unsigned i = 0; i < sizeof(logo)/sizeof(logo[0]); i++) {
        logo_render(logo[i].t, logo[i].progress);
        char path[256];
        snprintf(path, sizeof(path), "build/%s.ppm", logo[i].name);
        dump_ppm(path);
    }

    recovery_remote_info = fake_remote;
    struct { const char *name; int remote; recovery_state_t st; unsigned keys; } rec[] = {
        { "recovery_none_offline", 0, { .reason = RECOVERY_NO_DASHBOARD, .dl = RECOVERY_DL_OFFLINE } },
        { "recovery_offline_wifi", 2, { .reason = RECOVERY_NO_DASHBOARD, .dl = RECOVERY_DL_OFFLINE, .offer_wifi = 1 } },
        { "recovery_none_download", 2, { .reason = RECOVERY_NO_DASHBOARD, .dl = RECOVERY_DL_DOWNLOADING, .permille = 420,
            .bytes = 3250000, .total = 7740000, .version = "1.5.0", .store = "pinstant" } },
        { "recovery_checksum_install", 1, { .reason = RECOVERY_CHECKSUM, .detail = "org.pinstant.dashboard 1.4.2 \xB7 sha256 mismatch in dashboard.elf",
            .dl = RECOVERY_DL_INSTALLING, .permille = 800, .version = "1.5.0", .store = "pinstant", .previous = "1.4.1" } },
        { "recovery_crashed_failed", 2, { .reason = RECOVERY_CRASHED, .detail = "org.pinstant.dashboard 1.5.0",
            .dl = RECOVERY_DL_FAILED, .error = "Couldn't reach store.example.invalid:8095 (timed out).", .store = "pinstant", .previous = "1.4.2" }, K_RIGHT },
        { "recovery_start_done", 0, { .reason = RECOVERY_START_FAILED, .dl = RECOVERY_DL_DONE, .version = "1.5.0" } },
        { "recovery_checking", 2, { .reason = RECOVERY_CRASHED, .dl = RECOVERY_DL_CHECKING, .store = "pinstant", .previous = "1.4.2" } },
    };
    for (unsigned i = 0; i < sizeof(rec)/sizeof(rec[0]); i++) {
        remote_mode = rec[i].remote;
        long t = 10000L * (i + 1);                       // the remote card refreshes each second
        recovery_frame(t, 0, &rec[i].st);
        if (rec[i].keys) recovery_frame(t + 100, rec[i].keys, &rec[i].st);
        recovery_frame(t + 200, 0, &rec[i].st);
        char path[256];
        snprintf(path, sizeof(path), "build/%s.ppm", rec[i].name);
        dump_ppm(path);
        for (int k = 0; k < 2; k++) {                   // focus back to the first button
            recovery_frame(t + 300 + 200 * k, K_LEFT, &rec[i].st);
            recovery_frame(t + 400 + 200 * k, 0, &rec[i].st);
        }
    }
    return 0;
}

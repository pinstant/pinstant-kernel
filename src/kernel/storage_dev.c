// storage_dev.c - kernel glue for the SD storage stack: init, per-frame poll,
// busy hook (keeps frames + watchdog going during long card jobs), status
// line, and developer key chords for testing before the dashboard UI has
// card dialogs. GPL-2.0-or-later.
//
// Dev chords (hold F5, then press):  I = install /pinstant/inbox packages,
// L = launch the first game, A = "use this card" (adopt),
// F then (within 5 s) Y = FORMAT the card (erases it), D = list the card's
// root directory in the debug log, P = copy the package embedded with
// STORAGE_TEST_PKG=<file.tar.zst> (test builds only) into the inbox.
#include <stdio.h>
#include <string.h>
#include "kernel.h"
#include "storage.h"
#include "games.h"
#include "kbd.h"
#include "dbg.h"
#include "fb.h"
#include "boot_motion.h"
#include "emmc2.h"
#include "storage_int.h"
#include "sysboot.h"

#ifdef STORAGE_TEST_PKG
// test builds: packages embedded in the image, copied to the inbox on F5+P
#define EMBED(sym, file) __asm__(".section .rodata\n.balign 16\n.global " #sym "_start\n" #sym "_start:\n" \
                                 ".incbin \"" file "\"\n.global " #sym "_end\n" #sym "_end:\n.previous\n")
EMBED(test_pkg, STORAGE_TEST_PKG);
extern const char test_pkg_start[], test_pkg_end[];
#ifdef STORAGE_TEST_PKG2
EMBED(test_pkg2, STORAGE_TEST_PKG2);
extern const char test_pkg2_start[], test_pkg2_end[];
#endif

static void copy_test_pkg(const char *file, const char *a, const char *b)
{
    const char *name = strrchr(file, '/');
    char path[128];
    snprintf(path, sizeof path, PIN_INBOX "/%s", name ? name + 1 : file);
    int r = st_write_atomic(path, a, (size_t)(b - a));
    dbg_log2(r == 0 ? "dev: copied to inbox: " : "dev: copy FAILED: ", path);
}
#endif

static void dev_list_root(void)
{
    DIR d;
    FILINFO fi;
    if (!storage_fs_mounted() || f_opendir(&d, "/") != FR_OK) { dbg_log("dev: card root not readable"); return; }
    int n = 0;
    char b[96];
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (n < 16) {
            snprintf(b, sizeof b, "dev: /%s%s %llu", fi.fname, (fi.fattrib & AM_DIR) ? "/" : "", (unsigned long long)fi.fsize);
            dbg_log(b);
        }
        n++;
    }
    f_closedir(&d);
    snprintf(b, sizeof b, "dev: card root: %d entries", n);
    dbg_log(b);
}

#ifndef STORAGE_DEV_KEYS
#define STORAGE_DEV_KEYS 1
#endif

// All startup painting goes through the one permanent ownership gate.
// A saved/restored storage hook must be harmless in recovery (which never
// receives a normal application's first-frame/health notification) as well
// as on a running dashboard. st_busy_tick already feeds the watchdog.
static void busy_hook(void)
{
    if (boot_motion_owns_display()) boot_motion_poll();
}

void storage_kernel_init(void)
{
    dbg_log("storage: init (agent A build " __DATE__ " " __TIME__ ")");
    storage_init();
    storage_set_busy_hook(busy_hook);
}

static uint32_t seen_gen;
static int held_prev[256];

static int pressed(unsigned u)       // edge: newly held this frame
{
    int h = kbd_key_held(u);
    int p = h && !held_prev[u];
    held_prev[u] = h;
    return p;
}

void storage_kernel_frame(void)
{
    storage_poll();
    if (storage_generation() != seen_gen) {
        seen_gen = storage_generation();
        storage_info_t si;
        storage_info(&si);
        static const char *nm[] = { "none", "busy", "unreadable", "foreign", "ready", "newer", "error" };
        static const char *fsn[] = { "-", "FAT12", "FAT16", "FAT32", "exFAT" };
        char b[80];
        snprintf(b, sizeof b, "sd: %s %s %lluMB free %lluMB games %d inbox %d %s", nm[si.state], fsn[si.fs],
                 (unsigned long long)(si.size_bytes >> 20), (unsigned long long)(si.free_bytes >> 20),
                 games_count(), games_inbox_count(), si.error);
        dbg_pin(4, b);
        dbg_log(b);
    }
    {   // controller view, once a second: PRESENT_STATE (bit16 inserted,
        // bit17 stable, bit18 CD level), base clock, last error
        static uint64_t t_dbg;
        uint64_t now = read_cntpct();
        if (now - t_dbg > read_cntfrq()) {
            t_dbg = now;
            char b[80];
            snprintf(b, sizeof b, "emmc2: ps %08x %s | %s", (unsigned)emmc2_present_state(), emmc2_desc(), emmc2_error());
            dbg_pin(3, b);
            static int nlog;
            if (storage_state() != CARD_READY && (nlog++ % 5) == 0) dbg_log(b);   // every 5 s until ready
        }
    }
#if STORAGE_DEV_KEYS
    static uint64_t fmt_armed;
    int f5 = kbd_key_held(0x3E);
    if (pressed(0x3E)) dbg_log("dev: F5 held (I/L/A/D/P/F+Y)");
    int kI = pressed(0x0C), kL = pressed(0x0F), kA = pressed(0x04), kF = pressed(0x09), kY = pressed(0x1C);
    int kD = pressed(0x07), kP = pressed(0x13);
    if (!f5) return;
    if (kD) dev_list_root();
#ifdef STORAGE_TEST_PKG
    if (kP) {
        if (storage_state() != CARD_READY) dbg_log("dev: card not ready for the test packages");
        else {
            copy_test_pkg(STORAGE_TEST_PKG, test_pkg_start, test_pkg_end);
#ifdef STORAGE_TEST_PKG2
            copy_test_pkg(STORAGE_TEST_PKG2, test_pkg2_start, test_pkg2_end);
#endif
            games_inbox_scan();
        }
    }
#else
    (void)kP;
#endif
    if (kI) dbg_log(games_install_inbox_async() == 0 ? "dev: installing inbox" : "dev: install not possible now");
    if (kA) dbg_log(storage_adopt_async() == 0 ? "dev: adopting card" : "dev: adopt not possible now");
    if (kL) {
        game_info_t gi;
        if (games_get(0, &gi) == 0) {
            dbg_log2("dev: launching ", gi.id);
            int r = games_launch(gi.id);
            char b[80];
            snprintf(b, sizeof b, "dev: launch -> %d %s", r, games_last_error());
            dbg_log(b);
        } else dbg_log("dev: no games");
    }
    if (kF) { fmt_armed = read_cntpct() + 5ULL * read_cntfrq(); dbg_log("dev: FORMAT armed: F5+Y within 5 s erases the card"); }
    if (kY && fmt_armed && read_cntpct() < fmt_armed) {
        fmt_armed = 0;
        dbg_log(storage_format_async() == 0 ? "dev: formatting card" : "dev: format not possible now");
    }
#endif
}

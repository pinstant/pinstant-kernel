// test_appmgr.c - host test for appmgr.c (Settings > Storage: rc7
// storage_device, app_usage, app_uninstall, app_move, app_clear_saves,
// job_status) on a FatFs disk image, with the real storage.c and games.c.
// The system key is absent here (STORAGE_HOST). GPL-2.0-or-later. Agent E.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include "../../src/kernel/storage.h"
#include "../../src/kernel/games.h"
#include "../../src/kernel/storage_int.h"
#include "../../src/kernel/emmc2.h"
#include "../../src/kernel/loader.h"
#include "../../src/kernel/appmgr.h"
#include "../../src/kernel/artcache.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- fake card (as in test_storage.c) ----
static int fd = -1, present;
static uint64_t nsec;
static void d_probe_start(void) {}
static int d_probe_step(void) { return present ? EMMC2_READY : EMMC2_NOCARD; }
static int d_alive(void) { return present; }
static void d_stop(void) {}
static int d_read(uint64_t lba, uint32_t n, void *b) { return pread(fd, b, n * 512ULL, (off_t)(lba * 512)) == (ssize_t)(n * 512ULL) ? 0 : -1; }
static int d_write(uint64_t lba, uint32_t n, const void *b) { return pwrite(fd, b, n * 512ULL, (off_t)(lba * 512)) == (ssize_t)(n * 512ULL) ? 0 : -1; }
static uint64_t d_sectors(void) { return present ? nsec : 0; }
static const char *d_error(void) { return ""; }
static const char *d_desc(void) { return "fake card"; }
static const storage_dev_t fake = { d_probe_start, d_probe_step, d_alive, d_stop, d_read, d_write, d_sectors, d_error, d_desc };

static void settle(void) { for (int t = 0; t < 500; t++) { storage_poll(); if (storage_state() != CARD_BUSY && t > 2) return; usleep(10000); } }
static void insert(const char *img)
{
    if (fd >= 0) close(fd);
    fd = open(img, O_RDWR);
    nsec = (uint64_t)lseek(fd, 0, SEEK_END) / 512;
    present = 1;
    for (int t = 0; t < 500 && (storage_state() == CARD_NONE || storage_state() == CARD_BUSY); t++) { storage_poll(); usleep(10000); }
}
static void eject(void) { present = 0; for (int t = 0; t < 500 && storage_state() != CARD_NONE; t++) { storage_poll(); usleep(10000); } }

// ---- kernel stubs ----
const struct loader_engine_req *engine_req;
void artcache_remove(const char *key) { (void)key; }  // no screenshot cache on the fake card
int loader_abi_supported(int major) { return major == 1; }
int loader_check_elf(const char *path, char *err, size_t es) { (void)path; (void)err; (void)es; return 0; }   // games_launch_check (PIN_LAUNCH_F_CHECK)
int loader_run(const char *id, const char *gd, const char *sd, const char *entry, int abi, char *err, size_t es)
{ (void)id; (void)gd; (void)sd; (void)entry; (void)abi; (void)err; (void)es; return 0; }
static char busy_id[65];
int appmgr_app_in_use(const char *id) { return !strcmp(id, busy_id); }

static void put(const char *path, size_t n)
{
    char dir[200];
    snprintf(dir, sizeof dir, "%s", path);
    *strrchr(dir, '/') = 0;
    CHECK(st_mkdir_p(dir) == FR_OK);
    FIL f;
    CHECK(f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    static char b[4096];
    memset(b, 'x', sizeof b);
    UINT bw;
    while (n) { UINT k = n > sizeof b ? sizeof b : (UINT)n; f_write(&f, b, k, &bw); n -= k; }
    f_close(&f);
}
static size_t put_text(const char *path, const char *s)
{
    char dir[200];
    snprintf(dir, sizeof dir, "%s", path);
    *strrchr(dir, '/') = 0;
    st_mkdir_p(dir);
    CHECK(st_write_atomic(path, s, strlen(s)) == FR_OK);
    return strlen(s);
}

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static double worst_frame;
static int frames, done_events, done_result;
static void frame(void)
{
    int r = 0;
    double t = now_ms();
    if (appmgr_frame(&r)) { done_events++; done_result = r; }
    t = now_ms() - t;
    if (t > worst_frame) worst_frame = t;
    frames++;
    storage_poll();
}
static int usage_wait(const char *id, struct pin_app_usage *u)
{
    for (int i = 0; i < 2000; i++) {
        memset(u, 0, sizeof *u);
        u->size = sizeof *u;
        int r = appmgr_usage(id, u);
        if (r != PIN_E_AGAIN) return r;
        frame();
    }
    return PIN_E_AGAIN;
}
static struct pin_job_status job(void) { struct pin_job_status s; memset(&s, 0, sizeof s); s.size = sizeof s; appmgr_job(&s); return s; }

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    char img[256], cmd[512];
    storage_set_dev(&fake);
    storage_init();
    snprintf(img, sizeof img, "%s/card.img", dir);
    snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 256M %s", img, img);
    CHECK(system(cmd) == 0);
    insert(img);
    CHECK(storage_format_async() == 0);
    settle();
    CHECK(storage_state() == CARD_READY);

    // a game with nested data + saves + a snapshot, an engine and a game it runs
    size_t app = 0;
    app += put_text("/pinstant/games/com.t.game/manifest.json", "{\"id\":\"com.t.game\",\"title\":\"Test Game\",\"version\":1,\"entry\":\"game.elf\"}");
    put("/pinstant/games/com.t.game/game.elf", 100000); app += 100000;
    put("/pinstant/games/com.t.game/data/sub/a.bin", 50000); app += 50000;
    char p[200];
    for (int i = 0; i < 300; i++) { snprintf(p, sizeof p, "/pinstant/games/com.t.game/many/f%03d.dat", i); put(p, 100); app += 100; }
    put("/pinstant/saves/com.t.game/slot1.sav", 10000);
    put("/pinstant/saves/com.t.game/cfg/opts.ini", 300);
    put("/pinstant/suspend/com.t.game/suspend.pss", 5000);
    put_text("/pinstant/games/com.t.eng/manifest.json", "{\"id\":\"com.t.eng\",\"title\":\"Test Engine\",\"type\":\"engine\",\"version\":1,"
             "\"entry\":\"engine.elf\",\"provides\":[{\"format\":\"tfmt\",\"name\":\"T\"}]}");
    put("/pinstant/games/com.t.eng/engine.elf", 2000);
    put_text("/pinstant/games/com.t.eg/manifest.json", "{\"id\":\"com.t.eg\",\"title\":\"Engine Game\",\"version\":1,"
             "\"requires\":{\"format\":\"tfmt\"},\"content\":[\"data.bin\"]}");
    put("/pinstant/games/com.t.eg/data.bin", 3000);
    games_rescan();
    CHECK(games_find("com.t.game") >= 0 && games_find("com.t.eng") >= 0 && games_find("com.t.eg") >= 0);

    // ---- devices ----
    struct pin_storage_device d;
    memset(&d, 0, sizeof d); d.size = sizeof d;
    CHECK(appmgr_device(0, &d) == 0 && d.size == sizeof d && d.kind == PIN_DEV_CARD && d.present && d.can_install && !d.read_only);
    CHECK(!strcmp(d.label, "Game card") && d.size_bytes > 0 && d.free_bytes > 0 && d.free_bytes <= d.size_bytes);
    memset(&d, 0, sizeof d); d.size = 16;                     // an older, shorter struct: only 16 bytes filled
    CHECK(appmgr_device(0, &d) == 0 && d.size == 16 && d.size_bytes == 0);
    memset(&d, 0, sizeof d); d.size = sizeof d;
    CHECK(appmgr_device(1, &d) == 0 && d.kind == PIN_DEV_SYSTEM && !d.present && !d.can_install);
    CHECK(appmgr_device(2, &d) == PIN_E_NOENT);

    // ---- usage: counted in the background ----
    struct pin_app_usage u;
    memset(&u, 0, sizeof u); u.size = sizeof u;
    CHECK(appmgr_usage("com.t.game", &u) == PIN_E_AGAIN);
    CHECK(appmgr_usage("no.such.app", &u) == PIN_E_NOENT);
    frames = 0;
    CHECK(usage_wait("com.t.game", &u) == 0);
    printf("  usage: app %llu save %llu suspend %llu after %d frames\n", (unsigned long long)u.app_bytes,
           (unsigned long long)u.save_bytes, (unsigned long long)u.suspend_bytes, frames);
    CHECK(u.app_bytes == app && u.save_bytes == 10300 && u.suspend_bytes == 5000 && u.device == PIN_DEV_CARD);
    CHECK(frames > 1);                                        // 300+ entries never in one frame
    CHECK(usage_wait("com.t.eng", &u) == 0 && u.app_bytes > 2000 && u.save_bytes == 0);

    // ---- refusals ----
    CHECK(appmgr_uninstall("com.t.eng", 0) == PIN_E_BUSY);   // Engine Game uses it
    struct pin_job_status s = job();
    CHECK(s.state == PIN_JOB_FAILED && s.result == PIN_E_BUSY && strstr(s.error, "Engine Game"));
    printf("  engine refused: %s\n", s.error);
    snprintf(busy_id, sizeof busy_id, "com.t.game");
    CHECK(appmgr_uninstall("com.t.game", 0) == PIN_E_BUSY);
    CHECK(appmgr_clear_saves("com.t.game") == PIN_E_BUSY);
    s = job();
    CHECK(strstr(s.error, "Test Game") != 0);
    busy_id[0] = 0;
    CHECK(appmgr_uninstall("no.such.app", 0) == PIN_E_NOENT);
    CHECK(appmgr_move("com.t.game", 1) == PIN_E_INVAL);
    CHECK(appmgr_move("no.such.app", 1) == PIN_E_NOENT);
    CHECK(appmgr_clear_saves("../x") == PIN_E_INVAL);

    // ---- clear saves: gone at once, trash emptied in the background ----
    CHECK(appmgr_clear_saves("com.t.game") == 0);
    CHECK(!st_exists("/pinstant/saves/com.t.game"));
    CHECK(st_exists("/pinstant/trash"));
    for (int i = 0; i < 200 && st_exists("/pinstant/trash"); i++) frame();
    CHECK(!st_exists("/pinstant/trash"));
    CHECK(usage_wait("com.t.game", &u) == 0 && u.save_bytes == 0 && u.app_bytes == app);
    CHECK(appmgr_clear_saves("com.t.game") == PIN_E_NOENT);

    // ---- uninstall keeping saves: a job with progress ----
    put("/pinstant/saves/com.t.game/slot1.sav", 10000);
    done_events = 0;
    CHECK(appmgr_uninstall("com.t.game", PIN_UNINSTALL_KEEP_SAVES) == 0);
    CHECK(games_find("com.t.game") < 0);                      // gone from the list at once
    CHECK(!st_exists("/pinstant/games/com.t.game"));
    CHECK(!st_exists("/pinstant/suspend/com.t.game"));        // a stale snapshot goes with it
    s = job();
    CHECK(s.state == PIN_JOB_RUNNING && !strcmp(s.text, "Uninstalling Test Game"));
    CHECK(appmgr_uninstall("com.t.eg", 0) == PIN_E_BUSY);    // one job at a time
    CHECK(job().state == PIN_JOB_RUNNING);                    // and the refusal didn't touch it
    int last = -1, mono = 1, steps = 0;
    while (job().state == PIN_JOB_RUNNING && steps < 5000) {
        frame(); steps++;
        int pr = job().progress;
        if (pr < last) mono = 0;
        last = pr;
    }
    s = job();
    printf("  uninstall: %d frames, state %u result %d progress %d\n", steps, s.state, s.result, s.progress);
    CHECK(s.state == PIN_JOB_DONE && s.result == 0 && s.progress == 1000 && mono && steps > 2);
    CHECK(done_events == 1 && done_result == 0);
    CHECK(st_exists("/pinstant/saves/com.t.game/slot1.sav"));  // kept
    CHECK(!st_exists("/pinstant/trash"));
    CHECK(appmgr_usage("com.t.game", &u) == PIN_E_NOENT);

    // ---- the engine once nothing uses it; saves removed this time ----
    put("/pinstant/saves/com.t.eg/s.sav", 100);
    CHECK(appmgr_uninstall("com.t.eg", 0) == 0);
    while (job().state == PIN_JOB_RUNNING) frame();
    CHECK(job().state == PIN_JOB_DONE && !st_exists("/pinstant/saves/com.t.eg"));
    CHECK(appmgr_uninstall("com.t.eng", 0) == 0);
    while (job().state == PIN_JOB_RUNNING) frame();
    CHECK(job().state == PIN_JOB_DONE && games_find("com.t.eng") < 0);

    // ---- a store bridge ("type": "bridge"): listed, measured and removed like any package ----
    put_text("/pinstant/games/org.t.bridge/manifest.json", "{\"id\":\"org.t.bridge\",\"type\":\"bridge\",\"title\":\"Test Bridge\",\"version\":1,"
             "\"bridge\":{\"api\":1,\"delivers\":[\"data\"],\"formats\":[\"tfmt\"],\"id_prefix\":\"bridged.t\",\"folders\":[\"games\"]}}");
    put("/pinstant/games/org.t.bridge/bridge.lua", 700);
    put("/pinstant/cache/bridge/org.t.bridge/x.bin", 100);
    games_rescan();
    CHECK(games_find("org.t.bridge") >= 0);
    CHECK(usage_wait("org.t.bridge", &u) == 0 && u.app_bytes >= 700);
    CHECK(appmgr_uninstall("org.t.bridge", 0) == 0);
    while (job().state == PIN_JOB_RUNNING) frame();
    CHECK(job().state == PIN_JOB_DONE && job().result == 0 && games_find("org.t.bridge") < 0 && !st_exists("/pinstant/games/org.t.bridge"));

    // ---- leftovers of an interrupted uninstall: cleaned after the next mount ----
    put("/pinstant/trash/old.app.7/deep/er/file.bin", 4000);
    eject();
    insert(img);
    for (int i = 0; i < 200 && st_exists("/pinstant/trash"); i++) frame();
    CHECK(!st_exists("/pinstant/trash"));
    CHECK(st_exists("/pinstant/saves/com.t.game/slot1.sav"));

    // ---- card removed during a job ----
    put_text("/pinstant/games/com.t.big/manifest.json", "{\"id\":\"com.t.big\",\"version\":1}");
    for (int i = 0; i < 400; i++) { snprintf(p, sizeof p, "/pinstant/games/com.t.big/f%03d", i); put(p, 10); }
    games_rescan();
    CHECK(appmgr_uninstall("com.t.big", 0) == 0);
    frame();
    eject();
    frame();
    s = job();
    CHECK(s.state == PIN_JOB_FAILED && s.result == PIN_E_IO);
    printf("  card removed: %s\n", s.error);
    insert(img);
    CHECK(games_find("com.t.big") < 0);                       // already in the trash
    for (int i = 0; i < 500 && st_exists("/pinstant/trash"); i++) frame();
    CHECK(!st_exists("/pinstant/trash"));                     // finished quietly later

    printf("  worst appmgr_frame: %.2f ms\n", worst_frame);
    CHECK(worst_frame < 30);
    printf(fails ? "appmgr_host: %d FAILED\n" : "appmgr_host: all passed\n", fails);
    return fails != 0;
}

// test_storage.c - host test for storage.c + games.c + FatFs + json/sha256/
// tar/zstd on disk-image files (WSL: bash run.sh). GPL-2.0-or-later.
//
// Scenarios: no card; blank card -> UNREADABLE -> format (FAT32) -> READY;
// mkfs.vfat card with files -> FOREIGN -> adopt keeps files -> READY;
// inbox install (good / tampered / unsafe / plain tar / downgrade);
// interrupted install recovery; newer volume format; removal; large card
// -> exFAT; registry + art + last_played; system cards (MBR, p1 PINSTANTSYS
// = "1:", p2 = "0:" games; formatting p2 leaves p1 alone).

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include "../../src/kernel/storage.h"
#include "../../src/kernel/games.h"
#include "../../src/kernel/storage_int.h"
#include "../../src/kernel/emmc2.h"
#include "../../src/kernel/loader.h"
#include "../../src/lib/json.h"
#include "../../src/lib/sha256.h"
#include "../../src/kernel/sdpart.h"
#include "../../src/kernel/sdtest.h"
#include "../../src/fatfs/ff.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- fake card ----
static int fd = -1, present, alive_fail;
static uint64_t nsec;
static void d_probe_start(void) {}
static int d_probe_step(void) { return present ? EMMC2_READY : EMMC2_NOCARD; }
static int d_alive(void) { return present && !alive_fail; }
static void d_stop(void) {}
static int d_read(uint64_t lba, uint32_t n, void *b) { return pread(fd, b, n * 512ULL, (off_t)(lba * 512)) == (ssize_t)(n * 512ULL) ? 0 : -1; }
static int d_write(uint64_t lba, uint32_t n, const void *b) { return pwrite(fd, b, n * 512ULL, (off_t)(lba * 512)) == (ssize_t)(n * 512ULL) ? 0 : -1; }
static uint64_t d_sectors(void) { return present ? nsec : 0; }
static const char *d_error(void) { return ""; }
static const char *d_desc(void) { return "fake card"; }
static const storage_dev_t fake = { d_probe_start, d_probe_step, d_alive, d_stop, d_read, d_write, d_sectors, d_error, d_desc };

static void poll_until(int (*done)(void), int ms)
{
    for (int t = 0; t < ms; t += 10) {
        storage_poll();
        if (done()) return;
        usleep(10000);
    }
}
static int not_busy_present(void) { return storage_state() != CARD_NONE && storage_state() != CARD_BUSY; }
static int is_none(void) { return storage_state() == CARD_NONE; }
static int not_busy(void) { return storage_state() != CARD_BUSY; }

static void insert(const char *img)
{
    if (fd >= 0) close(fd);
    fd = open(img, O_RDWR);
    nsec = (uint64_t)lseek(fd, 0, SEEK_END) / 512;
    present = 1;
    poll_until(not_busy_present, 3000);
}
static void eject(void) { present = 0; poll_until(is_none, 3000); }
static void settle(void) { storage_poll(); poll_until(not_busy, 5000); }

// MBR helpers for the system-card cases (agent E)
static void mbr_entry(uint8_t *s, int i, int type, uint32_t start, uint32_t count)
{
    uint8_t *e = s + 446 + 16 * i;
    memset(e, 0, 16);
    e[4] = (uint8_t)type;
    for (int k = 0; k < 4; k++) { e[8 + k] = (uint8_t)(start >> (8 * k)); e[12 + k] = (uint8_t)(count >> (8 * k)); }
}
static void write_mbr(const char *img, uint64_t s1, uint64_t n1, int t1, uint64_t s2, uint64_t n2, int t2)
{
    uint8_t s[512];
    memset(s, 0, sizeof s);
    mbr_entry(s, 0, t1, (uint32_t)s1, (uint32_t)n1);
    s[446] = 0x80;
    mbr_entry(s, 1, t2, (uint32_t)s2, (uint32_t)n2);
    s[510] = 0x55; s[511] = 0xAA;
    int f = open(img, O_RDWR);
    if (f < 0 || pwrite(f, s, 512, 0) != 512) { printf("write_mbr failed\n"); fails++; }
    if (f >= 0) close(f);
}

// loader stub
const struct loader_engine_req *engine_req;
int loader_abi_supported(int major) { return major == 1; }
int loader_check_elf(const char *path, char *err, size_t es) { (void)path; (void)err; (void)es; return 0; }
static int launched;
static char run_id_seen[72], run_gd_seen[128], run_game_seen[72];
int loader_run(const char *id, const char *gd, const char *sd, const char *entry, int abi, char *err, size_t es)
{
    (void)sd; (void)entry; (void)abi; (void)err; (void)es;
    snprintf(run_id_seen, sizeof run_id_seen, "%s", id);
    snprintf(run_gd_seen, sizeof run_gd_seen, "%s", gd);
    snprintf(run_game_seen, sizeof run_game_seen, "%s", engine_req ? engine_req->game_id : "");
    printf("  (loader stub: %s)\n", id);
    launched++;
    return 7;
}

static int hooks;
static void busy_hook(void) { hooks++; storage_poll(); /* must be ignored */ }

static void put_host_file(const char *host, const char *cardpath)
{
    FILE *h = fopen(host, "rb");
    if (!h) { printf("missing %s\n", host); fails++; return; }
    FIL f;
    CHECK(f_open(&f, cardpath, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    char b[65536];
    size_t n;
    UINT bw;
    while ((n = fread(b, 1, sizeof b, h)) > 0) f_write(&f, b, (UINT)n, &bw);
    f_close(&f);
    fclose(h);
}

// any installed package (apps and engines too), by its registry index
static int find_all(const char *id, game_info_t *gi)
{
    int i = games_find(id);
    return i >= 0 && games_internal(i, gi, 0, 0, 0) == 0 ? i : -1;
}

static int find_game(const char *id, game_info_t *gi)
{
    for (int i = 0; i < games_count(); i++) { games_get(i, gi); if (!strcmp(gi->id, id)) return i; }
    return -1;
}

static void sh(const char *cmd) { if (system(cmd)) { printf("cmd failed: %s\n", cmd); fails++; } }

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    char cmd[2048], img[256], pk[256];
    storage_set_dev(&fake);
    storage_init();
    storage_set_busy_hook(busy_hook);

    // ---- json / sha256 unit checks ----
    {
        const char *js = "{\"a\":1,\"b\":\"x\\u00e9\\n\",\"c\":[1,{\"d\":true}],\"e\":-42}";
        json_tok_t t[32];
        int n = json_parse(js, strlen(js), t, 32);
        CHECK(n > 0);
        int64_t v;
        char s[16];
        CHECK(json_get_int(js, t, n, 0, "e", &v) == 0 && v == -42);
        CHECK(json_get_str(js, t, n, 0, "b", s, sizeof s) == 0 && !strcmp(s, "x\xc3\xa9\n"));
        int c = json_obj_get(js, t, n, 0, "c");
        CHECK(c > 0 && t[c].size == 2);
        int o = json_arr_get(t, n, c, 1);
        CHECK(o > 0 && json_obj_get(js, t, n, o, "d") > 0);
        CHECK(json_parse("{\"a\":}", 6, t, 32) < 0);
        CHECK(json_parse("[1,2", 4, t, 32) < 0);
        uint8_t d[32];
        char hx[65];
        sha256("abc", 3, d);
        sha256_hex(d, hx);
        CHECK(!strcmp(hx, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        sha256_ctx cx;
        sha256_init(&cx);
        char ab[1000]; memset(ab, 'a', sizeof ab);
        for (int i = 0; i < 1000; i++) sha256_update(&cx, ab, 1000);
        sha256_final(&cx, d);
        sha256_hex(d, hx);
        CHECK(!strcmp(hx, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));   // 1M 'a'
    }

    // ---- no card ----
    settle();
    CHECK(storage_state() == CARD_NONE);

    // ---- blank card -> UNREADABLE -> format -> READY ----
    snprintf(img, sizeof img, "%s/blank.img", dir);
    snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 256M %s", img, img); sh(cmd);
    insert(img);
    settle();
    CHECK(storage_state() == CARD_UNREADABLE);
    CHECK(storage_adopt_async() < 0);
    CHECK(storage_format_async() == 0);
    CHECK(storage_state() == CARD_BUSY);
    hooks = 0;
    settle();
    CHECK(storage_state() == CARD_READY);
    storage_info_t si;
    storage_info(&si);
    printf("  formatted: fs=%d size=%llu free=%llu label=%s vol=%s hooks=%d\n", si.fs,
           (unsigned long long)si.size_bytes, (unsigned long long)si.free_bytes, si.label, si.volume_id, hooks);
    CHECK(si.fs == CARD_FS_FAT32);
    CHECK(!strcmp(si.label, "PINSTANT"));
    CHECK(strlen(si.volume_id) == 36);
    CHECK(si.format == 1);
    CHECK(st_exists("/pinstant/games") && st_exists("/pinstant/inbox"));
    CHECK(games_count() == 0);
    // fsck from the host side (the card must stay PC-readable)
    eject(); settle();
    CHECK(storage_state() == CARD_NONE);
    snprintf(cmd, sizeof cmd, "fsck.vfat -n -o 2048 %s >/dev/null 2>&1 || "
             "(echo '  fsck.vfat on the partition:'; true)", img);
    sh(cmd);
    insert(img); settle();
    CHECK(storage_state() == CARD_READY);

    // ---- inbox installs ----
    const char *pkgs[][2] = {
        { "good.tar.zst", "com.test.one 1" },
        { "plain.tar", "com.test.two 3 --plain" },
        { "tamper.tar.zst", "com.test.bad 1 --tamper" },
        { "unsafe.tar.zst", "com.test.evil 1 --unsafe" },
    };
    for (int i = 0; i < 4; i++) {
        snprintf(pk, sizeof pk, "%s/%s", dir, pkgs[i][0]);
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s %s", dir, pk, pkgs[i][1]); sh(cmd);
        char cp[128];
        snprintf(cp, sizeof cp, "/pinstant/inbox/%s", pkgs[i][0]);
        put_host_file(pk, cp);
    }
    CHECK(games_inbox_scan() == 4);
    CHECK(games_install_inbox_async() == 0);
    settle();
    CHECK(storage_state() == CARD_READY);
    printf("  after install: %d games, last error '%s'\n", games_count(), games_last_error());
    CHECK(games_count() == 2);
    game_info_t gi;
    int gi1 = find_game("com.test.one", &gi);
    CHECK(gi1 >= 0);
    if (gi1 >= 0) {
        CHECK(gi.version == 1 && !strcmp(gi.category, "Puzzle") && gi.age_value == 3);
        CHECK(!strcmp(gi.creator_name, "Tester \xc3\xa9"));
        CHECK(!strcmp(gi.description, "A \"test\" game\nline 2"));
        CHECK(gi.n_links == 1 && !strcmp(gi.links[0].url, "https://example.org/src"));
        CHECK(gi.playable == 1);
        game_image_t ic = games_get_icon(gi1);
        CHECK(ic.pixels && ic.w == 4 && ic.h == 3 && ic.pixels[0] == 0x80112233u);
        game_image_t bn = games_get_banner(gi1);
        CHECK(!bn.pixels);
        games_get(gi1, &gi);
        CHECK(gi.icon.pixels == ic.pixels);
    }
    CHECK(find_game("com.test.two", &gi) >= 0 && gi.version == 3);
    CHECK(st_exists("/pinstant/inbox/tamper.tar.zst.failed"));
    {   // (agent E) the reason is kept beside a failed package
        FIL rf; char why[100] = ""; UINT br = 0;
        CHECK(f_open(&rf, "/pinstant/inbox/tamper.tar.zst.failed.txt", FA_READ) == FR_OK);
        f_read(&rf, why, sizeof why - 1, &br); f_close(&rf); why[br] = 0;
        printf("  tamper.tar.zst.failed.txt: %s", why);
        CHECK(strstr(why, "checksum mismatch") != 0);
    }
    CHECK(st_exists("/pinstant/inbox/unsafe.tar.zst.failed"));
    CHECK(!st_exists("/pinstant/inbox/good.tar.zst"));
    CHECK(!st_exists("/pinstant/games/com.test.bad") && !st_exists("/pinstant/escape.txt") && !st_exists("/pinstant/cache/escape.txt"));
    CHECK(st_exists("/pinstant/saves/com.test.one"));

    // ---- update + downgrade refused ----
    snprintf(pk, sizeof pk, "%s/up.tar.zst", dir);
    snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s com.test.one 2", dir, pk); sh(cmd);
    put_host_file(pk, "/pinstant/inbox/up.tar.zst");
    snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s com.test.two 2", dir, pk); sh(cmd);
    put_host_file(pk, "/pinstant/inbox/down.tar.zst");
    CHECK(games_install_inbox_async() == 0);
    settle();
    CHECK(find_game("com.test.one", &gi) >= 0 && gi.version == 2);
    CHECK(find_game("com.test.two", &gi) >= 0 && gi.version == 3);
    CHECK(st_exists("/pinstant/inbox/down.tar.zst.failed"));
    CHECK(!st_exists("/pinstant/games/com.test.one.old") && !st_exists("/pinstant/games/com.test.one.new"));

    // ---- sliced install (agent E): a unit of work per poll at a tiny budget;
    // the card stays usable meanwhile, launches wait, progress only grows ----
    {
        snprintf(pk, sizeof pk, "%s/slice.tar.zst", dir);
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s com.test.slice 1", dir, pk); sh(cmd);
        put_host_file(pk, "/pinstant/inbox/slice.tar.zst");
        storage_set_slice_us(1);
        hooks = 0;
        CHECK(games_install_inbox_async() == 0);
        int polls = 0, usable = 1, grows = 1, last = -1, refused = 0;
        while (storage_state() == CARD_BUSY && polls < 100000) {
            storage_poll();
            polls++;
            if (storage_state() != CARD_BUSY) break;
            if (!storage_mounted() || !storage_writable() || !storage_fs_mounted() || !storage_installing()) usable = 0;
            int p = storage_progress();
            if (p < last) grows = 0;
            last = p;
            if (polls == 3) refused = games_launch("com.test.one") == -1 && strstr(games_last_error(), "install");
        }
        printf("  sliced install: %d polls, last progress %d, busy hooks %d\n", polls, last, hooks);
        CHECK(polls > 10 && usable && grows && refused && hooks == 0);
        CHECK(storage_state() == CARD_READY && !storage_installing());
        CHECK(find_game("com.test.slice", &gi) >= 0 && !st_exists("/pinstant/inbox/slice.tar.zst"));
        CHECK(!st_exists("/pinstant/cache/inst"));
        storage_set_slice_us(0);
        games_rescan();
        uint32_t gen_before = games_generation();
        uint64_t revision = games_apps_revision();
        CHECK(revision != 0);
        games_path_changed("1:/pinstant/games/other");
        games_path_changed("/pinstant/games/com.test.slice.new/.verified");
        games_path_changed("0:/pinstant/games/com.test.slice.old/manifest.json");
        games_path_changed("0:/pinstant/gamesaves/config");
        games_path_changed("/pinstant/saves/com.test.one/file");
        CHECK(games_refresh() == games_all_count() && games_generation() == gen_before);
        CHECK(games_apps_revision() == revision);
        games_path_changed("0:/PINSTANT/Games/com.test.slice/manifest.json");
        CHECK(games_apps_revision() != revision);
        CHECK(games_refresh() >= 0 && games_generation() != gen_before);
        gen_before = games_generation();
        CHECK(games_refresh() >= 0 && games_generation() == gen_before);
        st_rm_rf("/pinstant/games/com.test.slice");      // (the later checks count two games)
        st_rm_rf("/pinstant/saves/com.test.slice");
        games_path_changed("/pinstant/games/com.test.slice");
        CHECK(games_refresh() >= 0 && find_game("com.test.slice", &gi) < 0);
    }

    // ---- launch + last_played ----
    st_set_wall_time(1765000000);
    uint64_t launched_revision = games_apps_revision();
    CHECK(games_launch("com.test.one") == 7 && launched == 1);
    CHECK(games_apps_revision() == launched_revision);
    CHECK(games_launch("com.nope") == -1);
    {
        size_t n;
        char *s = st_read_file("/pinstant/state.json", 4096, &n);
        CHECK(s && strstr(s, "\"com.test.one\":1765000000"));
        printf("  state.json: %s", s ? s : "(none)\n");
        free(s);
        // keep foreign keys
        const char *mine = "{\"server_time\":123,\"settings\":{\"x\":[1,2]},\"last_played\":{\"com.test.two\":5}}";
        st_write_atomic("/pinstant/state.json", mine, strlen(mine));
        CHECK(games_launch("com.test.one") == 7);
        s = st_read_file("/pinstant/state.json", 4096, &n);
        CHECK(s && strstr(s, "\"server_time\":123") && strstr(s, "\"settings\":{\"x\":[1,2]}") &&
              strstr(s, "\"com.test.two\":5") && strstr(s, "\"com.test.one\":1765000000"));
        printf("  state.json: %s", s ? s : "(none)\n");
        free(s);
    }

    // ---- interrupted install recovery ----
    // a verified .new without its base -> completed; an unverified .new -> removed;
    // a lone .old -> rolled back
    st_mkdir_p("/pinstant/games/com.test.rec.new");
    f_rename("/pinstant/games/com.test.two", "/pinstant/games/com.test.two.old");
    f_rename("/pinstant/games/com.test.one", "/pinstant/games/com.test.one.new");
    st_write_atomic("/pinstant/games/com.test.one.new/.verified", "1\n", 2);
    // an interrupted atomic write of volume.json (only .tmp left)
    f_rename("/pinstant/volume.json", "/pinstant/volume.json.tmp");
    eject(); settle(); insert(img); settle();
    CHECK(storage_state() == CARD_READY);
    CHECK(games_count() == 2);
    CHECK(!st_exists("/pinstant/games/com.test.rec.new"));
    CHECK(st_exists("/pinstant/games/com.test.two/manifest.json"));
    CHECK(st_exists("/pinstant/games/com.test.one/manifest.json") && !st_exists("/pinstant/games/com.test.one/.verified"));
    CHECK(st_exists("/pinstant/volume.json"));

    // ---- removal while ready ----
    alive_fail = 1; poll_until(is_none, 3000); alive_fail = 0;
    CHECK(storage_state() == CARD_NONE && games_count() == 0);
    present = 0;

    // ---- newer format -> read-only ----
    insert(img); settle();
    const char *newer = "{\"format\":9,\"volume_id\":\"x\"}";
    st_write_atomic("/pinstant/volume.json", newer, strlen(newer));
    eject(); settle(); insert(img); settle();
    CHECK(storage_state() == CARD_NEWER);
    storage_info(&si);
    CHECK(si.read_only == 1 && si.format == 9);
    CHECK(games_install_inbox_async() < 0 && storage_adopt_async() < 0);
    CHECK(games_count() == 2);
    {
        FIL f;
        CHECK(f_open(&f, "/pinstant/x.txt", FA_CREATE_ALWAYS | FA_WRITE) != FR_OK);
    }

    // ---- foreign FAT card (PC formatted, with files) -> adopt ----
    eject(); settle();
    snprintf(img, sizeof img, "%s/foreign.img", dir);
    snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 64M %s && mkfs.vfat -F 32 -n MYCARD %s >/dev/null && "
             "mcopy -i %s %s/mkpkg.py ::/photo.jpg 2>/dev/null || "
             "(printf 'hello' > %s/hello.txt && true)", img, img, img, img, dir, dir);
    sh(cmd);
    insert(img); settle();
    CHECK(storage_state() == CARD_FOREIGN);
    // drop a file through FatFs so we can check it survives adopt
    {
        FIL f; UINT bw;
        CHECK(f_open(&f, "/Holiday Photo.jpg", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
        f_write(&f, "JPEGDATA", 8, &bw);
        f_close(&f);
    }
    CHECK(storage_adopt_async() == 0);
    settle();
    CHECK(storage_state() == CARD_READY);
    storage_info(&si);
    CHECK(!strcmp(si.label, "MYCARD"));
    CHECK(st_exists("/Holiday Photo.jpg") && st_exists("/pinstant/volume.json"));
    eject(); settle();
    snprintf(cmd, sizeof cmd, "fsck.vfat -n %s", img); sh(cmd);

    // ---- engines (6d): an engine-run game is hidden until its engine is installed ----
    {
        snprintf(img, sizeof img, "%s/eng.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 64M %s", img, img); sh(cmd);
        insert(img);
        CHECK(storage_format_async() == 0);
        settle();
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s/eg.tar.zst com.test.rom 1 --engine-game", dir, dir); sh(cmd);
        snprintf(pk, sizeof pk, "%s/eg.tar.zst", dir);
        put_host_file(pk, "/pinstant/inbox/eg.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        settle();
        char fmt[40] = "";
        CHECK(games_count() == 0 && games_needs_engine_count() == 1);
        CHECK(games_needs_engine_get(0, &gi, fmt, sizeof fmt) == 0 && !strcmp(fmt, "testfmt"));
        CHECK(games_launch("com.test.rom") < 0);
        printf("  engine game without engine: %s\n", games_last_error());
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s/en.tar.zst com.test.engine 1 --engine", dir, dir); sh(cmd);
        snprintf(pk, sizeof pk, "%s/en.tar.zst", dir);
        put_host_file(pk, "/pinstant/inbox/en.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        settle();
        CHECK(games_count() == 1 && games_needs_engine_count() == 0 && games_all_count() == 2);
        CHECK(games_get(0, &gi) == 0 && !strcmp(gi.id, "com.test.rom") && gi.playable);
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s/en.tar.zst com.test.other 1 --engine", dir, dir); sh(cmd);
        put_host_file(pk, "/pinstant/inbox/en.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        settle();
        st_mkdir_p("/pinstant/system");
        const char *prefs = "/pinstant/system/engines.json";
        const char *choice = "{\"defaults\":{\"testfmt\":\"com.test.engine\"},\"games\":{\"com.test.rom\":\"com.test.other\"}}";
        CHECK(st_write_atomic(prefs, choice, strlen(choice)) == 0);
        uint32_t before_choice = games_generation();
        games_path_changed("0:/pinstant/system/engines.json");
        CHECK(games_refresh() == 3 && games_generation() != before_choice);
        before_choice = games_generation();
        CHECK(games_refresh() == 3 && games_generation() == before_choice);
        CHECK(games_launch("com.test.rom") == 7 && !strcmp(run_id_seen, "com.test.other"));
        CHECK(games_engine_users("com.test.other", 0, 0) == 1);
        CHECK(games_engine_users("com.test.engine", 0, 0) == 0);
        choice = "{\"defaults\":{\"testfmt\":\"com.test.other\"},\"games\":{\"com.test.rom\":\"com.test.gone\"}}";
        CHECK(st_write_atomic(prefs, choice, strlen(choice)) == 0);
        CHECK(games_launch("com.test.rom") == 7 && !strcmp(run_id_seen, "com.test.other"));
        CHECK(st_write_atomic(prefs, "{}", 2) == 0);
        CHECK(games_launch("com.test.rom") == 7 && !strcmp(run_id_seen, "com.test.engine"));
        eject();
    }

    // ---- a data-only screensaver ("type": "app" + "requires"): usable once its engine is installed,
    // run by the engine in its own folders, and it keeps the engine installed (docs/screensavers.md) ----
    {
        snprintf(img, sizeof img, "%s/sav.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 64M %s", img, img); sh(cmd);
        insert(img);
        CHECK(storage_format_async() == 0);
        settle();
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s/sv.tar.zst com.test.shader 1 --engine-saver", dir, dir); sh(cmd);
        snprintf(pk, sizeof pk, "%s/sv.tar.zst", dir);
        put_host_file(pk, "/pinstant/inbox/sv.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        settle();
        int si = find_all("com.test.shader", &gi), type = -1;
        const char *run_id = "", *entry = "";
        CHECK(si >= 0 && !gi.playable && !strcmp(gi.category, "Screen savers"));
        CHECK(games_count() == 0 && games_needs_engine_count() == 0);       // an app: not in the game lists
        CHECK(games_saver_engine(si, &run_id, &entry) == -1 && !engine_req);
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s/en2.tar.zst com.test.engine 1 --engine", dir, dir); sh(cmd);
        snprintf(pk, sizeof pk, "%s/en2.tar.zst", dir);
        put_host_file(pk, "/pinstant/inbox/en2.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        settle();
        si = find_all("com.test.shader", &gi);
        CHECK(si >= 0 && gi.playable);
        CHECK(games_internal(si, 0, 0, &type, 0) == 0 && type == 3);
        CHECK(games_saver_engine(si, &run_id, &entry) == 1 && !strcmp(run_id, "com.test.engine") && !strcmp(entry, "game.elf"));
        CHECK(engine_req && !strcmp(engine_req->game_id, "com.test.shader") && !strcmp(engine_req->format, "testfmt") &&
              engine_req->n_content == 1 && !strcmp(engine_req->content[0], "shader/shader.pshd") &&
              !strcmp(engine_req->engine_dir, "/pinstant/games/com.test.engine"));
        engine_req = 0;
        int ei = find_all("com.test.engine", &gi);
        CHECK(ei >= 0 && games_saver_engine(ei, &run_id, &entry) == 0 && !engine_req);     // a plain program
        char title[64];
        CHECK(games_engine_users("com.test.engine", title, sizeof title) == 1);            // not uninstalled under it
        // opened like an app, it also runs with its engine
        CHECK(games_launch("com.test.shader") == 7 && !strcmp(run_id_seen, "com.test.engine") &&
              !strcmp(run_gd_seen, "/pinstant/games/com.test.shader") && !strcmp(run_game_seen, "com.test.shader"));
        eject();
    }

    // ---- store bridges ("type": "bridge", SDK docs/store-bridge.md): data-only packages that are
    // installed, listed and removed like any other and never started; and what a bridge delivers
    // ("bridged.<bridge>...") stays engine-run data ----
    {
        snprintf(img, sizeof img, "%s/bridge.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 64M %s", img, img); sh(cmd);
        insert(img);
        CHECK(storage_format_async() == 0);
        settle();
        const char *bp[][2] = {
            { "br.tar.zst", "org.test.bridge.one 1 --bridge" },
            { "br-elf.tar.zst", "org.test.bridge.elf 1 --bridge-elf" },
            { "br-entry.tar.zst", "org.test.bridge.entry 1 --bridge-entry" },
            { "br-perms.tar.zst", "org.test.bridge.perms 1 --bridge-perms" },
            { "br-noscript.tar.zst", "org.test.bridge.noscript 1 --bridge-noscript" },
            { "item.tar.zst", "bridged.test.rom-1 1 --engine-game" },
            { "item-native.tar.zst", "bridged.test.native 1" },
            { "item-perms.tar.zst", "bridged.test.perms 1 --engine-game --perms" },
        };
        for (int i = 0; i < 8; i++) {
            snprintf(pk, sizeof pk, "%s/%s", dir, bp[i][0]);
            snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s %s", dir, pk, bp[i][1]); sh(cmd);
            char cp[128];
            snprintf(cp, sizeof cp, "/pinstant/inbox/%s", bp[i][0]);
            put_host_file(pk, cp);
        }
        CHECK(games_install_inbox_async() == 0);                // the sideload inbox
        settle();
        int type = -1;
        uint64_t perms = 1;
        const char *entry = "";
        int bi = find_all("org.test.bridge.one", &gi);
        CHECK(bi >= 0 && !gi.playable && gi.version == 1 && !strcmp(gi.title, "Bridge org.test.bridge.one"));
        CHECK(bi >= 0 && games_internal(bi, 0, &entry, &type, &perms) == 0 && type == 4 && perms == 0 && !strcmp(entry, "bridge.lua"));
        CHECK(st_exists("/pinstant/games/org.test.bridge.one/bridge.lua") && !st_exists("/pinstant/inbox/br.tar.zst"));
        CHECK(games_count() == 0 && games_needs_engine_count() == 1);          // not a game; the bridged item waits for an engine
        CHECK(games_launch("org.test.bridge.one") < 0 && strstr(games_last_error(), "store bridge"));
        CHECK(games_launch_check("org.test.bridge.one") < 0 && strstr(games_last_error(), "store bridge"));
        CHECK(find_all("org.test.bridge.elf", &gi) < 0 && st_exists("/pinstant/inbox/br-elf.tar.zst.failed"));
        CHECK(find_all("org.test.bridge.entry", &gi) < 0 && st_exists("/pinstant/inbox/br-entry.tar.zst.failed"));
        CHECK(find_all("org.test.bridge.perms", &gi) < 0 && st_exists("/pinstant/inbox/br-perms.tar.zst.failed"));
        CHECK(find_all("org.test.bridge.noscript", &gi) < 0 && st_exists("/pinstant/inbox/br-noscript.tar.zst.failed"));
        CHECK(find_all("bridged.test.rom-1", &gi) >= 0);
        CHECK(find_all("bridged.test.native", &gi) < 0 && st_exists("/pinstant/inbox/item-native.tar.zst.failed"));
        CHECK(find_all("bridged.test.perms", &gi) < 0 && st_exists("/pinstant/inbox/item-perms.tar.zst.failed"));
        {
            FIL rf; char why[100] = ""; UINT br = 0;
            CHECK(f_open(&rf, "/pinstant/inbox/br-elf.tar.zst.failed.txt", FA_READ) == FR_OK);
            f_read(&rf, why, sizeof why - 1, &br); f_close(&rf); why[br] = 0;
            printf("  br-elf.tar.zst.failed.txt: %s", why);
            CHECK(strstr(why, "not allowed in a bridge") != 0);
        }
        // an update through the inbox, and no downgrade
        snprintf(pk, sizeof pk, "%s/br2.tar.zst", dir);
        snprintf(cmd, sizeof cmd, "python3 %s/mkpkg.py %s org.test.bridge.one 2 --bridge", dir, pk); sh(cmd);
        put_host_file(pk, "/pinstant/inbox/br2.tar.zst");
        snprintf(pk, sizeof pk, "%s/br.tar.zst", dir);
        put_host_file(pk, "/pinstant/inbox/br-down.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        settle();
        CHECK(find_all("org.test.bridge.one", &gi) >= 0 && gi.version == 2 && st_exists("/pinstant/inbox/br-down.tar.zst.failed"));
        // staged by hand (a card edited on a PC), found by a rescan and by the scan at mount
        {
            static const char m[] = "{\"id\":\"org.test.bridge.hand\",\"type\":\"bridge\",\"title\":\"By hand\",\"version\":3,"
                                    "\"bridge\":{\"api\":1,\"delivers\":[\"data\"],\"formats\":[\"testfmt\"],\"id_prefix\":\"bridged.hand\",\"folders\":[\"games\"]}}";
            FIL f; UINT bw;
            st_mkdir_p("/pinstant/games/org.test.bridge.hand");
            CHECK(f_open(&f, "/pinstant/games/org.test.bridge.hand/manifest.json", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
            f_write(&f, m, sizeof m - 1, &bw); f_close(&f);
            games_rescan();
            CHECK(find_all("org.test.bridge.hand", &gi) < 0);                      // no script: not a bridge yet
            CHECK(f_open(&f, "/pinstant/games/org.test.bridge.hand/bridge.lua", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
            f_write(&f, "-- x\n", 5, &bw); f_close(&f);
            games_rescan();
            int hi = find_all("org.test.bridge.hand", &gi);
            CHECK(hi >= 0 && gi.version == 3 && !gi.playable && games_internal(hi, 0, 0, &type, 0) == 0 && type == 4);
            // a hand-made "bridged." folder that is a program is not listed
            static const char n[] = "{\"id\":\"bridged.hand.prog\",\"title\":\"Prog\",\"version\":1,\"entry\":\"game.elf\"}";
            st_mkdir_p("/pinstant/games/bridged.hand.prog");
            CHECK(f_open(&f, "/pinstant/games/bridged.hand.prog/manifest.json", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
            f_write(&f, n, sizeof n - 1, &bw); f_close(&f);
            CHECK(f_open(&f, "/pinstant/games/bridged.hand.prog/game.elf", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
            f_write(&f, "\x7f" "ELF", 4, &bw); f_close(&f);
            games_rescan();
            CHECK(find_all("bridged.hand.prog", &gi) < 0);
            // docs/minidash-tabs.md: a microapp's mini-dash tab; a bad tab id is no tab, not a bad package
            static const char *const tabs[][2] = {
                { "org.test.tab.media", "{\"id\":\"org.test.tab.media\",\"type\":\"app\",\"presentation\":\"micro\",\"title\":\"M\",\"version\":1,"
                                        "\"minidash_tab\":{\"id\":\"media\",\"title\":\"Media\",\"icon\":\"tv\",\"compact\":true},\"hide_from_apps\":true}" },
                { "org.test.tab.bad",   "{\"id\":\"org.test.tab.bad\",\"type\":\"app\",\"presentation\":\"micro\",\"title\":\"B\",\"version\":1,"
                                        "\"minidash_tab\":{\"id\":\"Bad Id\",\"title\":\"X\",\"compact\":true},\"hide_from_apps\":true}" },
                { "org.test.tab.wide",  "{\"id\":\"org.test.tab.wide\",\"type\":\"app\",\"presentation\":\"micro\",\"title\":\"W\",\"version\":1,"
                                        "\"minidash_tab\":{\"id\":\"media\"},\"hide_from_apps\":true}" },
            };
            for (int k = 0; k < 3; k++) {
                char d[96], f2[128];
                snprintf(d, sizeof d, "/pinstant/games/%s", tabs[k][0]);
                st_mkdir_p(d);
                snprintf(f2, sizeof f2, "%s/manifest.json", d);
                CHECK(f_open(&f, f2, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
                f_write(&f, tabs[k][1], (UINT)strlen(tabs[k][1]), &bw); f_close(&f);
                snprintf(f2, sizeof f2, "%s/game.elf", d);
                CHECK(f_open(&f, f2, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
                f_write(&f, "\x7f" "ELF", 4, &bw); f_close(&f);
            }
            games_rescan();
            CHECK(find_all("org.test.tab.media", &gi) >= 0 && !strcmp(gi.mtab_id, "media") && !strcmp(gi.mtab_title, "Media") &&
                  !strcmp(gi.mtab_icon, "tv") && gi.mtab_compact && gi.hide_from_apps);
            CHECK(find_all("org.test.tab.bad", &gi) >= 0 && !gi.mtab_id[0] && !gi.hide_from_apps);
            CHECK(find_all("org.test.tab.wide", &gi) >= 0 && !gi.mtab_id[0] && !gi.hide_from_apps);   // no compact layout: no tab
        }
        eject();
        insert(img); settle();                                   // the scan at mount (a boot)
        CHECK(find_all("org.test.bridge.one", &gi) >= 0 && gi.version == 2);
        CHECK(find_all("org.test.bridge.hand", &gi) >= 0 && find_all("bridged.test.rom-1", &gi) >= 0 && find_all("bridged.hand.prog", &gi) < 0);
        eject();
    }

    // ---- the real Quake package from the SDK (if run.sh was given one) ----
    snprintf(pk, sizeof pk, "%s/quake.tar.zst", dir);
    if (access(pk, R_OK) == 0) {
        snprintf(img, sizeof img, "%s/quake.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 128M %s", img, img); sh(cmd);
        insert(img);
        CHECK(storage_format_async() == 0);
        settle();
        CHECK(storage_state() == CARD_READY);
        put_host_file(pk, "/pinstant/inbox/com.idsoftware.quake.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        {   // (agent E) in a game's slice: no poll much over the budget
            storage_set_slice_us(1500);
            int polls = 0;
            uint64_t worst = 0;
            while (storage_state() == CARD_BUSY && polls < 1000000) {
                uint64_t t0 = st_us();
                storage_poll();
                uint64_t d = st_us() - t0;
                if (d > worst && storage_state() == CARD_BUSY) worst = d;
                polls++;
            }
            printf("  quake sliced: %d polls, slowest slice %llu us (budget 1500)\n", polls, (unsigned long long)worst);
            CHECK(polls > 20);
            storage_set_slice_us(0);
        }
        int qi = find_game("com.idsoftware.quake", &gi);
        printf("  quake: index %d, last error '%s'\n", qi, games_last_error());
        CHECK(qi >= 0 && gi.playable && gi.age_value == 16 && !strcmp(gi.category, "Shooter"));
        CHECK(st_exists("/pinstant/games/com.idsoftware.quake/id1/pak0.pak"));
        game_image_t ic = games_get_icon(qi), cd = games_get_media(qi, GAME_ART_CARD);
        printf("  quake art: icon %dx%d card %dx%d\n", ic.w, ic.h, cd.w, cd.h);
        CHECK(ic.pixels && cd.pixels);
        for (int k = GAME_ART_HERO; k < GAME_ART_COUNT; k++) {
            game_image_t m = games_get_media(qi, (game_art_t)k);
            printf("  quake art %d: %dx%d\n", k, m.w, m.h);
        }
        CHECK(games_rescan() == 1 && games_find("com.idsoftware.quake") == 0);
        eject();
    } else printf("  (no quake.tar.zst: skipped)\n");

    // ---- any real store package (run.sh EXTRA_PKG=<file.tar.zst>, agent E): it
    // must install sliced, or fail with a reason (engine.megadrive-2, 2026-12-06) ----
    snprintf(pk, sizeof pk, "%s/extra.tar.zst", dir);
    if (access(pk, R_OK) == 0) {
        snprintf(img, sizeof img, "%s/extra.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 256M %s", img, img); sh(cmd);
        insert(img);
        CHECK(storage_format_async() == 0);
        settle();
        CHECK(storage_state() == CARD_READY);
        put_host_file(pk, "/pinstant/inbox/extra.tar.zst");
        CHECK(games_install_inbox_async() == 0);
        storage_set_slice_us(1500);
        int polls = 0;
        while (storage_state() == CARD_BUSY && polls < 2000000) { storage_poll(); polls++; }
        storage_set_slice_us(0);
        int failed = st_exists("/pinstant/inbox/extra.tar.zst.failed");
        printf("  extra package: %d polls, %s, %d games, last error '%s'\n", polls, failed ? "FAILED" : "installed",
               games_all_count(), games_last_error());
        CHECK(!failed && !st_exists("/pinstant/inbox/extra.tar.zst"));
        eject();
    }

    // ---- system cards (agent E, docs/single-drive.md): MBR, p1 FAT32 PINSTANTSYS, p2 games ----
    {
        struct sdpart sp;
        uint8_t s[512];
        CHECK(sdpart_sys_pref(1) == SDPART_SYS_SD_FIRST && sdpart_sys_pref(4) == SDPART_SYS_USB_ONLY);
        CHECK(sdpart_sys_pref(2) == SDPART_SYS_USB_FIRST && sdpart_sys_pref(-1) == SDPART_SYS_USB_FIRST);
        memset(s, 0, sizeof s);
        CHECK(!sdpart_parse_mbr(s, 1000, &sp));                           // no signature
        s[510] = 0x55; s[511] = 0xAA;
        mbr_entry(s, 0, 0xEE, 1, 999);
        CHECK(!sdpart_parse_mbr(s, 1000, &sp));                           // GPT protective
        mbr_entry(s, 0, 0x0C, 2048, 999);
        CHECK(!sdpart_parse_mbr(s, 1000, &sp));                           // past the end
        mbr_entry(s, 0, 0x0C, 100, 400);
        mbr_entry(s, 1, 0x07, 500, 500);
        CHECK(sdpart_parse_mbr(s, 1000, &sp) && sp.mbr && sp.start[1] == 500 && sp.count[1] == 500 && sp.type[1] == 0x07);
        s[0] = 0xEB; memcpy(s + 82, "FAT32   ", 8);
        CHECK(!sdpart_parse_mbr(s, 1000, &sp));                           // a whole-card FAT volume

        // 300 MB card: p1 128 MB FAT32 PINSTANTSYS (mkfs.vfat at its offset), p2 blank
        const uint64_t p1s = 2048, p1n = 128 * 2048, p2s = p1s + p1n;
        snprintf(img, sizeof img, "%s/sys.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 300M %s", img, img); sh(cmd);
        const uint64_t tot = 300 * 2048, p2n = tot - p2s;
        write_mbr(img, p1s, p1n, 0x0C, p2s, p2n, 0x0C);
        snprintf(cmd, sizeof cmd, "mkfs.vfat -F 32 -s 1 --offset=%llu -n PINSTANTSYS %s %llu >/dev/null",
                 (unsigned long long)p1s, img, (unsigned long long)(p1n / 2)); sh(cmd);
        CHECK(storage_system_card() == 0);                               // the last card was none
        insert(img); settle();
        storage_info(&si);
        printf("  system card: state %d, system_card %d, size %llu MB\n", storage_state(), storage_system_card(),
               (unsigned long long)(si.size_bytes >> 20));
        CHECK(storage_state() == CARD_UNREADABLE);                       // p2 is blank: p1 is not "0:"
        CHECK(storage_system_card() == 1);
        CHECK(si.size_bytes == p2n * 512);
        // "1:" = p1 through physical drive 2 (what sysdrive.c does on the console)
        static FATFS sysfs;
        VolToPart[1].pd = SDPART_PD_SDSYS; VolToPart[1].pt = 1;
        CHECK(f_mount(&sysfs, "1:", 1) == FR_OK);
        char lab[24] = ""; DWORD vsn;
        CHECK(f_getlabel("1:", lab, &vsn) == FR_OK && !strcmp(lab, "PINSTANTSYS"));
        CHECK(st_mkdir_p("1:/system") == FR_OK && st_write_atomic("1:/system/marker.txt", "keep me", 7) == FR_OK);
        // "Erase games" formats p2 only
        CHECK(storage_format_async() == 0);
        settle();
        storage_info(&si);
        printf("  system card formatted: fs=%d size=%llu MB label=%s\n", si.fs, (unsigned long long)(si.size_bytes >> 20), si.label);
        CHECK(storage_state() == CARD_READY && si.fs == CARD_FS_FAT32 && !strcmp(si.label, "PINSTANT"));
        CHECK(si.size_bytes == p2n * 512);
        CHECK(st_exists("/pinstant/games") && !st_exists("1:/pinstant"));
        size_t mn = 0;
        char *mk = st_read_file("1:/system/marker.txt", 64, &mn);
        CHECK(mk && mn == 7 && !memcmp(mk, "keep me", 7));
        free(mk);
        CHECK(st_write_atomic("/pinstant/x.txt", "games", 5) == FR_OK);
        f_mount(0, "1:", 0);
        // re-insert: still a system card, both sides intact; the MBR kept p1
        eject(); insert(img); settle();
        CHECK(storage_state() == CARD_READY && storage_system_card() == 1 && st_exists("/pinstant/x.txt"));
        {
            uint8_t m[512];
            int f2 = open(img, O_RDONLY);
            CHECK(f2 >= 0 && pread(f2, m, 512, 0) == 512);
            close(f2);
            CHECK(sdpart_parse_mbr(m, tot, &sp) && sp.type[0] == 0x0C && sp.start[0] == p1s && sp.count[0] == p1n && sp.start[1] == p2s);
        }
        CHECK(f_mount(&sysfs, "1:", 1) == FR_OK && st_exists("1:/system/marker.txt") && !st_exists("1:/pinstant/x.txt"));
        f_mount(0, "1:", 0);
        VolToPart[1].pd = SDPART_PD_USB; VolToPart[1].pt = 0;
        eject();
        snprintf(cmd, sizeof cmd, "fsck.vfat -n %s >/dev/null 2>&1 || true", img); sh(cmd);

        // p1 with another label: not a system card; FatFs's own search mounts p1 as "0:"
        snprintf(cmd, sizeof cmd, "mkfs.vfat -F 32 -s 1 --offset=%llu -n OTHER %s %llu >/dev/null",
                 (unsigned long long)p1s, img, (unsigned long long)(p1n / 2)); sh(cmd);
        insert(img); settle();
        storage_info(&si);
        printf("  other label: state %d, system_card %d, size %llu MB\n", storage_state(), storage_system_card(),
               (unsigned long long)(si.size_bytes >> 20));
        CHECK(storage_system_card() == 0 && storage_state() == CARD_FOREIGN && si.size_bytes == tot * 512);
        eject();
        snprintf(cmd, sizeof cmd, "rm -f %s", img); sh(cmd);

        // 40 GB system card: p2 becomes exFAT (the same > 32 GB rule, on p2's size)
        snprintf(img, sizeof img, "%s/sysbig.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 40G %s", img, img); sh(cmd);
        const uint64_t bt = 40ULL * 1024 * 2048, b1n = 2048ULL * 2048;   // p1 2 GiB
        write_mbr(img, p1s, b1n, 0x0C, p1s + b1n, bt - p1s - b1n, 0x07);
        snprintf(cmd, sizeof cmd, "mkfs.vfat -F 32 -s 8 --offset=%llu -n pinstantsys %s %llu >/dev/null",
                 (unsigned long long)p1s, img, (unsigned long long)(b1n / 2)); sh(cmd);
        insert(img); settle();
        CHECK(storage_system_card() == 1);                               // label match ignores case
        VolToPart[1].pd = SDPART_PD_SDSYS; VolToPart[1].pt = 1;
        { FRESULT r0 = f_mount(&sysfs, "1:", 1); printf("  big system card p1 before: mount %d type %d\n", (int)r0, sysfs.fs_type); CHECK(r0 == FR_OK); }
        f_mount(0, "1:", 0);
        CHECK(storage_format_async() == 0);
        settle();
        storage_info(&si);
        printf("  big system card: fs=%d size=%llu MB free=%llu MB\n", si.fs, (unsigned long long)(si.size_bytes >> 20),
               (unsigned long long)(si.free_bytes >> 20));
        CHECK(storage_state() == CARD_READY && si.fs == CARD_FS_EXFAT && si.size_bytes == (bt - p1s - b1n) * 512);
        VolToPart[1].pd = SDPART_PD_SDSYS; VolToPart[1].pt = 1;
        FRESULT mr = f_mount(&sysfs, "1:", 1);
        printf("  big system card p1: mount %d type %d\n", (int)mr, sysfs.fs_type);
        CHECK(mr == FR_OK && sysfs.fs_type == FS_FAT32);
        f_mount(0, "1:", 0);
        VolToPart[1].pd = SDPART_PD_USB; VolToPart[1].pt = 0;
        eject();
        snprintf(cmd, sizeof cmd, "rm -f %s", img); sh(cmd);
    }

    // ---- making a system card on the console (sdtest.c): 4 GB card, p1 2 GiB, then a tree copy ----
    {
        snprintf(img, sizeof img, "%s/mk.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 4G %s", img, img); sh(cmd);
        insert(img); settle();
        CHECK(storage_format_async() == 0);
        settle();
        CHECK(storage_state() == CARD_READY && storage_system_card() == 0);
        CHECK(st_write_atomic("/pinstant/old.txt", "old", 3) == FR_OK);
        char err[96];
        int r = sdcard_make_system(SDTEST_SYS_SECTORS, 0, 0, err, sizeof err);
        storage_info(&si);
        printf("  make system card: %d '%s', state %d, system_card %d, p2 %llu MB, fs %d\n", r, err, storage_state(),
               storage_system_card(), (unsigned long long)(si.size_bytes >> 20), si.fs);
        CHECK(r == 0 && storage_state() == CARD_READY && storage_system_card() == 1);
        CHECK(si.fs == CARD_FS_FAT32 && si.size_bytes == ((4ULL << 30 >> 9) - SDTEST_ALIGN - SDTEST_SYS_SECTORS) / SDTEST_ALIGN * SDTEST_ALIGN * 512);
        CHECK(!st_exists("/pinstant/old.txt") && st_exists("/pinstant/games"));
        static FATFS f2;
        char lab[24] = ""; DWORD vsn;
        CHECK(f_mount(&f2, "2:", 1) == FR_OK && f2.fs_type == FS_FAT32 && f_getlabel("2:", lab, &vsn) == FR_OK && !strcmp(lab, "PINSTANTSYS"));
        CHECK((uint64_t)(f2.n_fatent - 2) * f2.csize >= SDTEST_SYS_SECTORS - 65536 && f2.csize == 8);
        // copy a tree with a nested folder and a 300 KB file from p2 to p1
        CHECK(st_mkdir_p("/pinstant/media/deep/er") == FR_OK);
        char *big = malloc(300000);
        for (int i = 0; i < 300000; i++) big[i] = (char)(i * 7 + 3);
        CHECK(st_write_atomic("/pinstant/media/deep/er/big.bin", big, 300000) == FR_OK);
        CHECK(st_write_atomic("/pinstant/media/A long name.json", "{}", 2) == FR_OK);
        uint64_t nb = 0;
        CHECK(sdcard_copy_tree("0:/pinstant/media", "2:/", 0, &nb) == FR_OK && nb == 300002);
        size_t bn = 0;
        char *back = st_read_file("2:/deep/er/big.bin", 400000, &bn);
        CHECK(back && bn == 300000 && !memcmp(back, big, 300000));
        free(back); free(big);
        CHECK(st_exists("2:/A long name.json"));
        f_mount(0, "2:", 0);
        // too small a card is refused before anything is written
        eject();
        snprintf(cmd, sizeof cmd, "rm -f %s", img); sh(cmd);
        snprintf(img, sizeof img, "%s/small.img", dir);
        snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 2G %s", img, img); sh(cmd);
        insert(img); settle();
        CHECK(sdcard_make_system(SDTEST_SYS_SECTORS, 0, 0, err, sizeof err) < 0);
        printf("  small card: '%s', state %d\n", err, storage_state());
        CHECK(storage_state() == CARD_UNREADABLE);
        eject();
        snprintf(cmd, sizeof cmd, "rm -f %s", img); sh(cmd);
    }

    // ---- big card -> exFAT ----
    snprintf(img, sizeof img, "%s/big.img", dir);
    snprintf(cmd, sizeof cmd, "rm -f %s && truncate -s 40G %s", img, img); sh(cmd);
    insert(img); settle();
    CHECK(storage_state() == CARD_UNREADABLE);
    CHECK(storage_format_async() == 0);
    settle();
    CHECK(storage_state() == CARD_READY);
    storage_info(&si);
    printf("  big: fs=%d size=%llu MB free=%llu MB label=%s\n", si.fs, (unsigned long long)(si.size_bytes >> 20),
           (unsigned long long)(si.free_bytes >> 20), si.label);
    CHECK(si.fs == CARD_FS_EXFAT && !strcmp(si.label, "PINSTANT"));
    eject(); settle();
    snprintf(cmd, sizeof cmd, "rm -f %s", img); sh(cmd);

    printf(fails ? "storage host test: %d FAILED\n" : "storage host test: all passed\n", fails);
    return fails != 0;
}

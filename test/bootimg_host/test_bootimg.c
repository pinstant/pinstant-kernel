// Host test of src/kernel/bootimg.c (boot.img A/B, PLATFORM_PLAN 3a v1.9b):
// the real FatFs on a RAM disk as drive 1: (the system drive). Tryboot
// set-up, promotion, power loss after every step (repair at the next boot),
// and a plain deploy over a waiting tryboot.img. GPL-2.0-or-later (this project).
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/kernel/storage_int.h"
#include "../../src/kernel/sysdrive.h"
#include "../../src/kernel/sysboot.h"
#include "../../src/kernel/bootimg.h"
#include "../../src/fatfs/diskio.h"

static int fails;
#define CHECK(c, ...) do { if (c) printf("  ok   "); else { printf("  FAIL "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

// ---- loader stubs (games.c, linked through storage.c) ----
const struct loader_engine_req *engine_req;
int loader_abi_supported(int major) { return major == 1; }
int loader_run(const char *id, const char *gd, const char *sd, const char *entry, int abi, char *err, size_t es)
{ (void)id; (void)gd; (void)sd; (void)entry; (void)abi; (void)err; (void)es; return 0; }
int loader_check_elf(const char *path, char *err, size_t es) { (void)path; (void)err; (void)es; return 0; }

// ---- drive 1: a RAM disk ----
#define NSEC (64u * 1024 * 2)           // 64 MB
static uint8_t *disk;
int sysdrive_disk_status(void) { return 0; }
int sysdrive_disk_read(uint8_t *b, uint64_t lba, uint32_t n) { memcpy(b, disk + lba * 512, n * 512ull); return 0; }
int sysdrive_disk_write(const uint8_t *b, uint64_t lba, uint32_t n) { memcpy(disk + lba * 512, b, n * 512ull); return 0; }
int sysdrive_disk_ioctl(uint8_t cmd, void *b)
{
    if (cmd == GET_SECTOR_COUNT) *(LBA_t *)b = NSEC;
    else if (cmd == GET_SECTOR_SIZE) *(WORD *)b = 512;
    else if (cmd == GET_BLOCK_SIZE) *(DWORD *)b = 1;
    return 0;
}
int sysdrive_mounted(void) { return 1; }
int sysdrive_write_pending(void) { return 0; }
void sysboot_logq(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("    [q] "); vprintf(fmt, ap); printf("\n"); va_end(ap); }
void sysboot_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("    [log] "); vprintf(fmt, ap); printf("\n"); va_end(ap); }

// ---- helpers ----
static void put(const char *p, const char *s) { CHECK(st_write_atomic(p, s, strlen(s)) == FR_OK, "write %s", p); }
static char *get(const char *p) { size_t n; char *s = st_read_file(p, 1 << 20, &n); return s; }
static int has(const char *p) { FILINFO fi; return f_stat(p, &fi) == FR_OK; }
static int is(const char *p, const char *want) { char *s = get(p); int ok = s && !strcmp(s, want); free(s); return ok; }
static int ramdisk_in(const char *p) { char *s = get(p); int ok = s && !strncmp(s, "boot_ramdisk=1\n", 15); free(s); return ok; }

#define CFG "arm_64bit=1\nkernel=os/current/kernel8.img\n"
#define TRYCFG "arm_64bit=1\nkernel=os/next/kernel8.img\n"

static void fresh_key(void)
{
    static FATFS fs;
    static BYTE work[FF_MAX_SS * 4];
    f_mount(0, "1:", 0);
    memset(disk, 0, NSEC * 512ull);
    MKFS_PARM opt = { FM_FAT32, 0, 0, 0, 0 };
    int a = f_mkfs("1:", &opt, work, sizeof work), b = f_mount(&fs, "1:", 1), c = f_mkdir("1:/system");
    CHECK(!a && !b && !c, "fresh key (mkfs %d mount %d mkdir %d)", a, b, c);
    st_write_atomic("1:/config.txt", CFG, strlen(CFG));
    st_write_atomic("1:/tryboot.txt", TRYCFG, strlen(TRYCFG));
}

static void deploy(const char *img, int v)
{
    char js[128];
    snprintf(js, sizeof js, "{\"id\":\"org.pinstant.os\",\"version\":%d,\"version_name\":\"v%d\",\"format\":\"boot.img\"}", v, v);
    put(BOOTIMG_TRY, img);
    put(BOOTIMG_TRY_JSON, js);
}

static int promote_all(void)
{
    if (bootimg_promote_begin()) return -100;
    int r, n = 0;
    while ((r = bootimg_promote_step()) > 0) n++;
    return r ? r : n;
}

int main(void)
{
    disk = calloc(NSEC, 512);
    char v[64];

    printf("tryboot set-up\n");
    fresh_key();
    CHECK(bootimg_tryboot_prepare(v, sizeof v) == 0, "no tryboot.img: plain os/next tryboot");
    CHECK(is("1:/tryboot.txt", TRYCFG), "tryboot.txt untouched without an image");
    deploy("IMAGE-A", 1);
    CHECK(bootimg_tryboot_prepare(v, sizeof v) == 1 && !strcmp(v, "v1 (1)"), "tryboot.img waiting: %s", v);
    CHECK(ramdisk_in("1:/tryboot.txt") && is("1:/config.txt", CFG), "boot_ramdisk=1 into tryboot.txt only");
    CHECK(bootimg_tryboot_prepare(v, sizeof v) == 1, "again: no second line");
    { char *s = get("1:/tryboot.txt"); CHECK(s && !strstr(s + 1, "boot_ramdisk"), "boot_ramdisk once"); free(s); }

    printf("promotion (first image on the key)\n");
    CHECK(promote_all() == 3, "promoted in 4 steps");
    CHECK(is(BOOTIMG_BOOT, "IMAGE-A") && !has(BOOTIMG_TRY) && !has(BOOTIMG_PREV), "boot.img = A, no tryboot.img, no previous");
    CHECK(has(BOOTIMG_BOOT_JSON) && !has(BOOTIMG_TRY_JSON) && !has(BOOTIMG_MARK), "boot.json moved, marker gone");
    CHECK(ramdisk_in("1:/config.txt"), "config.txt now boots boot.img");

    printf("promotion (second image)\n");
    deploy("IMAGE-B", 2);
    CHECK(promote_all() == 3, "promoted");
    CHECK(is(BOOTIMG_BOOT, "IMAGE-B") && is(BOOTIMG_PREV, "IMAGE-A"), "boot.img = B, boot.prev.img = A");
    bootimg_version(BOOTIMG_BOOT_JSON, v, sizeof v);
    CHECK(!strcmp(v, "v2 (2)"), "boot.json = %s", v);
    bootimg_version(BOOTIMG_PREV_JSON, v, sizeof v);
    CHECK(!strcmp(v, "v1 (1)"), "boot.prev.json = %s", v);
    CHECK(promote_all() == -100, "nothing to promote: refused");

    printf("power loss after each step, repair at the next boot\n");
    for (int k = 1; k <= 3; k++) {
        fresh_key();
        deploy("IMAGE-A", 1);
        promote_all();
        deploy("IMAGE-C", 3);
        bootimg_promote_begin();
        for (int s = 0; s < k; s++) bootimg_promote_step();
        int bootable = has(BOOTIMG_BOOT) || has("1:/config.txt");
        bootimg_repair();
        const char *want = k >= 2 ? "IMAGE-C" : "IMAGE-A";     // after step 2 the switch is finished; before, nothing moved
        CHECK(bootable && is(BOOTIMG_BOOT, want) && !has(BOOTIMG_MARK), "lost after step %d: boot.img = %s", k, want);
        CHECK(ramdisk_in("1:/config.txt"), "lost after step %d: config.txt boots boot.img", k);
        bootimg_version(BOOTIMG_BOOT_JSON, v, sizeof v);
        CHECK(!strcmp(v, k >= 2 ? "v3 (3)" : "v1 (1)"), "lost after step %d: boot.json %s", k, v);
    }

    printf("marker, but tryboot.img gone too: the previous one comes back\n");
    fresh_key();
    deploy("IMAGE-A", 1);
    promote_all();
    deploy("IMAGE-D", 4);
    bootimg_promote_begin();
    bootimg_promote_step();
    bootimg_promote_step();                              // boot.img -> boot.prev.img
    f_unlink(BOOTIMG_TRY);
    bootimg_repair();
    CHECK(is(BOOTIMG_BOOT, "IMAGE-A") && !has(BOOTIMG_MARK), "boot.img = A again");

    printf("a plain kernel deploy drops a waiting tryboot.img\n");
    deploy("IMAGE-E", 5);
    sysboot_img_plain_deploy();
    CHECK(!has(BOOTIMG_TRY) && !has(BOOTIMG_TRY_JSON) && is(BOOTIMG_BOOT, "IMAGE-A"), "tryboot.img gone, boot.img kept");
    CHECK(bootimg_tryboot_prepare(v, sizeof v) == 0, "next tryboot is the plain os/next one");

    printf("%s (%d failures)\n", fails ? "FAILED" : "passed", fails);
    return fails ? 1 : 0;
}

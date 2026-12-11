/* Real FatFs migration backend against isolated image files. No live disks.
 * GPL-2.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include "sdmigrate.h"
#include "storage.h"
#include "storage_int.h"
#include "sdpart.h"
#include "pin_abi.h"
#include "../../src/fatfs/diskio.h"
#define CARD_BYTES (192ULL << 20)
#define KEY_BYTES (64ULL << 20)
static FILE *card, *key;
static FATFS cfs, kfs;
static int after_erase, card_state = CARD_READY;
static uint32_t gen = 1;
static uint64_t now;
static const char *folder;
static jmp_buf power_cut;
static int armed, writes_left, cut_on_key;
uint64_t st_ms(void) { return now; }
uint64_t st_us(void) { return now * 1000; }
void st_log(const char *fmt, ...) { (void)fmt; }
void st_busy_tick(void) {}
static int raw_read(uint64_t lba, uint32_t n, void *data)
{ return fseek(card, (long)(lba * 512), SEEK_SET) || fread(data, 512, n, card) != n ? -1 : 0; }
static int raw_write(uint64_t lba, uint32_t n, const void *data)
{ int r = fseek(card, (long)(lba * 512), SEEK_SET) || fwrite(data, 512, n, card) != n; fflush(card); return r ? -1 : 0; }
static uint64_t sectors(void) { return CARD_BYTES / 512; }
static int cid(uint8_t out[16]) { memset(out, 0, 16); out[0] = 0x42; return 0; }
static const storage_dev_t device = { .read = raw_read, .write = raw_write, .sectors = sectors, .identity = cid };
const storage_dev_t *storage_dev(void) { return &device; }
int sysdrive_mounted(void) { return 1; }
int sysdrive_on_sd(void) { return 0; }
int sysdrive_write_pending(void) { return 0; }
uint32_t sysdrive_write_lost(void) { return 0; }
void sysdrive_prefer_writes(int on) { (void)on; }
int storage_write_pending(void) { return 0; }
int storage_migration_available(void) { return 1; }
uint32_t storage_generation(void) { return gen; }
card_state_t storage_state(void) { return (card_state_t)card_state; }
void storage_info(storage_info_t *s) { memset(s, 0, sizeof *s); strcpy(s->volume_id, after_erase ? "new" : "original"); }
int storage_card_release(void) { f_mount(NULL, "0:", 0); gen++; card_state = CARD_BUSY; return 0; }
void storage_card_reprobe(void) { after_erase = 1; assert(f_mount(&cfs, "0:", 1) == FR_OK); card_state = CARD_READY; gen++; }
DSTATUS disk_status(BYTE pd) { return pd < 3 ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE pd) { return disk_status(pd); }
DRESULT disk_read(BYTE pd, BYTE *buf, LBA_t sector, UINT count)
{
    FILE *f = pd == 1 ? key : card;
    return fseek(f, (long)(sector * 512), SEEK_SET) || fread(buf, 512, count, f) != count ? RES_ERROR : RES_OK;
}
DRESULT disk_write(BYTE pd, const BYTE *buf, LBA_t sector, UINT count)
{
    FILE *f = pd == 1 ? key : card;
    if (pd != 1 && !sector && count && buf[510] == 0x55 && buf[511] == 0xaa && buf[446 + 4] == 0x0c) after_erase = 1;
    int r = fseek(f, (long)(sector * 512), SEEK_SET) || fwrite(buf, 512, count, f) != count;
    fflush(f);
    if (armed && (pd == 1) == cut_on_key && !--writes_left) longjmp(power_cut, 1);
    return r ? RES_ERROR : RES_OK;
}
DRESULT disk_ioctl(BYTE pd, BYTE cmd, void *out)
{
    switch (cmd) {
    case CTRL_SYNC: fflush(pd == 1 ? key : card); return RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t *)out = (LBA_t)((pd == 1 ? KEY_BYTES : CARD_BYTES) / 512); return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)out = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)out = 8; return RES_OK;
    }
    return RES_PARERR;
}
DWORD get_fattime(void) { return (46u << 25) | (12u << 21) | (6u << 16); }
int st_write_atomic(const char *name, const void *data, size_t n)
{
    FIL f; UINT bw;
    if (f_open(&f, name, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return -1;
    int r = f_write(&f, data, (UINT)n, &bw) != FR_OK || bw != n;
    if (f_close(&f) != FR_OK) r = 1;
    return r ? -1 : 0;
}
static void file(const char *name, unsigned value, unsigned size)
{
    FIL f; assert(f_open(&f, name, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    unsigned char buf[4096]; memset(buf, (int)value, sizeof buf);
    while (size) { UINT n = size > sizeof buf ? sizeof buf : size, bw; assert(f_write(&f, buf, n, &bw) == FR_OK && bw == n); size -= n; }
    assert(f_close(&f) == FR_OK);
}
static void check(const char *name, unsigned value, unsigned size)
{
    FIL f; assert(f_open(&f, name, FA_READ) == FR_OK && f_size(&f) == size);
    unsigned char buf[4096];
    while (size) { UINT n = size > sizeof buf ? sizeof buf : size, br; assert(f_read(&f, buf, n, &br) == FR_OK && br == n); for (UINT i = 0; i < n; i++) assert(buf[i] == value); size -= n; }
    assert(f_close(&f) == FR_OK);
}
static FILE *image(const char *name, uint64_t size)
{
    char path[1024]; snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "w+b"); assert(f);
    assert(!fseek(f, (long)(size - 1), SEEK_SET)); assert(fputc(0, f) != EOF); fflush(f); return f;
}
static void prepare(void)
{
    card = image("fatfs-card.img", CARD_BYTES); key = image("fatfs-key.img", KEY_BYTES);
    VolToPart[0].pd = 0; VolToPart[0].pt = 0; VolToPart[1].pd = 1; VolToPart[1].pt = 0;
    VolToPart[2].pd = 2; VolToPart[2].pt = 1;
    void *buf = malloc(65536); assert(buf);
    MKFS_PARM opt = { .fmt = FM_FAT32 | FM_SFD, .n_fat = 2, .au_size = 512 };
    assert(f_mkfs("0:", &opt, buf, 65536) == FR_OK); assert(f_mkfs("1:", &opt, buf, 65536) == FR_OK); free(buf);
    assert(f_mount(&cfs, "0:", 1) == FR_OK && f_mount(&kfs, "1:", 1) == FR_OK);
    assert(f_setlabel("1:PINSTANTSYS") == FR_OK);
    const char *dirs[] = { "0:/pinstant", "0:/pinstant/saves", "0:/pinstant/suspend", "0:/pinstant/games", "0:/pinstant/games/game", "0:/pinstant/empty", "1:/system" };
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; i++) assert(f_mkdir(dirs[i]) == FR_OK);
    file("0:/pinstant/volume.json", 7, 64); file("0:/pinstant/saves/save.bin", 11, 32768);
    file("0:/pinstant/suspend/game.pss", 22, 65536); file("0:/pinstant/games/game/game.elf", 33, 131072);
    file("1:/start4.elf", 44, 32768); file("1:/kernel8.img", 55, 65536); file("1:/system/config.json", 66, 512);
    after_erase = 0; card_state = CARD_READY; sdmigrate_kernel_init();
}
static struct pin_storage_migration status(void)
{ struct pin_storage_migration s = { .size = sizeof s }; assert(!sdmigrate_status(&s)); return s; }
static void confirm(void)
{
    struct pin_storage_migration s = { .size = sizeof s }; assert(!sdmigrate_plan(3, &s));
    for (int k = 0; k < 10000 && status().state == PIN_MIGRATION_SCANNING; k++) { now++; sdmigrate_poll(); }
    s = status();
    if (s.state != PIN_MIGRATION_READY) printf("plan failed state=%u error=%d %s\n", s.state, s.error, s.message);
    assert(s.state == PIN_MIGRATION_READY && s.selected_flags == 3 && s.games_selected == 1);
    assert(!sdmigrate_start(s.confirm_token, s.selected_flags));
}
static void reboot_image(void)
{
    /* A reset discards FatFs RAM; never close the interrupted FIL objects. */
    f_mount(NULL, "0:", 0); f_mount(NULL, "1:", 0); f_mount(NULL, "2:", 0);
    memset(&cfs, 0, sizeof cfs); memset(&kfs, 0, sizeof kfs);
    gen++; card_state = CARD_READY;
    assert(f_mount(&kfs, "1:", 1) == FR_OK);
    if (!after_erase) assert(f_mount(&cfs, "0:", 1) == FR_OK);
    sdmigrate_kernel_init();
    for (int k = 0; k < 20; k++) sdmigrate_poll();
    assert(status().state == PIN_MIGRATION_IDLE); /* never resume automatically */
    confirm();
}
static void run_case(uint32_t cut_phase, unsigned cut_offset)
{
    fprintf(stderr, "FatFs cut phase=%u offset=%u\n", cut_phase, cut_offset);
    prepare(); confirm();
    unsigned at_phase = 0; int cut = !cut_phase;
    for (int k = 0; k < 10000 && status().state != PIN_MIGRATION_DONE && status().state != PIN_MIGRATION_ERROR; k++) {
        if (!cut && status().state == cut_phase && at_phase++ == cut_offset) { reboot_image(); cut = 1; }
        now++; sdmigrate_poll();
        if (status().state >= PIN_MIGRATION_COPY_SYSTEM && status().state < PIN_MIGRATION_PUBLISH) {
            FILINFO info; assert(f_stat("2:/start4.elf", &info) != FR_OK);
        }
    }
    struct pin_storage_migration s = status();
    if (s.state != PIN_MIGRATION_DONE) printf("failed state=%u error=%d %s\n", s.state, s.error, s.message);
    assert(s.state == PIN_MIGRATION_DONE);
    assert(cut);
    check("0:/pinstant/saves/save.bin", 11, 32768); check("0:/pinstant/suspend/game.pss", 22, 65536);
    check("0:/pinstant/games/game/game.elf", 33, 131072); check("1:/start4.elf", 44, 32768);
    FATFS p1; assert(f_mount(&p1, "2:", 1) == FR_OK); check("2:/start4.elf", 44, 32768); check("2:/kernel8.img", 55, 65536);
    f_mount(NULL, "0:", 0); f_mount(NULL, "1:", 0); f_mount(NULL, "2:", 0); fclose(card); fclose(key);
}
static void torn_newest_journal(void)
{
    prepare(); confirm();
    for (int k = 0; k < 10000 && status().state < PIN_MIGRATION_COPY_SYSTEM; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_COPY_SYSTEM);
    uint64_t seq[2] = {0}; FIL f; UINT br;
    for (int slot = 0; slot < 2; slot++) {
        char path[64]; snprintf(path, sizeof path, "1:/migrate/journal%d.bin", slot);
        assert(f_open(&f, path, FA_READ) == FR_OK && f_lseek(&f, 8) == FR_OK);
        assert(f_read(&f, &seq[slot], 8, &br) == FR_OK && br == 8); assert(f_close(&f) == FR_OK);
    }
    char path[64]; snprintf(path, sizeof path, "1:/migrate/journal%d.bin", seq[1] > seq[0] ? 1 : 0);
    /* Model power loss after truncation, before the replacement record lands. */
    assert(f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK && f_close(&f) == FR_OK);
    reboot_image();
    for (int k = 0; k < 10000 && status().state != PIN_MIGRATION_DONE && status().state != PIN_MIGRATION_ERROR; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_DONE);
    check("0:/pinstant/saves/save.bin", 11, 32768);
    f_mount(NULL, "0:", 0); f_mount(NULL, "1:", 0); f_mount(NULL, "2:", 0); fclose(card); fclose(key);
}
static void corrupt_backup(void)
{
    prepare(); confirm();
    for (int k = 0; k < 10000 && status().state < PIN_MIGRATION_ERASE; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_ERASE && !after_erase);
    DIR d; FILINFO info; assert(f_opendir(&d, "1:/migrate/data") == FR_OK);
    assert(f_readdir(&d, &info) == FR_OK && info.fname[0]); f_closedir(&d);
    char path[512]; snprintf(path, sizeof path, "1:/migrate/data/%s", info.fname);
    FIL f; UINT bw; uint8_t wrong = 0xee;
    assert(f_open(&f, path, FA_WRITE) == FR_OK && f_write(&f, &wrong, 1, &bw) == FR_OK && bw == 1); assert(f_close(&f) == FR_OK);
    reboot_image();
    for (int k = 0; k < 10000 && status().state != PIN_MIGRATION_ERROR; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_ERROR && !after_erase);
    check("0:/pinstant/saves/save.bin", 11, 32768); check("1:/start4.elf", 44, 32768);
    f_mount(NULL, "0:", 0); f_mount(NULL, "1:", 0); f_mount(NULL, "2:", 0); fclose(card); fclose(key);
}
static void constrained_capacity(void)
{
    prepare(); assert(f_mkdir("1:/migrate") == FR_OK);
    DWORD clusters; FATFS *fs; assert(f_getfree("1:", &clusters, &fs) == FR_OK);
    uint64_t available = (uint64_t)clusters * fs->csize * 512;
    assert(available > (16u << 20) + 160 * 1024);
    file("1:/migrate/padding", 9, (unsigned)(available - (16u << 20) - 160 * 1024));
    struct pin_storage_migration s = { .size = sizeof s }; assert(!sdmigrate_plan(3, &s));
    for (int k = 0; k < 10000 && status().state == PIN_MIGRATION_SCANNING; k++) { now++; sdmigrate_poll(); }
    s = status(); assert(s.state == PIN_MIGRATION_READY && s.selected_flags == 1 && s.games_total == 1 && s.games_selected == 0);
    assert(!sdmigrate_start(s.confirm_token, s.selected_flags));
    for (int k = 0; k < 10000 && status().state != PIN_MIGRATION_DONE && status().state != PIN_MIGRATION_ERROR; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_DONE);
    check("0:/pinstant/saves/save.bin", 11, 32768); check("0:/pinstant/suspend/game.pss", 22, 65536);
    FILINFO info; assert(f_stat("0:/pinstant/games/game/game.elf", &info) == FR_NO_PATH);
    f_mount(NULL, "0:", 0); f_mount(NULL, "1:", 0); f_mount(NULL, "2:", 0); fclose(card); fclose(key);
}
static void cut_inside_disk_write(uint32_t phase, int nth)
{
    prepare(); confirm();
    for (int k = 0; k < 10000 && status().state < phase; k++) { now++; sdmigrate_poll(); }
    assert(status().state == phase);
    if (!setjmp(power_cut)) {
        writes_left = nth; cut_on_key = phase == PIN_MIGRATION_BACKUP; armed = 1;
        for (int k = 0; k < 10000 && status().state != PIN_MIGRATION_DONE && status().state != PIN_MIGRATION_ERROR; k++) { now++; sdmigrate_poll(); }
        assert(!"injected disk-write cut was not reached");
    }
    armed = 0; reboot_image();
    for (int k = 0; k < 10000 && status().state != PIN_MIGRATION_DONE && status().state != PIN_MIGRATION_ERROR; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_DONE);
    check("0:/pinstant/saves/save.bin", 11, 32768); check("0:/pinstant/suspend/game.pss", 22, 65536);
    check("0:/pinstant/games/game/game.elf", 33, 131072);
    f_mount(NULL, "0:", 0); f_mount(NULL, "1:", 0); f_mount(NULL, "2:", 0); fclose(card); fclose(key);
}
static void changed_source(int added_file)
{
    prepare(); confirm();
    for (int k = 0; k < 10000 && status().state < PIN_MIGRATION_VERIFY_BACKUP; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_VERIFY_BACKUP);
    if (added_file) file("0:/pinstant/saves/new.bin", 88, 512);
    else file("0:/pinstant/saves/save.bin", 99, 32768);
    for (int k = 0; k < 10000 && status().state != PIN_MIGRATION_ERROR; k++) { now++; sdmigrate_poll(); }
    assert(status().state == PIN_MIGRATION_ERROR && !after_erase);
    check(added_file ? "0:/pinstant/saves/new.bin" : "0:/pinstant/saves/save.bin", added_file ? 88 : 99, added_file ? 512 : 32768);
    f_mount(NULL, "0:", 0); f_mount(NULL, "1:", 0); f_mount(NULL, "2:", 0); fclose(card); fclose(key);
}
int main(int argc, char **argv)
{
    assert(argc == 2); folder = argv[1];
    run_case(0, 0);
    for (uint32_t phase = PIN_MIGRATION_BACKUP; phase <= PIN_MIGRATION_PUBLISH; phase++) {
        run_case(phase, 0); run_case(phase, phase == PIN_MIGRATION_ERASE ? 1 : 2);
    }
    corrupt_backup();
    torn_newest_journal();
    constrained_capacity();
    cut_inside_disk_write(PIN_MIGRATION_BACKUP, 3);
    cut_inside_disk_write(PIN_MIGRATION_ERASE, 1);
    cut_inside_disk_write(PIN_MIGRATION_FORMAT, 1);
    cut_inside_disk_write(PIN_MIGRATION_FORMAT, 3);
    cut_inside_disk_write(PIN_MIGRATION_FORMAT, 17);
    changed_source(0); changed_source(1);
    puts("real FatFs migration: baseline + 16 phase/chunk resets + 5 in-write cuts, corruption/truncated journal, constrained capacity, saves/suspends/games and firmware-last publication passed");
    return 0;
}

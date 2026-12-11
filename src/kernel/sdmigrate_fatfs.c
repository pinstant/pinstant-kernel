/* Bounded file/partition backend for the migration transaction controller.
 * The USB key is the permanent recovery source until publication completes.
 * GPL-2.0-or-later. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdmigrate.h"
#include "storage.h"
#include "storage_int.h"
#include "sysdrive.h"
#include "sdpart.h"
#include "sdtest.h"
#include "pin_abi.h"
#include "../fatfs/diskio.h"
#ifndef STORAGE_HOST
#include "rng.h"
#include "loader.h"
#include "loader_int.h"
extern struct prog progs[];
#include "bgsched.h"
#include "appmgr.h"
#include "sysupdate.h"
#include "../net/remote.h"
#endif
#ifndef SDMIGRATE_SYS_SECTORS
#define SDMIGRATE_SYS_SECTORS SDTEST_SYS_SECTORS
#endif
#ifndef SDMIGRATE_SYS_CLUSTER
#define SDMIGRATE_SYS_CLUSTER 4096
#endif
#ifndef SDMIGRATE_DATA_CLUSTER
#define SDMIGRATE_DATA_CLUSTER 4096
#endif
#ifndef SDMIGRATE_MIN_GAMES_SECTORS
#define SDMIGRATE_MIN_GAMES_SECTORS (1ULL << 30 >> 9)
#endif
#define MAX_FILES 4096
#define PATH_BYTES 384
#define CHUNK 16384
#define RESERVE (16ULL << 20)
#define LIST_MAGIC 0x314c4d53u
#define DIRECTORY 0x100u
#define VERIFY_SOURCE 100u /* internal: verify original against the durable backup */
enum { REQUIRED, SNAPSHOT, GAME, SYSTEM, BOOT };
struct record { char path[PATH_BYTES]; uint64_t size; uint32_t kind, crc; };
struct list_header {
    uint32_t magic, version, count, flags, crc, games;
    struct sdmigrate_identity identity;
    uint64_t saves_bytes, suspend_bytes, games_bytes, system_bytes;
};
struct walker { DIR dir; size_t prefix; };
static struct {
    struct record *records;
    struct list_header header;
    struct walker walk[16]; int depth, scanning_system, scan_mode;
    char path[512];
    uint64_t costs[5], data_costs[5], system_bytes, last_pending, last_durable_ms;
    uint32_t key_cluster, data_cluster;
    uint32_t oversized;
    uint32_t source_seen, source_pending;
    int check_source;
    uint64_t max_backup_size;
    uint32_t cursor, count, lost_at_start, format_step;
    int resume_phase, loaded, claimed, mounted_target, copy_active, verify_active, finalizing;
    FIL list, source, target;
    uint32_t crc;
    uint64_t offset;
    uint8_t buffer[CHUNK];
    FATFS p1, p2;
} F;
#ifdef STORAGE_HOST
static uint64_t sequence;
#endif
static int apps_idle(int allow_background)
{
#ifndef STORAGE_HOST
    const char *id, *ids[SLOT_COUNT]; int slots[SLOT_COUNT], states[SLOT_COUNT];
    int front = loader_front(&id);
    struct pin_job_status job = { .size = sizeof job };
    if ((front >= 0 && front != SLOT_SHELL) || remote_busy() || sysupdate_migration_busy() ||
        appmgr_job(&job) || job.state == PIN_JOB_RUNNING) return 0;
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        if (allow_background && slot >= SLOT_BG0) continue;
        struct prog *p = &progs[slot];
        if (p->fds) for (int fd = 0; fd < PROG_MAX_FDS; fd++)
            if (p->fds[fd].used && (p->fds[fd].oflags & PIN_O_WRITE)) return 0;
    }
    int n = loader_behind(ids, slots, states, SLOT_COUNT);
    for (int k = 0; k < n; k++) if (slots[k] != SLOT_SHELL && !(allow_background && slots[k] >= SLOT_BG0)) return 0;
#else
    (void)allow_background;
#endif
    return 1;
}

static int add64(uint64_t *v, uint64_t n) { if (UINT64_MAX - *v < n) return -1; *v += n; return 0; }
static int mkdirs(const char *path)
{
    char p[512]; size_t n = strlen(path);
    if (n >= sizeof p) return -1;
    memcpy(p, path, n + 1);
    for (size_t i = 3; i <= n; i++) if (p[i] == '/' || !p[i]) {
        char c = p[i]; p[i] = 0; FRESULT r = f_mkdir(p); p[i] = c;
        if (r != FR_OK && r != FR_EXIST) return -1;
    }
    return 0;
}
static int identity(void *ctx, struct sdmigrate_identity *id)
{
    (void)ctx;
    const storage_dev_t *d = storage_dev();
    if (!d || !d->identity || !sysdrive_mounted() || sysdrive_on_sd() || !d->sectors()) return PIN_E_GONE;
    memset(id, 0, sizeof *id);
    if (d->identity(id->card)) return PIN_E_GONE;
    DWORD serial; char label[24];
    if (f_getlabel("1:", label, &serial) != FR_OK || strcmp(label, SYS_LABEL)) return PIN_E_GONE;
    memcpy(id->key, &serial, sizeof serial);
    id->generation = storage_generation(); id->sectors = d->sectors();
    storage_info_t info; storage_info(&info); memcpy(id->volume, info.volume_id, sizeof id->volume);
    return 0;
}
static int valid_path(const char *path)
{
    if (!memchr(path, 0, PATH_BYTES) || !*path || *path == '/' || strchr(path, ':') || strchr(path, '\\')) return 0;
    const char *p = path;
    while (*p) {
        const char *e = strchr(p, '/'); size_t n = e ? (size_t)(e - p) : strlen(p);
        if (!n || (n == 1 && *p == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return 0;
        p = e ? e + 1 : p + n;
    }
    return 1;
}
static unsigned category(const char *path, int system)
{
    if (system) return !strchr(path, '/') && !strncmp(path, "start", 5) && strstr(path, ".elf") ? BOOT : SYSTEM;
    if (!strncmp(path, "suspend", 7) && (!path[7] || path[7] == '/')) return SNAPSHOT;
    if ((!strncmp(path, "games", 5) && (!path[5] || path[5] == '/')) ||
        (!strncmp(path, "media", 5) && (!path[5] || path[5] == '/'))) return GAME;
    return REQUIRED;
}
static int selected(const struct record *r)
{
    unsigned kind = r->kind & ~DIRECTORY;
    if (kind == SNAPSHOT) return (F.header.flags & PIN_MIGRATION_INCLUDE_SUSPEND) != 0;
    if (kind == GAME) return (F.header.flags & PIN_MIGRATION_COPY_GAMES) != 0;
    return 1;
}
static uint32_t records_crc(void)
{
    uint32_t crc = 0;
    for (uint32_t i = 0; i < F.header.count; i++) {
        struct record r = F.records[i];
        /* System files remain on the USB key. Their per-copy size/CRC may
         * change on a resumed copy; backed-up user data is immutable. */
        if ((r.kind & ~DIRECTORY) >= SYSTEM) r.size = r.crc = 0;
        crc = sdmigrate_crc32(crc, &r, sizeof r);
    }
    return crc;
}
static void close_work(void)
{
    if (F.copy_active || F.verify_active) { f_close(&F.source); f_close(&F.target); }
    F.copy_active = F.verify_active = 0;
}
int sdmigrate_quiesce(int enable)
{
    if (enable && (!apps_idle(1) || !storage_migration_available())) return PIN_E_BUSY;
#ifndef STORAGE_HOST
    int r = bgsched_migration_quiesce(enable);
    if (r) return r;
#endif
    if (!enable) {
        close_work(); f_close(&F.list);
        for (int k = 0; k < 16; k++) f_closedir(&F.walk[k].dir);
        if (F.claimed) {
            f_mount(NULL, "2:", 0); f_mount(NULL, "0:", 0);
            F.mounted_target = F.claimed = 0;
            storage_card_reprobe();
        }
    }
    return 0;
}
static int walk_begin(int system)
{
    F.depth = 0; F.scanning_system = system;
    snprintf(F.path, sizeof F.path, "%s", system ? "1:" : "0:/pinstant");
    F.walk[0].prefix = strlen(F.path);
    return f_opendir(&F.walk[0].dir, F.path) == FR_OK ? 0 : -1;
}
static int skip(const char *relative, int system)
{
    if (system) return !strcmp(relative, "migrate") || !strcmp(relative, "System Volume Information") ||
        !strcmp(relative, "$RECYCLE.BIN") || !strcmp(relative, "system/logs") || !strcmp(relative, ".pinstant-migrate.part");
    return !strcmp(relative, "cache") || !strcmp(relative, "inbox") || !strcmp(relative, "trash");
}
static int walk_step(void)
{
    if (F.depth < 0) return 1;
    FILINFO fi;
    if (f_readdir(&F.walk[F.depth].dir, &fi) != FR_OK) return -1;
    if (!fi.fname[0]) {
        f_closedir(&F.walk[F.depth].dir);
        if (!F.depth) { F.depth = -1; return 1; }
        F.depth--; F.path[F.walk[F.depth].prefix] = 0; return 0;
    }
    size_t n = F.walk[F.depth].prefix, fn = strlen(fi.fname);
    if (n + fn + 2 > sizeof F.path) return -1;
    snprintf(F.path + n, sizeof F.path - n, "/%s", fi.fname);
    const char *relative = F.path + (F.scanning_system ? 3 : 12);
    if (skip(relative, F.scanning_system)) { F.path[n] = 0; return 0; }
    if (strlen(relative) >= PATH_BYTES || F.count >= MAX_FILES || !valid_path(relative)) return -1;
    struct record *r = &F.records[F.count++]; memset(r, 0, sizeof *r);
    strcpy(r->path, relative); r->size = fi.fattrib & AM_DIR ? 0 : (uint64_t)fi.fsize;
    unsigned kind = category(relative, F.scanning_system); r->kind = kind | (fi.fattrib & AM_DIR ? DIRECTORY : 0);
    if (kind < SYSTEM && r->size > F.max_backup_size) F.oversized |= 1u << kind;
    uint32_t unit = kind >= SYSTEM ? SDMIGRATE_SYS_CLUSTER : F.key_cluster;
    if (r->size > UINT64_MAX - unit - 4096) return -1;
    uint64_t allocated = (r->size + unit - 1) / unit * unit + 4096;
    if (r->kind & DIRECTORY) allocated += unit;
    if (add64(&F.costs[kind], allocated)) return -1;
    unit = F.data_cluster;
    if (r->size > UINT64_MAX - unit - 4096) return -1;
    allocated = (r->size + unit - 1) / unit * unit + 4096;
    if (r->kind & DIRECTORY) allocated += unit;
    if (add64(&F.data_costs[kind], allocated)) return -1;
    if (kind == GAME && (r->kind & DIRECTORY) && !strncmp(relative, "games/", 6) && !strchr(relative + 6, '/')) F.header.games++;
    if (fi.fattrib & AM_DIR) {
        if (F.depth == 15) return -1;
        F.depth++; F.walk[F.depth].prefix = strlen(F.path);
        if (f_opendir(&F.walk[F.depth].dir, F.path) != FR_OK) return -1;
    } else F.path[n] = 0;
    return 0;
}
static int free_bytes(const char *drive, uint64_t *out)
{
    DWORD clusters; FATFS *fs;
    if (f_getfree(drive, &clusters, &fs) != FR_OK) return -1;
    *out = (uint64_t)clusters * fs->csize * 512; return 0;
}
static int list_open(int write)
{
    if (mkdirs("1:/migrate") || mkdirs("1:/migrate/data")) return -1;
    return f_open(&F.list, "1:/migrate/list.bin", write ? FA_CREATE_ALWAYS | FA_WRITE : FA_READ) == FR_OK ? 0 : -1;
}
static int scan_work(void *ctx, int first, uint32_t options, struct pin_storage_migration *s)
{
    (void)ctx;
    if (first) {
        if (!apps_idle(0) || !storage_migration_available()) return PIN_E_BUSY;
        close_work(); F.cursor = F.count = 0; F.loaded = 0; F.scan_mode = 0;
        if (!F.records) F.records = calloc(MAX_FILES, sizeof *F.records);
        if (!F.records) return PIN_E_NOMEM;
        if (F.resume_phase) {
            if (list_open(0)) return PIN_E_IO;
            UINT br;
            if (f_read(&F.list, &F.header, sizeof F.header, &br) != FR_OK || br != sizeof F.header ||
                F.header.magic != LIST_MAGIC || F.header.version != 1 || F.header.count > MAX_FILES) return PIN_E_IO;
            struct sdmigrate_identity current;
            if (identity(NULL, &current) || memcmp(current.card, F.header.identity.card, 16) ||
                memcmp(current.key, F.header.identity.key, 16) || current.sectors != F.header.identity.sectors ||
                current.sectors != s->card_sectors || F.header.flags != s->selected_flags ||
                F.header.saves_bytes != s->saves_bytes || F.header.suspend_bytes != s->suspend_bytes ||
                F.header.games_bytes != s->games_bytes || F.header.games != s->games_total) return PIN_E_IO;
            F.scan_mode = 3;
        } else {
            memset(&F.header, 0, sizeof F.header); memset(F.costs, 0, sizeof F.costs); memset(F.data_costs, 0, sizeof F.data_costs); F.oversized = 0;
            F.header.magic = LIST_MAGIC; F.header.version = 1;
            if (identity(NULL, &F.header.identity) || storage_state() != CARD_READY || walk_begin(0)) return PIN_E_GONE;
            DWORD clusters; FATFS *keyfs;
            if (f_getfree("1:", &clusters, &keyfs) != FR_OK) return PIN_E_IO;
            F.key_cluster = keyfs->csize * 512;
            F.max_backup_size = keyfs->fs_type == FS_EXFAT ? UINT64_MAX : UINT32_MAX;
            uint64_t data_sectors = F.header.identity.sectors > SDTEST_ALIGN + SDMIGRATE_SYS_SECTORS ?
                F.header.identity.sectors - SDTEST_ALIGN - SDMIGRATE_SYS_SECTORS : 0;
            F.data_cluster = data_sectors * 512 > (32ULL << 30) ? 131072 : SDMIGRATE_DATA_CLUSTER;
            F.lost_at_start = sysdrive_write_lost();
        }
    }
    if (F.scan_mode == 3) {
        uint32_t n = F.header.count - F.cursor;
        if (n > CHUNK / sizeof(struct record)) n = CHUNK / sizeof(struct record);
        if (n) {
            UINT br; UINT bytes = n * sizeof(struct record);
            if (f_read(&F.list, F.records + F.cursor, bytes, &br) != FR_OK || br != bytes) return PIN_E_IO;
            for (uint32_t i = 0; i < n; i++) {
                struct record *r = &F.records[F.cursor + i];
                if (!valid_path(r->path) || (r->kind & ~(DIRECTORY | 7u)) || (r->kind & ~DIRECTORY) > BOOT) return PIN_E_IO;
            }
            F.cursor += n; return 0;
        }
        f_close(&F.list);
        if (F.header.flags != s->selected_flags || (F.resume_phase >= PIN_MIGRATION_VERIFY_BACKUP && F.header.crc != records_crc())) return PIN_E_IO;
        F.loaded = 1; return 1;
    }
    if (F.scan_mode < 2) {
        /* One directory entry per call: directory/FAT reads are bounded. */
        int r = walk_step(); if (r < 0) return PIN_E_IO;
        if (!r) return 0;
        if (!F.scanning_system) { if (walk_begin(1)) return PIN_E_IO; return 0; }
        uint64_t available, total = F.header.identity.sectors;
        if (total > UINT32_MAX || total <= SDTEST_ALIGN + SDMIGRATE_SYS_SECTORS + SDMIGRATE_MIN_GAMES_SECTORS ||
            free_bytes("1:", &available) || available <= RESERVE || F.costs[REQUIRED] > available - RESERVE || (F.oversized & (1u << REQUIRED))) return PIN_E_NOSPC;
        uint64_t data_capacity = (total - SDTEST_ALIGN - SDMIGRATE_SYS_SECTORS) * 512;
        uint64_t data_reserve = RESERVE + data_capacity / 100; /* FATs, bitmap, root and alignment */
        if (data_capacity <= data_reserve || F.data_costs[REQUIRED] > data_capacity - data_reserve ||
            F.costs[BOOT] > SDMIGRATE_SYS_SECTORS * 512 - RESERVE ||
            F.costs[SYSTEM] > SDMIGRATE_SYS_SECTORS * 512 - RESERVE - F.costs[BOOT]) return PIN_E_NOSPC;
        uint64_t budget = available - RESERVE;
        uint64_t data_budget = data_capacity - data_reserve - F.data_costs[REQUIRED];
        budget -= F.costs[REQUIRED];
        F.header.flags = options;
        if (!(options & PIN_MIGRATION_INCLUDE_SUSPEND) || F.costs[SNAPSHOT] > budget || F.data_costs[SNAPSHOT] > data_budget || (F.oversized & (1u << SNAPSHOT))) F.header.flags &= ~PIN_MIGRATION_INCLUDE_SUSPEND;
        else { budget -= F.costs[SNAPSHOT]; data_budget -= F.data_costs[SNAPSHOT]; }
        if (!(options & PIN_MIGRATION_COPY_GAMES) || F.costs[GAME] > budget || F.data_costs[GAME] > data_budget || (F.oversized & (1u << GAME))) F.header.flags &= ~PIN_MIGRATION_COPY_GAMES;
        F.header.count = F.count;
        F.header.saves_bytes = s->saves_bytes = F.costs[REQUIRED];
        F.header.suspend_bytes = s->suspend_bytes = F.costs[SNAPSHOT];
        F.header.games_bytes = s->games_bytes = F.costs[GAME];
        F.header.system_bytes = F.costs[SYSTEM] + F.costs[BOOT];
        s->backup_free = available; s->selected_flags = F.header.flags;
        s->games_total = F.header.games; s->games_selected = F.header.flags & PIN_MIGRATION_COPY_GAMES ? F.header.games : 0;
        s->bytes_total = F.header.saves_bytes + (F.header.flags & 1 ? F.header.suspend_bytes : 0) + (F.header.flags & 2 ? F.header.games_bytes : 0);
        snprintf(s->message, sizeof s->message, "Saves kept; snapshots %s; games %s. All other card files are erased.",
                 F.header.flags & 1 ? "kept" : "NOT kept", F.header.flags & 2 ? "copied" : "download again");
        if (list_open(1)) return PIN_E_IO;
        UINT bw;
        if (f_write(&F.list, &F.header, sizeof F.header, &bw) != FR_OK || bw != sizeof F.header) return PIN_E_IO;
        F.scan_mode = 2; F.cursor = 0;
        return 0;
    }
    uint32_t n = F.header.count - F.cursor;
    if (n > CHUNK / sizeof(struct record)) n = CHUNK / sizeof(struct record);
    if (n) {
        UINT bw; UINT bytes = n * sizeof(struct record);
        if (f_write(&F.list, F.records + F.cursor, bytes, &bw) != FR_OK || bw != bytes) return PIN_E_IO;
        F.cursor += n; return 0;
    }
    if (f_close(&F.list) != FR_OK) return PIN_E_IO;
    F.loaded = 1; return 1;
}
static int scan(void *ctx, int first, uint32_t options, struct pin_storage_migration *s)
{
    if (first) F.resume_phase = 0;
    return scan_work(ctx, first, options, s);
}
static int resume_scan(void *ctx, int first, uint32_t phase, struct pin_storage_migration *s)
{
    if (first) { F.resume_phase = (int)phase; F.lost_at_start = sysdrive_write_lost(); }
    return scan_work(ctx, first, s->requested_flags, s);
}
static int ready(void *ctx, int resume_phase, const struct pin_storage_migration *s)
{
    (void)ctx;
    if (!apps_idle(0) || !storage_migration_available()) return PIN_E_BUSY;
    F.resume_phase = resume_phase;
    if (!F.loaded && resume_phase) return 0; /* next sliced scan loads and validates the manifest */
    if (!F.loaded || F.header.flags != s->selected_flags) return PIN_E_IO;
    struct sdmigrate_identity current;
    if (identity(NULL, &current)) return PIN_E_GONE;
    F.check_source = resume_phase < PIN_MIGRATION_ERASE ||
        (F.header.identity.volume[0] && !memcmp(current.volume, F.header.identity.volume, sizeof current.volume));
    if (!resume_phase) {
        uint64_t available;
        if (storage_state() != CARD_READY || free_bytes("1:", &available) || available <= RESERVE || s->bytes_total > available - RESERVE) return PIN_E_NOSPC;
    }
    sysdrive_prefer_writes(1);
    return sysdrive_write_lost() == F.lost_at_start ? 0 : PIN_E_IO;
}
static int journal_read(void *ctx, unsigned slot, void *data, size_t n)
{
    (void)ctx; char path[64]; snprintf(path, sizeof path, "1:/migrate/journal%u.bin", slot);
    FIL f; FRESULT r = f_open(&f, path, FA_READ);
    if (r == FR_NO_FILE || r == FR_NO_PATH) return 1;
    if (r != FR_OK) return -1;
    /* A torn/truncated newest record is invalid data, not failure to read
     * the other slot. The controller can select the preceding CRC-valid one. */
    memset(data, 0, n);
    UINT br; r = f_read(&f, data, (UINT)n, &br); f_close(&f);
    return r == FR_OK ? 0 : -1;
}
static int journal_write(void *ctx, unsigned slot, const void *data, size_t n)
{
    (void)ctx; if (mkdirs("1:/migrate")) return -1;
    char path[64]; snprintf(path, sizeof path, "1:/migrate/journal%u.bin", slot);
    FIL f; if (f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return -1;
    UINT bw; FRESULT r = f_write(&f, data, (UINT)n, &bw); FRESULT close = f_close(&f);
    F.last_durable_ms = st_ms(); F.last_pending = UINT64_MAX;
    return r == FR_OK && close == FR_OK && bw == n ? 0 : -1;
}
static int durable(void *ctx)
{
    (void)ctx;
    if (sysdrive_write_lost() != F.lost_at_start) return -1;
    uint64_t pending = (uint64_t)sysdrive_write_pending() + storage_write_pending();
    if (!pending) return 1;
    if (pending != F.last_pending) { F.last_pending = pending; F.last_durable_ms = st_ms(); }
    return st_ms() - F.last_durable_ms > 5000 ? -1 : 0;
}
static uint64_t nonce(void *ctx)
{
    (void)ctx;
#ifndef STORAGE_HOST
    uint64_t random;
    return rng_read(&random, sizeof random) ? 0 : random;
#else
    uint64_t n = ++sequence ^ st_us();
    for (unsigned k = 0; k < 16; k++) n = (n ^ F.header.identity.card[k]) * 1099511628211ULL;
    return n ? n : ++sequence;
#endif
}
static int record_save(unsigned index)
{
    FIL f; UINT bw;
    if (f_open(&f, "1:/migrate/list.bin", FA_WRITE) != FR_OK) return -1;
    FRESULT r = f_lseek(&f, sizeof F.header + (FSIZE_t)index * sizeof(struct record));
    if (r == FR_OK) r = f_write(&f, &F.records[index], sizeof(struct record), &bw);
    FRESULT close = f_close(&f);
    return r == FR_OK && close == FR_OK && bw == sizeof(struct record) ? 0 : -1;
}
static int header_save(void)
{
    F.header.crc = records_crc();
    FIL f; UINT bw;
    if (f_open(&f, "1:/migrate/list.bin", FA_WRITE) != FR_OK) return -1;
    FRESULT r = f_write(&f, &F.header, sizeof F.header, &bw); FRESULT close = f_close(&f);
    return r == FR_OK && close == FR_OK && bw == sizeof F.header ? 0 : -1;
}
static void paths(const struct record *r, unsigned index, uint32_t phase, char *source, char *target, char *temp)
{
    unsigned kind = r->kind & ~DIRECTORY;
    if (phase == PIN_MIGRATION_BACKUP) {
        snprintf(source, 512, "0:/pinstant/%s", r->path); snprintf(target, 512, "1:/migrate/data/%08x", index);
        strcpy(temp, "1:/migrate/part.tmp");
    } else if (kind >= SYSTEM) {
        snprintf(source, 512, "1:/%s", r->path); snprintf(target, 512, "2:/%s", r->path);
        strcpy(temp, "2:/.pinstant-migrate.part");
    } else {
        snprintf(source, 512, "1:/migrate/data/%08x", index); snprintf(target, 512, "0:/pinstant/%s", r->path);
        strcpy(temp, "0:/.pinstant-migrate.part");
    }
}
static int copy_record(unsigned index, uint32_t phase, int verify)
{
    struct record *r = &F.records[index];
    char source[512], target[512], temp[512]; paths(r, index, phase, source, target, temp);
    if (r->kind & DIRECTORY) {
        if (verify && phase == PIN_MIGRATION_VERIFY_RESTORE) {
            FILINFO info;
            return f_stat(target, &info) == FR_OK && (info.fattrib & AM_DIR) ? 1 : PIN_E_IO;
        }
        if (phase != PIN_MIGRATION_BACKUP && !verify && mkdirs(target)) return PIN_E_IO;
        return 1;
    }
    if (!F.copy_active && !F.verify_active) {
        if (f_open(&F.source, verify ? (phase == PIN_MIGRATION_VERIFY_BACKUP ? source : target) : source, FA_READ) != FR_OK) return PIN_E_IO;
        if (phase == PIN_MIGRATION_VERIFY_BACKUP) { /* source is the numbered backup, not the old card */
            f_close(&F.source); snprintf(source, sizeof source, "1:/migrate/data/%08x", index);
            if (f_open(&F.source, source, FA_READ) != FR_OK) return PIN_E_IO;
        }
        if ((r->kind & ~DIRECTORY) >= SYSTEM && !verify) r->size = f_size(&F.source);
        if (f_size(&F.source) != r->size) { f_close(&F.source); return PIN_E_IO; }
        /* Reclaim an earlier completed destination before restarting a
         * phase. The durable source is on the other drive; retaining both
         * the old destination and a full temporary copy could exhaust an
         * otherwise valid near-capacity recovery plan. */
        if (!verify) {
            FRESULT gone = f_unlink(target);
            if (gone != FR_OK && gone != FR_NO_FILE && gone != FR_NO_PATH) { f_close(&F.source); return PIN_E_IO; }
        }
        if (!verify && f_open(&F.target, temp, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) { f_close(&F.source); return PIN_E_IO; }
        F.offset = F.crc = 0; F.copy_active = !verify; F.verify_active = verify;
    }
    UINT br, bw;
    if (f_read(&F.source, F.buffer, sizeof F.buffer, &br) != FR_OK) { close_work(); return PIN_E_IO; }
    if (br) {
        F.crc = sdmigrate_crc32(F.crc, F.buffer, br); F.offset += br;
        if (!verify && (f_write(&F.target, F.buffer, br, &bw) != FR_OK || bw != br)) { close_work(); return PIN_E_IO; }
        return 0;
    }
    if (f_close(&F.source) != FR_OK) { close_work(); return PIN_E_IO; }
    if (verify) {
        F.verify_active = 0;
        return F.offset == r->size && F.crc == r->crc ? 1 : PIN_E_IO;
    }
    if (f_close(&F.target) != FR_OK) { F.copy_active = 0; return PIN_E_IO; }
    F.copy_active = 0;
    f_unlink(target);
    if (f_rename(temp, target) != FR_OK) return PIN_E_IO;
    if (phase == PIN_MIGRATION_BACKUP || (r->kind & ~DIRECTORY) >= SYSTEM) {
        r->crc = F.crc;
        return record_save(index) ? PIN_E_IO : 1;
    }
    /* A restore may never redefine the verified backup's expected CRC. */
    return F.crc == r->crc ? 1 : PIN_E_IO;
}
static int claim(void)
{
    if (F.claimed) return 0;
    if (storage_card_release()) return -1;
    F.claimed = 1; return 0;
}
static int verify_source_step(void)
{
    if (F.source_pending) {
        int r = copy_record(F.source_pending - 1, VERIFY_SOURCE, 1);
        if (r > 0) F.source_pending = 0;
        return r < 0 ? r : 0;
    }
    if (F.depth < 0) {
        uint32_t expected = 0;
        for (uint32_t i = 0; i < F.header.count; i++)
            if ((F.records[i].kind & ~DIRECTORY) < SYSTEM && selected(&F.records[i])) expected++;
        return F.source_seen == expected ? 1 : PIN_E_IO;
    }
    FILINFO fi;
    if (f_readdir(&F.walk[F.depth].dir, &fi) != FR_OK) return PIN_E_IO;
    if (!fi.fname[0]) {
        f_closedir(&F.walk[F.depth].dir);
        if (!F.depth) F.depth = -1;
        else { F.depth--; F.path[F.walk[F.depth].prefix] = 0; }
        return 0;
    }
    size_t n = F.walk[F.depth].prefix;
    if (n + strlen(fi.fname) + 2 > sizeof F.path) return PIN_E_IO;
    snprintf(F.path + n, sizeof F.path - n, "/%s", fi.fname);
    const char *relative = F.path + 12;
    unsigned kind = category(relative, 0);
    if (skip(relative, 0) || (kind == GAME && !(F.header.flags & 2)) || (kind == SNAPSHOT && !(F.header.flags & 1))) { F.path[n] = 0; return 0; }
    uint32_t i;
    for (i = 0; i < F.header.count; i++) if ((F.records[i].kind & ~DIRECTORY) < SYSTEM && !strcmp(F.records[i].path, relative)) break;
    if (i == F.header.count || F.records[i].kind != (kind | (fi.fattrib & AM_DIR ? DIRECTORY : 0)) ||
        F.records[i].size != (fi.fattrib & AM_DIR ? 0 : (uint64_t)fi.fsize)) return PIN_E_IO;
    F.source_seen++;
    if (fi.fattrib & AM_DIR) {
        if (F.depth == 15) return PIN_E_IO;
        F.depth++; F.walk[F.depth].prefix = strlen(F.path);
        if (f_opendir(&F.walk[F.depth].dir, F.path) != FR_OK) return PIN_E_IO;
    } else { F.path[n] = 0; F.source_pending = i + 1; }
    return 0;
}
static void put32(uint8_t *p, uint32_t n) { for (unsigned k = 0; k < 4; k++) p[k] = (uint8_t)(n >> (k * 8)); }
static int erase(void)
{
    if (claim()) return PIN_E_BUSY;
    uint8_t b[512] = {0}; uint64_t total = F.header.identity.sectors;
    uint64_t second = SDTEST_ALIGN + SDMIGRATE_SYS_SECTORS, length = (total - second) / SDTEST_ALIGN * SDTEST_ALIGN;
    for (int k = 0; k < 2; k++) {
        uint8_t *e = b + 446 + k * 16; e[0] = k ? 0 : 0x80; e[4] = 0x0c;
        e[1] = e[5] = 0xfe; e[2] = e[3] = e[6] = e[7] = 0xff;
        put32(e + 8, (uint32_t)(k ? second : SDTEST_ALIGN)); put32(e + 12, (uint32_t)(k ? length : SDMIGRATE_SYS_SECTORS));
    }
    b[510] = 0x55; b[511] = 0xaa;
    if (disk_write(SDPART_PD_SDSYS, b, 0, 1) != RES_OK) return PIN_E_IO;
    memset(b, 0, sizeof b);
    if (disk_write(SDPART_PD_SDSYS, b, SDTEST_ALIGN, 1) != RES_OK || disk_write(SDPART_PD_SDSYS, b, second, 1) != RES_OK) return PIN_E_IO;
    VolToPart[0].pd = SDPART_PD_CARD; VolToPart[0].pt = 2;
    VolToPart[2].pd = SDPART_PD_SDSYS; VolToPart[2].pt = 1;
    return 1;
}
static int mount_target(void)
{
    if (F.mounted_target) return 0;
    if (claim()) return -1;
    VolToPart[0].pd = SDPART_PD_CARD; VolToPart[0].pt = 2;
    VolToPart[2].pd = SDPART_PD_SDSYS; VolToPart[2].pt = 1;
    if (f_mount(&F.p1, "2:", 1) != FR_OK || f_mount(&F.p2, "0:", 1) != FR_OK) return -1;
    char label[24]; DWORD serial;
    if (f_getlabel("2:", label, &serial) != FR_OK || strcmp(label, SYS_LABEL)) return -1;
    F.mounted_target = 1; return 0;
}
static int format(void)
{
    if (claim()) return PIN_E_BUSY;
    VolToPart[0].pd = SDPART_PD_CARD; VolToPart[0].pt = 2;
    VolToPart[2].pd = SDPART_PD_SDSYS; VolToPart[2].pt = 1;
    MKFS_PARM opt = { .fmt = FM_FAT32, .n_fat = 2, .au_size = SDMIGRATE_SYS_CLUSTER };
    void *work = malloc(65536); if (!work) return PIN_E_NOMEM;
    FRESULT r;
    if (!F.format_step) r = f_mkfs("2:", &opt, work, 65536);
    else {
        opt.au_size = SDMIGRATE_DATA_CLUSTER;
        uint64_t bytes = (F.header.identity.sectors - SDTEST_ALIGN - SDMIGRATE_SYS_SECTORS) * 512;
        if (bytes > (32ULL << 30)) { opt.fmt = FM_EXFAT; opt.n_fat = 1; opt.au_size = 131072; }
        r = f_mkfs("0:", &opt, work, 65536);
    }
    free(work); if (r != FR_OK) return PIN_E_IO;
    if (!F.format_step++) {
        if (f_mount(&F.p1, "2:", 1) != FR_OK || f_setlabel("2:" SYS_LABEL) != FR_OK) return PIN_E_IO;
        f_mount(NULL, "2:", 0); return 0;
    }
    if (mount_target() || f_setlabel("0:PINSTANT") != FR_OK) return PIN_E_IO;
    return 1;
}
static int step(void *ctx, uint32_t phase, int first, struct pin_storage_migration *s)
{
    (void)ctx;
    if (first) { close_work(); F.cursor = 0; F.format_step = 0; F.finalizing = 0; }
    if (phase == PIN_MIGRATION_ERASE) return erase();
    if (phase == PIN_MIGRATION_FORMAT) return format();
    if (phase >= PIN_MIGRATION_COPY_SYSTEM && mount_target()) return PIN_E_IO;
    while (F.cursor < F.header.count) {
        struct record *r = &F.records[F.cursor]; unsigned kind = r->kind & ~DIRECTORY;
        int include = selected(r);
        if (phase == PIN_MIGRATION_BACKUP || phase == PIN_MIGRATION_VERIFY_BACKUP) include &= kind < SYSTEM;
        else if (phase == PIN_MIGRATION_COPY_SYSTEM) include = kind == SYSTEM;
        else if (phase == PIN_MIGRATION_RESTORE) include &= kind < SYSTEM;
        else if (phase == PIN_MIGRATION_VERIFY_RESTORE) include &= kind != BOOT;
        else if (phase == PIN_MIGRATION_PUBLISH) include = kind == BOOT;
        if (!include) { F.cursor++; continue; }
        int rcode = copy_record(F.cursor, phase, phase == PIN_MIGRATION_VERIFY_BACKUP || phase == PIN_MIGRATION_VERIFY_RESTORE);
        if (rcode < 0) return rcode;
        if (rcode) F.cursor++;
        s->progress = phase * 80 + (F.header.count ? F.cursor * 70 / F.header.count : 0);
        return 0;
    }
    if (phase == PIN_MIGRATION_BACKUP && !F.finalizing++) return header_save() ? PIN_E_IO : 0;
    if (phase == PIN_MIGRATION_VERIFY_BACKUP && F.check_source) {
        if (!F.finalizing++) {
            F.source_seen = F.source_pending = 0;
            if (walk_begin(0)) return PIN_E_IO;
            return 0;
        }
        return verify_source_step();
    }
    if (phase == PIN_MIGRATION_PUBLISH && !F.finalizing++) {
        static const char marker[] = "{\"format\":1,\"migrated\":true}\n";
        if (st_write_atomic("1:/system/migrated.json", marker, sizeof marker - 1)) return PIN_E_IO;
        return 0;
    }
    if (phase == PIN_MIGRATION_PUBLISH) {
        int d = durable(NULL);
        if (d < 0) return PIN_E_IO;
        if (!d) return 0;
        f_mount(NULL, "2:", 0); f_mount(NULL, "0:", 0); F.mounted_target = 0;
        storage_card_reprobe(); F.claimed = 0; sysdrive_prefer_writes(0);
    }
    return 1;
}
void sdmigrate_kernel_init(void)
{
    static const struct sdmigrate_ops ops = { identity, scan, ready, step, journal_read, journal_write, durable, nonce, resume_scan };
    /* Real boot starts from zeroed BSS. This also lets host image tests model
     * that reset without flushing open FatFs objects after a simulated cut. */
    free(F.records); memset(&F, 0, sizeof F);
    sdmigrate_init(&ops, NULL);
}

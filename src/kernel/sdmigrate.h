/* Transaction controller for key -> SD migration. GPL-2.0-or-later. */
#ifndef SDMIGRATE_H
#define SDMIGRATE_H
#include "storage_migration_abi.h"
#include <stddef.h>
struct sdmigrate_identity {
    uint8_t card[16], key[16];
    uint64_t sectors;
    uint32_t generation;
    char volume[40];
};
/* Backend operations are bounded, restartable units. No phase may destroy
 * source data except ERASE/FORMAT, and no phase writes USB boot/system files.
 * A successful verify must read durable media, not a stale writeback cache.
 * first=1 restarts a phase after a power cut; copy/verify must be idempotent. */
struct sdmigrate_ops {
    int (*identity)(void *ctx, struct sdmigrate_identity *out);
    int (*scan)(void *ctx, int first, uint32_t options, struct pin_storage_migration *status);
    int (*ready)(void *ctx, int resume, const struct pin_storage_migration *status);
    int (*step)(void *ctx, uint32_t phase, int first, struct pin_storage_migration *status);
    int (*journal_read)(void *ctx, unsigned slot, void *data, size_t size); /* 0 read, 1 absent, <0 I/O */
    int (*journal_write)(void *ctx, unsigned slot, const void *data, size_t size);
    int (*durable)(void *ctx); /* 1 all prior writes durable, 0 pending, <0 failed */
    uint64_t (*nonce)(void *ctx);
    int (*resume_scan)(void *ctx, int first, uint32_t phase, struct pin_storage_migration *status);
};
void sdmigrate_init(const struct sdmigrate_ops *ops, void *ctx);
int sdmigrate_plan(uint32_t options, struct pin_storage_migration *out);
int sdmigrate_start(uint64_t token, uint32_t selected_flags);
int sdmigrate_status(struct pin_storage_migration *out);
void sdmigrate_poll(void); /* one bounded backend unit, called from storage_poll */
int sdmigrate_active(void);
void sdmigrate_kernel_init(void);
uint32_t sdmigrate_crc32(uint32_t crc, const void *data, size_t n);
#endif

/* rc13 storage migration wire contract. Append-only. SPDX-License-Identifier: MIT */
#ifndef STORAGE_MIGRATION_ABI_H
#define STORAGE_MIGRATION_ABI_H
#include <stdint.h>
#ifndef PIN_STORAGE_MIGRATION_DEFINED
#define PIN_STORAGE_MIGRATION_DEFINED 1
#define PIN_MIGRATION_INCLUDE_SUSPEND 1u
#define PIN_MIGRATION_COPY_GAMES 2u
#define PIN_MIGRATION_CANCEL 0x80000000u /* plan only, alone; scan/review only */
enum {
    PIN_MIGRATION_IDLE, PIN_MIGRATION_SCANNING, PIN_MIGRATION_READY,
    PIN_MIGRATION_BACKUP, PIN_MIGRATION_VERIFY_BACKUP, PIN_MIGRATION_ERASE,
    PIN_MIGRATION_FORMAT, PIN_MIGRATION_COPY_SYSTEM, PIN_MIGRATION_RESTORE,
    PIN_MIGRATION_VERIFY_RESTORE, PIN_MIGRATION_PUBLISH, PIN_MIGRATION_DONE,
    PIN_MIGRATION_ERROR, PIN_MIGRATION_NEEDS_RESUME
};
struct pin_storage_migration {
    uint32_t size, state, requested_flags, selected_flags;
    uint64_t confirm_token, card_sectors, backup_free, saves_bytes, suspend_bytes,
             games_bytes, bytes_done, bytes_total;
    uint32_t progress;
    int32_t error;
    char message[96];
    uint32_t games_total, games_selected;
    uint32_t reserved[6];
};
_Static_assert(sizeof(struct pin_storage_migration) == 216, "rc13 migration status size");
#endif
/* Appended ABI entries 146..148, after rc12 media_session_*:
 * int storage_migration_plan(uint32_t options, struct pin_storage_migration *out);
 * int storage_migration_start(uint64_t confirm_token, uint32_t selected_flags);
 * int storage_migration_status(struct pin_storage_migration *out);
 * Privileges: storage.all AND system. plan begins a non-destructive sliced scan;
 * poll status, never repeat plan while active. start must echo READY's exact
 * token/selected_flags, consumes it once, and rechecks key/card identity and space.
 * Resume after a reboot requires a fresh user confirmation, never automatic erase.
 */
#endif

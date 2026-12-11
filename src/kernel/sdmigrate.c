/* Power-loss-safe phase controller. GPL-2.0-or-later. */
#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include "sdmigrate.h"
#include "pin_abi.h"
#define JOURNAL_MAGIC 0x324d4453u
#define OPTIONS (PIN_MIGRATION_INCLUDE_SUSPEND | PIN_MIGRATION_COPY_GAMES)
int sdmigrate_quiesce(int enable) __attribute__((weak));
struct journal {
    uint32_t magic, version;
    uint64_t sequence;
    struct sdmigrate_identity identity;
    struct pin_storage_migration status;
    uint32_t resume_after;
    uint8_t reserved[128];
    uint32_t crc;
};
static struct {
    struct sdmigrate_ops ops;
    void *ctx;
    struct pin_storage_migration status;
    struct sdmigrate_identity identity;
    uint64_t sequence;
    uint32_t resume_phase, resume_after;
    int initialized, first, waiting, resume, journal_bad;
} M;
uint32_t sdmigrate_crc32(uint32_t crc, const void *data, size_t n)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (n--) { crc ^= *p++; for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u))); }
    return ~crc;
}
static void fail(int error, const char *message)
{
    M.status.state = PIN_MIGRATION_ERROR; M.status.confirm_token = 0;
    M.status.error = error < 0 ? error : PIN_E_IO;
    snprintf(M.status.message, sizeof M.status.message, "%s", message);
    M.waiting = 0;
    M.initialized = 0; /* a fresh plan reloads the last durable recovery phase */
    if (sdmigrate_quiesce) sdmigrate_quiesce(0);
}
void sdmigrate_init(const struct sdmigrate_ops *ops, void *ctx)
{
    memset(&M, 0, sizeof M);
    if (ops) M.ops = *ops;
    M.ctx = ctx; M.status.size = sizeof M.status;
}
static int same_card(const struct sdmigrate_identity *a, const struct sdmigrate_identity *b, int erased)
{
    return !memcmp(a->card, b->card, sizeof a->card) && !memcmp(a->key, b->key, sizeof a->key) &&
           a->sectors == b->sectors && (erased || !memcmp(a->volume, b->volume, sizeof a->volume));
}
static int load_journal(void)
{
    struct journal best; int valid = 0, present = 0;
    memset(&best, 0, sizeof best);
    for (unsigned slot = 0; slot < 2; slot++) {
        struct journal j;
        int r = M.ops.journal_read(M.ctx, slot, &j, sizeof j);
        if (r < 0) return PIN_E_IO;
        if (r) continue;
        present = 1;
        if (j.magic != JOURNAL_MAGIC || j.version != 1 || j.status.size != sizeof j.status ||
            j.crc != sdmigrate_crc32(0, &j, offsetof(struct journal, crc)) ||
            j.status.state < PIN_MIGRATION_BACKUP || j.status.state > PIN_MIGRATION_DONE ||
            (j.status.selected_flags & ~OPTIONS)) continue;
        if (!valid || j.sequence > best.sequence) { best = j; valid = 1; }
    }
    if (!valid) return present ? PIN_E_IO : 0;
    M.sequence = best.sequence;
    if (best.status.state == PIN_MIGRATION_DONE) return 0;
    M.status = best.status; M.status.state = PIN_MIGRATION_NEEDS_RESUME; M.status.confirm_token = 0;
    M.identity = best.identity; M.resume_phase = best.status.state; M.resume_after = best.resume_after;
    M.resume = 1;
    return 1;
}
static void journal_save(void)
{
    struct journal j;
    memset(&j, 0, sizeof j);
    j.magic = JOURNAL_MAGIC; j.version = 1; j.sequence = ++M.sequence;
    j.identity = M.identity; j.status = M.status; j.status.confirm_token = 0; j.resume_after = M.resume_after;
    j.crc = sdmigrate_crc32(0, &j, offsetof(struct journal, crc));
    if (M.ops.journal_write(M.ctx, (unsigned)(j.sequence & 1u), &j, sizeof j)) { fail(PIN_E_IO, "Migration journal could not be written"); return; }
    M.first = 1; M.waiting = 1;
}
int sdmigrate_status(struct pin_storage_migration *out)
{
    if (!out || out->size < sizeof *out) return PIN_E_INVAL;
    *out = M.status;
    if (M.waiting && out->state == PIN_MIGRATION_DONE) {
        out->state = PIN_MIGRATION_PUBLISH; out->progress = 990;
        snprintf(out->message, sizeof out->message, "Finishing the durable migration journal...");
    }
    return 0;
}
int sdmigrate_active(void)
{
    return M.status.state == PIN_MIGRATION_SCANNING ||
           (M.status.state >= PIN_MIGRATION_BACKUP && M.status.state <= PIN_MIGRATION_PUBLISH) || M.waiting;
}
int sdmigrate_plan(uint32_t options, struct pin_storage_migration *out)
{
    if (options == PIN_MIGRATION_CANCEL) {
        if (!out || out->size < sizeof *out) return PIN_E_INVAL;
        if (M.waiting || (M.status.state >= PIN_MIGRATION_BACKUP && M.status.state <= PIN_MIGRATION_PUBLISH)) return PIN_E_BUSY;
        M.status.confirm_token = 0; M.status.state = PIN_MIGRATION_IDLE;
        if (sdmigrate_quiesce) sdmigrate_quiesce(0);
        return sdmigrate_status(out);
    }
    if (!out || out->size < sizeof *out || (options & ~OPTIONS)) return PIN_E_INVAL;
    if (!M.ops.identity || !M.ops.scan || !M.ops.ready || !M.ops.step || !M.ops.journal_read ||
        !M.ops.journal_write || !M.ops.durable || !M.ops.nonce) return PIN_E_NOSYS;
    if (sdmigrate_active()) return PIN_E_BUSY;
    if (M.journal_bad) return sdmigrate_status(out);
    if (!M.initialized) {
        M.initialized = 1;
        int r = load_journal();
        if (r < 0) { M.journal_bad = 1; fail(r, "Migration journal is damaged; keep the USB key for recovery"); return sdmigrate_status(out); }
    }
    struct sdmigrate_identity current;
    if (M.ops.identity(M.ctx, &current)) { fail(PIN_E_GONE, "The system key and original SD card are required"); return sdmigrate_status(out); }
    if (sdmigrate_quiesce) { int r = sdmigrate_quiesce(1); if (r) return r; }
    if (M.resume) {
        if (!same_card(&M.identity, &current, M.resume_phase >= PIN_MIGRATION_ERASE || M.resume_after >= PIN_MIGRATION_ERASE)) {
            fail(PIN_E_GONE, "This is not the original migration card and system key"); return sdmigrate_status(out);
        }
        M.identity.generation = current.generation;
        if (M.ops.resume_scan) {
            M.status.state = PIN_MIGRATION_SCANNING; M.first = 1;
            snprintf(M.status.message, sizeof M.status.message, "Checking the interrupted migration backup; nothing will be erased");
            return sdmigrate_status(out);
        }
        M.status.state = PIN_MIGRATION_READY;
        snprintf(M.status.message, sizeof M.status.message, "Resume this interrupted migration; keep the USB key connected");
        if (M.ops.ready(M.ctx, 1, &M.status)) { fail(PIN_E_IO, "Verified migration backups are unavailable"); return sdmigrate_status(out); }
        M.status.confirm_token = M.ops.nonce(M.ctx);
        if (!M.status.confirm_token) { fail(PIN_E_IO, "Could not prepare a fresh confirmation"); return sdmigrate_status(out); }
        return sdmigrate_status(out);
    }
    memset(&M.status, 0, sizeof M.status); M.status.size = sizeof M.status;
    M.identity = current; M.status.card_sectors = current.sectors;
    M.status.requested_flags = options; M.status.selected_flags = options;
    M.status.state = PIN_MIGRATION_SCANNING; M.first = 1;
    snprintf(M.status.message, sizeof M.status.message, "Checking backups and available space; nothing will be erased");
    return sdmigrate_status(out);
}
int sdmigrate_start(uint64_t token, uint32_t flags)
{
    if (M.status.state != PIN_MIGRATION_READY || !token || token != M.status.confirm_token || flags != M.status.selected_flags) return PIN_E_INVAL;
    M.status.confirm_token = 0; /* consumed exactly once, even if revalidation fails */
    struct sdmigrate_identity current;
    if (M.ops.identity(M.ctx, &current) || !same_card(&M.identity, &current, M.resume && (M.resume_phase >= PIN_MIGRATION_ERASE || M.resume_after >= PIN_MIGRATION_ERASE)) ||
        current.generation != M.identity.generation) { fail(PIN_E_GONE, "The card changed after confirmation was prepared"); return PIN_E_GONE; }
    int r = M.ops.ready(M.ctx, M.resume ? (M.resume_after ? M.resume_after : M.resume_phase) : 0, &M.status);
    if (r) { fail(r, "Available space or the verified backup changed"); return r < 0 ? r : PIN_E_IO; }
    if (M.resume && M.resume_phase >= PIN_MIGRATION_ERASE) {
        M.resume_after = M.resume_phase == PIN_MIGRATION_VERIFY_BACKUP ? M.resume_after : M.resume_phase;
        if (M.resume_after == PIN_MIGRATION_PUBLISH) M.resume_after = PIN_MIGRATION_VERIFY_RESTORE;
        M.status.state = PIN_MIGRATION_VERIFY_BACKUP;
    } else M.status.state = M.resume ? M.resume_phase : PIN_MIGRATION_BACKUP;
    M.status.error = 0;
    journal_save();
    return M.status.state == PIN_MIGRATION_ERROR ? M.status.error : 0;
}
void sdmigrate_poll(void)
{
    if (M.waiting) {
        int r = M.ops.durable(M.ctx);
        if (r < 0) fail(PIN_E_IO, "Writes did not reach durable storage; migration stopped");
        else if (r) { M.waiting = 0; if (M.status.state == PIN_MIGRATION_DONE && sdmigrate_quiesce) sdmigrate_quiesce(0); }
        return;
    }
    if (M.status.state == PIN_MIGRATION_SCANNING) {
        uint32_t phase = M.resume_after >= PIN_MIGRATION_ERASE ? M.resume_after : M.resume_phase;
        int r = M.resume && M.ops.resume_scan ? M.ops.resume_scan(M.ctx, M.first, phase, &M.status)
                                            : M.ops.scan(M.ctx, M.first, M.status.requested_flags, &M.status);
        M.first = 0;
        if (r < 0) fail(r, "Not enough safe backup space, or a source could not be read");
        else if (r) {
            if (M.status.selected_flags & ~M.status.requested_flags) { fail(PIN_E_INVAL, "Invalid migration plan"); return; }
            M.status.state = PIN_MIGRATION_READY; M.status.progress = 0;
            M.status.confirm_token = M.ops.nonce(M.ctx);
            if (!M.status.confirm_token) fail(PIN_E_IO, "Could not prepare a confirmation token");
        }
        return;
    }
    if (M.status.state < PIN_MIGRATION_BACKUP || M.status.state >= PIN_MIGRATION_DONE) return;
    struct sdmigrate_identity current;
    if (M.ops.identity(M.ctx, &current) || !same_card(&M.identity, &current, M.status.state >= PIN_MIGRATION_ERASE || M.resume_after >= PIN_MIGRATION_ERASE)) {
        fail(PIN_E_GONE, "The migration card or system key was removed"); return;
    }
    int r = M.ops.step(M.ctx, M.status.state, M.first, &M.status); M.first = 0;
    if (r < 0) { fail(r, "Migration stopped safely; keep the USB key and resume after checking it"); return; }
    if (!r) return;
    /* Each next phase is journaled AND flushed before its first operation. */
    if (M.status.state == PIN_MIGRATION_VERIFY_BACKUP && M.resume_after >= PIN_MIGRATION_ERASE) {
        M.status.state = M.resume_after; M.resume_after = 0;
    } else M.status.state++;
    if (M.status.state == PIN_MIGRATION_DONE) {
        M.resume = 0; M.resume_phase = M.resume_after = 0;
        M.status.progress = 1000;
        snprintf(M.status.message, sizeof M.status.message, "System and saved data copied. Power off before unplugging the USB key.");
    }
    journal_save();
}

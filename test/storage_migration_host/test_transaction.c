/* Transaction-controller crash tests on file-backed sector images.
 * These test ordering/identity/journals, not the still-separate FatFs backend.
 * GPL-2.0-or-later. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdmigrate.h"
#include "pin_abi.h"
enum { IMAGE = 262144, DATA = 65536, BYTES = 16384, BACKUP = 131072, JOURNAL = 32768, SLOT = 2048 };
static unsigned char original[BYTES], firmware[512];
struct env {
    FILE *key, *card;
    unsigned char pending[SLOT];
    size_t pending_len;
    unsigned pending_slot;
    int delay, erased, backup_verified, restored_verified, erase_calls, present;
    uint32_t generation;
    uint64_t nonce;
    unsigned char cid;
};
static void put(FILE *f, long at, const void *data, size_t n)
{ assert(!fseek(f, at, SEEK_SET)); assert(fwrite(data, 1, n, f) == n); assert(!fflush(f)); }
static void get(FILE *f, long at, void *data, size_t n)
{ assert(!fseek(f, at, SEEK_SET)); assert(fread(data, 1, n, f) == n); }
static int identity(void *p, struct sdmigrate_identity *id)
{
    struct env *e = p;
    if (!e->present) return -1;
    memset(id, 0, sizeof *id); id->card[0] = e->cid; id->key[0] = 42;
    id->generation = e->generation; id->sectors = IMAGE / 512;
    strcpy(id->volume, e->erased ? "new-volume" : "original-volume");
    return 0;
}
static int scan(void *p, int first, uint32_t flags, struct pin_storage_migration *s)
{
    (void)p; (void)first;
    s->saves_bytes = BYTES; s->backup_free = IMAGE - BACKUP;
    s->bytes_total = BYTES * 2; s->selected_flags = flags;
    return 1;
}
static int ready(void *p, int resume, const struct pin_storage_migration *s)
{
    (void)s;
    struct env *e = p;
    if (resume && e->erased) {
        unsigned char b[BYTES]; get(e->key, BACKUP, b, sizeof b);
        if (memcmp(b, original, sizeof b)) return PIN_E_IO;
    }
    return 0;
}
static int step(void *p, uint32_t phase, int first, struct pin_storage_migration *s)
{
    struct env *e = p; (void)first;
    unsigned char b[BYTES];
    switch (phase) {
    case PIN_MIGRATION_BACKUP:
        get(e->card, DATA, b, sizeof b); put(e->key, BACKUP, b, sizeof b); break;
    case PIN_MIGRATION_VERIFY_BACKUP:
        get(e->key, BACKUP, b, sizeof b); if (memcmp(b, original, sizeof b)) return PIN_E_IO;
        e->backup_verified = 1; break;
    case PIN_MIGRATION_ERASE:
        assert(e->backup_verified && !e->pending_len);
        memset(b, 0, sizeof b); put(e->card, DATA, b, sizeof b); e->erased = 1; e->erase_calls++; break;
    case PIN_MIGRATION_FORMAT: break;
    case PIN_MIGRATION_COPY_SYSTEM: put(e->card, 512, firmware, sizeof firmware); break;
    case PIN_MIGRATION_RESTORE:
        get(e->key, BACKUP, b, sizeof b); put(e->card, DATA, b, sizeof b); break;
    case PIN_MIGRATION_VERIFY_RESTORE:
        get(e->card, DATA, b, sizeof b); if (memcmp(b, original, sizeof b)) return PIN_E_IO;
        e->restored_verified = 1; break;
    case PIN_MIGRATION_PUBLISH:
        assert(e->restored_verified);
        put(e->card, 0, "BOOTABLE", 8); break;
    default: assert(0);
    }
    s->progress = phase * 90;
    return 1;
}
static int journal_read(void *p, unsigned slot, void *data, size_t n)
{
    struct env *e = p; assert(n <= SLOT);
    get(e->key, JOURNAL + (long)slot * SLOT, data, n);
    unsigned char *b = data; int any = 0;
    for (size_t i = 0; i < n; i++) any |= b[i];
    return any ? 0 : 1;
}
static int journal_write(void *p, unsigned slot, const void *data, size_t n)
{
    struct env *e = p; assert(!e->pending_len && n <= SLOT);
    memcpy(e->pending, data, n); e->pending_len = n; e->pending_slot = slot; e->delay = 2;
    return 0;
}
static int durable(void *p)
{
    struct env *e = p;
    if (!e->pending_len) return 1;
    if (e->delay--) return 0;
    put(e->key, JOURNAL + (long)e->pending_slot * SLOT, e->pending, e->pending_len); e->pending_len = 0;
    return 1;
}
static uint64_t nonce(void *p) { return ++((struct env *)p)->nonce; }
static const struct sdmigrate_ops ops = { identity, scan, ready, step, journal_read, journal_write, durable, nonce, NULL };
static struct pin_storage_migration status(void)
{ struct pin_storage_migration s = { .size = sizeof s }; assert(!sdmigrate_status(&s)); return s; }
static void fresh(struct env *e, const char *dir)
{
    memset(e, 0, sizeof *e); e->present = 1; e->cid = 7; e->generation = 1; e->nonce = 100;
    char path[1024]; snprintf(path, sizeof path, "%s/key.img", dir); e->key = fopen(path, "w+b"); assert(e->key);
    snprintf(path, sizeof path, "%s/card.img", dir); e->card = fopen(path, "w+b"); assert(e->card);
    unsigned char zero[4096] = {0};
    for (int k = 0; k < IMAGE / 4096; k++) { put(e->key, k * 4096, zero, sizeof zero); put(e->card, k * 4096, zero, sizeof zero); }
    put(e->key, 0, firmware, sizeof firmware); put(e->card, DATA, original, sizeof original);
    sdmigrate_init(&ops, e);
}
static int confirm(struct env *e)
{
    (void)e;
    struct pin_storage_migration s = { .size = sizeof s };
    assert(!sdmigrate_plan(3, &s));
    if (s.state == PIN_MIGRATION_ERROR) return 0;
    for (int k = 0; k < 20 && status().state == PIN_MIGRATION_SCANNING; k++) sdmigrate_poll();
    s = status(); assert(s.state == PIN_MIGRATION_READY && s.confirm_token);
    assert(sdmigrate_start(s.confirm_token + 1, s.selected_flags) == PIN_E_INVAL);
    assert(sdmigrate_start(s.confirm_token, s.selected_flags ^ 1u) == PIN_E_INVAL);
    assert(!sdmigrate_start(s.confirm_token, s.selected_flags));
    assert(sdmigrate_start(s.confirm_token, s.selected_flags) == PIN_E_INVAL);
    return 1;
}
static void finish(struct env *e)
{
    for (int k = 0; k < 200 && status().state != PIN_MIGRATION_DONE && status().state != PIN_MIGRATION_ERROR; k++) sdmigrate_poll();
    assert(status().state == PIN_MIGRATION_DONE);
    unsigned char b[BYTES]; get(e->card, DATA, b, sizeof b); assert(!memcmp(b, original, sizeof b));
    get(e->key, 0, b, sizeof firmware); assert(!memcmp(b, firmware, sizeof firmware));
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    for (unsigned i = 0; i < BYTES; i++) original[i] = (unsigned char)(i * 13 + 7);
    memset(firmware, 0x9b, sizeof firmware);
    for (int cut = 0; cut < 50; cut++) {
        struct env e; fresh(&e, argv[1]); assert(confirm(&e));
        for (int k = 0; k < cut && status().state != PIN_MIGRATION_DONE; k++) sdmigrate_poll();
        /* Tear the newest journal sector as well as dropping all RAM state. */
        if (e.pending_len) put(e.key, JOURNAL + (long)e.pending_slot * SLOT, e.pending, e.pending_len / 2);
        e.pending_len = 0; e.backup_verified = e.restored_verified = 0; e.generation++;
        sdmigrate_init(&ops, &e);
        int before = e.erase_calls;
        for (int k = 0; k < 10; k++) sdmigrate_poll();
        assert(e.erase_calls == before); /* recovery never acts without fresh confirmation */
        if (confirm(&e)) finish(&e);
        else {
            assert(!e.erased && !e.erase_calls);
            unsigned char b[BYTES]; get(e.card, DATA, b, sizeof b); assert(!memcmp(b, original, sizeof b));
            assert(!confirm(&e)); /* a second call cannot bypass damaged-journal refusal */
        }
        fclose(e.key); fclose(e.card);
    }
    struct env e; fresh(&e, argv[1]);
    struct pin_storage_migration cancelled = { .size = sizeof cancelled };
    assert(!sdmigrate_plan(3, &cancelled));
    assert(!sdmigrate_plan(PIN_MIGRATION_CANCEL, &cancelled) && cancelled.state == PIN_MIGRATION_IDLE);
    assert(!sdmigrate_plan(3, &cancelled)); sdmigrate_poll(); cancelled = status();
    uint64_t old_token = cancelled.confirm_token;
    assert(!sdmigrate_plan(PIN_MIGRATION_CANCEL, &cancelled));
    assert(sdmigrate_start(old_token, 3) == PIN_E_INVAL);
    assert(confirm(&e));
    assert(sdmigrate_plan(PIN_MIGRATION_CANCEL, &cancelled) == PIN_E_BUSY);
    fclose(e.key); fclose(e.card); fresh(&e, argv[1]);
    struct pin_storage_migration s = { .size = sizeof s }; assert(!sdmigrate_plan(0, &s)); sdmigrate_poll(); s = status();
    e.cid++; assert(sdmigrate_start(s.confirm_token, s.selected_flags) == PIN_E_GONE); assert(!e.erase_calls);
    fclose(e.key); fclose(e.card);
    puts("migration transaction: 50 crash/torn-journal positions + identity/token guards passed");
    return 0;
}

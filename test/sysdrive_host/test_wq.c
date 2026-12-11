// test_wq.c - host test of the system drive's write queue (sysdrive.c):
// random writes / reads / syncs against a mock USB key whose writes take a
// random number of polls and sometimes fail. Checks:
//   - every read returns the newest data written (queue + key + read-ahead);
//   - at every instant the key holds the state after some sync point j plus
//     only writes of epoch j+1 (what a power cut would leave);
//   - after a flush the key equals the reference;
//   - metadata reads (cached sectors) never wait for a write in flight;
//   - flush waits while the key makes progress, gives up only on a stall.
// Built by run.sh (sysdrive.c is #included so its statics can be set up).
// GPL-2.0-or-later (this project).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

uint64_t host_ticks;
static uint8_t host_wq[16384][512];
#define WQ_DATA_ADDR ((uintptr_t)host_wq)
static uint8_t host_rc[8192][512];
#define RC_DATA_ADDR ((uintptr_t)host_rc)
#define USE_SYSDRIVE 1
#include "k/sysdrive.c"
const storage_dev_t *storage_dev(void) { return NULL; }
uint32_t storage_generation(void) { return 0; }
int storage_system_card(void) { return 0; }
uint64_t storage_card_sectors(void) { return 0; }
void (*storage_get_busy_hook(void))(void) { return NULL; }
void storage_set_busy_hook(void (*hook)(void)) { (void)hook; }
void storage_poll(void) {}

void dbg_log(const char *s) { if (getenv("WQ_VERBOSE")) printf("  log: %s\n", s); }
void dbg_pin(int l, const char *s) { (void)l; (void)s; }
void st_busy_tick(void) {}
FRESULT f_mount(FATFS *fs, const TCHAR *p, BYTE o) { (void)fs; (void)p; (void)o; return FR_OK; }
FRESULT f_getlabel(const TCHAR *p, TCHAR *l, DWORD *v) { (void)p; (void)l; (void)v; return FR_OK; }
FRESULT f_getfree(const TCHAR *p, DWORD *n, FATFS **f) { (void)p; (void)n; (void)f; return FR_INT_ERR; }
FRESULT f_opendir(DIR *d, const TCHAR *p) { (void)d; (void)p; return FR_NO_PATH; }
FRESULT f_readdir(DIR *d, FILINFO *f) { (void)d; (void)f; return FR_NO_PATH; }
FRESULT f_closedir(DIR *d) { (void)d; return FR_OK; }

// ---- mock key ----
#define NSEC 1024
static uint64_t key[NSEC];               // tag of each sector on the key
static uint64_t ref[NSEC];               // what reads must return
static int key_ready = 1;
static struct { int busy, polls, fail, fin, res; uint64_t lba; uint32_t n; uint8_t data[128 * 512]; } fly;
static int stat_async, stat_fail, stat_sync, stat_reads;
static int slow_polls;                   // > 0: every write takes this many polls, never fails

static uint64_t tag_of(const uint8_t *p) { uint64_t t; memcpy(&t, p, 8); return t; }
static void check_sector(const uint8_t *p, const char *what)
{
    uint64_t t = tag_of(p);
    for (int i = 8; i < 512; i++)
        if (p[i] != (uint8_t)(t * 7 + i)) { printf("FAIL: %s: sector body corrupt (tag %llu)\n", what, (unsigned long long)t); exit(1); }
}
static void key_apply(uint64_t lba, uint32_t n, const uint8_t *d)
{
    for (uint32_t i = 0; i < n; i++) { check_sector(d + i * 512, "key write"); key[lba + i] = tag_of(d + i * 512); }
}

int usbmsc_state(int u) { (void)u; return key_ready ? MSC_READY : MSC_NONE; }
uint64_t usbmsc_sectors(int u) { (void)u; return NSEC; }
const char *usbmsc_desc(int u) { (void)u; return "mock"; }
const char *usbmsc_error(int u) { (void)u; return ""; }
uint32_t usbmsc_generation(void) { return 1; }
int usbmsc_hc_present(int u, uint32_t *g) { (void)u; if (g) *g = 1; return 1; }
void usbmsc_poll(void) {}

static void fly_finish(void)                // the key answers (like aw_step reaching AW_FIN)
{
    if (!fly.busy || fly.fin) return;
    fly.fin = 1;
    fly.res = 0;
    if (fly.fail) { stat_fail++; if (rand() % 2) key_apply(fly.lba, fly.n / 2, fly.data); fly.res = -2; }  // maybe half landed
    else key_apply(fly.lba, fly.n, fly.data);
}

int usbmsc_read(int u, uint64_t lba, uint32_t n, void *buf)
{
    (void)u;
    fly_finish();                                         // usbmsc waits for a write in flight (aw_wait)
    stat_reads++;
    uint8_t *p = buf;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t t = key[lba + i];
        memcpy(p + i * 512, &t, 8);
        for (int k = 8; k < 512; k++) p[i * 512 + k] = (uint8_t)(t * 7 + k);
    }
    return 0;
}
int usbmsc_write(int u, uint64_t lba, uint32_t n, const void *buf)
{
    (void)u;
    if (fly.busy) { printf("FAIL: sync write while async in flight\n"); exit(1); }
    stat_sync++;
    key_apply(lba, n, buf);
    return 0;
}
int usbmsc_write_start(int u, uint64_t lba, uint32_t n, const void *buf)
{
    (void)u;
    if (fly.busy || n > USBMSC_ASYNC_MAX || lba + n > NSEC) return -1;
    if (!slow_polls && rand() % 50 == 0) return -1;       // could not start
    fly.busy = 1; fly.fin = 0; fly.lba = lba; fly.n = n;
    fly.polls = slow_polls ? slow_polls : rand() % 4 == 0 ? rand() % 40 : rand() % 3;
    fly.fail = slow_polls ? 0 : rand() % 30 == 0;
    memcpy(fly.data, buf, n * 512);
    stat_async++;
    return 0;
}
int usbmsc_write_poll(int u)
{
    (void)u;
    host_ticks++;                                         // each poll is 1 us of waiting
    if (!fly.busy) return 0;
    if (!fly.fin && fly.polls-- > 0) return 1;
    fly_finish();
    fly.busy = 0;
    return fly.res;
}
int usbmsc_write_busy(int u) { (void)u; return fly.busy; }

// ---- epoch tracking for the power-cut invariant ----
#define MAXEP 4096
static uint64_t (*snap)[NSEC];           // snap[j] = ref after j syncs
static int nep;                          // syncs so far
typedef struct { uint32_t sec; uint64_t tag; int ep; } wr_t;
static wr_t *wlog; static int nw, wcap;

static int tag_written_in(uint32_t sec, uint64_t tag, int ep)
{
    for (int i = nw - 1; i >= 0 && wlog[i].ep >= ep; i--)
        if (wlog[i].ep == ep && wlog[i].sec == sec && wlog[i].tag == tag) return 1;
    return 0;
}

static void check_cut(void)
{
    // snap[j] = the reference after epochs 0..j-1. The key must equal some
    // snap[j], except for sectors holding a tag written in epoch j (the one
    // being drained): later epochs never reach the key before epoch j is done.
    for (int j = nep; j >= 0; j--) {
        int ok = 1;
        for (uint32_t s = 0; s < NSEC && ok; s++)
            if (key[s] != snap[j][s] && !tag_written_in(s, key[s], j)) ok = 0;
        if (ok) return;
    }
    printf("FAIL: key state is not a prefix of the epochs (power-cut ordering broken), nep %d\n", nep);
    exit(1);
}

static uint64_t next_tag = 1;
static uint8_t wbuf[256 * 512], rbuf[256 * 512];

static void do_write(uint32_t lba, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint64_t t = next_tag++;
        memcpy(wbuf + i * 512, &t, 8);
        for (int k = 8; k < 512; k++) wbuf[i * 512 + k] = (uint8_t)(t * 7 + k);
        ref[lba + i] = t;
        if (nw == wcap) { wcap = wcap ? wcap * 2 : 4096; wlog = realloc(wlog, sizeof *wlog * wcap); }
        wlog[nw++] = (wr_t){ lba + i, t, nep };
    }
    if (sysdrive_disk_write(wbuf, lba, n) != RES_OK) { printf("FAIL: write returned error\n"); exit(1); }
}

static void do_read(uint32_t lba, uint32_t n)
{
    if (sysdrive_disk_read(rbuf, lba, n) != RES_OK) { printf("FAIL: read returned error\n"); exit(1); }
    for (uint32_t i = 0; i < n; i++) {
        check_sector(rbuf + i * 512, "read");
        if (tag_of(rbuf + i * 512) != ref[lba + i]) {
            printf("FAIL: read lba %u: got tag %llu want %llu (queued %d)\n", lba + i,
                   (unsigned long long)tag_of(rbuf + i * 512), (unsigned long long)ref[lba + i], (int)wq_count);
            exit(1);
        }
    }
}

static void do_sync(void)
{
    sysdrive_disk_ioctl(CTRL_SYNC, 0);
    nep++;
    if (nep >= MAXEP) { printf("FAIL: test too long\n"); exit(1); }
    memcpy(snap[nep], ref, sizeof ref);
}

int main(int argc, char **argv)
{
    unsigned seed = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
    int ops = argc > 2 ? atoi(argv[2]) : 20000;
    srand(seed);
    snap = calloc(MAXEP, sizeof *snap);
    sd.unit = 0; sd.verified = 1; sd.mounted = 1;
    for (int op = 0; op < ops; op++) {
        int k = rand() % 100;
        uint32_t lba, n;
        int wp = seed % 2 ? 40 : 12;                      // odd seeds: writes outrun the key (queue full)
        if (k < wp) {                                     // FatFs-like writes: 1 sector, a cluster, or a run
            n = rand() % 3 == 0 ? 1 : rand() % 3 == 0 ? 8 : 1 + rand() % 200;
            lba = rand() % 5 == 0 ? rand() % 4 : (uint32_t)(rand() % (NSEC - n));   // hot FAT/dir sectors
            if (lba + n > NSEC) n = NSEC - lba;
            do_write(lba, n);
        } else if (k < 70) {                              // reads, often sequential (read-ahead)
            static uint32_t seq;
            n = rand() % 2 ? 8 : 1 + rand() % 256;
            lba = rand() % 2 ? seq : (uint32_t)(rand() % NSEC);
            if (lba + n > NSEC) { lba = 0; }
            if (lba + n > NSEC) n = NSEC - lba;
            seq = lba + n;
            do_read(lba, n);
        } else if (k < 85) {
            do_sync();
        } else {                                          // frames
            int f = 1 + rand() % 5;
            for (int i = 0; i < f; i++) { sysdrive_kernel_frame(); check_cut(); }
        }
        check_cut();
    }
    do_sync();
    if (!sysdrive_flush(60000)) { printf("FAIL: flush timed out\n"); return 1; }
    if (memcmp(key, ref, sizeof key)) { printf("FAIL: key != reference after flush\n"); return 1; }
    for (uint32_t l = 0; l < NSEC; l += 64) do_read(l, 64);

    // Metadata cache: small sectors read or written once are served from RAM
    // while a slow write is in flight (the 1.7 s f_stat frame).
    for (uint32_t l = 0; l < 16; l++) do_read(l, 1);             // FAT/dir sectors: read once
    do_write(20, 1);                                             // a small write joins the cache
    sysdrive_flush(60000);
    slow_polls = 1;                                              // (no random start failures here)
    host_ticks += 1000000;                                       // reads quiet: writes may start at once
    do_write(600, 128);                                          // a big write...
    if (fly.busy) { printf("FAIL: a write started from disk_write (only the frame starts them)\n"); return 1; }
    sysdrive_kernel_frame();                                     // ...started by the frame
    if (!fly.busy) { printf("FAIL: no write in flight for the cache check\n"); return 1; }
    fly.polls = 1000000;                                         // ...that the key takes ages over
    int reads0 = stat_reads;
    for (uint32_t l = 0; l < 16; l++) do_read(l, 1);
    do_read(20, 1);
    do_read(4, 8);
    if (stat_reads != reads0 || !fly.busy || fly.fin) { printf("FAIL: cached metadata read waited for the key\n"); return 1; }
    rc_drop(900, 1);
    ra_drop();                                                   // (nor in the read-ahead window)
    do_read(900, 1);                                             // a miss does go to the key
    if (stat_reads != reads0 + 1) { printf("FAIL: cache miss did not read the key\n"); return 1; }
    fly.polls = 0;
    slow_polls = 0;
    if (!sysdrive_flush(60000) || memcmp(key, ref, sizeof key)) { printf("FAIL: final flush\n"); return 1; }
    // a slow key that keeps finishing writes is waited for past the stall time
    for (int i = 0; i < 40; i++) do_write(700 + i * 2, 1);       // 40 separate commands
    if (fly.busy) fly.polls = 15000;
    slow_polls = 15000;                                          // each write: 15 ms, under the 20 ms stall
    if (!sysdrive_flush(20) || memcmp(key, ref, sizeof key)) { printf("FAIL: flush gave up on a slow but working key\n"); return 1; }
    slow_polls = 0;
    // a stalled key: flush gives up after the stall time, not before
    slow_polls = 100000000;                                      // (the flush starts it: disk_write doesn't)
    do_write(800, 1);
    uint64_t f0 = host_ticks;
    if (sysdrive_flush(20)) { printf("FAIL: flush claimed success with the key stalled\n"); return 1; }
    if (host_ticks - f0 < 20000) { printf("FAIL: flush gave up early\n"); return 1; }
    fly.polls = 0;
    slow_polls = 0;
    if (!sysdrive_flush(20) || memcmp(key, ref, sizeof key)) { printf("FAIL: flush after the stall\n"); return 1; }
    // Reads first: a write queued while reads are going on is not started
    // (a read miss would wait behind it), until the reads go quiet.
    sysdrive_flush(60000);
    host_ticks += 1000000;
    rc_drop(200, 8); ra_drop();
    do_read(200, 8);                                            // reading (a miss: it went to the key)...
    uint32_t held0 = st_held;
    do_write(310, 4);                                           // ...a save meanwhile
    sysdrive_kernel_frame();
    if (fly.busy || wq_count != 4 || st_held == held0) { printf("FAIL: write started while reads were going on\n"); return 1; }
    rc_drop(400, 8);
    int r0 = stat_reads;
    do_read(400, 8);                                            // a miss goes straight to the key
    if (stat_reads != r0 + 1) { printf("FAIL: read miss did not reach the key\n"); return 1; }
    do_read(310, 4);                                            // the held data reads back from RAM
    host_ticks += RD_QUIET_MS * 1000;                            // reads go quiet
    for (int i = 0; i < 200 && wq_count; i++) sysdrive_kernel_frame();
    if (wq_count || memcmp(key, ref, sizeof key)) { printf("FAIL: held write not written once reads went quiet\n"); return 1; }
    // continuous reads cannot hold a write for ever
    do_write(500, 1);
    for (int i = 0; i < 100000 && wq_count; i++) { rc_drop(200, 8); ra_drop(); do_read(200, 8); sysdrive_kernel_frame(); host_ticks += 100; }
    if (wq_count) { printf("FAIL: write held for ever by continuous reads\n"); return 1; }
    // Uploads keep moving while reads go on (pinctl put at 0.13 MB/s,
    // 2026-12-06): 3 simulated seconds at 60 fps, the upload throttled at
    // 2 MB queued like remote.c, each key write done by the next frame.
    // A: FatFs metadata reads that hit the cache (they never wait for the key);
    // B: also a cache miss every frame (the dashboard reading the key).
    for (int sc = 0; sc < 2; sc++) {
        sysdrive_flush(60000);
        host_ticks += 1000000;
        slow_polls = 1;
        for (uint32_t l = 0; l < 8; l++) do_read(l, 1);           // the FAT/dir sectors, cached
        uint64_t queued = 0, w0 = wq_count;
        uint32_t lba = 0, since_sync = 0;
        for (int f = 0; f < 180; f++) {
            for (int k = 0; k < 2 && wq_count <= 4096; k++) {     // remote.c: 16 KB chunks, pause past 2 MB
                do_read(0, 1);                                    // FatFs follows the chain (cache hit)
                do_write(16 + lba, 32);
                queued += 32;
                lba = (lba + 32) % 960;
                if ((since_sync += 32) >= 512) { do_sync(); since_sync = 0; }
            }
            if (sc == 1) { rc_drop(990, 8); ra_drop(); do_read(990, 8); }   // the dashboard misses the cache
            sysdrive_kernel_frame();
            host_ticks += 16667;
        }
        double mbs = (double)(queued + w0 - wq_count) * 512 / 3.0 / 1e6;
        printf("  upload while %s: %.2f MB/s reached the key\n", sc ? "the dashboard misses the cache" : "reads hit the cache", mbs);
        if (mbs < (sc ? 0.5 : 1.5)) { printf("FAIL: upload held back by reads (%.2f MB/s)\n", mbs); return 1; }
        slow_polls = 0;
    }
    if (!sysdrive_flush(60000) || memcmp(key, ref, sizeof key)) { printf("FAIL: flush after the upload\n"); return 1; }
    uint32_t hits, misses;
    sysdrive_cache_stats(&hits, &misses);
    printf("ok seed %u: %d ops, %d syncs, %d async writes (%d failed), %d sync fallbacks, %d key reads, max queued %u, cache %u hits %u misses, writes held %u\n",
           seed, ops, nep, stat_async, stat_fail, stat_sync, stat_reads, (unsigned)wq_max, hits, misses, (unsigned)st_held);
    return 0;
}

#include "subsystem_guard.h"
// usbmsc.c - USB mass storage: bulk-only transport (CBW/CSW, reset
// recovery) and the SCSI commands a USB key needs, on top of the xHCI side
// in usbmsc_hc.inc (inside usbhid.c). See usbmsc.h.
//
// Written from the USB Mass Storage Class Bulk-Only Transport 1.0 spec and
// SCSI SPC-3 / SBC-2 (INQUIRY, TEST UNIT READY, REQUEST SENSE, READ
// CAPACITY(10/16), READ(10), WRITE(10)). GPL-2.0-or-later (this project).

#include <stdio.h>
#include <string.h>
#include "usbmsc.h"
#include "kernel.h"
#include "dbg.h"
#include "sysboot.h"

// DMA buffers (.dma = Normal non-cacheable, see link.ld/mmu.c). The bounce
// buffer is 64 KB aligned so one TRB never crosses a 64 KB boundary.
#define BOUNCE   65536u
static uint8_t __attribute__((aligned(65536), section(".dma"))) bounce[BOUNCE];
static uint8_t __attribute__((aligned(64), section(".dma"))) cbw[64];
static uint8_t __attribute__((aligned(64), section(".dma"))) csw[64];

// The non-blocking write (usbmsc_write_start/poll) has its own buffers, so
// it can be in flight while nothing else is.
static uint8_t __attribute__((aligned(65536), section(".dma"))) abounce[BOUNCE];
static uint8_t __attribute__((aligned(64), section(".dma"))) acbw[64];
static uint8_t __attribute__((aligned(64), section(".dma"))) acsw[64];

#define CBW_SIG 0x43425355u   // "USBC"
#define CSW_SIG 0x53425355u   // "USBS"

typedef struct {
    int      state;
    uint32_t hc_gen;           // usbmsc_hc gen this state belongs to
    uint32_t tag;
    uint64_t sectors;
    uint32_t bsize;
    int      tries;
    uint64_t next;             // ms
    uint8_t  sk, asc, ascq;    // last sense
    char     desc[48];
    char     err[40];          // last transport failure (pinned debug line)
    uint64_t probe_t0;         // ms: probing started (budget PROBE_MS)
    int      xerr;             // transport errors while probing
    int      fails;            // failed probes of this device (back-off)
    int      not_disk;         // INQUIRY answered: not a direct-access device
    uint64_t reprobe_at;       // ms: next probe of a FAILED unit
} unit_t;

static unit_t units[USBMSC_MAX];
static uint32_t gen = 1;

// The boot must never block on a disk: a unit gets PROBE_MS to answer
// INQUIRY + TEST UNIT READY + READ CAPACITY, and at most PROBE_XERR
// transport errors; then it is FAILED until it is plugged in again. A device
// that failed is not probed again for RETRY_MS even if it re-enumerates
// (the KVM's virtual disk does, after USB resets).
#define PROBE_MS    4000
#define PROBE_XERR  3
#define RETRY_MS    20000
static struct { char hc[16]; uint64_t until; } bad[USBMSC_MAX];
// A FAILED unit is probed again (bounded, as above) after a back-off that
// doubles each time: 3 s, 6 s, 12 s ... 60 s. A cold USB key can miss the
// first probe; the KVM's virtual disk keeps failing and costs little.
#define REPROBE_MS     3000
#define REPROBE_MAX_MS 60000
#define REPROBE_LIMIT  4

static uint64_t now_ms(void) { return read_cntpct() * 1000ULL / read_cntfrq(); }
static void wr32le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t rd32le(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint32_t rd32be(const uint8_t *p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

static void set_state(int u, int s)
{
    if (units[u].state == s) return;
    units[u].state = s;
    gen++;
}

static void aw_wait(int u);

// One BOT command. data/len: the bounce buffer (or a prefix of it).
// Returns 0 = command passed, 1 = command failed (CSW status 1: ask REQUEST
// SENSE), < 0 transport error (reset recovery done).
static int bot(int u, const uint8_t *cdb, int cdblen, int in, uint32_t len, uint32_t timeout_ms)
{
    aw_wait(u);                                          // a write in flight finishes first
    unit_t *un = &units[u];
    memset(cbw, 0, 31);
    wr32le(cbw, CBW_SIG);
    wr32le(cbw + 4, ++un->tag);
    wr32le(cbw + 8, len);
    cbw[12] = (len && in) ? 0x80 : 0;
    cbw[13] = 0;                                         // LUN 0
    cbw[14] = (uint8_t)cdblen;
    memcpy(cbw + 15, cdb, (size_t)cdblen);
    uint32_t got = 0;
    int r = usbmsc_hc_bulk(u, 0, cbw, 31, &got, 1000);
    if (r) {
        snprintf(un->err, sizeof un->err, "CBW %d cc%u", r, (unsigned)usbmsc_hc_last_cc(u));
        dbg_logdec("msc: CBW failed ", r);
        if (r != -4) usbmsc_hc_reset(u);
        return -1;
    }
    if (len) {
        r = usbmsc_hc_bulk(u, in, bounce, len, &got, timeout_ms);
        if (r == -1 || r == -3 || r == -4) {             // timeout / error: reset recovery
            snprintf(un->err, sizeof un->err, "data %d cc%u", r, (unsigned)usbmsc_hc_last_cc(u));
            dbg_logdec("msc: data phase failed ", r);
            if (r != -4) usbmsc_hc_reset(u);
            return -2;
        }
        // r == -2: stalled (halt cleared): go on to the CSW
    }
    // The CSW comes when the device has finished the command: after a WRITE
    // a USB key may first program flash for well over a second (garbage
    // collection). Waiting only 1 s here, then resetting, made keys drop
    // off the bus during long writes. Wait as long as the command may take.
    uint32_t csw_ms = timeout_ms > 1000 ? timeout_ms : 1000;
    r = usbmsc_hc_bulk(u, 1, csw, 13, &got, csw_ms);
    if (r == -2) r = usbmsc_hc_bulk(u, 1, csw, 13, &got, csw_ms);   // once more after a stall
    if (r || got != 13 || rd32le(csw) != CSW_SIG || rd32le(csw + 4) != un->tag) {
        snprintf(un->err, sizeof un->err, "CSW %d cc%u n%u %08x", r, (unsigned)usbmsc_hc_last_cc(u), (unsigned)got, (unsigned)rd32le(csw));
        dbg_logdec("msc: bad CSW ", r ? r : (int)got);
        if (r != -4) usbmsc_hc_reset(u);
        return -3;
    }
    uint8_t st = csw[12];
    if (st == 0) return 0;
    if (st == 1) return 1;
    usbmsc_hc_reset(u);                                   // phase error
    return -5;
}

static void request_sense(int u)
{
    uint8_t cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    unit_t *un = &units[u];
    un->sk = un->asc = un->ascq = 0;
    memset(bounce, 0, 18);
    if (bot(u, cdb, 6, 1, 18, 1000) == 0) {
        un->sk = bounce[2] & 0xf;
        un->asc = bounce[12];
        un->ascq = bounce[13];
    }
}

static void log_sense(int u, const char *what)
{
    char b[80];
    snprintf(b, sizeof b, "msc%d: %s: sense %x/%02x/%02x", u, what, units[u].sk, units[u].asc, units[u].ascq);
    dbg_log(b);
}

static int scsi(int u, const uint8_t *cdb, int cdblen, int in, uint32_t len, uint32_t timeout_ms)
{
    int r = bot(u, cdb, cdblen, in, len, timeout_ms);
    if (r == 1) request_sense(u);
    return r;
}

static void trim_copy(char *dst, const uint8_t *src, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) dst[k++] = (src[i] >= 32 && src[i] < 127) ? (char)src[i] : ' ';
    while (k && dst[k - 1] == ' ') k--;
    dst[k] = 0;
}

static int bring_up_inquiry(int u)
{
    uint8_t cdb[6] = { 0x12, 0, 0, 0, 36, 0 };
    memset(bounce, 0, 36);
    if (scsi(u, cdb, 6, 1, 36, 1000)) return -1;
    char vend[9], prod[17], hc[16];
    trim_copy(vend, bounce + 8, 8);
    trim_copy(prod, bounce + 16, 16);
    usbmsc_hc_desc(u, hc, sizeof hc);
    snprintf(units[u].desc, sizeof units[u].desc, "%s %s (%s)", vend, prod, hc);
    char b[80];
    snprintf(b, sizeof b, "msc%d: %s type %d%s", u, units[u].desc, bounce[0] & 0x1f, (bounce[1] & 0x80) ? " removable" : "");
    dbg_log(b);
    return (bounce[0] & 0x1f) == 0 ? 0 : -2;               // direct-access block device only
}

static int read_capacity(int u)
{
    unit_t *un = &units[u];
    uint8_t cdb[10] = { 0x25 };
    memset(bounce, 0, 8);
    if (scsi(u, cdb, 10, 1, 8, 2000)) return -1;
    uint64_t last = rd32be(bounce);
    uint32_t bs = rd32be(bounce + 4);
    if (last == 0xffffffffu) {                              // > 2 TB: READ CAPACITY(16)
        uint8_t c16[16] = { 0x9E, 0x10 };
        c16[13] = 32;
        memset(bounce, 0, 32);
        if (scsi(u, c16, 16, 1, 32, 2000)) return -1;
        last = ((uint64_t)rd32be(bounce) << 32) | rd32be(bounce + 4);
        bs = rd32be(bounce + 8);
    }
    un->bsize = bs;
    un->sectors = last + 1;
    char b[80];
    snprintf(b, sizeof b, "msc%d: %llu sectors x %u = %llu MB", u, (unsigned long long)un->sectors, (unsigned)bs,
             (unsigned long long)(un->sectors * bs >> 20));
    dbg_log(b);
    if (bs != 512) { dbg_log("msc: only 512-byte sectors are supported"); return -2; }
    return 0;
}

static void probe_failed(int u)
{
    sysboot_mark("msc-fail");
    char hc[16];
    usbmsc_hc_desc(u, hc, sizeof hc);
    int k = 0;
    for (int i = 0; i < USBMSC_MAX; i++) if (!strcmp(bad[i].hc, hc) || bad[i].until < bad[k].until) k = i;
    for (int i = 0; i < USBMSC_MAX; i++) if (!strcmp(bad[i].hc, hc)) { k = i; break; }
    snprintf(bad[k].hc, sizeof bad[k].hc, "%s", hc);
    bad[k].until = units[u].not_disk ? ~0ULL : now_ms() + RETRY_MS;   // not a disk: never again this boot
    if (!units[u].err[0]) snprintf(units[u].err, sizeof units[u].err, "probe failed");
    unit_t *un = &units[u];
    uint64_t wait = (uint64_t)REPROBE_MS << (un->fails < 5 ? un->fails : 5);
    if (wait > REPROBE_MAX_MS) wait = REPROBE_MAX_MS;
    un->fails++;
    // Give up for good (until it is unplugged) once it clearly isn't a
    // usable disk: not a direct-access device, or it never answered after
    // REPROBE_LIMIT probes (the KVM's virtual disk with nothing mounted).
    un->reprobe_at = (un->not_disk || un->fails >= REPROBE_LIMIT) ? 0 : now_ms() + wait;
    if (!un->reprobe_at) dbg_logdec("msc: not probing again until replugged: unit ", u);
    set_state(u, MSC_FAILED);
}

static int recently_failed(int u)
{
    char hc[16];
    usbmsc_hc_desc(u, hc, sizeof hc);
    uint64_t t = now_ms();
    for (int i = 0; i < USBMSC_MAX; i++) if (bad[i].hc[0] && !strcmp(bad[i].hc, hc) && t < bad[i].until) return 1;
    return 0;
}

// Bring-up steps, one per poll so a slow key never stalls a frame for long.
static void step(int u)
{
    unit_t *un = &units[u];
    uint64_t t = now_ms();
    if (t < un->next) return;
    switch (un->state) {
    case MSC_PROBING:
        if (!un->probe_t0) un->probe_t0 = t;
        if (t - un->probe_t0 > PROBE_MS || un->xerr >= PROBE_XERR) {
            char b[80];
            snprintf(b, sizeof b, "msc%d: gave up after %llu ms, %d transport error(s): skipped", u,
                     (unsigned long long)(t - un->probe_t0), un->xerr);
            dbg_log(b);
            probe_failed(u);
            return;
        }
        if (un->tries == 0) {
            usbmsc_hc_max_lun(u);                           // some keys want this first
            int iq = bring_up_inquiry(u);
            if (iq == -2) un->not_disk = 1;
            if (iq) {
                dbg_log("msc: INQUIRY failed / not a disk");
                probe_failed(u);
                return;
            }
        }
        {
            uint8_t tur[6] = { 0x00 };
            int r = scsi(u, tur, 6, 0, 0, 500);
            if (r < 0) un->xerr++;
            if (r == 0 && read_capacity(u) == 0) {
                set_state(u, MSC_READY);
                sysboot_mark("msc-ready");
                char b[80];
                snprintf(b, sizeof b, "msc%d: ready after %d TUR", u, un->tries + 1);
                dbg_log(b);
                return;
            }
            if (r == 0) { probe_failed(u); return; }            // capacity unusable
            if (r == 1 && un->sk == 2 && un->asc == 0x3A) {     // MEDIUM NOT PRESENT
                if (un->tries == 0) log_sense(u, "no medium");
                set_state(u, MSC_NOMEDIUM);
                un->next = t + 2000;
                un->tries = 1;
                return;
            }
            if (r == 1 && un->tries < 3) log_sense(u, "TUR");
            if (++un->tries > 50) { dbg_log("msc: unit never became ready"); probe_failed(u); return; }
            un->next = t + 100;
        }
        break;
    case MSC_FAILED:                                        // bounded re-probe after the back-off
        if (!un->reprobe_at || t < un->reprobe_at) break;
        dbg_logdec("msc: re-probing unit ", u);
        un->reprobe_at = 0;
        un->probe_t0 = 0; un->xerr = 0; un->tries = 0; un->err[0] = 0;
        usbmsc_hc_reset(u);
        set_state(u, MSC_PROBING);
        un->next = t + 100;
        break;
    case MSC_NOMEDIUM: {                                    // poll for a medium every 2 s
        uint8_t tur[6] = { 0x00 };
        int r = scsi(u, tur, 6, 0, 0, 500);
        un->next = t + 2000;
        if (r == 0) { set_state(u, MSC_PROBING); un->tries = 1; un->next = 0; un->probe_t0 = 0; un->xerr = 0; }
        else if (r < 0) set_state(u, MSC_FAILED);
        break;
    }
    default:
        break;
    }
}

void usbmsc_poll(void)
{
    FS_GUARD;
    for (int u = 0; u < USBMSC_MAX; u++) {
        unit_t *un = &units[u];
        uint32_t g = 0;
        int present = usbmsc_hc_present(u, &g);
        if (!present) {
            if (un->state != MSC_NONE) { memset(un, 0, sizeof *un); gen++; }
            continue;
        }
        if (un->state == MSC_NONE || un->hc_gen != g) {    // new device in this unit
            memset(un, 0, sizeof *un);
            un->hc_gen = g;
            un->state = MSC_PROBING;
            un->next = now_ms() + 50;
            gen++;
            if (recently_failed(u)) {                       // re-enumerated failing device: back off first
                snprintf(un->err, sizeof un->err, "failed recently");
                un->state = MSC_FAILED;
                un->fails = 1;
                un->reprobe_at = now_ms() + REPROBE_MS * 2;
            }
        }
        step(u);
    }
}

int usbmsc_state(int u) {
    FS_GUARD; return (u >= 0 && u < USBMSC_MAX) ? units[u].state : MSC_NONE; }
uint64_t usbmsc_sectors(int u) {
    FS_GUARD; return usbmsc_state(u) == MSC_READY ? units[u].sectors : 0; }
const char *usbmsc_desc(int u) {
    FS_GUARD; return (u >= 0 && u < USBMSC_MAX) ? units[u].desc : ""; }
const char *usbmsc_error(int u) {
    FS_GUARD; return (u >= 0 && u < USBMSC_MAX) ? units[u].err : ""; }
uint32_t usbmsc_generation(void) {
    FS_GUARD; return gen; }

// READ(10) / WRITE(10) through the bounce buffer, 128 sectors per command.
static int rw(int u, uint64_t lba, uint32_t n, void *rbuf, const void *wbuf)
{
    if (usbmsc_state(u) != MSC_READY) return -1;
    unit_t *un = &units[u];
    if (lba + n > un->sectors || lba + n > 0xffffffffULL) return -1;
    uint8_t *rp = rbuf;
    const uint8_t *wp = wbuf;
    while (n) {
        uint32_t c = n > BOUNCE / 512 ? BOUNCE / 512 : n;
        uint8_t cdb[10] = { wbuf ? 0x2A : 0x28, 0,
                            (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba,
                            0, (uint8_t)(c >> 8), (uint8_t)c, 0 };
        int r = -1;
        for (int attempt = 0; attempt < 3; attempt++) {
            if (wbuf) memcpy(bounce, wp, c * 512);
            r = scsi(u, cdb, 10, wbuf ? 0 : 1, c * 512, wbuf ? 10000 : 5000);
            if (r == 0) break;
            if (!usbmsc_hc_present(u, 0)) break;
            char b[80];
            snprintf(b, sizeof b, "msc%d: %s lba %llu x%u failed %d sense %x/%02x", u, wbuf ? "write" : "read",
                     (unsigned long long)lba, (unsigned)c, r, un->sk, un->asc);
            dbg_log(b);
            if (r == 1 && un->sk == 2 && un->asc == 0x3A) { set_state(u, MSC_NOMEDIUM); return -1; }
            if (r == 1 && un->sk == 7) return -2;            // write protected
        }
        if (r) return -1;
        if (rbuf) { memcpy(rp, bounce, c * 512); rp += c * 512; }
        else wp += c * 512;
        lba += c;
        n -= c;
    }
    return 0;
}

// ------------------------------------------------- non-blocking WRITE(10) ---
// A USB key may take well over a second to answer a WRITE (it programs
// flash before it sends the CSW: 1.7 s on the first write to a block after
// power-up on a Transcend 4 GB). The CBW goes out at once; the data and
// the CSW are then polled from the frame loop (usbmsc_write_poll) instead
// of spinning, so frames keep coming while the key works. One write in
// flight at a time; any other command on the unit waits for it (aw_wait).
enum { AW_IDLE, AW_DATA, AW_CSW, AW_FIN };
static struct {
    int st, u, result, csw_retry;
    uint32_t tag;
    uint64_t dl;               // ms deadline of the running phase
} aw = { .u = -1 };
#define AW_TIMEOUT_MS 10000

static void aw_finish(int result)
{
    aw.result = result;
    aw.st = AW_FIN;
}

static void aw_fail(int u, int result, const char *what, int r)
{
    unit_t *un = &units[u];
    snprintf(un->err, sizeof un->err, "%s %d cc%u", what, r, (unsigned)usbmsc_hc_last_cc(u));
    char b[80];
    snprintf(b, sizeof b, "msc%d: async write: %s failed %d", u, what, r);
    dbg_log(b);
    aw_finish(result);
    if (r != -4) usbmsc_hc_reset(u);
}

// One step: check the running phase, move on when it is done.
static void aw_step(void)
{
    int u = aw.u;
    uint32_t got = 0;
    int r;
    switch (aw.st) {
    case AW_DATA:
        r = usbmsc_hc_check(u, &got);
        if (r == 1) {
            if (now_ms() < aw.dl) return;
            usbmsc_hc_abort(u);
            aw_fail(u, -2, "data", -1);
            return;
        }
        if (r && r != -2) { aw_fail(u, -2, "data", r); return; }   // -2: stalled (cleared): CSW next
        memset(acsw, 0, 13);
        if ((r = usbmsc_hc_submit(u, 1, acsw, 13))) { aw_fail(u, -3, "CSW", r); return; }
        aw.st = AW_CSW;
        aw.dl = now_ms() + AW_TIMEOUT_MS;
        return;
    case AW_CSW:
        r = usbmsc_hc_check(u, &got);
        if (r == 1) {
            if (now_ms() < aw.dl) return;
            usbmsc_hc_abort(u);
            aw_fail(u, -3, "CSW", -1);
            return;
        }
        if (r == -2 && !aw.csw_retry++) {                    // once more after a stall
            if ((r = usbmsc_hc_submit(u, 1, acsw, 13)) == 0) { aw.dl = now_ms() + AW_TIMEOUT_MS; return; }
        }
        if (r || got != 13 || rd32le(acsw) != CSW_SIG || rd32le(acsw + 4) != aw.tag) {
            aw_fail(u, -3, "CSW", r ? r : (int)got);
            return;
        }
        if (acsw[12] == 0) { aw_finish(0); return; }
        if (acsw[12] == 1) {                                 // command failed: fetch the sense
            aw_finish(-1);
            request_sense(u);
            log_sense(u, "async write");
            return;
        }
        aw_fail(u, -5, "phase", acsw[12]);
        return;
    default:
        return;
    }
}

static void aw_wait(int u)
{
    if (aw.u != u) return;
    while (aw.st == AW_DATA || aw.st == AW_CSW) aw_step();
}

int usbmsc_write_start(int u, uint64_t lba, uint32_t n, const void *buf)
{
    FS_GUARD;
    if (usbmsc_state(u) != MSC_READY || aw.st != AW_IDLE) return -1;
    unit_t *un = &units[u];
    if (!n || n > USBMSC_ASYNC_MAX || n > BOUNCE / 512 || lba + n > un->sectors || lba + n > 0xffffffffULL) return -1;
    memcpy(abounce, buf, (size_t)n * 512);
    uint32_t len = n * 512;
    memset(acbw, 0, 31);
    wr32le(acbw, CBW_SIG);
    wr32le(acbw + 4, aw.tag = ++un->tag);
    wr32le(acbw + 8, len);
    acbw[12] = 0;                                        // data out
    acbw[14] = 10;
    uint8_t cdb[10] = { 0x2A, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba,
                        0, (uint8_t)(n >> 8), (uint8_t)n, 0 };
    memcpy(acbw + 15, cdb, 10);
    aw.u = u;
    aw.csw_retry = 0;
    uint32_t got = 0;
    int r = usbmsc_hc_bulk(u, 0, acbw, 31, &got, 1000);  // the key is idle: takes the CBW at once
    if (r) {
        snprintf(un->err, sizeof un->err, "CBW %d cc%u", r, (unsigned)usbmsc_hc_last_cc(u));
        if (r != -4) usbmsc_hc_reset(u);
        aw.st = AW_IDLE;
        return -1;
    }
    if ((r = usbmsc_hc_submit(u, 0, abounce, len))) {
        aw_fail(u, -2, "data", r);
        aw.st = AW_IDLE;
        return -1;
    }
    aw.st = AW_DATA;
    aw.dl = now_ms() + AW_TIMEOUT_MS;
    return 0;
}

int usbmsc_write_poll(int u)
{
    FS_GUARD;
    if (aw.u != u || aw.st == AW_IDLE) return 0;
    aw_step();
    if (aw.st != AW_FIN) return 1;
    aw.st = AW_IDLE;
    return aw.result;
}

int usbmsc_write_busy(int u) {
    FS_GUARD; return aw.u == u && aw.st != AW_IDLE; }

int usbmsc_read(int u, uint64_t lba, uint32_t n, void *buf) {
    FS_GUARD; return rw(u, lba, n, buf, 0); }
int usbmsc_write(int u, uint64_t lba, uint32_t n, const void *buf) {
    FS_GUARD; return rw(u, lba, n, 0, buf); }


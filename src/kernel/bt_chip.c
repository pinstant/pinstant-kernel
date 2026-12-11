// bt_chip.c - Bluetooth controller bring-up (see bt_chip.h). The vendor
// commands (0xFC18 baud, 0xFC2E minidriver, 0xFC4C / 0xFC4E patch RAM,
// 0xFC01 BD_ADDR) are the ones every Broadcom / Cypress host driver uses
// (BlueZ btbcm as the behavioural reference; no code copied).
// GPL-2.0-or-later (this project). Agent G.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bt_chip.h"
#include "bt_uart.h"
#include "bt/bt_h4.h"
#include "bt/bt_hci.h"
#include "bt/bt_hcd.h"
#include "bt/bt_host.h"
#include "bt/bt_store.h"
#include "bt/bt_pads.h"
#include "bt/bt_hid.h"
#include "hidkeys.h"
#include "vinput.h"
#include "usbhid.h"
#include "gamepad.h"
#include "kernel.h"
#include "mb.h"
#include "dbg.h"
#include "storage_int.h"
#include "sysdrive.h"
#include "bt_manage.h"
#include "inputdev.h"
#include "chore.h"
#include "rng.h"
#include "../net/net_guard.h"

#ifndef USE_BT
#define USE_BT 0                  // off until the bring-up is proven on hardware
#endif

#define HCD_PATH  SYS_DRV "/system/firmware/bt/BCM4345C5.hcd"
#ifndef FAST_BAUD
#define FAST_BAUD 2000000u        // Linux: bcm43430 max_speed / DT max-speed = 2 Mbaud; 115200 = stay slow (no 0xFC18)
#endif
// The ROM firmware gave no reply to 0xFC18 on the Pi 400 (3M and 2M, 2026-12-06),
// so the patch downloads at 115200 (as hciattach bcm43xx does) and the fast rate
// is asked of the patched firmware only; no reply there = stay at 115200.
static uint32_t cur_fast = 115200;

enum { B_OFF, B_WAIT_DRIVE, B_LOAD, B_PWR_LOW, B_PWR_ON, B_RESET1, B_BAUD1, B_MINI, B_DL, B_LAUNCHED,
       B_RESET2, B_BAUD2, B_ADDR, B_INFO, B_UP, B_FAIL };
static const char *const bname[] = { "off", "wait-drive", "load", "power-low", "power-on", "reset", "baud", "minidriver",
                                     "download", "launched", "reset2", "baud2", "address", "info", "up", "failed" };

static struct {
    int st, waiting, step_ok;
    uint64_t at;                  // a timed wait ends
    uint8_t *hcd; size_t hcd_n, hcd_off;
    int records, sent;
    uint64_t t0;
    uint32_t max_us; int max_st;
    uint8_t addr[6];
} B;
static struct bt_hid standard_hid[BT_MAX_DEV];
// The consumer / system-control keys of a Bluetooth keyboard (the house key,
// volume, transport, power): same descriptor, other usage pages (hidkeys.h).
static struct hidkeys standard_keys[BT_MAX_DEV];
static uint32_t standard_keys_down[BT_MAX_DEV];
static uint32_t standard_mouse_buttons[BT_MAX_DEV];
static struct h4_rx H4;
static struct bt_host HOST;
static int host_on, want_pair_dev = -1;   // BT_AUTOPAIR: 1 = connect to pair_addr, 2 = done
static uint8_t pair_addr[6];
static void bt_manage_pad_attached(int dev);
static uint32_t bt_manage_class(const uint8_t a[6]);
static const char *bt_manage_name(const uint8_t a[6]);
static void bt_manage_passkey(const uint8_t a[6],uint32_t pk);
static void standard_key(int dev,const char *type,char key[64])
{char address[18];bts_addr_str(HOST.dev[dev].addr,address);snprintf(key,64,"bt:%s:%s",address,type);}
static void host_start(void);
static void trace_cmd(const uint8_t *p, size_t n);
static void autopair_tick(void);
static void pad_stats(void);

static uint64_t now_us(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }
static void blog(const char *a, const char *b) { char l[208]; snprintf(l, sizeof l, "bt: %s%s", a, b ? b : ""); dbg_log(l); }
static struct hci HCI;
// The HCI and UART counters, for a failed or stuck step (no packet data).
static void diag(const char *what)
{
    char b[200];
    snprintf(b, sizeof b, "%s: credits %d queued %d busy %d timeouts %u stalls %u unmatched %u uart fr %03x errors %u",
             what, HCI.credits, HCI.qn, HCI.busy, (unsigned)HCI.timeouts, (unsigned)HCI.stalls, (unsigned)HCI.unmatched,
             (unsigned)bt_uart_flags(), (unsigned)bt_uart_errors());
    blog(b, 0);
}
static void fail(const char *why) { blog("bring-up failed: ", why); diag("at failure"); B.st = B_FAIL; bt_power(0); }
static void wait_ms(uint32_t ms) { B.at = read_cntpct() + (uint64_t)read_cntfrq() * ms / 1000; }
static int waited(void) { return read_cntpct() >= B.at; }

// Transmit ring. The UART FIFO holds 32 bytes, and a patch record (~255
// bytes) takes 22 ms at 115200, so a blocking write either stalls the pump or
// times out half-sent. A packet goes into the ring whole or not at all (the
// HCI layer retries a refused packet from its start), and the pump drains
// it within a small time budget.
#define TXR 4096u
static uint8_t txr[TXR];
static uint32_t txr_h, txr_n;                      // read index, bytes queued
static void tx_drain(uint32_t budget_us)
{
    uint64_t end = read_cntpct() + (uint64_t)read_cntfrq() * budget_us / 1000000;
    while (txr_n) {
        uint32_t seg = TXR - txr_h < txr_n ? TXR - txr_h : txr_n;
        size_t k = bt_uart_write(txr + txr_h, seg, 0);    // non-blocking: what the FIFO takes
        txr_h = (txr_h + (uint32_t)k) % TXR; txr_n -= (uint32_t)k;
        if (!k && read_cntpct() >= end) break;
    }
}
static int tx_put(const uint8_t *p, size_t n)
{
    if (n > TXR - txr_n) return -1;                 // refused whole: nothing went out
    for (size_t i = 0; i < n; i++) txr[(txr_h + txr_n + i) % TXR] = p[i];
    txr_n += (uint32_t)n;
    tx_drain(0);
    return 0;
}
static void set_baud(uint32_t baud) { tx_drain(50000); bt_uart_set_baud(baud); }  // the ring goes out at the old rate
static int tx(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    int r = tx_put(p, n);
    if (!r && n && p[0] == 0x01) trace_cmd(p, n);
    return r;
}
static void on_event(void *ctx, uint8_t code, const uint8_t *p, size_t n) { (void)ctx; (void)code; (void)p; (void)n; }

// ---- BT_HCITRACE (test images only): HCI commands and events, L2CAP
// signalling, SDP and HID control traffic, the first HID input reports of a
// link. Link keys and PINs are never printed; keyboard reports are skipped.
#ifndef BT_HCITRACE
#define BT_HCITRACE 0
#endif
static uint32_t bt_manage_class(const uint8_t a[6]);
static void trace_hex(const char *tag, const uint8_t *p, size_t n)
{
    char b[80];
    size_t shown = n < 40 ? n : 40, o = 0;
    do {
        int m = snprintf(b, sizeof b, "%s", o ? "    " : tag);
        for (size_t i = o; i < shown && i < o + 20; i++) m += snprintf(b + m, sizeof b - (size_t)m, "%02x", p[i]);
        if (o + 20 >= shown && n > shown) snprintf(b + m, sizeof b - (size_t)m, " +%u", (unsigned)(n - shown));
        dbg_log(b);
        o += 20;
    } while (o < shown);
}
static void trace_cmd(const uint8_t *p, size_t n)        // H4 command: 01 op op len params
{
    if (!BT_HCITRACE || B.st != B_UP || n < 4) return;
    uint16_t op = (uint16_t)(p[1] | p[2] << 8);
    char t[48];
    if (op == 0x040B || op == 0x040D || op == 0x2019 || op == 0x201A) {   // keys, PINs: the address only
        snprintf(t, sizeof t, "bt> %04x (secret) ..%02x:%02x", op, n > 5 ? p[5] : 0, n > 4 ? p[4] : 0);
        dbg_log(t); return;
    }
    snprintf(t, sizeof t, "bt> %04x ", op);
    trace_hex(t, p + 4, n - 4);
}
static void trace_evt(const uint8_t *p, size_t n)        // event: code len params
{
    if (!BT_HCITRACE || B.st != B_UP || n < 2) return;
    uint8_t c = p[0];
    if (c == 0x13 || c == 0x02 || c == 0x22 || c == 0x2F || (c == 0x3E && n > 2 && p[2] == 0x02)) return;   // credits, scan results
    char t[48];
    if (c == 0x18) {
        snprintf(t, sizeof t, "bt< ev18 link key ..%02x:%02x type %u", n > 3 ? p[3] : 0, p[2], n > 24 ? p[24] : 0);
        dbg_log(t); return;
    }
    snprintf(t, sizeof t, "bt< ev%02x ", c);
    trace_hex(t, p + 2, n - 2);
}
static uint16_t intr_seen[16];
static void trace_acl(int out, const uint8_t *p, size_t n)   // ACL: handle len, L2CAP len cid ...
{
    if (!BT_HCITRACE || n < 4) return;
    uint16_t acl = (uint16_t)((p[0] | p[1] << 8) & 0x0FFF);
    int pb = (p[1] >> 4) & 3;
    char t[48];
    if (pb == 1 || n < 8) { snprintf(t, sizeof t, "bt%c acl%u cont %u", out ? '>' : '<', acl, (unsigned)n - 4); dbg_log(t); return; }
    uint16_t cid = (uint16_t)(p[6] | p[7] << 8), psm = 0;
    for (int i = 0; i < BT_MAX_DEV; i++)                  // LE: SMP opcodes only (keys, nonces), no key presses
        if (HOST.dev[i].state != BD_FREE && HOST.dev[i].le && HOST.dev[i].acl == acl) {
            if (cid == 6) { snprintf(t, sizeof t, "bt%c %u smp %02x", out ? '>' : '<', acl, n > 8 ? p[8] : 0); dbg_log(t); return; }
            if (cid == 4 && n > 8 && (p[8] == 0x1B || p[8] == 0x1D) && !out) { if (intr_seen[acl & 15]++ >= 4) return; }
            snprintf(t, sizeof t, "bt%c %u/le%u ", out ? '>' : '<', acl, cid);
            trace_hex(t, p + 8, n - 8);
            return;
        }
    if (cid != 1)
        for (int i = 0; i < L2_MAX_CH; i++) {
            struct l2_ch *c = &HOST.l2.ch[i];
            if (c->state != L2_CLOSED && c->acl == acl && (out ? c->rcid : c->lcid) == cid) { psm = c->psm; break; }
        }
    if (psm == L2_PSM_HID_INTR && !out) {
        for (int i = 0; i < BT_MAX_DEV; i++)
            if (HOST.dev[i].state != BD_FREE && HOST.dev[i].acl == acl && (bt_manage_class(HOST.dev[i].addr) & 0x40)) return;
        if (intr_seen[acl & 15]++ >= 8) return;
    }
    snprintf(t, sizeof t, "bt%c %u/%04x ", out ? '>' : '<', acl, cid == 1 ? 1 : psm);
    trace_hex(t, p + 8, n - 8);
}

static void on_pkt(void *ctx, int type, const uint8_t *p, size_t n)
{
    (void)ctx;
    if (type == H4_EVT) {
        trace_evt(p, n);
        if (BT_HCITRACE && n >= 5 && p[0] == 0x03 && !p[2]) intr_seen[p[3] & 15] = 0;   // a new link
        hci_on_event(&HCI, p, n, now_us());
    }
    else if (type == H4_ACL && host_on) { trace_acl(0, p, n); bt_host_acl(&HOST, p, n); }
}

// Command results: B.step_ok = 1 ok, -1 failed; B.waiting cleared.
static uint8_t ver[8], rd_addr[6];
static void done(void *ctx, uint16_t op, int st, const uint8_t *r, size_t n)
{
    (void)ctx;
    if (op == HCD_LAUNCH_RAM) st = 0;                      // some firmware reboots before answering
    B.step_ok = st == 0 ? 1 : -1;
    B.waiting = 0;
    if (st) { char b[48]; snprintf(b, sizeof b, "command %04x status %d", op, st); blog(b, 0); }
    if (!st && op == 0x1001 && n >= 8) memcpy(ver, r, 8);
    if (!st && op == 0x1009 && n >= 6) memcpy(rd_addr, r, 6);
}
static void cmd(uint16_t op, const void *p, uint8_t n)
{
    B.waiting = 1; B.step_ok = 0;
    if (hci_cmd(&HCI, op, p, n, done, 0)) { B.waiting = 0; B.step_ok = -1; }
}

static int board_mac(uint8_t m[6])
{
    mbox[0] = 8 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00010003; mbox[3] = 6; mbox[4] = 0;
    mbox[5] = 0; mbox[6] = 0;
    mbox[7] = MBOX_TAG_LAST;
    if (!mbox_call(MBOX_CH_PROP)) return -1;
    const uint8_t *b = (const uint8_t *)&mbox[5];
    memcpy(m, b, 6);
    return 0;
}

static void baud_cmd(int early)
{
    if (early || FAST_BAUD == 115200) { B.waiting = 0; B.step_ok = 1; return; }
    uint8_t p[6] = { 0, 0, (uint8_t)FAST_BAUD, (uint8_t)(FAST_BAUD >> 8), (uint8_t)(FAST_BAUD >> 16), (uint8_t)(FAST_BAUD >> 24) };
    cmd(0xFC18, p, 6);
}

static void step(void)
{
    // a command's reply decides the next state; until then, nothing to do
    if (B.waiting) return;
    if (B.step_ok < 0 && B.st != B_DL && B.st != B_BAUD2) { char b[40]; snprintf(b, sizeof b, "%s step", bname[B.st]); fail(b); return; }
    switch (B.st) {
    case B_WAIT_DRIVE:
        if (!sysdrive_mounted()) return;
        B.st = B_LOAD;
        return;
    case B_LOAD: {
        size_t n = 0;
        B.hcd = st_read_file(HCD_PATH, 256 * 1024, &n);
        if (!B.hcd) { blog("no firmware: ", HCD_PATH); B.st = B_OFF; return; }
        int r = hcd_check(B.hcd, n);
        if (r < 0) { fail(r == -1 ? "firmware file malformed" : "firmware file has no launch"); free(B.hcd); B.hcd = 0; return; }
        B.hcd_n = n; B.records = r;
        char b[64]; snprintf(b, sizeof b, "firmware %u bytes, %d records", (unsigned)n, r); blog(b, 0);
        bt_power(0);
        wait_ms(20);
        B.t0 = read_cntpct();
        B.st = B_PWR_LOW;
        return;
    }
    case B_PWR_LOW:
        if (!waited()) return;
        bt_power(1);
        bt_uart_init(115200);
        txr_h = txr_n = 0;
        wait_ms(100);
        B.st = B_PWR_ON;
        return;
    case B_PWR_ON:
        if (!waited()) return;
        hci_flush(&HCI);
        cmd(HCI_OP(3, 3), 0, 0);                            // HCI_Reset
        B.st = B_RESET1;
        return;
    case B_RESET1:
        baud_cmd(1);
        B.st = B_BAUD1;
        return;
    case B_BAUD1:
        cmd(0xFC2E, 0, 0);                                  // download minidriver
        B.st = B_MINI;
        return;
    case B_MINI:                                            // the minidriver answered: 50 ms, then the patch
        wait_ms(50);
        B.hcd_off = 0;
        B.st = B_DL;
        return;
    case B_DL: {
        if (!waited()) return;
        if (B.step_ok < 0) { fail("patch record refused"); return; }
        struct hcd_cmd c;
        int r = hcd_next(B.hcd, B.hcd_n, &B.hcd_off, &c);
        if (r <= 0) { fail("patch ended without launch"); return; }
        cmd(c.opcode, c.params, c.len);
        B.sent++;
        if (c.opcode == HCD_LAUNCH_RAM) { B.st = B_LAUNCHED; wait_ms(250); }
        return;
    }
    case B_LAUNCHED:
        if (!waited()) return;
        free(B.hcd); B.hcd = 0;
        set_baud(115200);                           // the new firmware starts at 115200
        hci_flush(&HCI);
        cmd(HCI_OP(3, 3), 0, 0);
        B.st = B_RESET2;
        return;
    case B_RESET2:
        baud_cmd(0);
        B.st = B_BAUD2;
        return;
    case B_BAUD2: {
        if (B.step_ok < 0) { blog("no reply to 0xFC18: staying at 115200", 0); B.step_ok = 1; }
        else cur_fast = FAST_BAUD;
        set_baud(cur_fast);
        uint8_t m[6], a[6];
        if (board_mac(m)) { fail("no board MAC"); return; }
        // MAC + 2 (big-endian as printed), sent little-endian
        uint32_t lo = ((uint32_t)m[3] << 16 | (uint32_t)m[4] << 8 | m[5]) + 2;
        m[3] = (uint8_t)(lo >> 16); m[4] = (uint8_t)(lo >> 8); m[5] = (uint8_t)lo;
        memcpy(B.addr, m, 6);
        for (int i = 0; i < 6; i++) a[i] = m[5 - i];
        cmd(0xFC01, a, 6);
        B.st = B_ADDR;
        return;
    }
    case B_ADDR:
        cmd(0x1001, 0, 0);                                  // Read_Local_Version_Information
        B.st = B_INFO;
        return;
    case B_INFO: {
        cmd(0x1009, 0, 0);                                  // Read_BD_ADDR (checked below)
        B.st = B_UP;
        return;
    }
    case B_UP: {
        static int said;
        if (said && host_on) {
            if (want_pair_dev == 1) { want_pair_dev = 2; bt_host_connect(&HOST, pair_addr); }
            autopair_tick();
            pad_stats();
            return;
        }
        if (said++) return;
        char b[200];
        uint32_t ms = (uint32_t)((read_cntpct() - B.t0) * 1000 / read_cntfrq());
        snprintf(b, sizeof b, "up in %u ms: hci %u rev %04x, lmp %u sub %04x, mfr %u, %d records, slowest frame %u us (%s)",
                 (unsigned)ms, ver[0], ver[1] | ver[2] << 8, ver[3], ver[6] | ver[7] << 8, ver[4] | ver[5] << 8,
                 B.sent, (unsigned)B.max_us, bname[B.max_st]);
        blog(b, 0);
        snprintf(b, sizeof b, "address %02x:%02x:%02x:%02x:%02x:%02x (wanted ..:%02x:%02x), uart errors %u",
                 rd_addr[5], rd_addr[4], rd_addr[3], rd_addr[2], rd_addr[1], rd_addr[0], B.addr[4], B.addr[5],
                 (unsigned)bt_uart_errors());
        blog(b, 0);
        host_start();
        return;
    }
    default:
        return;
    }
}

// ---- running: the host core, bt.json, pads ---------------------------------
#define BT_JSON SYS_DRV "/system/config/bt.json"
#define BT_BAK  SYS_DRV "/system/config/bt.json.bak"
#ifndef BT_AUTOPAIR
#define BT_AUTOPAIR 0             // test builds: pair with the first pad a scan finds
#endif
static struct bts STORE;
static struct { int slot, kind; uint32_t reports, full, used, changes; uint8_t last[16]; } hp[BT_MAX_DEV];
#ifndef BT_PADDUMP
#define BT_PADDUMP 0              // test images only (-DBT_PADDUMP=1): pad reports' bytes, 2 a second at most; never keyboards
#endif
// Every 20 s while a pad is connected: its report counters (no report data).
static void pad_stats(void)
{
    static uint64_t next;
    uint64_t t = read_cntpct();
    if (t < next) return;
    next = t + 20ull * read_cntfrq();
    for (int i = 0; i < BT_MAX_DEV; i++) {
        if (hp[i].slot < 0 || HOST.dev[i].state != BD_UP) continue;
        char b[96];
        snprintf(b, sizeof b, "pad%d ..%02x:%02x r%u full%u dec%u", hp[i].slot + 1,
                 HOST.dev[i].addr[1], HOST.dev[i].addr[0], (unsigned)hp[i].reports,
                 (unsigned)hp[i].full, (unsigned)hp[i].used);
        blog(b, 0);
        snprintf(b, sizeof b, "pad%d changes%u uart%u pollmax%uus", hp[i].slot + 1,
                 (unsigned)hp[i].changes, (unsigned)bt_uart_errors(), (unsigned)B.max_us);
        blog(b, 0);
    }
}
static uint8_t sw_counter;

static int store_save(void)
{
    char *b = malloc(8192);
    if (!b) return -1;
    int result=-1;
    size_t n = bts_format(&STORE, b, 8192);
    if (n < 8192) {
        size_t on = 0;
        char *old = st_read_file(BT_JSON, 16384, &on);
        if (old) { st_write_atomic(BT_BAK, old, on); memset(old, 0, on); free(old); }
        f_mkdir(SYS_DRV "/system/config");
        int r = st_write_atomic(BT_JSON, b, n);
        result=r;
        blog(r ? "bt.json save failed" : "bt.json saved", 0);
    }
    memset(b, 0, n < 8192 ? n : 8192);
    free(b);
    return result;
}
static void store_forget_backup(void){f_unlink(BT_BAK);}
static void store_load(void)
{
    size_t n = 0;
    char *js = st_read_file(BT_JSON, 16384, &n);
    if (!js) js = st_read_file(BT_BAK, 16384, &n);
    bts_init(&STORE);
    if (js) { bts_parse(&STORE, js, n); memset(js, 0, n); free(js); }
    char b[48]; snprintf(b, sizeof b, "%d paired device(s)", STORE.n); blog(b, 0);
}

static int s_key_get(void *c, const uint8_t a[6], uint8_t k[16])
{
    (void)c;
    struct bts_dev *d = bts_find(&STORE, a);
    if (!d) return -1;
    memcpy(k, d->key, 16);
    return 0;
}
static void s_key_put(void *c, const uint8_t a[6], const uint8_t k[16], uint8_t t)
{
    (void)c;
    bts_remember(&STORE, a, k, t);
    const char *name=bt_manage_name(a);
    if (name && name[0]) bts_set_info(&STORE,a,name,0,0);
    store_save();
}
static void s_found(void *c, const uint8_t a[6], uint32_t cls, int rssi, const char *name)
{
    (void)c;
    bt_manage_found(a,cls,name);
    char b[100];
    snprintf(b, sizeof b, "found ..%02x:%02x class %06x rssi %d \"%s\"", a[1], a[0], (unsigned)cls, rssi, name);
    blog(b, 0);
    // major class peripheral (0x05), minor joystick/gamepad bits
    if (BT_AUTOPAIR && want_pair_dev < 0 && ((cls >> 8) & 0x1F) == 0x05 && (cls & 0x0C)) {
        memcpy(pair_addr, a, 6);
        want_pair_dev = 1;
    }
}
static void s_passkey(void *c, const uint8_t a[6], uint32_t pk)
{
    (void)c;
    bt_manage_passkey(a,pk);
    blog("passkey requested (keyboard pairing: UI pending)", 0);   // the number itself goes to the screen, not the log
}
static void s_paired(void *c, const uint8_t a[6], int ok)
{
    (void)c;
    char b[48]; snprintf(b, sizeof b, "..%02x:%02x %s", a[1], a[0], ok ? "paired" : "pairing failed"); blog(b, 0);
}
static void s_hid_up(void *c, int dev, uint16_t vid, uint16_t pid, const uint8_t *desc, size_t dlen)
{
    (void)c;
    if (!vid && !pid) {                                 // no Device ID record (SDP skipped): known pad names
        struct bts_dev *sv = bts_find(&STORE, HOST.dev[dev].addr);
        const char *nm = bt_manage_name(HOST.dev[dev].addr);
        if ((!nm || !nm[0]) && sv) nm = sv->name;
        if (nm && !strcmp(nm, "Pro Controller")) { vid = 0x057e; pid = 0x2009; }
        else if (nm && !strcmp(nm, "Wireless Controller")) { vid = 0x054c; pid = 0x05c4; }
    }
    int kind = gamepad_kind(vid, pid, 3, 0, 0), bk = 0;
    if (kind == PAD_KIND_PS4) bk = BTPAD_DS4;
    else if (kind == PAD_KIND_SWITCH) bk = BTPAD_SWITCH;
    else if (dlen && gamepad_hid_is_pad(desc, (unsigned)dlen)) kind = PAD_KIND_GENERIC;
    char b[80];
    snprintf(b, sizeof b, "HID %04x:%04x, descriptor %u bytes, %s", vid, pid, (unsigned)dlen,
             bk == BTPAD_DS4 ? "DS4" : bk == BTPAD_SWITCH ? "Switch Pro" : kind ? "generic pad" : "not a pad (keyboard/mouse: later)");
    blog(b, 0);
    memset(&hp[dev], 0, sizeof hp[dev]);
    hp[dev].slot = -1; hp[dev].kind = bk;
    memset(&standard_hid[dev],0,sizeof standard_hid[dev]);standard_mouse_buttons[dev]=0;
    hidkeys_report(&standard_keys_down[dev],0);memset(&standard_keys[dev],0,sizeof standard_keys[dev]);
    if (!kind) {
        int parsed=bt_hid_parse(&standard_hid[dev],desc,dlen);
        // Only with the report protocol: a device put into boot protocol below sends none of these.
        if(parsed>=0&&dlen>0&&hidkeys_parse(desc,(size_t)dlen,&standard_keys[dev])>0){snprintf(b,sizeof b,"hid: %d consumer / system key fields",standard_keys[dev].nf);blog(b,0);}
        uint32_t cls=bt_manage_class(HOST.dev[dev].addr);
        struct bts_dev *saved=bts_find(&STORE,HOST.dev[dev].addr);
        int keyboard=(cls&0x40)!=0,mouse=(cls&0x80)!=0;
        if(saved){keyboard|=!strcmp(saved->kind,"keyboard");mouse|=!strcmp(saved->kind,"mouse");}
        if(parsed<0&&(keyboard!=mouse)){bt_hid_boot(&standard_hid[dev],keyboard,mouse);uint8_t boot=0x70;bt_host_hid_send(&HOST,dev,0,&boot,1);}
        struct bt_hid *h=&standard_hid[dev];char key[64],name[64];
        if(h->keyboard){standard_key(dev,"keyboard",key);snprintf(name,sizeof name,"%s",saved&&saved->name[0]?saved->name:"Bluetooth keyboard");inputdev_connect(key,IDEV_KEYBOARD,IDEV_BT,dev,vid,pid,name,1);}
        if(h->mouse){standard_key(dev,"mouse",key);snprintf(name,sizeof name,"%s",saved&&saved->name[0]?saved->name:"Bluetooth mouse");inputdev_connect(key,IDEV_MOUSE,IDEV_BT,dev,vid,pid,name,1);}
        if(saved&&(h->keyboard||h->mouse)){bts_set_info(&STORE,HOST.dev[dev].addr,0,h->keyboard?"keyboard":"mouse",0);store_save();}
        return;
    }
    // gamepad.c calls are kept here, in s_hid_input and in s_hid_down only:
    // SMP stage 2 wraps them in L_USB (agent F).
    int slot = gamepad_attach_src(kind, vid, pid, desc, (unsigned)dlen, PAD_SRC_BLUETOOTH);
    if (slot < 0) { blog("no free pad slot", 0); return; }
    hp[dev].slot = slot;
    bt_manage_pad_attached(dev);
    {char key[64],name[64],addr[18];bts_addr_str(HOST.dev[dev].addr,addr);snprintf(key,sizeof key,"bt:%s",addr);
     struct bts_dev *saved=bts_find(&STORE,HOST.dev[dev].addr);
     snprintf(name,sizeof name,"%s",saved&&saved->name[0]?saved->name:kind==PAD_KIND_PS4?"DualShock 4":kind==PAD_KIND_PS5?"DualSense":kind==PAD_KIND_SWITCH?"Switch Pro":"Bluetooth controller");
     inputdev_pad_bind(slot,key,IDEV_BT,vid,pid,name);
     const char *tag=kind==PAD_KIND_PS4?"ds4":kind==PAD_KIND_SWITCH?"switch":"pad";
     if(saved&&(!saved->name[0]||strcmp(saved->kind,tag))){bts_set_info(&STORE,HOST.dev[dev].addr,name,tag,0);store_save();}}


    uint8_t o[96]; size_t n;
    if (bk == BTPAD_DS4) {
        n = ds4_enable_full(o, sizeof o); bt_host_hid_send(&HOST, dev, 0, o, n);
        n = ds4_output(o, sizeof o, 0, 0, 0, 0, 64); bt_host_hid_send(&HOST, dev, 1, o, n);   // light bar blue
    } else if (bk == BTPAD_SWITCH) {
        uint8_t a = 0x30;
        n = sw_subcmd(o, sizeof o, &sw_counter, SW_SC_MODE, &a, 1); bt_host_hid_send(&HOST, dev, 1, o, n);
        a = (uint8_t)(1u << slot);
        n = sw_subcmd(o, sizeof o, &sw_counter, SW_SC_LEDS, &a, 1); bt_host_hid_send(&HOST, dev, 1, o, n);
    }
}
static void s_hid_input(void *c, int dev, const uint8_t *f, size_t n)
{
    (void)c;
    if (hp[dev].slot < 0) {
        if(n<2||f[0]!=HIDP_DATA_IN)return;
        {uint32_t now=standard_keys_down[dev];   // the house key and its neighbours: their own report, or beside the keys
         if(hidkeys_decode(&standard_keys[dev],f+1,n-1,&now)){if(now&~standard_keys_down[dev])input_note_physical();hidkeys_report(&standard_keys_down[dev],now);}}
        uint8_t keys[32],boot[8];struct hid_mouse_state mouse={0};char key[64];
        int result=bt_hid_decode(&standard_hid[dev],f+1,n-1,keys,&mouse);
        if(result<0)return;
        if(result&1){standard_key(dev,"keyboard",key);bt_hid_boot_report(keys,boot);usbhid_bt_keyboard(dev,boot);keys[28]=usbhid_bt_keyboard_mods(dev);/* usages 224..231: a GUI tap in progress is withheld (hometap.h) */inputdev_keys(inputdev_lookup(key),keys);}
        if(result&2){standard_key(dev,"mouse",key);uint32_t mid=inputdev_lookup(key);
            inputdev_mouse_scale(mid,&mouse.dx,&mouse.dy);   // the device's pointer speed (Devices tab)
            inputdev_mouse(mid,mouse.dx,mouse.dy,mouse.wheel,mouse.buttons);
            uint32_t changed=standard_mouse_buttons[dev]^mouse.buttons;
            for(int b=0;b<8;b++)if(changed&(1u<<b))vinput_hw_mouse(VEV_MOUSE_BUTTON,b,(mouse.buttons>>b)&1,0);
            if(mouse.dx||mouse.dy)vinput_hw_mouse(VEV_MOUSE_MOVE,0,mouse.dx,mouse.dy);
            if(mouse.wheel||mouse.pan)vinput_hw_mouse(VEV_MOUSE_WHEEL,0,mouse.wheel,mouse.pan);
            if(changed||mouse.dx||mouse.dy||mouse.wheel||mouse.pan)input_note_physical();
            standard_mouse_buttons[dev]=mouse.buttons;
        }
        return;
    }
    uint8_t r[96];
    hp[dev].reports++;
    if (n > 1 && f[1] == 0x11) hp[dev].full++;
    size_t k = hp[dev].kind ? btpad_input(hp[dev].kind, f, n, r, sizeof r) : 0;
    if (!hp[dev].kind && n > 1 && f[0] == HIDP_DATA_IN && n - 1 <= sizeof r) { memcpy(r, f + 1, n - 1); k = n - 1; }
    if (!k) return;
    hp[dev].used++;
    // buttons and sticks (the first 10 bytes): changed since the last report?
    size_t cn = k < 10 ? k : 10;
    if (memcmp(hp[dev].last, r, cn)) { hp[dev].changes++; memcpy(hp[dev].last, r, cn); }
    if (BT_PADDUMP) {
        static uint64_t next;
        uint64_t t = read_cntpct();
        if (t >= next) {                                // short lines survive the kernel log's line limit
            next = t + read_cntfrq() / 2;
            char b[96]; int m = snprintf(b, sizeof b, "pad%d raw len%u:", hp[dev].slot + 1, (unsigned)k);
            for (size_t i = 0; i < k && i < 10; i++)
                m += snprintf(b + m, sizeof b - (size_t)m, " %02x", r[i]);
            blog(b, 0);
            if (hp[dev].kind == BTPAD_DS4 && k >= 43) {
                unsigned count = r[33];
                if (!count) { snprintf(b, sizeof b, "pad%d touch n0", hp[dev].slot + 1); blog(b, 0); }
                for (unsigned j = 0; j < count && j < 4 && 34 + 9 * (j + 1) <= k; j++) {
                    m = snprintf(b, sizeof b, "pad%d touch n%u [%u]:", hp[dev].slot + 1, count, j);
                    for (unsigned i = 34 + j * 9; i < 43 + j * 9; i++)
                        m += snprintf(b + m, sizeof b - (size_t)m, " %02x", r[i]);
                    blog(b, 0);
                }
            }
        }
    }
    gamepad_report(hp[dev].slot, r, (unsigned)k);
}
static void s_hid_down(void *c, int dev)
{
    (void)c;
    if (hp[dev].slot >= 0) gamepad_detach(hp[dev].slot);
    else {
        uint8_t release[8]={0};char key[64];usbhid_bt_keyboard(dev,release);
        hidkeys_report(&standard_keys_down[dev],0);memset(&standard_keys[dev],0,sizeof standard_keys[dev]);
        standard_key(dev,"keyboard",key);inputdev_disconnect(inputdev_lookup(key));
        standard_key(dev,"mouse",key);inputdev_disconnect(inputdev_lookup(key));
        for(int b=0;b<8;b++)if(standard_mouse_buttons[dev]&(1u<<b))vinput_hw_mouse(VEV_MOUSE_BUTTON,b,0,0);
        standard_mouse_buttons[dev]=0;memset(&standard_hid[dev],0,sizeof standard_hid[dev]);
    }
    char b[96];
    snprintf(b, sizeof b, "HID device gone (pad %d: reports %u, full %u, changed %u)", hp[dev].slot + 1,
             (unsigned)hp[dev].reports, (unsigned)hp[dev].full, (unsigned)hp[dev].changes);
    hp[dev].slot = -1;
    blog(b, 0);
}
static void s_log(void *c, const char *m) { (void)c; dbg_log(m); }
// LE bonds live in bt.json beside the Classic ones (key = LTK; never logged).
static int s_le_key_get(void *c, const uint8_t a[6], uint8_t *at, uint8_t ltk[16], uint8_t ediv[2], uint8_t rnd[8])
{
    (void)c;
    struct bts_dev *d = bts_find(&STORE, a);
    if (!d || !d->le) return -1;
    *at = (uint8_t)(d->le - 1); memcpy(ltk, d->key, 16); memcpy(ediv, d->ediv, 2); memcpy(rnd, d->rnd, 8);
    return 0;
}
static void s_le_key_put(void *c, const uint8_t a[6], uint8_t at, const uint8_t ltk[16], const uint8_t ediv[2], const uint8_t rnd[8])
{
    (void)c;
    struct bts_dev *d = bts_remember(&STORE, a, ltk, 16);
    d->le = (uint8_t)(at + 1); memcpy(d->ediv, ediv, 2); memcpy(d->rnd, rnd, 8);
    const char *name = bt_manage_name(a);
    if (name && name[0]) bts_set_info(&STORE, a, name, 0, 0);
    store_save();
}
static int s_le_bonded(void *c, int i, uint8_t a[6], uint8_t *at)
{
    (void)c;
    for (int j = 0, k = 0; j < STORE.n; j++)
        if (STORE.d[j].le && k++ == i) { memcpy(a, STORE.d[j].addr, 6); *at = (uint8_t)(STORE.d[j].le - 1); return 0; }
    return -1;
}
static void s_le_found(void *c, const uint8_t a[6], uint8_t at, unsigned app, int hid, const char *name)
{
    (void)c;
    bt_manage_found_le(a, at, app, hid, name);
}
static int s_random(void *c, uint8_t *p, size_t n)
{
    (void)c;
    if (rng_read(p, n) == 0) return 0;
    uint64_t x = read_cntpct() * 0x9E3779B97F4A7C15ull + (uintptr_t)p;   // generator not ready: a weak mix (just works is unauthenticated anyway)
    for (size_t i = 0; i < n; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; x += read_cntpct(); p[i] = (uint8_t)(x >> 24); }
    return 0;
}
static int acl_out(void *c, const uint8_t *p, size_t n)
{
    (void)c;
    int r = tx_put(p, n);
    if (!r && n > 1) trace_acl(1, p + 1, n - 1);
    return r;
}

// ---- LE scan probe (BT_HCITRACE): which nearby devices advertise over
// Bluetooth Low Energy (HID over GATT keyboards, remotes, Xbox pads), logged
// once per address and again when a name or the HID service turns up.
static struct { uint8_t a[6], bits; } le_seen[32];
static int le_n;
static void le_adv(const uint8_t *p, size_t n)          // LE Advertising Report, after the subevent code
{
    if (n < 1 || p[0] != 1) return;                     // controllers send one report per event
    const uint8_t *r = p + 1; n--;
    if (n < 10 || n < 10u + r[8]) return;
    const uint8_t *a = r + 2, *d = r + 9;
    uint8_t dl = r[8];
    char name[25] = "";
    unsigned app = 0;
    int hid = 0;
    for (size_t o = 0; o + 1 < dl; ) {
        uint8_t l = d[o];
        if (!l || o + 1 + l > dl) break;
        uint8_t t = d[o + 1]; const uint8_t *v = d + o + 2; unsigned vl = l - 1u;
        if ((t == 0x08 || t == 0x09) && !name[0]) { unsigned k = vl < sizeof name - 1 ? vl : sizeof name - 1; memcpy(name, v, k); name[k] = 0; }
        else if (t == 0x19 && vl >= 2) app = v[0] | v[1] << 8;
        else if (t == 0x02 || t == 0x03) for (unsigned i = 0; i + 1 < vl; i += 2) if ((v[i] | v[i + 1] << 8) == 0x1812) hid = 1;
        o += 1u + l;
    }
    for (unsigned i = 0; name[i]; i++) if (name[i] < 32 || name[i] == '"') name[i] = '?';
    int i;
    for (i = 0; i < le_n; i++) if (!memcmp(le_seen[i].a, a, 6)) break;
    if (i == le_n) { if (le_n == 32) le_n = i = 0; memcpy(le_seen[i].a, a, 6); le_seen[i].bits = 0x80; le_n++; }
    uint8_t bits = (uint8_t)((name[0] ? 1 : 0) | (hid ? 2 : 0) | (app ? 4 : 0));
    if (!(le_seen[i].bits & 0x80) && !(bits & ~le_seen[i].bits)) return;
    le_seen[i].bits = (uint8_t)((le_seen[i].bits | bits) & 0x7F);
    char b[96];
    snprintf(b, sizeof b, "bt: le ..%02x:%02x t%u a%u %d app %04x%s \"%s\"", a[1], a[0], r[0], r[1],
             (int8_t)d[dl], app, hid ? " HID" : "", name);
    dbg_log(b);
}
static void host_event(void *ctx, uint8_t code, const uint8_t *p, size_t n)
{
    (void)ctx;
    if (BT_HCITRACE && code == 0x3E && n > 1 && p[0] == 0x02) le_adv(p + 1, n - 1);
    if (host_on) bt_host_event(&HOST, code, p, n);
}

static void host_start(void)
{
    store_load();
    static const struct bt_sink sk = { s_key_get, s_key_put, s_found, s_passkey, s_paired, s_hid_up, s_hid_input, s_hid_down, s_log, 0,
                                       s_le_key_get, s_le_key_put, s_le_bonded, s_le_found, s_random };
    bt_host_init(&HOST, &HCI, &sk, acl_out, 0);
    HCI.io.event = host_event;
    host_on = 1;
    bt_host_start(&HOST);
}

// Test builds (BT_AUTOPAIR): while nothing is paired, scan 10 s out of
// every 15, so a pad put into pairing mode (DS4: hold Share + PS) at any
// time is found and paired; a failed attempt scans again.
static void autopair_tick(void)
{
    if (!BT_AUTOPAIR || STORE.n || want_pair_dev == 1 || HOST.pairing) return;
    for (int i = 0; i < BT_MAX_DEV; i++) if (HOST.dev[i].state != BD_FREE) return;   // pairing in progress
    static uint64_t next;
    uint64_t t = now_us();
    if (t < next) return;
    next = t + 15000000ull;
    want_pair_dev = -1;
    blog("no paired devices: scanning 10 s (test build)", 0);
    bt_host_scan(&HOST, 10);
}

void bt_kernel_frame(void)
{
    if (!USE_BT || chore_fg_skip(CH_BT)) return;
    NET_GUARD;
    static int init;
    if (!init) {
        init = 1;
        h4_rx_init(&H4, on_pkt, 0);
        struct hci_io io = { tx, on_event, 0 };
        hci_init(&HCI, &io);
        B.st = B_WAIT_DRIVE;
    }
    if (B.st == B_OFF || B.st == B_FAIL) return;
    uint64_t t = read_cntpct();
    int st = B.st;
    if (st >= B_PWR_ON) {
        uint8_t buf[256];
        size_t n;
        tx_drain(B.st == B_UP ? 300 : 4000);              // bring-up: patch records; up: small HID packets
        while ((n = bt_uart_read(buf, sizeof buf)) > 0) h4_rx_feed(&H4, buf, n);
        hci_poll(&HCI, now_us());
    }
    step();
    bt_manage_tick();
    if (st >= B_PWR_ON) hci_poll(&HCI, now_us());           // send what step() queued now
#ifdef BT_TRACE
    if (B.st != st && B.st != B_DL) { char b[64]; snprintf(b, sizeof b, "state %s -> %s (rx errors %u)", bname[st], bname[B.st], (unsigned)bt_uart_errors()); blog(b, 0); }
    static uint64_t step_t; static int step_st = -1, said_stuck;
    if (B.st != step_st) { step_st = B.st; step_t = read_cntpct(); said_stuck = 0; }
    else if (!said_stuck && B.st != B_UP && B.st != B_FAIL && read_cntpct() - step_t > 3 * read_cntfrq()) { said_stuck = 1; diag(bname[B.st]); }
#endif
    uint32_t us = (uint32_t)((read_cntpct() - t) * 1000000ULL / read_cntfrq());
    if (st != B_LOAD && us > B.max_us) { B.max_us = us; B.max_st = st; }
}

int bt_ready(void) { NET_GUARD; return B.st == B_UP; }

// ---- Devices overlay management: requests queued by the foreground --------
#define BT_FOUND_MAX 24
static struct {
  uint8_t addr[6];
  char name[64];
  uint32_t cls, order;
  uint8_t le, atype;      // found by the LE scan: its address type
} found[BT_FOUND_MAX];
static int found_n;
static uint32_t found_seq;
static uint64_t scan_until;
// Attempts started from the Devices list that failed (bt_manage.h).
#define BT_FAILED_MAX 8
static struct {
  uint8_t addr[6], stage, code, used;
  char name[64];
} failed_dev[BT_FAILED_MAX];
static unsigned failed_next;
static uint32_t fail_seen;
static const char *bt_manage_name(const uint8_t a[6]);
static void fail_clear(const uint8_t a[6]) {
  for (int i = 0; i < BT_FAILED_MAX; i++)
    if (failed_dev[i].used && !memcmp(failed_dev[i].addr, a, 6))
      failed_dev[i].used = 0;
}
static void fail_set(const uint8_t a[6], int stage, int code) {
  int at = -1;
  for (int i = 0; i < BT_FAILED_MAX; i++)
    if (failed_dev[i].used && !memcmp(failed_dev[i].addr, a, 6))
      at = i;
  for (int i = 0; at < 0 && i < BT_FAILED_MAX; i++)
    if (!failed_dev[i].used)
      at = i;
  if (at < 0)
    at = (int)(failed_next++ % BT_FAILED_MAX); // full: the oldest goes
  memcpy(failed_dev[at].addr, a, 6);
  failed_dev[at].stage = (uint8_t)stage;
  failed_dev[at].code = (uint8_t)code;
  failed_dev[at].used = 1;
  snprintf(failed_dev[at].name, sizeof failed_dev[at].name, "%s", bt_manage_name(a));
}
// The stack's own account of why that device's attempt ended, if it gave one.
static void fail_from_host(const uint8_t a[6], int stage) {
  if (HOST.fail_serial != fail_seen && !memcmp(HOST.fail.addr, a, 6))
    fail_set(a, HOST.fail.stage, HOST.fail.code);
  else
    fail_set(a, stage, 0);
  fail_seen = HOST.fail_serial;
}
static struct {
  uint8_t addr[6];
  int op;
} manage_q[8];
static unsigned manage_head, manage_tail;
static uint64_t pairing_until, passkey_until;
static uint64_t connect_deadline[BT_MAX_DEV];
static char management_note[96];
static uint32_t management_serial;
static void management_notice(const char *text) {
  snprintf(management_note, sizeof management_note, "%s", text);
  management_serial++;
}
static uint32_t display_passkey;
static int sent_player[BT_MAX_DEV];
static void bt_manage_pad_attached(int dev) {
  if (dev >= 0 && dev < BT_MAX_DEV)
    sent_player[dev] = 0;
}
static void bt_manage_passkey(const uint8_t a[6], uint32_t pk) {
  (void)a;
  display_passkey = pk % 1000000;
  passkey_until = now_us() + 60000000;
}
void bt_manage_found(const uint8_t a[6], uint32_t cls, const char *name) {
  int i;
  for (i = 0; i < found_n; i++)
    if (!memcmp(found[i].addr, a, 6))
      break;
  if (i == found_n) {
    if (found_n == BT_FOUND_MAX)
      return;
    found_n++;
    memcpy(found[i].addr, a, 6);
    found[i].name[0] = 0;
    found[i].order = ++found_seq;
  }
  found[i].cls = cls;
  found[i].le = 0;
  if (name && name[0])
    snprintf(found[i].name, sizeof found[i].name, "%s", name);
  struct bts_dev *saved = bts_find(&STORE, a);
  if (saved && name && name[0])
    snprintf(saved->name, sizeof saved->name, "%s", name);
}
// An LE advertiser: listed if it offers the HID service (a later scan
// response may only bring its name). Its class of device is made up from the
// appearance, so the list and the HID glue treat it like a Classic one.
void bt_manage_found_le(const uint8_t a[6], uint8_t at, unsigned app, int hid, const char *name) {
  int i;
  for (i = 0; i < found_n; i++)
    if (!memcmp(found[i].addr, a, 6))
      break;
  if (i == found_n) {
    if (!hid || found_n == BT_FOUND_MAX)
      return;
    found_n++;
    memcpy(found[i].addr, a, 6);
    found[i].name[0] = 0;
    found[i].order = ++found_seq;
    found[i].cls = 0;
  } else if (!found[i].le)
    return;  // the inquiry found this address: it stays a Classic row
  found[i].le = 1;
  found[i].atype = at;
  if (app)
    found[i].cls = app == 0x03C1 ? 0x002540 : app == 0x03C2 ? 0x002580 : (app == 0x03C3 || app == 0x03C4) ? 0x002508 : 0x0025C0;
  else if (!found[i].cls)
    found[i].cls = 0x0025C0;   // HID, kind unknown: keyboard + pointer
  if (name && name[0])
    snprintf(found[i].name, sizeof found[i].name, "%s", name);
}
static int le_of(const uint8_t a[6], uint8_t *at) {
  for (int i = 0; i < found_n; i++)
    if (!memcmp(found[i].addr, a, 6) && found[i].le) { *at = found[i].atype; return 1; }
  struct bts_dev *d = bts_find(&STORE, a);
  if (d && d->le) { *at = (uint8_t)(d->le - 1); return 1; }
  return 0;
}
static int management_row(struct bt_device_info *out, int n, int max,
                          const uint8_t a[6]) {
  for (int i = 0; i < n; i++)
    if (!memcmp(out[i].addr, a, 6))
      return i;
  if (n >= max)
    return -1;
  memset(out + n, 0, sizeof *out);
  memcpy(out[n].addr, a, 6);
  return n;
}
int bt_devices(struct bt_device_info *out, int max) {
  NET_GUARD;
  if (!out || max <= 0)
    return 0;
  int n = 0;
  for (int k = 0; k < STORE.n; k++) {
    int i = management_row(out, n, max, STORE.d[k].addr);
    if (i < 0)
      continue;
    if (i == n)
      n++;
    out[i].paired = 1;
    snprintf(out[i].name, sizeof out[i].name, "%s",
             STORE.d[k].name[0] ? STORE.d[k].name : "Saved Bluetooth device");
    out[i].supported = !STORE.d[k].kind[0] ? -1 : 1;
  }
  for (int k = 0; k < found_n; k++) {
    int i = management_row(out, n, max, found[k].addr);
    if (i < 0)
      continue;
    if (i == n)
      n++;
    if (found[k].name[0])
      snprintf(out[i].name, sizeof out[i].name, "%s", found[k].name);
    out[i].supported |=
        ((found[k].cls >> 8) & 31) == 5 && (found[k].cls & 0xcc) != 0;
    out[i].found_order = found[k].order;
  }
  for (int k = 0; k < BT_FAILED_MAX; k++)
    if (failed_dev[k].used) {
      int i = management_row(out, n, max, failed_dev[k].addr);
      if (i < 0)
        continue;
      if (i == n) { // no longer in the scan results: its name was kept
        n++;
        snprintf(out[i].name, sizeof out[i].name, "%s", failed_dev[k].name);
      }
      out[i].failed = 1;
      out[i].fail_stage = failed_dev[k].stage;
      out[i].fail_code = failed_dev[k].code;
    }
  for (int k = 0; k < BT_MAX_DEV; k++)
    if (HOST.dev[k].state != BD_FREE) {
      int i = management_row(out, n, max, HOST.dev[k].addr);
      if (i < 0)
        continue;
      if (i == n)
        n++;
      out[i].state = HOST.dev[k].state;
      out[i].connected = HOST.dev[k].state == BD_UP;
      if (HOST.dev[k].state == BD_UP) {
        out[i].supported = hp[k].slot >= 0 || standard_hid[k].keyboard ||
                           standard_hid[k].mouse;
        if (hp[k].slot >= 0)
          out[i].input_id = inputdev_pad_id(hp[k].slot);
      }
    }
  for (int i = 0; i < n; i++) {
    char addr[18], key[64];
    bts_addr_str(out[i].addr, addr);
    snprintf(key, sizeof key, "bt:%s", addr);
    if (!out[i].input_id)
      out[i].input_id = inputdev_lookup(key);
    snprintf(key, sizeof key, "bt:%s:keyboard", addr);
    out[i].keyboard_id = inputdev_lookup(key);
    snprintf(key, sizeof key, "bt:%s:mouse", addr);
    out[i].mouse_id = inputdev_lookup(key);
    if (!out[i].input_id)
      out[i].input_id =
          out[i].keyboard_id ? out[i].keyboard_id : out[i].mouse_id;
  }
  for (int i = 0; i < n; i++)
    if (!out[i].name[0])
      snprintf(out[i].name, sizeof out[i].name, "Bluetooth device");
  return n;
}
int bt_devices_scan(void) {
  NET_GUARD;
  if (!USE_BT || !host_on || B.st != B_UP)
    return -1;
  found_n = 0;
  bt_host_scan(&HOST, 10);
  scan_until = now_us() + 15000000; // an Inquiry Complete that never comes does not spin for ever
  HOST.pairing = 0;
  HOST.targeted_pairing = 0;
  management_notice("Scanning for Bluetooth devices...");
  pairing_until = now_us() + 15000000;
  passkey_until = 0;
  return 0;
}
int bt_devices_scanning(void) {
  NET_GUARD;
  return USE_BT && host_on && HOST.scanning && now_us() < scan_until;
}
int bt_device_action(const uint8_t a[6], int op) {
  NET_GUARD;
  if (!USE_BT || !host_on || B.st != B_UP || !a || op < 1 || op > 3)
    return -1;
  if (manage_tail - manage_head >= 8)
    return -1;
  memcpy(manage_q[manage_tail & 7].addr, a, 6);
  manage_q[manage_tail & 7].op = op;
  manage_tail++;
  management_notice(op == BT_DEVICE_CONNECT      ? "Connection requested"
                    : op == BT_DEVICE_DISCONNECT ? "Disconnect requested"
                                                 : "Forget requested");
  return 0;
}
void bt_manage_tick(void) {
  // Called by the BT owner only; no UI callback or foreground wait.
  if (!host_on)
    return;
  bt_host_tick(&HOST,now_us());
  for (int k = 0; k < BT_MAX_DEV; k++)
    if (connect_deadline[k]) {
      if (HOST.dev[k].state == BD_UP) {
        connect_deadline[k] = 0;
        passkey_until = 0;
        fail_clear(HOST.dev[k].addr);
        management_notice("Device connected");
      } else if (HOST.dev[k].state == BD_FREE) {
        connect_deadline[k] = 0;
        passkey_until = 0;
        fail_from_host(HOST.dev[k].addr, BT_FAIL_CONNECT);
        management_notice("Couldn't connect. Select the device to see why");
      } else if (now_us() >= connect_deadline[k]) {
        fail_set(HOST.dev[k].addr, BT_FAIL_TIMEOUT, 0);
        fail_seen = HOST.fail_serial;
        bt_host_disconnect(&HOST, k);
        connect_deadline[k] = 0;
        passkey_until = 0;
        management_notice("Couldn't connect. Select the device to see why");
      }
    }
  if (pairing_until && now_us() >= pairing_until) {
    pairing_until = 0;
    HOST.pairing = 0;
    uint8_t page = 2;
    hci_cmd(&HCI, 0x0c1a, &page, 1, 0, 0);
  }
  for (int k = 0; k < BT_MAX_DEV; k++) {
    if (HOST.dev[k].state != BD_UP || hp[k].slot < 0) {
      sent_player[k] = 0;
      continue;
    }
    int player = inputdev_pad_player(hp[k].slot);
    if (player < 1 || player == sent_player[k])
      continue;
    uint8_t rgb[3], out[96];
    inputdev_player_colour(player, rgb);
    size_t n = 0;
    if (hp[k].kind == BTPAD_DS4)
      n = ds4_output(out, sizeof out, 0, 0, rgb[0], rgb[1], rgb[2]);
    else if (hp[k].kind == BTPAD_SWITCH) {
      uint8_t leds = (uint8_t)(1u << ((player - 1) % 4));
      if (player > 4)
        leds = (uint8_t)(leds << 4);
      n = sw_subcmd(out, sizeof out, &sw_counter, SW_SC_LEDS, &leds, 1);
    }
    if (!n || bt_host_hid_send(&HOST, k, 1, out, n) == 0)
      sent_player[k] = player;
  }
  if (manage_head == manage_tail)
    return;
  unsigned i = manage_head++ & 7;
  uint8_t a[6];
  memcpy(a, manage_q[i].addr, 6);
  int op = manage_q[i].op;
  if (op == BT_DEVICE_CONNECT) {
    HOST.pairing = 1;
    HOST.targeted_pairing = 1;
    memcpy(HOST.pairing_addr, a, 6);
    pairing_until = now_us() + 60000000;
    fail_clear(a); // a new attempt: the old failure is history
    fail_seen = HOST.fail_serial;
    uint8_t at = 0;
    int dev = le_of(a, &at) ? bt_host_connect_le(&HOST, a, at) : bt_host_connect(&HOST, a);
    if (dev < 0) {
      fail_set(a, BT_FAIL_START, 0);
      management_notice("Couldn't connect. Select the device to see why");
    }
    else {
      connect_deadline[dev] = now_us() + 40000000;
      management_notice("Connecting to the selected device...");
    }
    return;
  }
  HOST.pairing=0;HOST.targeted_pairing=0;pairing_until=passkey_until=0;
  for (int k = 0; k < BT_MAX_DEV; k++)
    if (HOST.dev[k].state != BD_FREE && !memcmp(HOST.dev[k].addr, a, 6)) {
      connect_deadline[k]=0;bt_host_disconnect(&HOST, k);
    }
  if (op == BT_DEVICE_FORGET) {
    // Gone from the list whether or not it was ever paired: its failure and
    // its scan result go too.
    fail_clear(a);
    for (int i = 0; i < found_n; i++)
      if (!memcmp(found[i].addr, a, 6)) {
        found[i] = found[--found_n];
        break;
      }
  }
  if (op == BT_DEVICE_FORGET && bts_forget(&STORE, a) == 0) {
    bt_host_le_bonds_changed(&HOST);
    uint8_t request[7];
    memcpy(request, a, 6);
    request[6] = 0;
    hci_cmd(&HCI, 0x0c12, request, 7, 0, 0);
    if(store_save()<0)management_notice("Pairing removed; settings could not be saved");
    else{store_forget_backup();management_notice("Device forgotten");}
  }
}
int bt_pair_prompt(char *out, int max) {
  NET_GUARD;
  if (!out || max <= 0)
    return 0;
  if (passkey_until && now_us() < passkey_until) {
    snprintf(out, (size_t)max, "Type %06u on the Bluetooth device",
             display_passkey);
    return 1;
  }
  out[0] = 0;
  return 0;
}

static const char *bt_manage_name(const uint8_t a[6]) {
  for (int i = 0; i < found_n; i++)
    if (!memcmp(found[i].addr, a, 6))
      return found[i].name;
  return "";
}

static uint32_t bt_manage_class(const uint8_t a[6]) {
  for (int i = 0; i < found_n; i++)
    if (!memcmp(found[i].addr, a, 6))
      return found[i].cls;
  return 0;
}

uint32_t bt_devices_notice(char *out, int max) {
  NET_GUARD;
  if (out && max > 0)
    snprintf(out, (size_t)max, "%s", management_note);
  return management_serial;
}

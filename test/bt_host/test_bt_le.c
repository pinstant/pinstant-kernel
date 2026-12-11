// test_bt_le.c - host tests for src/kernel/bt/bt_le.c (LE legacy pairing,
// bonding, HID over GATT) on the real bt_host / bt_hci, against a scripted
// controller and an M3-like remote (keyboard + mouse reports). GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "bt_host.h"
#include "bt_h4.h"
#include "bt_aes.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }
static int hexb(const char *s, uint8_t *o, int msb_first)   // test vectors are printed most significant first
{
    int n = (int)strlen(s) / 2;
    for (int i = 0; i < n; i++) { unsigned v; sscanf(s + 2 * i, "%2x", &v); o[msb_first ? n - 1 - i : i] = (uint8_t)v; }
    return n;
}

static struct hci H;
static struct bt_host B;
static uint16_t ops[256]; static uint8_t opp[256][32]; static int nops;
static uint8_t acl[64][80]; static size_t acl_n[64]; static int nacl, seen;
static const uint8_t me[6] = { 0xB7, 0xC3, 0xF5, 0x32, 0xA6, 0xDC };
static const uint8_t m3[6] = { 0x24, 0x7C, 0x10, 0x20, 0x30, 0x40 };
static int nfound, found_hid, nup, ninput, ndown, nputs; static char found_name[50];
static uint8_t in_frame[64]; static size_t in_n; static size_t up_dlen;
static struct { int have; uint8_t at, ltk[16], ediv[2], rnd[8]; } bond;
static char logs[4096];

static int hsend(void *c, const uint8_t *p, size_t n) { (void)c; ops[nops % 256] = (uint16_t)(p[1] | p[2] << 8); memset(opp[nops % 256], 0, 32); memcpy(opp[nops % 256], p + 4, n - 4 < 32 ? n - 4 : 32); nops++; return 0; }
static void hevent(void *c, uint8_t code, const uint8_t *p, size_t n) { (void)c; bt_host_event(&B, code, p, n); }
static int aout(void *c, const uint8_t *p, size_t n) { (void)c; memcpy(acl[nacl % 64], p, n); acl_n[nacl % 64] = n; nacl++; return 0; }
static void lg(void *c, const char *m) { (void)c; strncat(logs, m, sizeof logs - strlen(logs) - 2); strcat(logs, "\n"); }
static void hup(void *c, int d, uint16_t v, uint16_t p, const uint8_t *desc, size_t dl) { (void)c; (void)d; (void)v; (void)p; (void)desc; nup++; up_dlen = dl; }
static void hin(void *c, int d, const uint8_t *f, size_t n) { (void)c; (void)d; ninput++; memcpy(in_frame, f, n); in_n = n; }
static void hdown(void *c, int d) { (void)c; (void)d; ndown++; }
static int lkget(void *c, const uint8_t a[6], uint8_t *at, uint8_t ltk[16], uint8_t ediv[2], uint8_t rnd[8])
{ (void)c; if (!bond.have || memcmp(a, m3, 6)) return -1; *at = bond.at; memcpy(ltk, bond.ltk, 16); memcpy(ediv, bond.ediv, 2); memcpy(rnd, bond.rnd, 8); return 0; }
static void lkput(void *c, const uint8_t a[6], uint8_t at, const uint8_t ltk[16], const uint8_t ediv[2], const uint8_t rnd[8])
{ (void)c; (void)a; bond.have = 1; bond.at = at; memcpy(bond.ltk, ltk, 16); memcpy(bond.ediv, ediv, 2); memcpy(bond.rnd, rnd, 8); nputs++; }
static int lbonded(void *c, int i, uint8_t a[6], uint8_t *at) { (void)c; if (i || !bond.have) return -1; memcpy(a, m3, 6); *at = bond.at; return 0; }
static void lfound(void *c, const uint8_t a[6], uint8_t at, unsigned app, int hid, const char *name)
{ (void)c; (void)at; (void)app; if (memcmp(a, m3, 6)) return; nfound++; found_hid |= hid; if (name[0]) snprintf(found_name, sizeof found_name, "%s", name); }
static int rnd(void *c, uint8_t *p, size_t n) { (void)c; for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(0x30 + i); return 0; }

static uint64_t T;
static void pump(void)
{
    for (int k = 0; k < 64; k++) {
        int before = nops;
        hci_poll(&H, T += 10);
        if (nops == before) return;
        uint16_t op = ops[(nops - 1) % 256];
        if (op == 0x1009) { uint8_t e[12] = { 0x0E, 10, 1, 0x09, 0x10, 0 }; memcpy(e + 6, me, 6); hci_on_event(&H, e, 12, T); }
        else if (op == 0x1005) { uint8_t e[] = { 0x0E, 11, 1, 0x05, 0x10, 0, 0xFD, 0x03, 0x40, 0x08, 0, 0x0A, 0 }; hci_on_event(&H, e, sizeof e, T); }
        else if (op == 0x2002) { uint8_t e[] = { 0x0E, 7, 1, 0x02, 0x20, 0, 0, 0, 0 }; hci_on_event(&H, e, sizeof e, T); }
        else { uint8_t e[] = { 0x0E, 4, 1, (uint8_t)op, (uint8_t)(op >> 8), 0 }; hci_on_event(&H, e, 6, T); }
    }
}
static int last_op(uint16_t op) { for (int i = nops - 1; i >= 0 && i >= nops - 256; i--) if (ops[i % 256] == op) return i % 256 + 1; return 0; }
static void ev(const uint8_t *e, size_t n) { hci_on_event(&H, e, n, T); pump(); }

// ---- the remote ----
static const uint8_t map[] = {
    0x05,0x01,0x09,0x06,0xA1,0x01,0x85,0x01,0x05,0x07,0x19,0xE0,0x29,0xE7,0x15,0x00,0x25,0x01,0x75,0x01,
    0x95,0x08,0x81,0x02,0x95,0x01,0x75,0x08,0x81,0x01,0x95,0x06,0x75,0x08,0x15,0x00,0x25,0x65,0x19,0x00,
    0x29,0x65,0x81,0x00,0xC0,
    0x05,0x01,0x09,0x02,0xA1,0x01,0x85,0x02,0x09,0x01,0xA1,0x00,0x05,0x09,0x19,0x01,0x29,0x03,0x15,0x00,
    0x25,0x01,0x95,0x03,0x75,0x01,0x81,0x02,0x95,0x01,0x75,0x05,0x81,0x01,0x05,0x01,0x09,0x30,0x09,0x31,
    0x15,0x81,0x25,0x7F,0x75,0x08,0x95,0x02,0x81,0x06,0xC0,0xC0 };
// HID service 0x10..0x1A: map 0x12, report id 1 value 0x14 (CCCD 0x15, ref 0x16), report id 2 value 0x18 (0x19, 0x1A)
static const struct { uint16_t h, uuid, val; } attrs[] = {
    { 0x11, 0x2803, 0x12 }, { 0x12, 0x2A4B, 0 }, { 0x13, 0x2803, 0x14 }, { 0x14, 0x2A4D, 0 }, { 0x15, 0x2902, 0 }, { 0x16, 0x2908, 0 },
    { 0x17, 0x2803, 0x18 }, { 0x18, 0x2A4D, 0 }, { 0x19, 0x2902, 0 }, { 0x1A, 0x2908, 0 } };
#define NATTR (int)(sizeof attrs / sizeof attrs[0])
static uint8_t preq[7], pres[7] = { 0x02, 0x03, 0x00, 0x01, 16, 0x00, 0x03 }, srand_[16], mconf[16], mrand[16];
static int cccd_written, smp_step;
static void peer(uint16_t cid, const uint8_t *p, size_t n)
{
    uint8_t f[80]; size_t k = 0;
    if (!n) return;
    if (cid == 6) {
        if (p[0] == 0x01) { memcpy(preq, p, 7); memcpy(f, pres, 7); k = 7; smp_step = 1; }
        else if (p[0] == 0x03) {                          // their confirm: ours back
            memcpy(mconf, p + 1, 16);
            uint8_t tk[16] = { 0 }; f[0] = 0x03; ble_c1(tk, srand_, preq, pres, 0, me, 0, m3, f + 1); k = 17;
        } else if (p[0] == 0x04) { memcpy(mrand, p + 1, 16); f[0] = 0x04; memcpy(f + 1, srand_, 16); k = 17; }
    } else if (cid == 4) {
        uint16_t a = (uint16_t)(p[1] | p[2] << 8);
        if (p[0] == 0x10) {
            if (a <= 1) { uint8_t r[] = { 0x11, 6, 1, 0, 5, 0, 0x00, 0x18, 0x10, 0, 0x1A, 0, 0x12, 0x18 }; memcpy(f, r, sizeof r); k = sizeof r; }
            else { uint8_t r[] = { 0x01, 0x10, p[1], p[2], 0x0A }; memcpy(f, r, 5); k = 5; }
        } else if (p[0] == 0x08) {
            f[0] = 0x09; f[1] = 7; k = 2;
            for (int i = 0; i < NATTR && k + 7 <= 23; i++)
                if (attrs[i].uuid == 0x2803 && attrs[i].h >= a) {
                    uint16_t v = attrs[i].val, u = attrs[i + 1].uuid;
                    uint8_t e[7] = { (uint8_t)attrs[i].h, 0, 0x12, (uint8_t)v, 0, (uint8_t)u, (uint8_t)(u >> 8) };
                    memcpy(f + k, e, 7); k += 7;
                }
            if (k == 2) { uint8_t r[] = { 0x01, 0x08, p[1], p[2], 0x0A }; memcpy(f, r, 5); k = 5; }
        } else if (p[0] == 0x04) {
            f[0] = 0x05; f[1] = 1; k = 2;
            for (int i = 0; i < NATTR && k + 4 <= 23; i++)
                if (attrs[i].h >= a) { uint8_t e[4] = { (uint8_t)attrs[i].h, 0, (uint8_t)attrs[i].uuid, (uint8_t)(attrs[i].uuid >> 8) }; memcpy(f + k, e, 4); k += 4; }
            if (k == 2) { uint8_t r[] = { 0x01, 0x04, p[1], p[2], 0x0A }; memcpy(f, r, 5); k = 5; }
        } else if (p[0] == 0x0A || p[0] == 0x0C) {
            size_t off = p[0] == 0x0C ? (size_t)(p[3] | p[4] << 8) : 0;
            f[0] = (uint8_t)(p[0] + 1); k = 1;
            if (a == 0x12) { size_t m = sizeof map - off > 22 ? 22 : sizeof map - off; memcpy(f + 1, map + off, m); k += m; }
            else if (a == 0x16) { f[1] = 1; f[2] = 1; k = 3; }
            else if (a == 0x1A) { f[1] = 2; f[2] = 1; k = 3; }
        } else if (p[0] == 0x12) { cccd_written++; f[0] = 0x13; k = 1; }
    }
    if (!k) return;
    uint8_t pkt[90] = { 0x40, 0x20, (uint8_t)(k + 4), 0, (uint8_t)k, 0, (uint8_t)cid, 0 };
    memcpy(pkt + 8, f, k);
    bt_host_acl(&B, pkt, k + 8);
    pump();
}
static void peer_run(void)
{
    while (seen < nacl) {
        const uint8_t *a = acl[seen % 64];
        size_t n = acl_n[seen % 64];
        seen++;
        { uint8_t nc[] = { 0x13, 5, 1, 0x40, 0x00, 1, 0 }; hci_on_event(&H, nc, sizeof nc, T); }
        if (n < 9) continue;
        peer((uint16_t)(a[7] | a[8] << 8), a + 9, n - 9);
    }
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    // crypto against the published vectors
    uint8_t k[16], in[16], out[16], want[16];
    hexb("000102030405060708090a0b0c0d0e0f", k, 0); hexb("00112233445566778899aabbccddeeff", in, 0);
    bt_aes128(k, in, out); hexb("69c4e0d86a7b0430d8cdb78070b4c55a", want, 0);
    check(!memcmp(out, want, 16), "AES-128: FIPS-197 C.1");
    uint8_t zero[16] = { 0 }, r[16], q[7], s[7], ia[6], ra[6];
    hexb("5783D52156AD6F0E6388274EC6702EE0", r, 1); hexb("07071000000101", q, 1); hexb("05000800000302", s, 1);
    hexb("A1A2A3A4A5A6", ia, 1); hexb("B1B2B3B4B5B6", ra, 1);
    ble_c1(zero, r, q, s, 1, ia, 0, ra, out); hexb("1e1e3fef878988ead2a74dc5bef13b86", want, 1);
    check(!memcmp(out, want, 16), "c1: Core Vol 3 Part H 2.2.3 example");
    uint8_t r1[16], r2[16];
    hexb("000F0E0D0C0B0A091122334455667788", r1, 1); hexb("010203040506070899AABBCCDDEEFF00", r2, 1);
    ble_s1(zero, r1, r2, out); hexb("9a1fe1f0e8b0f49b5b4216ae796da062", want, 1);
    check(!memcmp(out, want, 16), "s1: Core Vol 3 Part H 2.2.4 example");

    struct hci_io io = { hsend, hevent, 0 };
    hci_init(&H, &io);
    struct bt_sink sk = { 0, 0, 0, 0, 0, hup, hin, hdown, lg, 0, lkget, lkput, lbonded, lfound, rnd };
    bt_host_init(&B, &H, &sk, aout, 0);
    bt_host_start(&B); pump();
    check(!memcmp(B.le_addr, me, 6), "start: our address read for pairing");

    // scan: an M3-like advertisement, then its scan response with the name
    bt_host_scan(&B, 10); pump();
    check(last_op(0x200B) && last_op(0x200C) && B.le_scanning, "a scan also scans LE");
    uint8_t adv[64] = { 0x3E, 0, 0x02, 1, 0x00, 0x00 };
    memcpy(adv + 6, m3, 6);
    uint8_t ad[] = { 2, 0x01, 0x05, 3, 0x03, 0x12, 0x18, 3, 0x19, 0x80, 0x01 };
    adv[12] = sizeof ad; memcpy(adv + 13, ad, sizeof ad); adv[13 + sizeof ad] = (uint8_t)-60; adv[1] = (uint8_t)(12 + sizeof ad);
    ev(adv, 14 + sizeof ad);
    uint8_t sr[] = { 3, 0x09, 'M', '3' };
    adv[4] = 0x04; adv[12] = sizeof sr; memcpy(adv + 13, sr, sizeof sr); adv[13 + sizeof sr] = (uint8_t)-60; adv[1] = (uint8_t)(12 + sizeof sr);
    ev(adv, 14 + sizeof sr);
    check(nfound == 2 && found_hid && !strcmp(found_name, "M3"), "advertised HID service and its name reported");

    // connect + pair
    int d = bt_host_connect_le(&B, m3, 0); pump();
    int ci = last_op(0x200D);
    check(d == 0 && ci && !memcmp(opp[ci - 1] + 6, m3, 6) && opp[ci - 1][4] == 0 && !B.le_scanning, "LE create connection to it (scan stopped)");
    uint8_t cc[21] = { 0x3E, 19, 0x01, 0, 0x40, 0x00, 0, 0 };
    memcpy(cc + 8, m3, 6);
    for (int i = 0; i < 16; i++) srand_[i] = (uint8_t)(0xA0 + i);
    ev(cc, 21);
    peer_run();
    check(smp_step == 1 && preq[1] == 0x03 && preq[3] == 0x01, "connected: pairing request (no IO, bonding)");
    uint8_t tk[16] = { 0 }, c[16], stk[16];
    ble_c1(tk, mrand, preq, pres, 0, me, 0, m3, c);
    check(!memcmp(c, mconf, 16), "our confirm value checks out");
    int ei = last_op(0x2019);
    ble_s1(tk, srand_, mrand, stk);
    check(ei && !memcmp(opp[ei - 1] + 12, stk, 16) && !opp[ei - 1][10] && !opp[ei - 1][11], "their random checked: encryption with the STK");
    check(!strstr(logs, "a0a1"), "no keys in the log");
    uint8_t enc[] = { 0x08, 4, 0, 0x40, 0x00, 1 };
    ev(enc, sizeof enc);
    // key distribution: LTK, then EDIV + Rand
    uint8_t kd[] = { 0x40, 0x20, 21, 0, 17, 0, 6, 0, 0x06, 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };
    bt_host_acl(&B, kd, sizeof kd);
    uint8_t mi[] = { 0x40, 0x20, 15, 0, 11, 0, 6, 0, 0x07, 0x34, 0x12, 1,1,1,1,2,2,2,2 };
    bt_host_acl(&B, mi, sizeof mi);
    check(nputs == 1 && bond.ltk[0] == 1 && bond.ediv[0] == 0x34 && bond.rnd[7] == 2, "bond stored (LTK, EDIV, Rand)");
    for (int i = 0; i < 40 && B.dev[0].state != BD_UP; i++) peer_run();
    check(nup == 1 && up_dlen == sizeof map, "GATT: HID service, report map over read blobs: HID up");
    check(cccd_written == 2 && B.dev[0].ble.ch[1].id == 1 && B.dev[0].ble.ch[2].id == 2, "both input reports: references read, notifications on");
    uint8_t nt[] = { 0x40, 0x20, 10, 0, 6, 0, 4, 0, 0x1B, 0x18, 0x00, 0x01, 0x05, 0xFB };
    bt_host_acl(&B, nt, sizeof nt);
    check(ninput == 1 && in_n == 5 && in_frame[0] == 0xA1 && in_frame[1] == 2 && in_frame[2] == 1 && in_frame[4] == 0xFB, "notification arrives as a HID input report with its ID");
    uint8_t pu[] = { 0x40, 0x20, 16, 0, 12, 0, 5, 0, 0x12, 7, 8, 0, 0x18, 0, 0x28, 0, 0x04, 0, 0x2C, 0x01 };
    bt_host_acl(&B, pu, sizeof pu); pump();
    check(last_op(0x2013) && acl[(nacl - 1) % 64][9] == 0x13, "connection parameter update accepted");
    uint8_t dc[] = { 0x05, 4, 0, 0x40, 0x00, 0x13 };
    ev(dc, sizeof dc);
    check(ndown == 1 && B.dev[0].state == BD_FREE, "disconnect: HID down");

    // the bonded remote wakes: accept list, connection, stored key
    bt_host_tick(&B, 100000000); pump();
    ci = last_op(0x200D);
    check(last_op(0x2011) && ci && opp[ci - 1][4] == 1, "bonded device paged through the accept list");
    cc[4] = 0x41;
    ev(cc, 21);
    ei = last_op(0x2019);
    check(B.dev[0].le && B.dev[0].known && ei && opp[ei - 1][0] == 0x41 && opp[ei - 1][10] == 0x34 && opp[ei - 1][12] == 1, "reconnect encrypts with the stored LTK");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}

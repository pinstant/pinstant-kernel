// Host test: remote key taps (pinctl key, 80 ms hold) through the whole
// keyboard chain, frame by frame, to look for a lost key release.
//
//   remote.c  do_key / in_push / input_service   (copied: the queue, with
//             the usbhid_unread() gate: one state per read)
//   vinput.c  vinput_remote_kbd's diff -> vin_push -> kbd sink   (the real vin_*)
//   usbhid.c  usbhid_inject / handle_kbd_report / remerge / usbhid_poll
//             with the tap latch   (copied)
//   abi.c     pump(): poll_input (guard 4) then netabi_pump -> input_service
//             (copied order)
//
// Frames are 16 ms with random slow ones (up to 300 ms), taps every 400 ms,
// and a real keyboard (the K400) that holds and releases its own keys. Every
// tap must give the program exactly one down and one up, and no press may
// run into the next tap. Without the gate a slow frame delivered a tap's
// release and the next press together: one long hold, and the dashboard
// auto-repeated (🟪D's 0.4 s taps).
// GPL-2.0-or-later (this project).
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "vinput.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- usbhid.c (copied) ----------------------------------------------------
static uint8_t inj[8], k400[8], merged[8];
static int merged_fresh;
static uint8_t tapped_mod, tapped[6];
static int ntapped;
static void note_taps(const uint8_t *r)
{
    tapped_mod |= r[0];
    for (int i = 2; i < 8; i++) {
        uint8_t c = r[i];
        if (c < 4) continue;
        int seen = 0;
        for (int j = 0; j < ntapped; j++) if (tapped[j] == c) seen = 1;
        if (!seen && ntapped < 6) tapped[ntapped++] = c;
    }
}
static void remerge(void)
{
    memset(merged, 0, 8);
    int k = 2;
    merged[0] |= k400[0];
    for (int j = 2; j < 8 && k < 8; j++) if (k400[j]) merged[k++] = k400[j];
    merged[0] |= inj[0];
    for (int j = 2; j < 8 && k < 8; j++) if (inj[j]) merged[k++] = inj[j];
    merged_fresh = 1;
}
static void k400_report(const uint8_t *r)          // handle_kbd_report
{
    int changed = 0;
    for (int i = 0; i < 8; i++) { if (k400[i] != r[i]) changed = 1; k400[i] = r[i]; }
    if (!changed) return;
    note_taps(r);
    remerge();
}
static void usbhid_inject(const uint8_t *report)
{
    for (int i = 0; i < 8; i++) inj[i] = report[i];
    note_taps(inj);
    remerge();
}
static int usbhid_poll(uint8_t *report)
{
    if (!merged_fresh) return 0;
    merged_fresh = 0;
    for (int i = 0; i < 8; i++) report[i] = merged[i];
    int extra = 0;
    report[0] |= tapped_mod;
    for (int t = 0; t < ntapped; t++) {
        int held = 0, slot = -1;
        for (int i = 2; i < 8; i++) {
            if (report[i] == tapped[t]) held = 1;
            if (!report[i] && slot < 0) slot = i;
        }
        if (!held && slot >= 0) { report[slot] = tapped[t]; extra = 1; }
    }
    if (tapped_mod & ~merged[0]) extra = 1;
    tapped_mod = 0;
    ntapped = 0;
    if (extra) merged_fresh = 1;
    return 1;
}

// ---- vinput.c's remote keyboard (vinput_remote_kbd, same diff) ------------
static struct vin V;
static int remote_kbd;
static uint64_t now_us;
static void s_kbd(const uint8_t r[8]) { usbhid_inject(r); }
static const struct vin_sink SINK = { s_kbd, 0, 0, 0, 0, 0 };
static void vinput_remote_kbd(const uint8_t rep[8])
{
    if (!remote_kbd) remote_kbd = vin_create(&V, VIN_OWNER_REMOTE, VIN_KEYBOARD, 0, -1, "pinctl keyboard", now_us);
    struct vin_dev *d = &V.dev[(remote_kbd & 0xFF) - 1];
    struct vin_ev ev[16];
    int n = 0;
    for (int b = 0; b < 8; b++) {
        int was = (d->rep[0] >> b) & 1, is = (rep[0] >> b) & 1;
        if (was != is) ev[n++] = (struct vin_ev){ VEV_KEY, (uint16_t)(0xE0 + b), is, 0 };
    }
    for (int k = 2; k < 8; k++) {
        uint8_t u = d->rep[k];
        if (!u) continue;
        int still = 0;
        for (int j = 2; j < 8; j++) if (rep[j] == u) still = 1;
        if (!still && n < 16) ev[n++] = (struct vin_ev){ VEV_KEY, u, 0, 0 };
    }
    for (int k = 2; k < 8; k++) {
        uint8_t u = rep[k];
        if (!u) continue;
        int was = 0;
        for (int j = 2; j < 8; j++) if (d->rep[j] == u) was = 1;
        if (!was && n < 16) ev[n++] = (struct vin_ev){ VEV_KEY, u, 1, 0 };
    }
    vin_push(&V, VIN_OWNER_REMOTE, remote_kbd, ev, n, now_us);
}

// ---- remote.c's queue (copied) ----------------------------------------------
struct inev { uint32_t at; uint8_t rep[8]; };
static struct inev inq[32];
static int inq_n;
static uint8_t held_rep[8];
static uint32_t now_ms(void) { return (uint32_t)(now_us / 1000); }
static void in_push(uint32_t at, const uint8_t rep[8])
{
    if (inq_n >= 32) return;
    inq[inq_n].at = at;
    memcpy(inq[inq_n].rep, rep, 8);
    inq_n++;
}
static int gate = 1;                               // 1: wait until the last state was read (the fix)
static void input_service(void)
{
    uint32_t n = now_ms();
    while (inq_n && (int32_t)(n - inq[0].at) >= 0) {
        if (gate && memcmp(inq[0].rep, held_rep, 8) && merged_fresh) break;   // usbhid_unread()
        memcpy(held_rep, inq[0].rep, 8);
        vinput_remote_kbd(held_rep);
        memmove(inq, inq + 1, sizeof inq[0] * (size_t)(inq_n - 1));
        inq_n--;
    }
}
static uint32_t in_tail_time(void) { return inq_n ? inq[inq_n - 1].at : now_ms(); }
static void do_tap(int usage, int hold)
{
    uint8_t r[8];
    memcpy(r, held_rep, 8);
    if (inq_n) memcpy(r, inq[inq_n - 1].rep, 8);
    int slot = -1, have = -1;
    for (int i = 2; i < 8; i++) { if (r[i] == usage) have = i; if (!r[i] && slot < 0) slot = i; }
    uint32_t t = in_tail_time();
    if (have < 0 && slot >= 0) r[slot] = (uint8_t)usage;
    in_push(t, r);
    for (int i = 2; i < 8; i++) if (r[i] == usage) r[i] = 0;
    in_push(t + (uint32_t)hold, r);
    in_push(t + (uint32_t)hold + 40, r);
}

// ---- abi.c: the program's view --------------------------------------------
static uint8_t hid_prev[8];
static int downs[256], ups[256];
static uint64_t down_at[256];
static int64_t longest[256];
static void poll_input(void)
{
    uint8_t r[8];
    for (int guard = 0; guard < 4 && usbhid_poll(r); guard++) {
        for (int i = 2; i < 8; i++) {
            if (!hid_prev[i]) continue;
            int still = 0;
            for (int j = 2; j < 8; j++) if (r[j] == hid_prev[i]) still = 1;
            if (still) continue;
            ups[hid_prev[i]]++;
            int64_t h = (int64_t)(now_us - down_at[hid_prev[i]]);
            if (h > longest[hid_prev[i]]) longest[hid_prev[i]] = h;
        }
        for (int i = 2; i < 8; i++) {
            if (r[i] < 4) continue;
            int was = 0;
            for (int j = 2; j < 8; j++) if (hid_prev[j] == r[i]) was = 1;
            if (was) continue;
            downs[r[i]]++;
            down_at[r[i]] = now_us;
        }
        memcpy(hid_prev, r, 8);
    }
}

static uint32_t rng = 12345;
static uint32_t rnd(uint32_t n) { rng = rng * 1103515245u + 12345u; return (rng >> 8) % n; }

static void run(const char *name, int gap_ms, int slow_pct, int k400_on, int taps)
{
    memset(&V, 0, sizeof V); vin_init(&V, &SINK); remote_kbd = 0;
    memset(inj, 0, 8); memset(k400, 0, 8); memset(merged, 0, 8); merged_fresh = 0; ntapped = 0; tapped_mod = 0;
    inq_n = 0; memset(held_rep, 0, 8); memset(hid_prev, 0, 8);
    memset(downs, 0, sizeof downs); memset(ups, 0, sizeof ups); memset(longest, 0, sizeof longest);
    now_us = 1000000;
    const int KEY = 0x51;                           // Down arrow
    uint64_t next_tap = now_us, end = now_us + (uint64_t)taps * gap_ms * 1000 + 1000000;
    int sent = 0;
    uint8_t krep[8] = { 0 };
    while (now_us < end) {
        // the frame: pump = poll_input, then the network (injects)
        poll_input();
        if (k400_on && rnd(100) < 20) {             // the K400: hold / release its own keys, repeat reports
            if (rnd(2)) krep[2] = krep[2] ? 0 : 0x04; // 'a'
            if (rnd(4) == 0) krep[0] ^= 0x02;        // shift
            k400_report(krep);
        }
        if (sent < taps && now_us >= next_tap) { do_tap(KEY, 80); sent++; next_tap += (uint64_t)gap_ms * 1000; }
        input_service();
        uint32_t f = rnd(100) < slow_pct ? 16 + rnd(300) : 16;
        now_us += f * 1000u;
    }
    poll_input();
    printf("  %-28s taps %d: downs %d ups %d, longest hold %lld ms\n", name, taps, downs[KEY], ups[KEY], (long long)(longest[KEY] / 1000));
    if (!gate) return;
    CHECK(downs[KEY] == taps, "%s: %d downs for %d taps", name, downs[KEY], taps);
    CHECK(ups[KEY] == downs[KEY], "%s: %d downs, %d ups (a release lost)", name, downs[KEY], ups[KEY]);
    // a press lasts its hold plus at most the frames that delivered it
    CHECK(longest[KEY] <= (80 + 2 * 316) * 1000, "%s: held %lld ms (more than the hold and two slow frames)", name, (long long)(longest[KEY] / 1000));
}

int main(void)
{
    printf("before the fix (every due state at once; not checked):\n");
    gate = 0;
    run("400 ms, slow frames, K400", 400, 15, 1, 400);
    gate = 1;
    printf("with the gate (one state per read):\n");
    run("400 ms apart", 400, 0, 0, 200);
    run("400 ms, slow frames", 400, 15, 0, 200);
    run("400 ms, slow frames, K400", 400, 15, 1, 400);
    run("150 ms apart, slow, K400", 150, 15, 1, 400);
    run("600 ms, slow frames, K400", 600, 15, 1, 200);
    printf(fails ? "taps: %d FAILED\n" : "taps: all passed\n", fails);
    return fails != 0;
}

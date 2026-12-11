// test_bt_l2cap.c - host tests for src/kernel/bt/bt_l2cap.c. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include "bt_l2cap.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static uint8_t out[16][700]; static size_t out_len[16]; static int nout;
static int tx(void *c, uint16_t acl, const uint8_t *f, size_t n) { (void)c; (void)acl; memcpy(out[nout % 16], f, n); out_len[nout % 16] = n; nout++; return 0; }
static int nopen, nclose, ndata, allow = 1; static size_t data_len; static uint8_t data0;
static void opened(void *c, struct l2_ch *ch) { (void)c; (void)ch; nopen++; }
static void closed(void *c, struct l2_ch *ch, int r) { (void)c; (void)ch; (void)r; nclose++; }
static void data(void *c, struct l2_ch *ch, const uint8_t *p, size_t n) { (void)c; (void)ch; ndata++; data_len = n; data0 = p[0]; }
static int accept(void *c, uint16_t acl, uint16_t psm) { (void)c; (void)acl; return allow && (psm == L2_PSM_HID_CTRL || psm == L2_PSM_HID_INTR); }

static struct l2 L;
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
// deliver a signalling command from the peer on ACL 0x40 (one fragment)
static void sig_in(uint8_t code, uint8_t id, const uint8_t *d, uint16_t dl)
{
    uint8_t f[128];
    put16(f, (uint16_t)(4 + dl)); put16(f + 2, 1);
    f[4] = code; f[5] = id; put16(f + 6, dl);
    if (dl) memcpy(f + 8, d, dl);
    l2_on_acl(&L, 0x2040, f, 8u + dl);
}
static const uint8_t *last_sig(void) { return out[(nout - 1) % 16] + 4; }

int main(void)
{
    struct l2_io io = { tx, opened, closed, data, accept, 0 };
    l2_init(&L, &io);

    // we connect to HID control
    struct l2_ch *c = l2_connect(&L, 0x40, L2_PSM_HID_CTRL);
    const uint8_t *s = last_sig();
    check(c && s[0] == 2 && s[4] == 0x11 && s[5] == 0 && c->lcid == 0x40, "connection request for PSM 0x11");
    uint8_t d[16];
    put16(d, 0x0071); put16(d + 2, c->lcid); put16(d + 4, 0); put16(d + 6, 0);
    sig_in(3, s[1], d, 8);
    s = last_sig();
    check(c->state == L2_CONFIG && c->rcid == 0x71 && s[0] == 4, "connected: our configuration request sent");
    uint8_t our_id = s[1];
    put16(d, c->lcid); put16(d + 2, 0); put16(d + 4, 0);
    sig_in(5, our_id, d, 6);
    check(c->state == L2_CONFIG && nopen == 0, "our config accepted, theirs pending");
    put16(d, c->lcid); put16(d + 2, 0); d[4] = 1; d[5] = 2; put16(d + 6, 185);
    sig_in(4, 9, d, 8);
    s = last_sig();
    check(s[0] == 5 && s[1] == 9 && c->state == L2_OPEN && nopen == 1 && c->rmtu == 185, "their config answered: open, their MTU kept");

    // data both ways
    uint8_t rep[] = { 0x0C, 0x00, 0x48, 0x00, 0xA1, 0x01, 0x80 };   // len 3, CID 0x48? (rewritten below)
    put16(rep, 3); put16(rep + 2, c->lcid);
    l2_on_acl(&L, 0x2040, rep, 7);
    check(ndata == 1 && data_len == 3 && data0 == 0xA1, "data on the channel delivered");
    uint8_t big[200] = { 0 };
    check(l2_send(&L, c, big, 186) == -1 && l2_send(&L, c, big, 185) == 0, "send honours the peer's MTU");
    check(out_len[(nout - 1) % 16] == 189 && out[(nout - 1) % 16][2] == 0x71, "frame to their CID");

    // fragmented frame: start + continuation
    uint8_t f1[] = { 0x05, 0x00, 0, 0, 0xA1, 0x30 }; put16(f1 + 2, c->lcid);
    uint8_t f2[] = { 0x01, 0x02, 0x03 };
    ndata = 0;
    l2_on_acl(&L, 0x2040, f1, sizeof f1);
    check(ndata == 0, "first fragment held");
    l2_on_acl(&L, 0x1040, f2, sizeof f2);
    check(ndata == 1 && data_len == 5, "reassembled");
    l2_on_acl(&L, 0x1040, f2, sizeof f2);
    check(L.bad == 1, "stray continuation counted");

    // the pad connects to us (interrupt channel)
    put16(d, L2_PSM_HID_INTR); put16(d + 2, 0x0080);
    sig_in(2, 20, d, 4);
    s = last_sig();
    struct l2_ch *in = l2_find_psm(&L, 0x40, L2_PSM_HID_INTR);
    check(in && in->rcid == 0x80 && s[0] == 4, "incoming accepted, our config request follows");
    const uint8_t *rsp = out[(nout - 2) % 16] + 4;
    check(rsp[0] == 3 && rsp[1] == 20 && rsp[8] == 0 && rsp[9] == 0, "connection response: success");
    put16(d, in->lcid); put16(d + 2, 0);
    sig_in(4, 21, d, 4);
    put16(d, in->lcid); put16(d + 2, 0); put16(d + 4, 0);
    sig_in(5, s[1], d, 6);
    check(in->state == L2_OPEN && nopen == 2, "incoming channel open");

    // refused PSM
    put16(d, 0x0003); put16(d + 2, 0x0090);
    sig_in(2, 30, d, 4);
    s = last_sig();
    check(s[0] == 3 && s[8] == 2, "unknown PSM refused");

    // peer disconnects control
    put16(d, c->lcid); put16(d + 2, 0x71);
    sig_in(6, 31, d, 4);
    s = last_sig();
    check(s[0] == 7 && c->state == L2_CLOSED && nclose == 1, "disconnect answered, channel closed");

    // link down closes the rest
    l2_link_down(&L, 0x40);
    check(in->state == L2_CLOSED && nclose == 2, "link down closes every channel");

    // malformed: a signal claiming more than it has
    uint8_t m[] = { 0x08, 0x00, 0x01, 0x00, 0x02, 0x05, 0x40, 0x00, 0, 0, 0, 0 };
    unsigned b0 = L.bad;
    l2_on_acl(&L, 0x2040, m, sizeof m);
    check(L.bad == b0 + 1, "truncated signal counted, nothing sent");
    // unknown signal code -> command reject
    sig_in(0x7F, 40, 0, 0);
    s = last_sig();
    check(s[0] == 1 && s[1] == 40, "unknown signal rejected");
    // echo
    sig_in(8, 41, 0, 0);
    check(last_sig()[0] == 9, "echo answered");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}

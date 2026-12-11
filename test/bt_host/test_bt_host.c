// test_bt_host.c - host tests for src/kernel/bt/bt_host.c on top of the
// real bt_hci / bt_l2cap / bt_sdp, with a scripted controller. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "bt_host.h"
#include "bt_h4.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static struct hci H;
static struct bt_host B;
static uint16_t ops[64]; static uint8_t opp[64][32]; static int nops;
static uint8_t acl_sent[32][700]; static size_t acl_len[32]; static int nacl;
static int keyed; static uint8_t stored_key[16]; static int nput, nup, ninput, ndown, npaired, nfound;
static uint16_t up_vid, up_pid; static size_t up_dlen; static char found_name[50];
static char logs[2048];

static int hsend(void *c, const uint8_t *p, size_t n) { (void)c; ops[nops % 64] = (uint16_t)(p[1] | p[2] << 8); memcpy(opp[nops % 64], p + 4, n - 4 < 32 ? n - 4 : 32); nops++; return 0; }
static void hevent(void *c, uint8_t code, const uint8_t *p, size_t n) { (void)c; bt_host_event(&B, code, p, n); }
static int aout(void *c, const uint8_t *p, size_t n) { (void)c; memcpy(acl_sent[nacl % 32], p, n); acl_len[nacl % 32] = n; nacl++; return 0; }
static int kget(void *c, const uint8_t a[6], uint8_t k[16]) { (void)c; (void)a; if (!keyed) return -1; memcpy(k, stored_key, 16); return 0; }
static void kput(void *c, const uint8_t a[6], const uint8_t k[16], uint8_t t) { (void)c; (void)a; (void)t; memcpy(stored_key, k, 16); keyed = 1; nput++; }
static void found(void *c, const uint8_t a[6], uint32_t cls, int rssi, const char *nm) { (void)c; (void)a; (void)cls; (void)rssi; nfound++; snprintf(found_name, sizeof found_name, "%s", nm); }
static void paired(void *c, const uint8_t a[6], int ok) { (void)c; (void)a; if (ok) npaired++; }
static void hup(void *c, int d, uint16_t v, uint16_t p, const uint8_t *desc, size_t dl) { (void)c; (void)d; (void)desc; nup++; up_vid = v; up_pid = p; up_dlen = dl; }
static void hin(void *c, int d, const uint8_t *f, size_t n) { (void)c; (void)d; (void)f; (void)n; ninput++; }
static void hdown(void *c, int d) { (void)c; (void)d; ndown++; }
static void lg(void *c, const char *m) { (void)c; strncat(logs, m, sizeof logs - strlen(logs) - 2); strcat(logs, "\n"); }

// controller: answer each sent command (Command Status for link-control ones)
static uint64_t T;
static void pump(void)
{
    for (int k = 0; k < 40; k++) {
        int before = nops;
        hci_poll(&H, T += 10);
        if (nops == before) return;
        uint16_t op = ops[(nops - 1) % 64];
        uint8_t ev[16];
        if ((op >> 10) == 1) { uint8_t e[] = { 0x0F, 4, 0, 1, (uint8_t)op, (uint8_t)(op >> 8) }; memcpy(ev, e, sizeof e); hci_on_event(&H, ev, 6, T); }
        else if (op == 0x1005) { uint8_t e[] = { 0x0E, 11, 1, 0x05, 0x10, 0, 0xFD, 0x03, 0x40, 0x08, 0, 0x0A, 0 }; hci_on_event(&H, e, sizeof e, T); }
        else { uint8_t e[] = { 0x0E, 4, 1, (uint8_t)op, (uint8_t)(op >> 8), 0 }; memcpy(ev, e, sizeof e); hci_on_event(&H, ev, 6, T); }
    }
}
static int sent_op(uint16_t op) { for (int i = 0; i < nops && i < 64; i++) if (ops[i] == op) return i + 1; return 0; }
static void ev(const uint8_t *e, size_t n) { hci_on_event(&H, e, n, T); pump(); }

// the peer's side of L2CAP, minimal: answer our requests on ACL 0x0040
static uint8_t pad[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
static void peer_acl(const uint8_t *l2, size_t n)
{
    uint8_t pkt[700];
    pkt[0] = 0x40; pkt[1] = 0x20; pkt[2] = (uint8_t)n; pkt[3] = (uint8_t)(n >> 8);
    memcpy(pkt + 4, l2, n);
    bt_host_acl(&B, pkt, n + 4);
    pump();
}
static uint16_t rcid_next = 0x0070;
static void peer_sig(uint8_t code, uint8_t id, const uint8_t *d, uint16_t dl)
{
    uint8_t f[128];
    f[0] = (uint8_t)(4 + dl); f[1] = 0; f[2] = 1; f[3] = 0;
    f[4] = code; f[5] = id; f[6] = (uint8_t)dl; f[7] = 0;
    if (dl) memcpy(f + 8, d, dl);
    peer_acl(f, 8u + dl);
}
// handle every new frame we sent: answer conn/config requests, SDP queries
static int seen_acl;
static const uint8_t hdesc[] = { 0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0xC0 };
static void peer_run(void)
{
    while (seen_acl < nacl) {
        const uint8_t *a = acl_sent[seen_acl % 32] + 5;    // past H4 type + ACL header
        seen_acl++;
        { uint8_t nc[] = { 0x13, 5, 1, 0x40, 0x00, 1, 0 }; hci_on_event(&H, nc, sizeof nc, T); }   // the controller sent it
        uint16_t cid = (uint16_t)(a[2] | a[3] << 8);
        const uint8_t *s = a + 4;
        if (cid == 1 && s[0] == 2) {                       // conn req -> success
            uint16_t psm = (uint16_t)(s[4] | s[5] << 8), scid = (uint16_t)(s[6] | s[7] << 8);
            (void)psm;
            uint8_t r[8] = { (uint8_t)rcid_next, 0, (uint8_t)scid, (uint8_t)(scid >> 8), 0, 0, 0, 0 };
            rcid_next++;
            peer_sig(3, s[1], r, 8);
            uint8_t c[4] = { (uint8_t)scid, (uint8_t)(scid >> 8), 0, 0 };      // their config request
            peer_sig(4, 0x50, c, 4);
        } else if (cid == 1 && s[0] == 4) {                // our config req -> success
            uint8_t r[6] = { 0, 0, 0, 0, 0, 0 };
            r[0] = 0; // source CID in a response = the requester's (our lcid): find from dcid we were given
            uint16_t dcid = (uint16_t)(s[4] | s[5] << 8);
            // map their cid back to our cid: we answer with our lcid = (dcid - 0x70) + 0x40
            uint16_t ours = (uint16_t)(dcid - 0x70 + 0x40);
            r[0] = (uint8_t)ours; r[1] = (uint8_t)(ours >> 8);
            peer_sig(5, s[1], r, 6);
        } else if (cid >= 0x70 && s[0] == 0x06) {           // SDP request
            uint16_t tid = (uint16_t)(s[1] << 8 | s[2]);
            uint16_t uuid = (uint16_t)(s[8] << 8 | s[9]);
            uint8_t body[64]; size_t k = 0;
            if (uuid == 0x1124) {
                body[k++] = 0x35; body[k++] = (uint8_t)(3 + 2 + 6 + sizeof hdesc);
                body[k++] = 0x09; body[k++] = 0x02; body[k++] = 0x06;
                body[k++] = 0x35; body[k++] = (uint8_t)(4 + 2 + sizeof hdesc);
                body[k++] = 0x35; body[k++] = (uint8_t)(2 + 2 + sizeof hdesc);
                body[k++] = 0x08; body[k++] = 0x22; body[k++] = 0x25; body[k++] = (uint8_t)sizeof hdesc;
                memcpy(body + k, hdesc, sizeof hdesc); k += sizeof hdesc;
            } else {
                const uint8_t pnp[] = { 0x35, 0x0C, 0x09, 0x02, 0x01, 0x09, 0x05, 0x4C, 0x09, 0x02, 0x02, 0x09, 0x09, 0xCC };
                memcpy(body, pnp, sizeof pnp); k = sizeof pnp;
            }
            uint8_t f[128]; size_t plen = 2 + k + 1;
            f[4] = 0x07; f[5] = (uint8_t)(tid >> 8); f[6] = (uint8_t)tid; f[7] = 0; f[8] = (uint8_t)plen;
            f[9] = 0; f[10] = (uint8_t)k; memcpy(f + 11, body, k); f[11 + k] = 0;
            size_t l = 5 + plen;
            f[0] = (uint8_t)l; f[1] = 0; f[2] = a[2]; f[3] = a[3];
            // their CID for our channel: we sent to rcid; reply goes to our lcid
            uint16_t ours = (uint16_t)(cid - 0x70 + 0x40);
            f[2] = (uint8_t)ours; f[3] = (uint8_t)(ours >> 8);
            peer_acl(f, 4 + l);
        }
    }
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    struct hci_io io = { hsend, hevent, 0 };
    hci_init(&H, &io);
    struct bt_sink s = { kget, kput, found, 0, paired, hup, hin, hdown, lg, 0, 0, 0, 0, 0, 0 };
    bt_host_init(&B, &H, &s, aout, 0);
    bt_host_start(&B);
    pump();
    check(sent_op(0x0C56) && sent_op(0x0C1A) && B.acl_credits == 8, "start: SSP on, page scan, ACL buffers read");

    // scan: an extended inquiry result with a name
    bt_host_scan(&B, 10);
    pump();
    uint8_t eir[255] = { 1 };
    memcpy(eir + 1, pad, 6); eir[7] = 1; eir[8] = 0; eir[9] = 0x08; eir[10] = 0x05; eir[11] = 0; eir[12] = 0; eir[13] = 0; eir[14] = (uint8_t)-50;
    const char *nm = "Wireless Controller";
    eir[15] = (uint8_t)(1 + strlen(nm)); eir[16] = 0x09; memcpy(eir + 17, nm, strlen(nm));
    uint8_t e2[260]; e2[0] = 0x2F; e2[1] = 254; memcpy(e2 + 2, eir, 254);
    ev(e2, 256);
    check(nfound == 1 && !strcmp(found_name, "Wireless Controller"), "scan result with its name");

    // pair: connect, auth, SSP, key, encryption, SDP, HID channels
    int d = bt_host_connect(&B, pad);
    pump();
    check(d == 0 && sent_op(0x0405), "create connection");
    uint8_t cc[11] = { 0, 0x40, 0x00 }; memcpy(cc + 3, pad, 6); cc[9] = 1; cc[10] = 0;
    uint8_t e[64]; e[0] = 0x03; e[1] = 11; memcpy(e + 2, cc, 11); ev(e, 13);
    check(sent_op(0x0411) && strstr(logs, "..22:11 connected"), "connected: authentication requested (address shortened in the log)");
    e[0] = 0x17; e[1] = 6; memcpy(e + 2, pad, 6); ev(e, 8);
    check(sent_op(0x040C), "no key yet: negative reply");
    e[0] = 0x31; ev(e, 8);
    int io_i = sent_op(0x042B);
    check(io_i && opp[io_i - 1][6] == 0x00 && opp[io_i - 1][8] == 0x04, "IO capability: display only, general bonding");
    e[0] = 0x33; e[1] = 10; memcpy(e + 2, pad, 6); e[8] = 1; e[9] = 2; e[10] = 3; e[11] = 4; ev(e, 12);
    check(sent_op(0x042C), "just works: confirmed");
    e[0] = 0x18; e[1] = 23; memcpy(e + 2, pad, 6); for (int i = 0; i < 16; i++) e[8 + i] = (uint8_t)(0xA0 + i); e[24] = 4; ev(e, 25);
    check(nput == 1 && stored_key[0] == 0xA0 && !strstr(logs, "a0a1"), "link key stored, not logged");
    e[0] = 0x06; e[1] = 3; e[2] = 0; e[3] = 0x40; e[4] = 0; ev(e, 5);
    check(sent_op(0x0413), "authenticated: encryption on");
    e[0] = 0x08; e[1] = 4; e[2] = 0; e[3] = 0x40; e[4] = 0; e[5] = 1; ev(e, 6);
    check(npaired == 1 && nacl >= 1, "encrypted: paired, SDP channel requested");
    for (int i = 0; i < 10; i++) peer_run();
    if (getenv("DBG")) { printf("state %d sdp_phase %d nacl %d bad %u\n", B.dev[0].state, B.dev[0].sdp_phase, nacl, B.l2.bad); for (int i = 0; i < nacl && i < 32; i++) { printf("acl %d:", i); for (size_t j = 0; j < acl_len[i] && j < 24; j++) printf(" %02x", acl_sent[i][j]); printf("\n"); } }
    check(nup == 1 && up_vid == 0x054C && up_pid == 0x09CC && up_dlen == sizeof hdesc, "HID up with VID/PID and descriptor from SDP");
    check(B.dev[0].ctrl && B.dev[0].intr && B.dev[0].state == BD_UP, "control and interrupt channels open");

    // an input report on the interrupt channel
    uint8_t rep[] = { 7, 0, 0, 0, 0xA1, 0x01, 0x80, 0x80 };
    uint16_t icid = B.dev[0].intr->lcid; rep[2] = (uint8_t)icid; rep[3] = (uint8_t)(icid >> 8); rep[0] = 4;
    peer_acl(rep, 8);
    check(ninput == 1, "input report delivered");
    uint8_t out[] = { 0xA2, 0x11 };
    check(bt_host_hid_send(&B, 0, 1, out, 2) == 0, "output report sent");

    // A Switch-mode pad (GameSir Nova Lite) browses our SDP records itself and
    // hangs up when nothing answers: it opens its own SDP channel to us.
    {
        uint8_t cr[4] = { 0x01, 0x00, 0x90, 0x00 };
        peer_sig(2, 0x60, cr, 4);
        struct l2_ch *in = 0;
        for (int i = 0; i < L2_MAX_CH; i++) if (B.l2.ch[i].state != L2_CLOSED && B.l2.ch[i].psm == 1 && B.l2.ch[i].rcid == 0x90) in = &B.l2.ch[i];
        check(in != 0, "the device's own SDP channel is accepted");
        if (in) {
            uint8_t cq[4] = { (uint8_t)in->lcid, (uint8_t)(in->lcid >> 8), 0, 0 }; peer_sig(4, 0x61, cq, 4);
            uint8_t cs[6] = { (uint8_t)in->lcid, (uint8_t)(in->lcid >> 8), 0, 0, 0, 0 }; peer_sig(5, in->ident, cs, 6);
            int a0 = nacl;
            uint8_t q[] = { 20, 0, (uint8_t)in->lcid, (uint8_t)(in->lcid >> 8), 0x06, 0x00, 0x01, 0x00, 0x0F,
                            0x35, 0x03, 0x19, 0x12, 0x00, 0x02, 0x40, 0x35, 0x05, 0x0A, 0x00, 0x00, 0xFF, 0xFF, 0x00 };
            peer_acl(q, sizeof q);
            const uint8_t *r = acl_sent[(nacl - 1) % 32] + 5;
            check(in->state == L2_OPEN && nacl == a0 + 1 && r[2] == 0x90 && r[4] == 0x07 && r[6] == 0x01 && r[11] == 0x35 && r[12] == 0,
                  "its SDP query gets an empty answer (no silence)");
            check(B.dev[0].state == BD_UP, "our HID link is untouched by it");
        }
    }

    // disconnect
    e[0] = 0x05; e[1] = 4; e[2] = 0; e[3] = 0x40; e[4] = 0; e[5] = 0x13; ev(e, 6);
    check(ndown == 1 && B.dev[0].state == BD_FREE, "link down: HID down, device freed");

    // reconnect from the pad: connection request, our key, its channels
    e[0] = 0x04; e[1] = 10; memcpy(e + 2, pad, 6); e[8] = 0x08; e[9] = 0x05; e[10] = 0; e[11] = 1; ev(e, 12);
    check(sent_op(0x0409), "known pad: connection accepted");
    e[0] = 0x03; e[1] = 11; memcpy(e + 2, cc, 11); e[3] = 0x41; ev(e, 13);
    int before = nops;
    e[0] = 0x17; e[1] = 6; memcpy(e + 2, pad, 6); ev(e, 8);
    check(nops > before && ops[(nops - 1) % 64] == 0x040B, "link key request answered with the stored key");
    // unknown device while not pairing: rejected
    uint8_t other[6] = { 9, 9, 9, 9, 9, 9 };
    B.pairing = 0; keyed = 0;
    e[0] = 0x04; e[1] = 10; memcpy(e + 2, other, 6); e[8] = 0; e[9] = 0; e[10] = 0; e[11] = 1; ev(e, 12);
    check(ops[(nops - 1) % 64] == 0x040A, "unknown device, not pairing: rejected");
    e[0] = 0x16; e[1] = 6; memcpy(e + 2, pad, 6); ev(e, 8);
    int pin_i = sent_op(0x040D);
    check(pin_i && opp[pin_i - 1][6] == 4 && !memcmp(opp[pin_i - 1] + 7, "0000", 4) && !strstr(logs, "30303030"),
          "legacy PIN pairing answered with 0000");

    // A manual pairing window accepts only the device selected on screen.
    uint8_t chosen[6]={8,7,6,5,4,3};B.pairing=1;B.targeted_pairing=1;memcpy(B.pairing_addr,chosen,6);
    e[0]=0x04;e[1]=10;memcpy(e+2,other,6);e[11]=1;ev(e,12);
    check(ops[(nops-1)%64]==0x040A,"targeted pairing rejects a different nearby device");
    memcpy(e+2,chosen,6);ev(e,12);check(ops[(nops-1)%64]==0x0409,"selected new device accepted");
    int pending=-1;for(int i=0;i<BT_MAX_DEV;i++)if(B.dev[i].state==BD_CONNECTING&&!memcmp(B.dev[i].addr,chosen,6))pending=i;
    check(pending>=0,"pending selected connection exists");bt_host_disconnect(&B,pending);pump();
    check(sent_op(0x0408)&&B.dev[pending].state==BD_FREE,"cancel pending connection releases slot and sends Create Connection Cancel");
    e[0]=0x03;e[1]=11;memcpy(e+2,cc,11);memcpy(e+5,chosen,6);e[3]=0x42;ev(e,13);
    check(ops[(nops-1)%64]==0x0406,"late success after cancellation disconnects orphan ACL");

    // Reproduce a genuine controller that brings ACL up, then stalls before HID.
    hci_init(&H,&io); bt_host_init(&B,&H,&s,aout,0);
    nops=nacl=seen_acl=0; rcid_next=0x70; keyed=1;
    bt_host_start(&B); pump();
    e[0]=0x04;e[1]=10;memcpy(e+2,pad,6);e[8]=8;e[9]=5;e[10]=0;e[11]=1;ev(e,12);
    e[0]=0x03;e[1]=11;memcpy(e+2,cc,11);ev(e,13);
    check(B.dev[0].state==BD_HID && B.dev[0].known,"bonded incoming ACL accepts normal peripheral-led setup");
    bt_host_tick(&B,1000000);pump();
    bt_host_tick(&B,2999999);pump();
    check(!sent_op(0x0411),"normal incoming setup gets a grace period");
    bt_host_tick(&B,3000000);pump();
    check(B.dev[0].state==BD_AUTH && sent_op(0x0411),"stalled incoming ACL starts authenticated host setup");
    e[0]=0x17;e[1]=6;memcpy(e+2,pad,6);ev(e,8);
    check(ops[(nops-1)%64]==0x040B,"reconnect uses stored key");
    e[0]=0x06;e[1]=3;e[2]=0;e[3]=0x40;e[4]=0;ev(e,5);
    check(B.dev[0].state==BD_ENCRYPT && sent_op(0x0413),"fallback requests encryption");
    e[0]=0x08;e[1]=4;e[2]=0;e[3]=0x40;e[4]=0;e[5]=1;ev(e,6);
    int up_before=nup;
    for(int i=0;i<10;i++)peer_run();
    check(B.dev[0].state==BD_UP && nup==up_before+1 && up_vid==0x054c && up_pid==0x09cc,"host fallback completes real SDP and both HID channels");
    bt_host_tick(&B,50000000);pump();
    check(!B.dev[0].closing,"successful reconnect does not time out");
    e[0]=0x05;e[1]=4;e[2]=0;e[3]=0x40;e[4]=0;e[5]=0x13;ev(e,6);
    check(B.dev[0].state==BD_FREE,"working reconnect detaches cleanly");
    e[0]=0x04;e[1]=10;memcpy(e+2,pad,6);e[8]=8;e[9]=5;e[10]=0;e[11]=1;ev(e,12);
    e[0]=0x03;e[1]=11;memcpy(e+2,cc,11);ev(e,13);
    bt_host_tick(&B,60000000);pump();bt_host_tick(&B,62000000);pump();
    bt_host_tick(&B,100000000);pump();
    check(B.dev[0].closing && ops[(nops-1)%64]==0x0406,"unresponsive incoming setup disconnects after bounded timeout");
    before=nops;bt_host_tick(&B,101000000);pump();check(nops==before,"timed out setup sends disconnect once");
    e[0]=0x05;e[1]=4;e[2]=0;e[3]=0x40;e[4]=0;e[5]=0x13;ev(e,6);
    check(B.dev[0].state==BD_FREE,"timed-out incoming ACL releases slot after controller acknowledgement");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}

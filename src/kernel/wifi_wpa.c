// wifi_wpa.c - host WPA2-Personal supplicant for the onboard Wi-Fi (the
// CYW43456 firmware has no in-dongle supplicant; docs/wifi-design.md 3).
// 4-way handshake and group-key handshake, CCMP only, key descriptor v2
// (HMAC-SHA1 MIC, AES key wrap). Written from IEEE 802.11-2020 12.7.
// GPL-2.0-or-later (this project). Agent G.
//
// Runs only from wifi.c's S_UP step (main loop / shell pump): EAPOL frames
// from rx context are queued here and handled by wifi_wpa_poll().
#include <string.h>
#include "wifi_crypto.h"
#ifndef PS101_WPA
#include <stdio.h>
#include "wifi.h"
#include "kernel.h"
#include "io.h"
#include "dbg.h"


// ---- randomness: BCM2711 RNG200, mixed with the counter through SHA-1 ---------
#define RNG_BASE   (PERIPHERAL_BASE + 0x104000)
#define RNG_CTRL   0x00
#define RNG_THRESH 0x10
#define RNG_FIFO   0x20
#define RNG_COUNT  0x24
static int rng_on;
static inline uint32_t rr(uint32_t o) { return *(volatile uint32_t *)(RNG_BASE + o); }
static inline void rw(uint32_t o, uint32_t v) { *(volatile uint32_t *)(RNG_BASE + o) = v; }

static void random_bytes(uint8_t *out, size_t n)
{
    if (!rng_on) {
        rw(RNG_THRESH, 0x40000);
        rw(RNG_COUNT, 2u << 8);
        rw(RNG_CTRL, (rr(RNG_CTRL) & ~0x1FFFu) | 1u);
        rng_on = 1;
    }
    static uint32_t ctr;
    while (n) {
        uint32_t pool[12];
        uint64_t d = deadline_ms(20);
        for (int i = 0; i < 8; i++) {
            while (!(rr(RNG_COUNT) & 0xFF) && !expired(d)) { }
            pool[i] = (rr(RNG_COUNT) & 0xFF) ? rr(RNG_FIFO) : 0;
        }
        uint64_t t = read_cntpct();
        pool[8] = (uint32_t)t; pool[9] = (uint32_t)(t >> 32); pool[10] = ++ctr; pool[11] = (uint32_t)(uintptr_t)out;
        uint8_t h[20];
        wc_sha1(pool, sizeof pool, h);
        size_t k = n < 20 ? n : 20;
        memcpy(out, h, k);
        out += k; n -= k;
        wc_wipe(pool, sizeof pool); wc_wipe(h, sizeof h);
    }
}

#endif
// ---- state ----------------------------------------------------------------------------
static struct {
    int armed;                 // a WPA2 join is under way / connected
    uint8_t pmk[32];
    uint8_t ptk[48];           // KCK 16 | KEK 16 | TK 16
    uint8_t snonce[32], anonce[32];
    uint8_t ap[6], sta[6];
    uint8_t ie[64]; size_t ie_len;   // our RSN IE (as sent in the association request)
    int ie_src;                // 1 = from the firmware's association request, 0 = default
    uint8_t replay[8]; int have_replay;
    int done;                  // PTK + GTK installed
    int link;                  // wifi_wpa_link() seen
    uint32_t dropped;          // EAPOL frames the queue had no room for (logged from poll)
} s;

#define QN 4
static struct { uint16_t len; uint8_t f[512]; } q[QN];
static int qh, qt;

#ifndef PS101_WPA
static void wlog(const char *a, const char *b)
{
    char line[160];
    snprintf(line, sizeof line, "wifi: wpa: %s%s", a, b ? b : "");
    dbg_log(line);
}

#endif
static void eapol_rx(const uint8_t *frame, size_t len)   // rx context: copy only
{
    if (!s.armed) return;
    if (len > sizeof q[0].f || ((qt + 1) % QN) == qh) { s.dropped++; return; }
    memcpy(q[qt].f, frame, len);
    q[qt].len = (uint16_t)len;
    qt = (qt + 1) % QN;
}

#ifndef PS101_WPA
// The RSN IE the firmware puts in its association request for wsec AES +
// wpa_auth WPA2-PSK, used until wifi.c hands us the real one.
static const uint8_t default_ie[] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00,
                                      0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02,
                                      0x00, 0x00 };

#define WSEC_AES      4
#define WPA2_AUTH_PSK 0x80

int wifi_wpa_prepare(const char *ssid, const char *pass, int sec)
{
    (void)sec;
    size_t pl = pass ? strlen(pass) : 0, sl = strlen(ssid);
    memset(&s, 0, sizeof s);
    qh = qt = 0;
    if (pl == 64) {                                    // already a PMK, as hex
        for (int i = 0; i < 32; i++) {
            unsigned v = 0;
            for (int k = 0; k < 2; k++) {
                char c = pass[2 * i + k];
                v = v * 16 + (unsigned)(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                                         c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99);
            }
            if (v > 255) return -1;
            s.pmk[i] = (uint8_t)v;
        }
    } else if (pl >= 8 && pl <= 63) {
        uint64_t t = read_cntpct();
        wc_pmk(pass, (const uint8_t *)ssid, sl, s.pmk);
        char b[48]; snprintf(b, sizeof b, "PMK derived in %u ms", (unsigned)((read_cntpct() - t) * 1000 / read_cntfrq()));
        wlog(b, 0);
    } else return -1;
    // Queued with the join (wifi.c ops, one per frame); a refused wsec or
    // wpa_auth ends the join there.
    uint32_t wsec = WSEC_AES, auth = WPA2_AUTH_PSK, zero = 0;
    if (wifi_join_iovar("wsec", &wsec, 4, 1) || wifi_join_iovar("wpa_auth", &auth, 4, 1)) { wc_wipe(&s, sizeof s); return -1; }
    wifi_join_iovar("sup_wpa", &zero, 4, 0);           // no in-firmware supplicant (may be absent: ignored)
    // Tell the firmware the exact RSN IE to put in the association request
    // (brcmfmac's connect does the same with wpa_supplicant's IE): msg 2/4
    // must carry the same bytes, and the firmware's own choice may differ.
    wifi_join_iovar("wpaie", default_ie, sizeof default_ie, 0);
    struct wifi_status st;
    wifi_status(&st);
    memcpy(s.sta, st.mac, 6);
    memcpy(s.ie, default_ie, sizeof default_ie);
    s.ie_len = sizeof default_ie;
    s.armed = 1;
    wifi_set_eapol_handler(eapol_rx);
    return 0;
}

#endif
void wifi_wpa_reset(void)
{
    wc_wipe(&s, sizeof s);
    qh = qt = 0;
}

// wifi.c (S_UP, after link up): AP address and the association request IEs.
void wifi_wpa_link(const uint8_t ap[6], const uint8_t *ies, size_t n)
{
    if (!s.armed) return;
    memcpy(s.ap, ap, 6);
    s.link = 1;
    for (size_t i = 0; ies && i + 2 <= n; ) {          // our RSN IE as actually sent
        uint8_t l = ies[i + 1];
        if (i + 2 + l > n) break;
        if (ies[i] == 48 && l + 2u <= sizeof s.ie && l >= 2 && ies[i + 2] == 1 && ies[i + 3] == 0) {
            memcpy(s.ie, ies + i, l + 2u);
            s.ie_len = l + 2u;
            s.ie_src = 1;
            break;
        }
        i += 2 + (size_t)l;
    }
    // Diagnostics (public data only): which RSN IE msg 2 will carry.
    char b[72]; int k = snprintf(b, sizeof b, "%s IE (%u of %u):", s.ie_src ? "assoc" : "default", (unsigned)s.ie_len, (unsigned)n);
    for (size_t j = 0; j < s.ie_len && k < (int)sizeof b - 3; j++) k += snprintf(b + k, sizeof b - (size_t)k, "%02x", s.ie[j]);
    wlog(b, 0);
    if (n) {                                           // first bytes of the request IEs (no secrets)
        k = snprintf(b, sizeof b, "req IEs:");
        for (size_t j = 0; j < n && j < 28; j++) k += snprintf(b + k, sizeof b - (size_t)k, "%02x", ies[j]);
        wlog(b, 0);
    }
}

// ---- EAPOL-Key frames ----------------------------------------------------------------------
// Ethernet (14) | EAPOL ver, type 3, len (4) | descriptor (95) | key data
#define KI_VER_MASK  0x0007
#define KI_PAIRWISE  0x0008
#define KI_INSTALL   0x0040
#define KI_ACK       0x0080
#define KI_MIC       0x0100
#define KI_SECURE    0x0200
#define KI_ERROR     0x0400
#define KI_ENCDATA   0x1000
#define D_INFO   1
#define D_KLEN   3
#define D_REPLAY 5
#define D_NONCE  13
#define D_RSC    61
#define D_MIC    77
#define D_DLEN   93
#define D_DATA   95

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

static int send_key(uint16_t info, const uint8_t *replay, const uint8_t *nonce, const uint8_t *data, size_t dn)
{
    uint8_t f[14 + 4 + D_DATA + 64];
    if (dn > 64) return -1;
    memset(f, 0, sizeof f);
    memcpy(f, s.ap, 6); memcpy(f + 6, s.sta, 6);
    f[12] = 0x88; f[13] = 0x8E;
    uint8_t *e = f + 14, *d = e + 4;
    e[0] = 1;                                          // 802.1X-2001 (what most APs send and accept)
    e[1] = 3;                                          // EAPOL-Key
    put16(e + 2, (uint16_t)(D_DATA + dn));
    d[0] = 2;                                          // RSN descriptor
    put16(d + D_INFO, info);
    memcpy(d + D_REPLAY, replay, 8);
    if (nonce) memcpy(d + D_NONCE, nonce, 32);
    put16(d + D_DLEN, (uint16_t)dn);
    if (dn) memcpy(d + D_DATA, data, dn);
    uint8_t mic[20];
    wc_hmac_sha1(s.ptk, 16, e, 4 + D_DATA + dn, mic);  // KCK
    memcpy(d + D_MIC, mic, 16);
    return wifi_tx_data(f, 14 + 4 + D_DATA + dn);
}

static int mic_ok(uint8_t *e, size_t elen)
{
    uint8_t *d = e + 4, got[16], mic[20];
    memcpy(got, d + D_MIC, 16);
    memset(d + D_MIC, 0, 16);
    wc_hmac_sha1(s.ptk, 16, e, elen, mic);
    memcpy(d + D_MIC, got, 16);
    return !memcmp(mic, got, 16);
}

static void derive_ptk(void)
{
    uint8_t data[76];
    int a_first = memcmp(s.ap, s.sta, 6) < 0;
    memcpy(data, a_first ? s.ap : s.sta, 6);
    memcpy(data + 6, a_first ? s.sta : s.ap, 6);
    int n_first = memcmp(s.anonce, s.snonce, 32) < 0;
    memcpy(data + 12, n_first ? s.anonce : s.snonce, 32);
    memcpy(data + 44, n_first ? s.snonce : s.anonce, 32);
    wc_prf(s.pmk, 32, "Pairwise key expansion", data, sizeof data, s.ptk, 48);
    wc_wipe(data, sizeof data);
}

#ifndef PS101_WPA
// brcmf_wsec_key_le (fwil_types.h), 164 bytes.
static int install_key(const uint8_t *key, size_t len, int idx, int pairwise, const uint8_t *rsc)
{
    uint8_t k[164];
    memset(k, 0, sizeof k);
    uint32_t v = (uint32_t)idx; memcpy(k + 0, &v, 4);
    v = (uint32_t)len; memcpy(k + 4, &v, 4);
    memcpy(k + 8, key, len);
    v = 4; memcpy(k + 112, &v, 4);                     // CRYPTO_ALGO_AES_CCM
    v = pairwise ? 2 : 0; memcpy(k + 116, &v, 4);      // BRCMF_PRIMARY_KEY for the pairwise key
    if (rsc) {                                         // receive sequence counter (group key)
        v = 1; memcpy(k + 132, &v, 4);
        uint32_t hi = (uint32_t)rsc[2] | (uint32_t)rsc[3] << 8 | (uint32_t)rsc[4] << 16 | (uint32_t)rsc[5] << 24;
        uint16_t lo = (uint16_t)(rsc[0] | rsc[1] << 8);
        memcpy(k + 140, &hi, 4); memcpy(k + 144, &lo, 2);
    }
    if (pairwise) memcpy(k + 156, s.ap, 6);
    int e = wifi_iovar_set("wsec_key", k, sizeof k);
    wc_wipe(k, sizeof k);
    return e;
}

#endif
// GTK KDE from decrypted key data: dd len 00-0f-ac 01 | keyid/tx, rsvd | GTK
static int find_gtk(const uint8_t *kd, size_t n, const uint8_t **gtk, size_t *glen, int *keyid)
{
    for (size_t i = 0; i + 2 <= n; ) {
        uint8_t t = kd[i], l = kd[i + 1];
        if (t == 0xDD && l == 0 && i + 2 == n) break;   // padding
        if (i + 2 + l > n) break;
        if (t == 0xDD && l >= 6 + 16 && kd[i + 2] == 0x00 && kd[i + 3] == 0x0F && kd[i + 4] == 0xAC && kd[i + 5] == 1) {
            *keyid = kd[i + 6] & 3;
            *gtk = kd + i + 8;
            *glen = (size_t)l - 6;
            return 0;
        }
        i += 2 + (size_t)l;
    }
    return -1;
}

// A 4-way message 1 from another address: is that the AP the firmware is
// associated with now? (WLC_GET_BSSID: S_UP context, one dcmd.)
#ifndef PS101_WPA
#define WLC_GET_BSSID 23
static int roamed_to(const uint8_t *from, uint16_t info)
{
    if (!((info & KI_PAIRWISE) && (info & KI_ACK) && !(info & KI_MIC))) return 0;
    uint8_t bssid[6] = { 0 };
    if (wifi_ioctl_get(WLC_GET_BSSID, bssid, 6)) return 0;
    return !memcmp(bssid, from, 6);
}

#endif
static void handle(uint8_t *f, size_t len)
{
    if (len < 14 + 4 + D_DATA) return;
    if (memcmp(f + 6, s.ap, 6) && roamed_to(f + 6, be16(f + 14 + 4 + D_INFO))) {
        // The firmware moved us to another AP of the same network (a mesh
        // node steering us, 802.11v): that AP now runs a fresh 4-way with
        // us. Same PMK, new PTK; the old keys went with the old AP.
        memcpy(s.ap, f + 6, 6);
        s.done = 0; s.have_replay = 0;
        char b[48];
        snprintf(b, sizeof b, "roamed to ..%02x:%02x:%02x, new 4-way", f[9], f[10], f[11]);
        wlog(b, 0);
    }
    if (memcmp(f + 6, s.ap, 6)) {                      // public: the sender's address
        char b[56];
        snprintf(b, sizeof b, "EAPOL from %02x:%02x:%02x:%02x:%02x:%02x, not our AP", f[6], f[7], f[8], f[9], f[10], f[11]);
        wlog(b, 0);
        return;
    }
    uint8_t *e = f + 14, *d = e + 4;
    if (e[1] != 3 || (d[0] != 2 && d[0] != 254)) return;
    size_t elen = 4 + (size_t)be16(e + 2);
    if (elen > len - 14) return;
    uint16_t info = be16(d + D_INFO);
    size_t dn = be16(d + D_DLEN);
    if (s.done) {   // after the 4-way every key frame is rare and worth a line (public header fields only)
        char b[72];
        snprintf(b, sizeof b, "key frame: info %04x klen %u kdlen %u len %u", info, be16(d + D_KLEN), (unsigned)dn, (unsigned)elen);
        wlog(b, 0);
    }
    if ((info & KI_VER_MASK) != 2) { wlog("unsupported key descriptor (needs AKM PSK, CCMP)", 0); return; }
    if (s.have_replay && memcmp(d + D_REPLAY, s.replay, 8) <= 0) { wlog("key frame replayed, dropped", 0); return; }
    if (D_DATA + dn > elen - 4) { wlog("key frame truncated, dropped", 0); return; }

    if ((info & KI_PAIRWISE) && (info & KI_ACK) && !(info & KI_MIC)) {          // message 1
        {   // diagnostics (public header fields only)
            char b[72];
            snprintf(b, sizeof b, "1/4: eapol v%u desc %u info %04x klen %u kdlen %u len %u",
                     e[0], d[0], info, be16(d + D_KLEN), (unsigned)dn, (unsigned)elen);
            wlog(b, 0);
        }
        memcpy(s.anonce, d + D_NONCE, 32);
        random_bytes(s.snonce, 32);
        derive_ptk();
        memcpy(s.replay, d + D_REPLAY, 8); s.have_replay = 1;
        send_key(2 | KI_PAIRWISE | KI_MIC, s.replay, s.snonce, s.ie, s.ie_len);
        wlog("4-way: 1/4 -> 2/4", 0);
        return;
    }
    if ((info & KI_PAIRWISE) && (info & KI_ACK) && (info & KI_MIC) && (info & KI_INSTALL)) {   // message 3
        if (memcmp(d + D_NONCE, s.anonce, 32)) { wlog("3/4: ANonce changed", 0); return; }
        if (!mic_ok(e, elen)) {
            wlog("3/4: bad MIC (wrong password?)", 0);
            if (!s.done) wifi_wpa_failed("wrong password");
            return;
        }
        memcpy(s.replay, d + D_REPLAY, 8);
        if (s.done) {
            // The AP resent 3/4: it missed our 4/4. Answer again (the firmware
            // now encrypts it, as wpa_supplicant's would be) but never reinstall
            // the keys: that would reset the packet numbers (KRACK).
            send_key(2 | KI_PAIRWISE | KI_MIC | KI_SECURE, s.replay, 0, 0, 0);
            wlog("4-way: 3/4 again -> 4/4 (keys kept)", 0);
            return;
        }
        uint8_t kd[256];
        const uint8_t *gtk = 0; size_t glen = 0; int keyid = 1;
        if ((info & KI_ENCDATA) && dn >= 24 && dn - 8 <= sizeof kd &&
            wc_aes_unwrap(s.ptk + 16, d + D_DATA, dn, kd) == 0)
            find_gtk(kd, dn - 8, &gtk, &glen, &keyid);
        send_key(2 | KI_PAIRWISE | KI_MIC | KI_SECURE, s.replay, 0, 0, 0);
        wlog("4-way: 3/4 -> 4/4", 0);
        // Message 4 must leave unencrypted: give the chip a moment before the key goes in.
        uint64_t dl = deadline_ms(5);
        while (!expired(dl)) { }
        int e1 = install_key(s.ptk + 32, 16, 0, 1, 0);
        int e2 = gtk ? install_key(gtk, glen, keyid, 0, d + D_RSC) : -1;
        wc_wipe(kd, sizeof kd);
        if (e1) { wlog("pairwise key refused", 0); wifi_wpa_failed("key install"); return; }
        if (e2) wlog("no group key (broadcast receive may fail)", 0);
        s.done = 1;
        wifi_wpa_connected();
        return;
    }
    if (!(info & KI_PAIRWISE) && (info & KI_ACK) && (info & KI_MIC) && s.done) {   // group key msg 1
        if (!mic_ok(e, elen)) { wlog("group 1/2: bad MIC, dropped", 0); return; }
        memcpy(s.replay, d + D_REPLAY, 8);
        uint8_t kd[256];
        const uint8_t *gtk = 0; size_t glen = 0; int keyid = 1, ie = -1;
        if (dn >= 24 && dn - 8 <= sizeof kd && wc_aes_unwrap(s.ptk + 16, d + D_DATA, dn, kd) == 0 &&
            find_gtk(kd, dn - 8, &gtk, &glen, &keyid) == 0)
            ie = install_key(gtk, glen, keyid, 0, d + D_RSC);
        wc_wipe(kd, sizeof kd);
        int te = send_key(2 | KI_MIC | KI_SECURE, s.replay, 0, 0, 0);
        char b[64];
        snprintf(b, sizeof b, "group 1/2 -> 2/2: key %d %s, reply %s", keyid,
                 ie == 0 ? "installed" : !gtk ? "not found" : "refused", te ? "not sent" : "sent");
        wlog(b, 0);
        return;
    }
    if (s.done) wlog("key frame not handled", 0);
}

void wifi_wpa_poll(void)
{
    if (!s.link) return;                               // AP address not known yet: keep the queue
    if (s.dropped) {
        char b[48]; snprintf(b, sizeof b, "%u EAPOL frames dropped (queue)", (unsigned)s.dropped);
        wlog(b, 0);
        s.dropped = 0;
    }
    while (qh != qt) {
        handle(q[qh].f, q[qh].len);
        wc_wipe(q[qh].f, q[qh].len);
        qh = (qh + 1) % QN;
    }
}

// The PMK for wifi.json (W4: saved instead of the passphrase).
int wifi_wpa_pmk(uint8_t out[32]) { if (!s.armed) return -1; memcpy(out, s.pmk, 32); return 0; }


// wifi.c - onboard Wi-Fi bring-up state machine, SDPCM framing and the BCDC
// ioctl/iovar protocol (docs/wifi-design.md 8, phases W1-W2).
// GPL-2.0-or-later (this project). Agent G. Frame formats and the firmware start
// sequence follow OpenBSD bwfm(4) (ISC; notice in wifi_chip.c).
//
// Everything runs from wifi_kernel_frame() on the main loop, one bounded step
// per call (the firmware upload is cut into 64 KB slices), so the boot screen
// and the dashboard never wait for Wi-Fi.


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../net/net_guard.h"
#include "chore.h"
#include "wifi.h"
#include "wifi_crypto.h"
#include "wifi_sdio.h"
#include "wifi_chip.h"
#include "wifi_pick.h"
#include "kernel.h"
#include "dbg.h"
#include "storage_int.h"     // FatFs
#include "sysdrive.h"
#include "loader.h"          // loader_overlay_active
#include "loader_int.h"      // cur->app_type: a game in front gets the short rx budget

#define FW_DIR      "1:/system/firmware/wlan/"
// Frame budget: bring-up runs from the main loop and the shells' pump, so
// no step may hold a frame for long. Waits are polled per frame; the
// firmware goes up in FW_PIECE writes until FW_BUDGET_US is used, read from
// the key FW_READ bytes at a time.
#define FW_READ      4096        // one USB key read: ~16 KB took 13 ms on the Pi
#define FW_PIECE     2048
#define FW_BUDGET_US 3000

enum {
    S_IDLE, S_WAIT_DRIVE, S_PWR_RESET, S_PWR_ON, S_POWER, S_ATTACH, S_FW_OPEN, S_FW_ALP, S_FW_UPLOAD,
    S_NVRAM, S_START, S_HT_WAIT, S_F2, S_F2_WAIT, S_INIT, S_INIT2, S_UP, S_FAIL
};
static const char *const st_name[] = {
    "idle", "wait-drive", "pwr-reset", "pwr-on", "sdio", "attach", "fw-open", "fw-alp", "fw-upload",
    "nvram", "start", "ht-wait", "f2", "f2-wait", "init", "init2", "up", "fail"
};

static struct {
    int st;
    int state;                  // enum wifi_state (public)
    uint64_t t0, step_deadline;
    FIL fw;
    int fw_open;
    uint32_t fw_off, fw_size, rstvec;
    uint32_t buf_len, buf_pos;  // FW_READ staging buffer
    uint32_t max_us, max_st;    // slowest bring-up frame (and its step)
    uint32_t max_read_us;       // slowest firmware read from the key
    uint32_t step_us[24];       // slowest frame per step (bring-up profile)
    const char *name;           // "brcmfmac43456-sdio"
    uint8_t tx_seq, tx_max_seq;
    uint16_t reqid;
    int sr;
    struct wifi_status s;
} w;

static uint32_t rxbuf[(16 * 1024) / 4];
static uint32_t txbuf[(4 * 1024) / 4];

static void wlog(const char *a, const char *b)
{
    char line[160];
    snprintf(line, sizeof line, "wifi: %s%s", a, b ? b : "");
    dbg_log(line);
}
static void wlogx(const char *a, uint32_t v)
{
    char line[96];
    snprintf(line, sizeof line, "wifi: %s0x%08x", a, (unsigned)v);
    dbg_log(line);
}

static void fail(int pub, const char *why, const char *detail)
{
    char e[64];
    snprintf(e, sizeof e, "%s%s%s", why, detail && *detail ? ": " : "", detail ? detail : "");
    strncpy(w.s.error, e, sizeof w.s.error - 1);
    wlog("FAILED ", e);
    if (w.fw_open) { f_close(&w.fw); w.fw_open = 0; }
    w.state = pub;
    w.st = S_FAIL;
    wifi_sdio_power_off();
}

static uint32_t ms_since(uint64_t t)
{
    return (uint32_t)((read_cntpct() - t) * 1000 / read_cntfrq());
}

// ------------------------------------------------------------ SDPCM ---
struct sdpcm_hdr {              // hw (4) + sw (8) = 12 bytes
    uint16_t frmlen, cksum;
    uint8_t  seq, chanflag, nextlen, dataoff, flowctl, maxseq;
    uint16_t res;
} __attribute__((packed));
#define CH_CONTROL 0
#define CH_EVENT   1
#define CH_DATA    2
#define CH_GLOM    3

struct bcdc_dcmd {              // 16-byte control header
    uint32_t cmd, len, flags, status;
} __attribute__((packed));
#define DCMD_ERROR      (1u << 0)
#define DCMD_SET        (1u << 1)
#define DCMD_ID(x)      (((uint32_t)(x) & 0xFFFF) << 16)
#define DCMD_ID_GET(x)  (((x) >> 16) & 0xFFFF)

#define WLC_GET_VERSION 1
#define WLC_UP          2
#define WLC_DOWN        3
#define WLC_GET_RATE    12
#define WLC_SET_INFRA   20
#define WLC_GET_CHANNEL 29
#define WLC_SET_AUTH    22
#define WLC_SET_SSID    26
#define WLC_DISASSOC    52
#define WLC_SET_PM      86
#define WLC_GET_RSSI    127
#define WLC_GET_VAR     262
#define WLC_SET_VAR     263

// Control reply matching
static struct { int want; uint16_t id; int done; uint32_t flags, status; uint8_t *buf; size_t len; } ctl;

static void on_control(uint8_t *p, size_t n)
{
    if (n < sizeof(struct bcdc_dcmd)) return;
    struct bcdc_dcmd *d = (struct bcdc_dcmd *)p;
    if (!ctl.want || DCMD_ID_GET(d->flags) != ctl.id) return;
    size_t dl = n - sizeof *d;
    if (ctl.buf && ctl.len) memcpy(ctl.buf, p + sizeof *d, dl < ctl.len ? dl : ctl.len);
    ctl.flags = d->flags;
    ctl.status = d->status;
    ctl.done = 1;
}

// ---- networks: scan results, join state (filled from rx context) --------
#define MAXBSS 32
static struct wifi_bss bss[MAXBSS];
static int nbss, scan_busy;
// Every BSS of the last scan (all bands, several per SSID) and when it ended:
// a join picks the band from these while they are fresh (wifi_pick.c).
#define MAXCAND 48
#define CAND_FRESH_S 60
static struct wifi_cand cands[MAXCAND];
static int ncand;
static uint64_t cand_at;
static int cands_fresh(void) { return cand_at && read_cntpct() - cand_at < (uint64_t)read_cntfrq() * CAND_FRESH_S; }
// BSSIDs a targeted join just failed on: left out of the pick for a while.
#define NSKIP 4
static struct { uint8_t mac[6]; uint64_t until; } skips[NSKIP];
// The join in progress was pinned to one BSS (5 GHz): its BSSID, and the key
// to redo it unpinned (the old behaviour) if it fails. Wiped once it ends.
static int join_pinned, retry_plain, no_pin_once;
static uint8_t pin_bssid[6];
static char retry_pass[72];
// Connected on 2.4 GHz: a scan now and then (idle link only) to move to 5 GHz.
#define MOVE_EVERY_S 300
#define MOVE_BACKOFF_S 1800
static uint64_t move_at;
static int move_scan;
static uint32_t move_frames;
static uint64_t move_t0;
static void move_check(void);
static void pm_check(void);
static int pm_cur = -1;                          // the WLC_SET_PM in force (-1: set it again)
static uint64_t pm_at;
static void chan_cb(int err, const uint8_t *r, size_t n);
static uint32_t io_type = 2;                     // WLC_GET_VERSION
static uint64_t scan_deadline, join_deadline;
static uint16_t scan_sync;
static int join_sec, link_up, ssid_ok, pm_pending, wpa_link_pending;
static uint64_t remember_at;                     // wifi_store_remember, a frame after "connected"
static uint32_t link_req_len;                    // assoc_info's request IE length (link_info_cb)
enum { TM_RX, TM_OPS, TM_WPA, TM_STORE, TM_JOIN, TM_STATS, TM_N };
static void tm_begin(void);
static void tm_mark(int k);
static void tm_end(void);
static void link_info_cb(int err, const uint8_t *r, size_t n);
static void stats_cb(int err, const uint8_t *r, size_t n);
static void rate_cb(int err, const uint8_t *r, size_t n);
static uint64_t stats_at, up_at;                 // next "link rx/tx" log line (0 = off); link up time
static int autojoin_done, user_off;
// Rejoin a remembered network (boot, or after the AP dropped us): one try
// after 0/1, 2, 5, 10, 30 s, then every 60 s, until it connects or the user
// joins / leaves something else. wifi_store_join() holds the key.
// Each try scans first (unless the last scan is fresh) so the join can pick
// the band (scanned: this try's scan is done or could not start).
static struct { int on, n, internal, scanned; char ssid[33]; uint64_t at; } rj;
static const uint8_t rj_wait_s[] = { 1, 2, 5, 10, 30 };
static uint8_t ap_mac[6];
static void (*eapol_rx)(const uint8_t *frame, size_t len);   // W4 supplicant

// Weak glue to the lwIP netif (src/net/wifi_netif.c).
__attribute__((weak)) void wifi_netif_attach(void) { }
const char *nettime_timezone_now(void) __attribute__((weak));   // src/net/nettime.c
__attribute__((weak)) void wifi_netif_link(int up) { (void)up; }
__attribute__((weak)) void wifi_netif_input(const uint8_t *f, size_t n) { (void)f; (void)n; }

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// Security from the capability privacy bit and the RSN / WPA IEs.
static int bss_security(uint16_t capab, const uint8_t *ie, size_t n)
{
    int rsn = 0, wpa = 0, psk = 0, sae = 0, eap = 0;
    for (size_t i = 0; i + 2 <= n; ) {
        uint8_t id = ie[i], l = ie[i + 1];
        if (i + 2 + l > n) break;
        const uint8_t *d = ie + i + 2;
        if (id == 48 && l >= 8) {                            // RSN: ver, group, pairwise list, AKM list
            rsn = 1;
            size_t o = 2 + 4;
            if (o + 2 <= l) { o += 2 + 4u * le16(d + o); }
            if (o + 2 <= l) {
                int na = le16(d + o); o += 2;
                for (int k = 0; k < na && o + 4 <= l; k++, o += 4) {
                    uint8_t t = d[o + 3];
                    if (t == 2 || t == 6) psk = 1; else if (t == 8) sae = 1; else if (t == 1 || t == 5) eap = 1;
                }
            }
        } else if (id == 221 && l >= 4 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 1) {
            wpa = 1;
        }
        i += 2 + (size_t)l;
    }
    if (rsn) {
        if (eap && !psk && !sae) return WIFI_SEC_ENTERPRISE;
        if (sae && psk) return WIFI_SEC_WPA2_WPA3;
        if (sae) return WIFI_SEC_WPA3;
        return WIFI_SEC_WPA2;
    }
    if (wpa) return WIFI_SEC_WPA2;                           // WPA1-only APs: shown as WPA2, join fails cleanly
    return (capab & 0x10) ? WIFI_SEC_WEP : WIFI_SEC_OPEN;
}

// One bss_info (brcmf_bss_info_le, natural alignment) from an escan result.
static void add_bss(const uint8_t *b, size_t n)
{
    if (n < 128) return;
    uint32_t len = le32(b + 4);
    if (len > n) return;
    struct wifi_bss x;
    memset(&x, 0, sizeof x);
    memcpy(x.bssid, b + 8, 6);
    uint16_t capab = le16(b + 16);
    uint8_t sl = b[18];
    if (sl > 32) sl = 32;
    memcpy(x.ssid, b + 19, sl);
    if (!x.ssid[0]) return;                                  // hidden: "Other network..."
    x.rssi = (int16_t)le16(b + 78);
    x.channel = b[88] ? b[88] : (uint8_t)(le16(b + 72) & 0xFF);
    uint16_t ieo = le16(b + 116);
    uint32_t iel = le32(b + 120);
    if (ieo + iel <= len) x.sec = (uint8_t)bss_security(capab, b + ieo, iel);
    else x.sec = (capab & 0x10) ? WIFI_SEC_WPA2 : WIFI_SEC_OPEN;
    {   // every BSS, for picking the band at join time (wifi_pick.c)
        struct wifi_cand c;
        memcpy(c.ssid, x.ssid, sizeof c.ssid); memcpy(c.bssid, x.bssid, 6);
        c.rssi = x.rssi; c.channel = x.channel; c.sec = x.sec;
        ncand = wifi_cand_add(cands, ncand, MAXCAND, &c);
    }
    for (int i = 0; i < nbss; i++)                           // one row per SSID: keep the strongest
        if (!strcmp(bss[i].ssid, x.ssid)) { if (x.rssi > bss[i].rssi) bss[i] = x; return; }
    if (nbss < MAXBSS) bss[nbss++] = x;
}

static void scan_done(void)
{
    scan_busy = 0;
    cand_at = read_cntpct();
    for (int i = 1; i < nbss; i++)                           // strongest first
        for (int j = i; j > 0 && bss[j].rssi > bss[j - 1].rssi; j--) {
            struct wifi_bss t = bss[j]; bss[j] = bss[j - 1]; bss[j - 1] = t;
        }
    int n5 = 0;
    for (int i = 0; i < ncand; i++) n5 += wifi_ch_is_5g(cands[i].channel);
    char b[64]; snprintf(b, sizeof b, "%d networks, %d BSSes, %d on 5 GHz", nbss, ncand, n5);
    wlog("scan done: ", b);
    // One line per result, in list order (what the mini-dash shows): lets
    // the remote log confirm a network's security without a screen grab.
    static const char *const sn[] = { "open", "WEP", "WPA2", "WPA3", "WPA2/3", "enterprise" };
    for (int i = 0; i < nbss; i++) {
        char l[80];
        snprintf(l, sizeof l, "%2d %4d dBm ch%-3u %-10s %s", i, bss[i].rssi, bss[i].channel,
                 bss[i].sec < 6 ? sn[bss[i].sec] : "?", bss[i].ssid[0] ? bss[i].ssid : "(hidden)");
        wlog("  ", l);
    }
}

#define E_SET_SSID      0
#define E_DEAUTH        5
#define E_DEAUTH_IND    6
#define E_DISASSOC      11
#define E_DISASSOC_IND  12
#define E_LINK          16
#define E_MIC_ERROR     17
#define E_ROAM          19
#define E_BCNLOST_MSG   31
#define E_ESCAN_RESULT  69
#define E_STATUS_PARTIAL 8

// A join pinned to a 5 GHz BSS failed (rx or S_UP context: flags only):
// leave that BSS out of the pick for 10 minutes, and redo the join by SSID
// alone, as before (S_UP, retry_plain) unless the key was wrong.
static void pin_failed(void)
{
    if (!join_pinned) return;
    join_pinned = 0;
    int k = 0;
    for (int i = 1; i < NSKIP; i++) if (skips[i].until < skips[k].until) k = i;
    memcpy(skips[k].mac, pin_bssid, 6);
    skips[k].until = read_cntpct() + (uint64_t)read_cntfrq() * 600;
    if (w.s.auth_failed) wc_wipe(retry_pass, sizeof retry_pass);
    else retry_plain = 1;
}
static void pin_done(void)
{
    join_pinned = 0;
    retry_plain = 0;
    wc_wipe(retry_pass, sizeof retry_pass);
}

static void rejoin_arm(const char *ssid, uint32_t delay_ms)
{
    rj.on = 1; rj.n = 0; rj.scanned = 0;
    snprintf(rj.ssid, sizeof rj.ssid, "%s", ssid);
    rj.at = read_cntpct() + (uint64_t)read_cntfrq() * delay_ms / 1000;
}

static void lost_link(const char *why)
{
    if (w.state != WIFI_CONNECTED && w.state != WIFI_CONNECTING) return;
    int was_up = w.state == WIFI_CONNECTED;
    if (w.state == WIFI_CONNECTING) { w.s.join_failed = 1; pin_failed(); }
    w.state = WIFI_READY;
    link_up = 0;
    wpa_link_pending = 0;
    wifi_wpa_reset();
    wifi_netif_link(0);
    char b[72];
    if (was_up) snprintf(b, sizeof b, "%s, up %u s", why, (unsigned)((read_cntpct() - up_at) / read_cntfrq()));
    else snprintf(b, sizeof b, "%s", why);
    wlog("link down: ", b);
    if (w.s.auth_failed) { rj.on = 0; return; }   // the key is wrong: the user must enter it again
    if (was_up && !rj.on) rejoin_arm(w.s.ssid, 1000);   // the AP dropped us: rejoin (rx context: flags only)
}

// Firmware event: Ethernet (14) + bcmeth (10) + brcmf_event_msg_be (48) + data.
// rx context: no dcmd from here (flags only; S_UP acts on them).
static void on_event(uint8_t *p, size_t n)
{
    w.s.rx_events++;
    if (n < 72 || p[12] != 0x88 || p[13] != 0x6C) return;
    const uint8_t *m = p + 24;
    uint32_t type = be32(m + 4), status = be32(m + 8), reason = be32(m + 12), dlen = be32(m + 20);
    uint16_t flags = (uint16_t)(m[2] << 8 | m[3]);
    const uint8_t *data = m + 48;
    if (72 + dlen > n) dlen = (uint32_t)(n - 72);
    switch (type) {
    case E_ESCAN_RESULT:
        if (!scan_busy) break;
        if (status == E_STATUS_PARTIAL) {
            if (dlen >= 12 && le16(data + 10) >= 1) add_bss(data + 12, dlen - 12);
        } else scan_done();                                  // 0 complete, else aborted
        break;
    case E_SET_SSID:
        if (w.state != WIFI_CONNECTING) break;
        if (status == 0) { ssid_ok = 1; wlog("associated", 0); }
        else { char b[24]; snprintf(b, sizeof b, "status %u", (unsigned)status); lost_link(b); }
        break;
    case E_LINK:
        if (flags & 1) {
            link_up = 1;
            memcpy(ap_mac, m + 24, 6);
            if (w.state == WIFI_CONNECTING && join_sec != WIFI_SEC_OPEN) wpa_link_pending = 1;   // 4-way next
            if (w.state == WIFI_CONNECTING && join_sec == WIFI_SEC_OPEN) {
                w.state = WIFI_CONNECTED;
                pin_done();
                w.s.join_ms = (uint32_t)((read_cntpct() - (join_deadline - (uint64_t)read_cntfrq() * 15)) * 1000 / read_cntfrq());
                pm_pending = 1;
                wifi_netif_link(1);
                wlog("connected to ", w.s.ssid);
                up_at = read_cntpct();
            }
        } else { char b[24]; snprintf(b, sizeof b, "reason %u", (unsigned)reason); lost_link(b); }
        break;
    case E_DEAUTH: case E_DEAUTH_IND: case E_DISASSOC: case E_DISASSOC_IND: {
        // event/reason, and whether it came from our AP (addresses are public)
        char b[48]; snprintf(b, sizeof b, "deauth %u/%u from ..%02x:%02x%s", (unsigned)type, (unsigned)reason,
                             m[28], m[29], memcmp(m + 24, ap_mac, 6) ? " (not our AP)" : "");
        lost_link(b);
        break;
    }
    case E_ROAM: case E_MIC_ERROR: case E_BCNLOST_MSG: {
        char b[56]; snprintf(b, sizeof b, "event %u status %u reason %u, ..%02x:%02x", (unsigned)type,
                             (unsigned)status, (unsigned)reason, m[28], m[29]);
        wlog(b, 0);
        break;
    }
    default: break;
    }
}

static void on_data(uint8_t *p, size_t n)
{
    w.s.rx_frames++;
    if (n < 14) return;
    if (p[12] == 0x88 && p[13] == 0x8E) { if (eapol_rx) eapol_rx(p, n); return; }   // EAPOL: the supplicant
    if (w.state == WIFI_CONNECTED) wifi_netif_input(p, n);
}

// Read and dispatch the frames the chip has queued, for at most a budget per
// call: a burst (a download, a scan) is spread over several frames instead
// of stalling one (rx_more makes S_UP come back next frame). A game in
// front (not paused under the mini-dash) gets 2 ms; the dashboard, apps and
// a paused game 8 ms, for download speed.
#define RX_BUDGET_GAME_US 2000
#define RX_BUDGET_US      8000
static int rx_more;
static uint32_t rx_budget_us(void)
{
    return (cur && cur->app_type == PIN_APP_GAME && !loader_overlay_active()) ? RX_BUDGET_GAME_US : RX_BUDGET_US;
}
static void rx_frames(void)
{
    struct sdpcm_hdr *h = (struct sdpcm_hdr *)rxbuf;
    uint8_t *data = (uint8_t *)rxbuf + sizeof *h;
    uint64_t t0 = read_cntpct(), lim = (uint64_t)read_cntfrq() * rx_budget_us() / 1000000;
    for (int guard = 0; guard < 256; guard++) {
        if (guard && read_cntpct() - t0 > lim) { rx_more = 1; return; }
        if (wchip_frame_rw(rxbuf, sizeof *h, 0)) return;
        if (h->frmlen == 0 && h->cksum == 0) return;
        if ((uint16_t)(h->frmlen ^ h->cksum) != 0xFFFF) { wlogx("rx: bad header ", h->frmlen); return; }
        if (h->frmlen < sizeof *h) return;
        w.tx_max_seq = h->maxseq;
        size_t flen = h->frmlen - sizeof *h;
        if (flen == 0) continue;
        if (flen + sizeof *h > sizeof rxbuf) { wlogx("rx: frame too big ", h->frmlen); return; }
        if (wchip_frame_rw(data, (flen + 3) & ~(size_t)3, 0)) return;
        if (h->dataoff < sizeof *h) continue;
        size_t off = h->dataoff - sizeof *h;
        if (off > flen) continue;
        switch (h->chanflag & 0x0F) {
        case CH_CONTROL: on_control(data + off, flen - off); break;
        case CH_EVENT:
        case CH_DATA: {
            // BCDC data header: flags, priority, flags2, data_offset (words)
            uint8_t *b = data + off;
            size_t bl = flen - off;
            if (bl < 4 || bl < 4 + (size_t)b[3] * 4) break;
            size_t skip = 4 + (size_t)b[3] * 4;
            if ((h->chanflag & 0x0F) == CH_EVENT) on_event(b + skip, bl - skip);
            else on_data(b + skip, bl - skip);
            break;
        }
        default: break;           // glom is disabled (bus:rxglom 0)
        }
    }
}

static int in_service;
static void service(void)
{
    if (in_service) return;                  // lwIP output from inside rx: no nesting
    in_service = 1;
    rx_more = 0;
    uint32_t is = wchip_dev_read(SDPCMD_INTSTATUS) & (SDPCMD_INT_HMB_SW_MASK | SDPCMD_INT_CHIPACTIVE);
    if (is) wchip_dev_write(SDPCMD_INTSTATUS, is);
    if (is & SDPCMD_INT_HMB_HOST_INT) {
        uint32_t hi = wchip_dev_read(SDPCMD_TOHOSTMAILBOXDATA);
        wchip_dev_write(SDPCMD_TOSBMAILBOX, SDPCMD_TOSB_INT_ACK);
        if (hi & SDPCMD_TOHOST_FWHALT) wlog("firmware halted (trap)", 0);
    }
    rx_frames();
    in_service = 0;
}

static int tx_ok(void)
{
    uint8_t d = (uint8_t)(w.tx_max_seq - w.tx_seq);
    return d != 0 && (d & 0x80) == 0;
}

static int tx_frame(int chan, const void *payload, size_t n, int bcdc_data, int wait)
{
    struct sdpcm_hdr *h = (struct sdpcm_hdr *)txbuf;
    size_t extra = bcdc_data ? 4 : 0;
    size_t len = sizeof *h + extra + n;
    size_t padto = (len > 512 && (len % 512)) ? 512 : 4;
    size_t tot = (len + padto - 1) / padto * padto;
    if (tot > sizeof txbuf) return -1;
    uint64_t d = deadline_ms(200);
    while (!tx_ok()) {                       // firmware flow control (credits)
        if (!wait || in_service) return -1;
        service();
        if (expired(d)) { wlog("tx: no credit", 0); return -1; }
    }
    memset(txbuf, 0, tot);
    h->frmlen = (uint16_t)len;
    h->cksum = (uint16_t)~len;
    h->seq = w.tx_seq++;
    h->chanflag = (uint8_t)chan;
    h->dataoff = sizeof *h;
    uint8_t *p = (uint8_t *)txbuf + sizeof *h;
    if (bcdc_data) { p[0] = 2 << 4; p += 4; }   // BCDC proto version 2
    memcpy(p, payload, n);
    w.s.tx_frames++;
    return wchip_frame_rw(txbuf, tot, 1);
}

// Send one control command; the reply lands in ctl (on_control). 0 sent.
static int dcmd_send(uint32_t cmd, const void *buf, size_t len, size_t outlen, int set, uint8_t *resp, int wait)
{
    static uint32_t msg[(1536 + 16) / 4];
    struct bcdc_dcmd *d = (struct bcdc_dcmd *)msg;
    size_t plen = len > outlen ? len : outlen;
    if (plen > sizeof msg - sizeof *d) return -1;
    memset(msg, 0, sizeof *d + plen);
    w.reqid++;
    d->cmd = cmd;
    d->len = (uint32_t)plen;
    d->flags = (set ? DCMD_SET : 0) | DCMD_ID(w.reqid);
    if (buf && len) memcpy((uint8_t *)msg + sizeof *d, buf, len);
    ctl.want = 1; ctl.id = w.reqid; ctl.done = 0;
    ctl.buf = set ? 0 : resp; ctl.len = set ? 0 : outlen;
    if (tx_frame(CH_CONTROL, msg, sizeof *d + plen, 0, wait)) { ctl.want = 0; return -1; }
    return 0;
}

static void ops_wait_inflight(void);
static uint32_t dcmd_max_us, dcmd_max_cmd;     // the slowest synchronous command this period

// Synchronous ioctl: bring-up, the 4-way key installs, user actions. The
// S_UP-time sequences (join, link info, power save, stats) use the op
// queue below instead, so no frame waits for the firmware.
static int dcmd(uint32_t cmd, void *buf, size_t len, size_t outlen, int set)
{
    ops_wait_inflight();
    uint64_t t0 = read_cntpct();
    if (dcmd_send(cmd, buf, len, outlen, set, buf, 1)) return -1;
    uint64_t dl = deadline_ms(1000);
    while (!ctl.done) {
        service();
        if (expired(dl)) { ctl.want = 0; w.s.ctl_timeouts++; return -2; }
    }
    ctl.want = 0;
    uint32_t us = (uint32_t)((read_cntpct() - t0) * 1000000ULL / read_cntfrq());
    if (us > dcmd_max_us) { dcmd_max_us = us; dcmd_max_cmd = cmd; }
    if (ctl.flags & DCMD_ERROR) return ctl.status ? (int)ctl.status : 1;
    return 0;
}

int wifi_ioctl_get(uint32_t cmd, void *buf, size_t len) {
    NET_GUARD; return dcmd(cmd, buf, len, len, 0); }
int wifi_ioctl_set(uint32_t cmd, const void *buf, size_t len) {
    NET_GUARD; return dcmd(cmd, (void *)(uintptr_t)buf, len, 0, 1); }

int wifi_iovar_get(const char *name, void *buf, size_t len)
{
    NET_GUARD;
    uint8_t q[1536];
    size_t nl = strlen(name) + 1;
    if (nl + len > sizeof q) return -1;
    memcpy(q, name, nl);
    memset(q + nl, 0, len);
    int e = dcmd(WLC_GET_VAR, q, nl, nl > len ? nl : len, 0);
    if (e == 0) memcpy(buf, q, len);
    return e;
}

int wifi_iovar_set(const char *name, const void *buf, size_t len)
{
    NET_GUARD;
    uint8_t q[1536];
    size_t nl = strlen(name) + 1;
    if (nl + len > sizeof q) return -1;
    memcpy(q, name, nl);
    memcpy(q + nl, buf, len);
    return dcmd(WLC_SET_VAR, q, nl + len, 0, 1);
}

int wifi_iovar_set_int(const char *name, uint32_t v) {
    NET_GUARD; return wifi_iovar_set(name, &v, 4); }

// ---- control op queue (S_UP) ---------------------------------------------
// One command in flight: sent in one frame, its reply collected in a later
// one (service() fills ctl), then the next is sent. A frame pays for an SDIO
// write and the reply copy, never for the firmware's turnaround.
#define OPQ 16
struct wop {
    uint32_t cmd;
    uint16_t len, outlen;
    uint8_t set, flags;
    uint8_t data[96];
    void (*cb)(int err, const uint8_t *resp, size_t n);
};
#define OPF_JOIN 1          // part of a join: dropped by a leave, a failure ends the join
#define OPF_CRIT 2          // failure ends the join
#define OPF_LOGFAIL 4       // log a failure
static struct wop opq[OPQ];
static int op_h, op_n, op_busy;
static struct wop op_cur;
static uint64_t op_dl;
static uint8_t op_resp[1536];
static uint32_t op_max_us;                    // the slowest op round trip (frames apart; for the log)
static uint64_t op_t0;

static int op_push(uint32_t cmd, const void *buf, size_t len, size_t outlen, int set, int flags,
                   void (*cb)(int, const uint8_t *, size_t))
{
    if (op_n >= OPQ || len > sizeof opq[0].data || outlen > sizeof op_resp) { wlog("op queue full", 0); return -1; }
    struct wop *o = &opq[(op_h + op_n) % OPQ];
    memset(o, 0, sizeof *o);
    o->cmd = cmd; o->len = (uint16_t)len; o->outlen = (uint16_t)outlen; o->set = (uint8_t)set;
    o->flags = (uint8_t)flags; o->cb = cb;
    if (buf && len) memcpy(o->data, buf, len);
    op_n++;
    return 0;
}

static int op_ioctl_set(uint32_t cmd, const void *v, size_t len, int flags, void (*cb)(int, const uint8_t *, size_t))
{
    return op_push(cmd, v, len, 0, 1, flags, cb);
}

static int op_iovar(const char *name, const void *v, size_t len, size_t outlen, int set, int flags,
                    void (*cb)(int, const uint8_t *, size_t))
{
    uint8_t q[96];
    size_t nl = strlen(name) + 1;
    if (nl + len > sizeof q) return -1;
    memcpy(q, name, nl);
    if (v && len) memcpy(q + nl, v, len);
    if (set) return op_push(WLC_SET_VAR, q, nl + len, 0, 1, flags, cb);
    return op_push(WLC_GET_VAR, q, nl, nl > outlen ? nl : outlen, 0, flags, cb);
}

static void join_refused(const char *what);

static void op_finish(int err)
{
    struct wop o = op_cur;
    op_busy = 0;
    ctl.want = 0;
    uint32_t us = (uint32_t)((read_cntpct() - op_t0) * 1000000ULL / read_cntfrq());
    if (us > op_max_us) op_max_us = us;
    if (err && (o.flags & OPF_LOGFAIL)) {
        char b[48];
        if (o.cmd == WLC_SET_VAR || o.cmd == WLC_GET_VAR) snprintf(b, sizeof b, "%.24s refused (%d)", (const char *)o.data, err);
        else snprintf(b, sizeof b, "ioctl %u refused (%d)", (unsigned)o.cmd, err);
        wlog(b, 0);
    }
    if (o.cb) o.cb(err, op_resp, o.outlen);
    if (err && (o.flags & OPF_CRIT)) join_refused(o.cmd == WLC_SET_SSID ? "SSID" : "join set-up");
}

static int op_result(void)
{
    if (ctl.flags & DCMD_ERROR) return ctl.status ? (int)ctl.status : 1;
    return 0;
}

// Once per S_UP frame: collect a reply, send the next command.
static void ops_step(void)
{
    if (op_busy) {
        if (ctl.done) op_finish(op_result());
        else if (expired(op_dl)) { w.s.ctl_timeouts++; op_finish(-2); }
        else return;
    }
    if (!op_n) return;
    struct wop *o = &opq[op_h];
    if (dcmd_send(o->cmd, o->data, o->len, o->outlen, o->set, op_resp, 0)) return;   // no credit: next frame
    op_cur = *o;
    op_h = (op_h + 1) % OPQ; op_n--;
    op_busy = 1;
    op_t0 = read_cntpct();
    op_dl = deadline_ms(1000);
}

// A synchronous command must not share ctl with an op in flight: finish it.
static void ops_wait_inflight(void)
{
    if (!op_busy) return;
    uint64_t dl = op_dl;
    while (!ctl.done && !expired(dl)) service();
    op_finish(ctl.done ? op_result() : -2);
}

static void ops_drop_join(void)
{
    struct wop keep[OPQ];
    int k = 0;
    for (int i = 0; i < op_n; i++) {
        struct wop *o = &opq[(op_h + i) % OPQ];
        if (!(o->flags & OPF_JOIN)) keep[k++] = *o;
    }
    for (int i = 0; i < k; i++) opq[i] = keep[i];
    op_h = 0; op_n = k;
    if (op_busy && (op_cur.flags & OPF_JOIN)) op_cur.flags &= (uint8_t)~(OPF_CRIT | OPF_JOIN), op_cur.cb = 0;
}

static void ops_reset(void)
{
    op_h = op_n = op_busy = 0;
    ctl.want = 0;
}

// For wifi_wpa.c: queue a join's iovar (after the leave, before the SSID).
int wifi_join_iovar(const char *name, const void *v, size_t len, int critical)
{
    NET_GUARD;
    return op_iovar(name, v, len, 0, 1, OPF_JOIN | OPF_LOGFAIL | (critical ? OPF_CRIT : 0), 0);
}

// ----------------------------------------------------- firmware files ---
static int read_file(const char *path, uint8_t **out, size_t *len)
{
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return -1;
    size_t n = (size_t)f_size(&f);
    uint8_t *b = malloc(n + 64);
    UINT got = 0;
    if (!b || f_read(&f, b, (UINT)n, &got) != FR_OK || got != n) { f_close(&f); free(b); return -1; }
    f_close(&f);
    *out = b; *len = n;
    return 0;
}

// nvram text -> NUL-separated "key=value" list, padded, plus the length token.
static size_t nvram_convert(uint8_t *buf, size_t n)
{
    uint8_t *src = buf, *end = buf + n, *dst = buf;
    size_t count = 0;
    int skip = 0;
    for (; src != end; ++src) {
        if (*src == '\n') { if (count) *dst++ = 0; count = 0; skip = 0; continue; }
        if (skip) continue;
        if (*src == '#' && count == 0) { skip = 1; continue; }
        if (*src == '\r') continue;
        *dst++ = *src; ++count;
    }
    if (count) *dst++ = 0;                       // last line without '\n'
    size_t len = (size_t)(dst - buf);
    size_t pad = ((len + 1 + 3) & ~(size_t)3) - len;
    memset(dst, 0, pad);
    len += pad;
    uint32_t tok = (uint32_t)(len / 4) & 0xFFFF;
    tok |= ~tok << 16;
    memcpy(buf + len, &tok, 4);
    return len + 4;
}

static int clm_load(void)
{
    char path[96];
    uint8_t *clm; size_t n;
    snprintf(path, sizeof path, FW_DIR "%s.clm_blob", w.name);
    if (read_file(path, &clm, &n)) { wlog("no CLM blob: ", path); return -1; }
    static uint8_t chunk[12 + 1400];
    size_t off = 0;
    int e = 0;
    while (off < n) {
        size_t len = n - off > 1400 ? 1400 : n - off;
        uint16_t flag = 1u << 12;                         // handler ver 1
        if (off == 0) flag |= 1u << 1;                    // begin
        if (off + len >= n) flag |= 1u << 2;              // end
        uint16_t type = 2;                                // CLM
        uint32_t l32 = (uint32_t)len, crc = 0;
        memcpy(chunk, &flag, 2); memcpy(chunk + 2, &type, 2);
        memcpy(chunk + 4, &l32, 4); memcpy(chunk + 8, &crc, 4);
        memcpy(chunk + 12, clm + off, len);
        if ((e = wifi_iovar_set("clmload", chunk, 12 + len))) break;
        off += len;
    }
    free(clm);
    if (e) { char b[16]; snprintf(b, sizeof b, "%d", e); wlog("clmload failed ", b); }
    return e;
}

// The country when wifi.json has none and the timezone says nothing:
// worldwide. A build may set its own (EXTRA_CFLAGS='-DWIFI_DEFAULT_CC="GB"').
#ifndef WIFI_DEFAULT_CC
#define WIFI_DEFAULT_CC "XX"
#endif
static char country_cc[3] = "XX";   // wifi_set_country
static int set_country(const char *cc)
{
    struct { char abbrev[4]; int32_t rev; char ccode[4]; } c;
    memset(&c, 0, sizeof c);
    strncpy(c.abbrev, cc, 3); strncpy(c.ccode, cc, 3);
    c.rev = -1;
    return wifi_iovar_set("country", &c, sizeof c);
}

// 802.11n (nmode), 802.11ac (vhtmode), WMM (wme) and A-MPDU must be on, or
// the firmware associates without HT and the link runs at legacy rates (the
// UDR7 sent to the Pi at 1 Mb/s). The firmware defaults are on (-1 = auto);
// put back any that read 0, and log them all once.
static void modes_check(void)
{
    static const char *const nm[] = { "nmode", "vhtmode", "wme", "ampdu" };
    char b[140];
    int k = snprintf(b, sizeof b, "modes:"), down = 0;
    for (unsigned i = 0; i < sizeof nm / sizeof nm[0]; i++) {
        int32_t v = 0;
        int e = wifi_iovar_get(nm[i], &v, 4);
        if (!e && v == 0) {
            // The firmware takes these only while down (BCME_NOTDOWN): an
            // explicit WLC_DOWN first, then read back what stuck.
            if (!down) { uint32_t z = 0; wifi_ioctl_set(WLC_DOWN, &z, 4); down = 1; }
            int s = wifi_iovar_set_int(nm[i], 1);
            int32_t r = -9;
            wifi_iovar_get(nm[i], &r, 4);
            k += snprintf(b + k, sizeof b - (size_t)k, " %s 0->%d (set %d)", nm[i], (int)r, s);
        } else if (e) k += snprintf(b + k, sizeof b - (size_t)k, " %s ?(%d)", nm[i], e);
        else k += snprintf(b + k, sizeof b - (size_t)k, " %s %d", nm[i], (int)v);
        if (k >= (int)sizeof b) break;
    }
    wlog(b, 0);
    {   // more of what decides HT, for the log (-99: the firmware has no such iovar)
        static const char *const pn[] = { "txchain", "rxchain", "mimo_bw_cap", "ldpc_cap", "stbc_rx", "chanspec" };
        for (unsigned i = 0; i < sizeof pn / sizeof pn[0]; i++) {   // one short line each (the log cuts long ones)
            int32_t v = -99;
            if (wifi_iovar_get(pn[i], &v, 4)) v = -99;
            snprintf(b, sizeof b, "ht input %s %d (0x%x)", pn[i], (int)v, (unsigned)v);
            wlog(b, 0);
        }
    }
    struct { char abbrev[4]; int32_t rev; char ccode[4]; } c;   // what the firmware really uses
    memset(&c, 0, sizeof c);
    if (wifi_iovar_get("country", &c, sizeof c) == 0) {
        char cb[48];
        snprintf(cb, sizeof cb, "%.3s/%d (asked %s)", c.ccode, (int)c.rev, country_cc);
        wlog("country ", cb);
    }
}

// --------------------------------------------------------- the steps ---
static void step(void)
{
    switch (w.st) {
    case S_WAIT_DRIVE:
        if (!sysdrive_mounted()) return;
        {
            FILINFO fi;
            if (f_stat(FW_DIR "manifest.json", &fi) != FR_OK) { fail(WIFI_NO_FIRMWARE, "no firmware", FW_DIR); return; }
        }
        if (!wifi_store_enabled()) {             // turned off in the mini-dash: the chip stays unpowered
            w.state = WIFI_OFF; w.st = S_IDLE; user_off = 1;
            wlog("off (wifi.json)", 0);
            return;
        }
        w.st = S_PWR_RESET;
        return;

    case S_PWR_RESET:                            // WL_ON low, hold 20 ms
        w.t0 = read_cntpct();
        wifi_sdio_power_reset();
        w.step_deadline = deadline_ms(20);
        w.st = S_PWR_ON;
        return;

    case S_PWR_ON:                               // WL_ON high, the chip boots its ROM: 150 ms
        if (!expired(w.step_deadline)) return;
        wifi_sdio_power_on();
        w.step_deadline = deadline_ms(150);
        w.st = S_POWER;
        return;

    case S_POWER: {
        if (!expired(w.step_deadline)) return;
        int e = wifi_sdio_init(50000000u);
        if (e) { fail(WIFI_NO_HW, "sdio", wifi_sdio_error()); return; }
        w.s.sd_clock_hz = wifi_sdio_clock();
        char b[48]; snprintf(b, sizeof b, "%u kHz, 4-bit", (unsigned)(w.s.sd_clock_hz / 1000));
        wlog("sdio card up, ", b);
        if (wifi_sdio_func_enable(1, 100)) { fail(WIFI_NO_HW, "F1 enable", wifi_sdio_error()); return; }
        w.st = S_ATTACH;
        return;
    }

    case S_ATTACH: {
        if (wchip_attach()) { fail(WIFI_NO_HW, "chip", wchip_error()); return; }
        w.s.chip = wchip.chip; w.s.chiprev = wchip.rev;
        char b[128];
        snprintf(b, sizeof b, "chip %04x rev %u, %d cores, ram %u KB @ 0x%x, pmurev %u",
                 wchip.chip, wchip.rev, wchip.ncores, (unsigned)(wchip.ramsize / 1024),
                 (unsigned)wchip.rambase, (unsigned)wchip.pmurev);
        wlog(b, 0);
        if (wchip.chip == WCHIP_4345 && wchip.rev == 9) w.name = "brcmfmac43456-sdio";
        else if (wchip.chip == WCHIP_4345) w.name = "brcmfmac43455-sdio";
        else { fail(WIFI_NO_HW, "unsupported chip", 0); return; }
        w.st = S_FW_OPEN;
        return;
    }

    case S_FW_OPEN: {
        char path[96];
        snprintf(path, sizeof path, FW_DIR "%s.bin", w.name);
        if (f_open(&w.fw, path, FA_READ) != FR_OK) { fail(WIFI_NO_FIRMWARE, "missing", path); return; }
        w.fw_open = 1;
        w.fw_size = (uint32_t)f_size(&w.fw);
        w.fw_off = 0;
        w.buf_len = w.buf_pos = 0;
        if (w.fw_size < 1024 || w.fw_size > wchip.ramsize) { fail(WIFI_NO_FIRMWARE, "bad size", path); return; }
        wchip_clock_request(1);                  // ALP for the upload
        w.step_deadline = deadline_ms(100);
        w.st = S_FW_ALP;
        return;
    }

    case S_FW_ALP:
        if (!wchip_clock_ready(1)) {
            if (expired(w.step_deadline)) fail(WIFI_ERROR, "clock", "ALP avail timeout");
            return;
        }
        w.st = S_FW_UPLOAD;
        return;

    case S_FW_UPLOAD: {
        static uint8_t __attribute__((aligned(64))) fbuf[FW_READ];
        uint64_t t_end = read_cntpct() + (uint64_t)read_cntfrq() * FW_BUDGET_US / 1000000;
        do {
            if (w.buf_pos == w.buf_len) {        // refill from the key (counts against the budget)
                if (w.fw_off && read_cntpct() + (uint64_t)read_cntfrq() / 1000 > t_end) break;   // < 1 ms left
                uint64_t tr = read_cntpct();
                UINT got = 0;
                uint32_t n = w.fw_size - w.fw_off;
                if (n > FW_READ) n = FW_READ;
                if (f_read(&w.fw, fbuf, n, &got) != FR_OK || got != n) { fail(WIFI_NO_FIRMWARE, "read error", w.name); return; }
                if (w.fw_off == 0) memcpy(&w.rstvec, fbuf, 4);
                uint32_t rus = (uint32_t)((read_cntpct() - tr) * 1000000ULL / read_cntfrq());
                if (rus > w.max_read_us) w.max_read_us = rus;
                w.buf_len = n; w.buf_pos = 0;
                continue;
            }
            uint32_t n = w.buf_len - w.buf_pos;
            if (n > FW_PIECE) n = FW_PIECE;
            if (wchip_ram_rw(wchip.rambase + w.fw_off, fbuf + w.buf_pos, n, 1)) { fail(WIFI_ERROR, "upload", wifi_sdio_error()); return; }
            if (w.fw_off == 0) {                 // spot-check the first piece
                static uint8_t chk[256];
                wchip_ram_rw(wchip.rambase, chk, sizeof chk, 0);
                if (memcmp(chk, fbuf, sizeof chk)) { fail(WIFI_ERROR, "upload verify", 0); return; }
            }
            w.buf_pos += n;
            w.fw_off += n;
        } while (w.fw_off < w.fw_size && read_cntpct() < t_end);
        if (w.fw_off >= w.fw_size) {
            f_close(&w.fw); w.fw_open = 0;
            char b[48]; snprintf(b, sizeof b, "%u bytes in %u ms", (unsigned)w.fw_size, (unsigned)ms_since(w.t0));
            wlog("firmware uploaded, ", b);
            w.st = S_NVRAM;
        }
        return;
    }

    case S_NVRAM: {
        char path[96];
        uint8_t *nv; size_t n;
        snprintf(path, sizeof path, FW_DIR "%s.txt", w.name);
        if (read_file(path, &nv, &n)) { fail(WIFI_NO_FIRMWARE, "missing", path); return; }
        size_t len = nvram_convert(nv, n);
        int e = wchip_ram_rw(wchip.rambase + wchip.ramsize - (uint32_t)len, nv, len, 1);
        free(nv);
        if (e) { fail(WIFI_ERROR, "nvram upload", wifi_sdio_error()); return; }
        w.st = S_START;
        return;
    }

    case S_START:                                // the firmware boots: wait for its HT clock
        wchip_set_active(w.rstvec);
        wchip_ht_clock(0, 0);
        wchip_clock_request(0);
        w.step_deadline = deadline_ms(500);
        w.st = S_HT_WAIT;
        return;

    case S_HT_WAIT:
        if (!wchip_clock_ready(0)) {
            if (expired(w.step_deadline)) fail(WIFI_ERROR, "firmware did not start", "HT avail timeout");
            return;
        }
        wchip_wr1(WSD_CHIPCLKCSR, wchip_rd1(WSD_CHIPCLKCSR) | WSD_CLK_FORCE_HT);
        wchip_dev_write(SDPCMD_TOSBMAILBOXDATA, SDPCM_PROT_VERSION << SDPCM_PROT_VERSION_SHIFT);
        w.st = S_F2;
        return;

    case S_F2:
        if (wifi_sdio_func_request(2)) { fail(WIFI_ERROR, "F2 enable", wifi_sdio_error()); return; }
        w.step_deadline = deadline_ms(3000);
        w.st = S_F2_WAIT;
        return;

    case S_F2_WAIT: {
        int r = wifi_sdio_func_ready(2);
        if (r < 0) { fail(WIFI_ERROR, "F2 enable", wifi_sdio_error()); return; }
        if (!r) {
            if (expired(w.step_deadline)) fail(WIFI_ERROR, "F2 never ready", 0);
            return;
        }
        wchip_dev_write(SDPCMD_HOSTINTMASK, SDPCMD_INT_HMB_SW_MASK | SDPCMD_INT_CHIPACTIVE);
        wchip_wr1(WSD_WATERMARK, 8);
        if ((w.sr = wchip_sr_capable())) {
            wchip_wr1(WSD_WAKEUPCTRL, wchip_rd1(WSD_WAKEUPCTRL) | WSD_WAKEUP_HTWAIT);
            wchip_wr1(WSD_CCCR_CARDCAP, WSD_CARDCAP_CMD14_SUPPORT | WSD_CARDCAP_CMD14_EXT);
            wchip_wr1(WSD_CHIPCLKCSR, WSD_CLK_FORCE_HT);
        }
        wifi_sdio_card_irq_enable();
        w.tx_seq = 0xFF; w.tx_max_seq = 0;
        w.st = S_INIT;
        return;
    }

    case S_INIT: {
        uint32_t v = 0;
        int e = wifi_ioctl_get(WLC_GET_VERSION, &v, 4);
        if (e) { char b[16]; snprintf(b, sizeof b, "%d", e); fail(WIFI_ERROR, "no ioctl reply", b); return; }
        io_type = v;                             // 1: 802.11n chanspecs, 2: 802.11ac
        wifi_iovar_set_int("bus:txglom", 0);
        wifi_iovar_set_int("bus:rxglom", 0);
        char ver[128] = { 0 };
        if (wifi_iovar_get("ver", ver, sizeof ver - 1) == 0) {
            for (char *p = ver; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
            strncpy(w.s.fw_version, ver, sizeof w.s.fw_version - 1);
            wlog("fw: ", w.s.fw_version);
        }
        wifi_iovar_get("cur_etheraddr", w.s.mac, 6);
        {
            char b[40];
            snprintf(b, sizeof b, "%02x:%02x:%02x:%02x:%02x:%02x", w.s.mac[0], w.s.mac[1],
                     w.s.mac[2], w.s.mac[3], w.s.mac[4], w.s.mac[5]);
            wlog("mac ", b);
        }
        w.st = S_INIT2;
        return;
    }

    case S_INIT2: {
        clm_load();
        {   // The country before the radio comes up (the firmware decides
            // 11n/11ac and the channels from it): the one saved in wifi.json,
            // else from the timezone (time.json), else XX (worldwide).
            char cc[3];
            char why[64];
            if (wifi_store_get_country(cc) == 0) snprintf(why, sizeof why, "wifi.json");
            else {
                const char *tz = nettime_timezone_now ? nettime_timezone_now() : "";
                memcpy(cc, wifi_cc_from_tz(tz), 3);
                snprintf(why, sizeof why, "timezone %s", tz && tz[0] ? tz : "unset");
                if (!strcmp(cc, "XX") && strcmp(WIFI_DEFAULT_CC, "XX")) {   // a build's own default
                    memcpy(cc, WIFI_DEFAULT_CC, 3);
                    snprintf(why, sizeof why, "the build default (timezone %s)", tz && tz[0] ? tz : "unset");
                }
            }
            country_cc[0] = cc[0]; country_cc[1] = cc[1];
            int e = set_country(country_cc);
            char b[96];
            snprintf(b, sizeof b, "country %s from %s%s", country_cc, why, e ? " (refused)" : "");
            wlog(b, 0);
        }
        // Host-side WPA2 can't follow a roam the firmware does on its own
        // (docs/wifi-design.md: the host chooses the AP); a lost AP is
        // rejoined from wifi.c instead. brcmfmac pairs roam_off with a
        // 4-beacon timeout.
        if (wifi_iovar_set_int("roam_off", 1)) wlog("roam_off refused", 0);
        wifi_iovar_set_int("bcn_timeout", 4);
        static char cap[512];                    // the firmware refuses short buffers
        memset(cap, 0, sizeof cap);
        if (wifi_iovar_get("cap", cap, sizeof cap - 1) == 0) {
            strncpy(w.s.caps, cap, sizeof w.s.caps - 1);
            wlog("cap: ", w.s.caps);
        }
        {   // events we act on (BWFM_EVENT_MASK_LEN 18; older firmware takes 16)
            uint8_t ev[18] = { 0 };
            static const uint8_t want[] = { E_SET_SSID, E_DEAUTH, E_DEAUTH_IND, E_DISASSOC,
                                            E_DISASSOC_IND, E_LINK, E_ESCAN_RESULT,
                                            E_MIC_ERROR, E_ROAM, E_BCNLOST_MSG };
            for (unsigned i = 0; i < sizeof want; i++) ev[want[i] / 8] |= (uint8_t)(1u << (want[i] % 8));
            int e = wifi_iovar_set("event_msgs", ev, 18);
            if (e) e = wifi_iovar_set("event_msgs", ev, 16);
            if (e) { char b[16]; snprintf(b, sizeof b, "%d", e); wlog("event_msgs failed ", b); }
        }
        wifi_iovar_set_int("allmulti", 1);       // mDNS (224.0.0.251) without a filter list
        modes_check();                           // 11n / 11ac / WMM on (settable only while down)
        { uint32_t one = 1; if (wifi_ioctl_set(WLC_UP, &one, 4)) wlog("WLC_UP failed", 0); }
        wifi_netif_attach();
        w.s.up_ms = ms_since(w.t0);
        char b[32]; snprintf(b, sizeof b, "%u ms", (unsigned)w.s.up_ms);
        wlog("firmware ready in ", b);
        char b2[80];
        snprintf(b2, sizeof b2, "%u us (%s), 4 KB read %u us", (unsigned)w.max_us,
                 st_name[w.max_st], (unsigned)w.max_read_us);
        wlog("slowest frame: ", b2);
        {   // every step that held a frame for more than 4 ms, one per line
            int k = 0;
            for (int i = 0; i < S_UP; i++)
                if (w.step_us[i] > 4000) {
                    char pl[48];
                    snprintf(pl, sizeof pl, "%s %u us", st_name[i], (unsigned)w.step_us[i]);
                    wlog("step over 4 ms: ", pl);
                    k++;
                }
            if (!k) wlog("steps over 4 ms: ", "none");
        }
        w.state = WIFI_READY;
        w.st = S_UP;
        return;
    }

    case S_UP: {
        // The SDIO card interrupt (DAT1) is latched by the host: one MMIO
        // read per frame. A slow fallback poll covers a missed latch.
        // Time-sliced (docs/wifi-design.md 8): every part below costs at most
        // about 1 ms; parts over 2 ms are logged (tm_*).
        static uint64_t next;
        tm_begin();
        if (rx_more || wifi_sdio_card_irq() || read_cntpct() >= next) {
            service();
            next = read_cntpct() + read_cntfrq() / 10;
        }
        tm_mark(TM_RX);
        ops_step();
        tm_mark(TM_OPS);
        if (scan_busy && expired(scan_deadline)) { wlog("scan timed out", 0); scan_done(); }
        if (w.state == WIFI_CONNECTING && expired(join_deadline)) {
            ops_drop_join();
            op_ioctl_set(WLC_DISASSOC, 0, 0, 0, 0);
            lost_link("join timed out");
        }
        if (wpa_link_pending) {                  // WPA2: hand the supplicant the AP and our RSN IE
            wpa_link_pending = 0;                // (two queued gets: link_info_cb, link_ies_cb)
            op_iovar("assoc_info", 0, 0, 512, 0, OPF_JOIN, link_info_cb);   // WL_ASSOC_INFO_MAX: the full buffer
        }
        if (w.state == WIFI_CONNECTING) wifi_wpa_poll();
        else if (w.state == WIFI_CONNECTED && join_sec != WIFI_SEC_OPEN) wifi_wpa_poll();   // group rekeys
        tm_mark(TM_WPA);
        if (pm_pending) {                        // link up: power save per pm_check (below)
            pm_pending = 0;
            pm_cur = -1;
            op_push(WLC_GET_CHANNEL, 0, 0, 12, 0, 0, chan_cb);   // the band we really joined
            stats_at = read_cntpct() + (uint64_t)read_cntfrq() * 10;
            {   // a failed move's back-off stands
                uint64_t m = read_cntpct() + (uint64_t)read_cntfrq() * MOVE_EVERY_S;
                if (move_at < m) move_at = m;
            }
            move_t0 = read_cntpct(); move_frames = w.s.rx_frames + w.s.tx_frames;
            move_scan = 0;
            if (rj.on) {
                char b[40]; snprintf(b, sizeof b, " (try %d)", rj.n);
                wlog("rejoined", b);
                rj.on = 0;
            }
            remember_at = read_cntpct() + read_cntfrq() / 4;   // the store, in a later frame
        } else if (remember_at && read_cntpct() >= remember_at) {
            remember_at = 0;
            uint8_t pmk[32];                     // remember it (wifi_store.c): derived key only
            int wpa2 = join_sec != WIFI_SEC_OPEN && wifi_wpa_pmk(pmk) == 0;
            if (w.state == WIFI_CONNECTED && (join_sec == WIFI_SEC_OPEN || wpa2)) wifi_store_remember(w.s.ssid, wpa2, pmk);
            wc_wipe(pmk, sizeof pmk);
        }
        tm_mark(TM_STORE);
        if (!autojoin_done) {                    // first frame up: join the remembered network
            autojoin_done = 1;
            if (w.state == WIFI_READY) wifi_store_autojoin();
        }
        if (retry_plain && w.state == WIFI_READY && !scan_busy) {
            // a join pinned to 5 GHz failed: the same join by SSID alone (the old way)
            retry_plain = 0;
            no_pin_once = 1;
            char ssid[33];
            memcpy(ssid, w.s.ssid, sizeof ssid);
            int keep = rj.internal;
            rj.internal = 1;                     // a rejoin in progress keeps going
            int e = wifi_join(ssid, retry_pass);
            rj.internal = keep;
            wc_wipe(retry_pass, sizeof retry_pass);
            wlog(e ? "5 GHz join failed, and the join by SSID was refused" : "5 GHz join failed: joining by SSID (any band)", 0);
        }
        if (rj.on && w.state == WIFI_READY && !scan_busy && !op_n && read_cntpct() >= rj.at && !rj.scanned &&
            !cands_fresh()) {
            rj.scanned = 1;                      // scan first, so the join can pick the band
            wifi_scan_start();                   // (if it can't start, the join goes by SSID)
        } else if (rj.on && w.state == WIFI_READY && !scan_busy && !op_n && read_cntpct() >= rj.at) {
            rj.scanned = 0;
            int n = rj.n < (int)sizeof rj_wait_s ? rj_wait_s[rj.n] : 60;
            rj.n++;
            rj.at = read_cntpct() + (uint64_t)read_cntfrq() * (uint64_t)n;   // the next try, if this one fails
            rj.internal = 1;
            int e = wifi_store_join(rj.ssid);
            rj.internal = 0;
            char b[56]; snprintf(b, sizeof b, " (try %d, next in %d s)", rj.n, n);
            wlog(e == -1 ? "rejoin: not remembered any more" : e ? "rejoin refused" : "rejoining", b);
            if (e == -1) rj.on = 0;
        }
        tm_mark(TM_JOIN);
        if (stats_at && read_cntpct() >= stats_at && w.state == WIFI_CONNECTED) {
            // every 10 s for the first 2 minutes, then once a minute: traffic
            // on the Wi-Fi link itself, and the signal (a queued get: stats_cb)
            uint32_t up = (uint32_t)((read_cntpct() - up_at) / read_cntfrq());
            op_push(WLC_GET_RATE, 0, 0, 4, 0, 0, rate_cb);
            op_push(WLC_GET_RSSI, 0, 0, 4, 0, 0, stats_cb);
            stats_at = read_cntpct() + (uint64_t)read_cntfrq() * (up < 120 ? 10 : 60);
        }
        move_check();
        pm_check();
        tm_mark(TM_STATS);
        tm_end();
        return;
    }

    default:
        return;
    }
}

// ---- S_UP helpers: queued-op callbacks, frame timing ----------------------
// The elements of an association request / response, by name (public data):
// whether HT / VHT / WMM went out and came back decides the link rate (a
// non-HT link runs at legacy rates, and the AP may fall to 1 Mbps).
static void ie_summary(const char *what, const uint8_t *ie, size_t n)
{
    char b[140];
    int k = snprintf(b, sizeof b, "%s (%u bytes):", what, (unsigned)n);
    int ht = 0, vht = 0, wmm = 0;
    for (size_t i = 0; i + 2 <= n && k < (int)sizeof b - 12; ) {
        uint8_t id = ie[i], l = ie[i + 1];
        if (i + 2 + l > n) break;
        const uint8_t *d = ie + i + 2;
        if (id == 45) ht = 1;
        if (id == 191) vht = 1;
        if (id == 221 && l >= 4 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 2) wmm = 1;
        if (id == 1 || id == 50) {                       // rates (500 kb/s units, bit 7 = basic)
            k += snprintf(b + k, sizeof b - (size_t)k, " %u[", id);
            for (int j = 0; j < l && k < (int)sizeof b - 8; j++)
                k += snprintf(b + k, sizeof b - (size_t)k, j ? ",%u" : "%u", (unsigned)(d[j] & 0x7F) / 2);
            k += snprintf(b + k, sizeof b - (size_t)k, "]");
        } else if (id == 221 && l >= 4) k += snprintf(b + k, sizeof b - (size_t)k, " v%02x%02x%02x-%u", d[0], d[1], d[2], d[3]);
        else k += snprintf(b + k, sizeof b - (size_t)k, " %u", id);
        i += 2 + (size_t)l;
    }
    wlog(b, 0);
    char s[48];
    snprintf(s, sizeof s, "%s: HT %s, VHT %s, WMM %s", what, ht ? "yes" : "NO", vht ? "yes" : "no", wmm ? "yes" : "NO");
    wlog(s, 0);
}
static uint32_t link_resp_len;
static void link_resp_cb(int err, const uint8_t *r, size_t n)
{
    (void)n;
    if (!err && link_resp_len) ie_summary("assoc resp", r, link_resp_len);
}
static void link_ies_cb(int err, const uint8_t *r, size_t n)
{
    (void)n;
    size_t len = err ? 0 : link_req_len;
    if (len) ie_summary("assoc req", r, len);
    wifi_wpa_link(ap_mac, len ? r : 0, len);
    if (link_resp_len) op_iovar("assoc_resp_ies", 0, 0, 512, 0, 0, link_resp_cb);
}
static void link_info_cb(int err, const uint8_t *r, size_t n)
{
    uint32_t il[2] = { 0, 0 };                   // brcmf_cfg80211_assoc_ielen_le: req_len, resp_len
    if (!err && n >= 8) memcpy(il, r, sizeof il);
    link_req_len = il[0] <= 512 ? il[0] : 0;
    link_resp_len = il[1] <= 512 ? il[1] : 0;
    if (link_req_len) op_iovar("assoc_req_ies", 0, 0, 512, 0, OPF_JOIN, link_ies_cb);
    else wifi_wpa_link(ap_mac, 0, 0);
}
static uint32_t link_rate;                       // WLC_GET_RATE: our tx rate, 500 kb/s units
static void rate_cb(int err, const uint8_t *r, size_t n)
{
    link_rate = 0;
    if (!err && n >= 4) memcpy(&link_rate, r, 4);
}
static void stats_cb(int err, const uint8_t *r, size_t n)
{
    int32_t rssi = 0;
    if (!err && n >= 4) memcpy(&rssi, r, 4);
    if (rssi < 0 && rssi > -128) w.s.rssi = (int16_t)rssi;
    uint32_t up = (uint32_t)((read_cntpct() - up_at) / read_cntfrq());
    char b[96];
    snprintf(b, sizeof b, "rx %u tx %u frames, rssi %d, ch %u, rate %u.%u Mb/s, up %u s", (unsigned)w.s.rx_frames,
             (unsigned)w.s.tx_frames, w.s.rssi, w.s.channel, (unsigned)link_rate / 2, (unsigned)(link_rate & 1) * 5,
             (unsigned)up);
    wlog("link ", b);
}
// WLC_GET_CHANNEL (channel_info_le: hw_channel, target_channel, scan_channel)
static void chan_cb(int err, const uint8_t *r, size_t n)
{
    if (err || n < 4) return;
    uint32_t ch = le32(r);
    if (!ch || ch > 200) return;
    w.s.channel = (uint8_t)ch;
    char b[64];
    snprintf(b, sizeof b, "on %s GHz ch%u, rssi %d", wifi_ch_is_5g(ch) ? "5" : "2.4", (unsigned)ch, w.s.rssi);
    wlog(b, 0);
}

// Power save (design 4, decision 11.4): a game in front keeps the radio
// associated in PM2 (fast power save, the firmware sleeps between beacons).
// Anywhere else (dashboard, apps, a paused game under the mini-dash) PM is
// off: PM2 put 100-700 ms on a ping that found the radio asleep, which the
// remote tools and the store feel. Checked twice a second.
static void pm_check(void)
{
    if (w.state != WIFI_CONNECTED) { pm_cur = -1; return; }
    uint64_t now = read_cntpct();
    if (pm_cur >= 0 && now < pm_at) return;
    pm_at = now + read_cntfrq() / 2;
    int game = cur && cur->app_type == PIN_APP_GAME && !loader_overlay_active();
    int want = game ? 2 : 0;
    if (want == pm_cur) return;
    uint32_t pm = (uint32_t)want;
    if (op_ioctl_set(WLC_SET_PM, &pm, 4, OPF_LOGFAIL, 0)) return;   // queue full: next time
    pm_cur = want;
    wlog(want ? "power save PM2 (game in front)" : "power save off", 0);
}

// Connected on 2.4 GHz: every MOVE_EVERY_S, if the link is idle (under 20
// frames/s, no game in front), scan; if a 5 GHz BSS of the network is at
// least WIFI_PICK_MOVE_MIN, rejoin (the join pins it). A failed move falls
// back to the SSID join and waits MOVE_BACKOFF_S before the next try.
static void move_check(void)
{
    if (w.state != WIFI_CONNECTED || !w.s.channel || wifi_ch_is_5g(w.s.channel) || rj.on) { move_scan = 0; return; }
    uint64_t now = read_cntpct();
    if (move_scan) {
        if (scan_busy) return;
        move_scan = 0;
        if (!cands_fresh() || !wifi_store_known(w.s.ssid)) return;
        uint8_t sk[NSKIP][6];
        int ns = 0;
        for (int i = 0; i < NSKIP; i++) if (skips[i].until > now) memcpy(sk[ns++], skips[i].mac, 6);
        char why[64];
        int i = wifi_pick_move(cands, ncand, w.s.ssid, join_sec == WIFI_SEC_OPEN, w.s.channel,
                               (const uint8_t (*)[6])sk, ns, why, sizeof why);
        wlog(i >= 0 ? "moving to 5 GHz: " : "staying on 2.4 GHz: ", why);
        if (i < 0) return;
        move_at = now + (uint64_t)read_cntfrq() * MOVE_BACKOFF_S;
        char ssid[33];
        memcpy(ssid, w.s.ssid, sizeof ssid);
        rejoin_arm(ssid, 10000);                 // if both joins fail, the rejoin takes over
        rj.internal = 1;
        int e = wifi_store_join(ssid);
        rj.internal = 0;
        if (e) wlog("move: join refused", 0);
        return;
    }
    if (!move_at || now < move_at || scan_busy || op_n) return;
    uint32_t secs = (uint32_t)((now - move_t0) / read_cntfrq());
    uint32_t frames = w.s.rx_frames + w.s.tx_frames - move_frames;
    int game = cur && cur->app_type == PIN_APP_GAME && !loader_overlay_active();
    move_t0 = now; move_frames = w.s.rx_frames + w.s.tx_frames;
    if (game || !secs || frames > 20 * secs) {  // busy: look again in a minute
        move_at = now + (uint64_t)read_cntfrq() * 60;
        return;
    }
    move_at = now + (uint64_t)read_cntfrq() * MOVE_EVERY_S;
    if (wifi_scan_start() == 0) move_scan = 1;
}

// Frame timing of the S_UP step: the longest of each part per 20 s, logged
// when one took over 2 ms (with the slowest synchronous command).
static const char *const tm_name[TM_N] = { "rx", "ops", "wpa", "store", "join", "stats" };
static uint32_t tm_max[TM_N], tm_total_max;
static uint64_t tm_t, tm_t0, tm_log;
static void tm_begin(void) { tm_t = tm_t0 = read_cntpct(); }
static void tm_mark(int k)
{
    uint64_t n = read_cntpct();
    uint32_t us = (uint32_t)((n - tm_t) * 1000000ULL / read_cntfrq());
    if (us > tm_max[k]) tm_max[k] = us;
    tm_t = n;
}
static void tm_end(void)
{
    uint64_t n = read_cntpct();
    uint32_t us = (uint32_t)((n - tm_t0) * 1000000ULL / read_cntfrq());
    if (us > tm_total_max) tm_total_max = us;
    if (n - tm_log < 20 * (uint64_t)read_cntfrq()) return;
    tm_log = n;
    if (tm_total_max > 2000 || dcmd_max_us > 2000) {
        char b[160];
        int k = snprintf(b, sizeof b, "frame max %u us:", (unsigned)tm_total_max);
        for (int i = 0; i < TM_N && k < (int)sizeof b; i++)
            k += snprintf(b + k, sizeof b - (size_t)k, " %s %u", tm_name[i], (unsigned)tm_max[i]);
        if (k < (int)sizeof b)
            snprintf(b + k, sizeof b - (size_t)k, "; sync cmd %u us (%u), op %u us", (unsigned)dcmd_max_us,
                     (unsigned)dcmd_max_cmd, (unsigned)op_max_us);
        wlog(b, 0);
    }
    for (int i = 0; i < TM_N; i++) tm_max[i] = 0;
    tm_total_max = dcmd_max_us = op_max_us = 0;
}

void wifi_kernel_init(void)
{
    NET_GUARD;
    memset(&w, 0, sizeof w);
    w.state = WIFI_STARTING;
    w.st = S_WAIT_DRIVE;
    wlog("waiting for the system drive (firmware)", 0);
}

void wifi_kernel_frame(void)
{
    if (chore_fg_skip(CH_WIFI)) return;
    NET_GUARD;
    if (w.st == S_IDLE || w.st == S_FAIL) return;
    if (w.st == S_UP) { step(); return; }
    uint64_t t = read_cntpct();                  // bring-up: track the slowest frame
    int st = w.st;
    step();
    uint32_t us = (uint32_t)((read_cntpct() - t) * 1000000ULL / read_cntfrq());
    if (us > w.max_us) { w.max_us = us; w.max_st = (uint32_t)st; }
    if (st < 24 && us > w.step_us[st]) w.step_us[st] = us;
}

void wifi_status(struct wifi_status *out)
{
    NET_GUARD;
    w.s.state = (w.state == WIFI_READY && scan_busy) ? WIFI_SCANNING : w.state;
    *out = w.s;
}

// net.c's wifi_poll (every net_poll, also under games: one MMIO read when idle).
void wifi_service(void)
{
    NET_GUARD;
    if (w.st != S_UP) return;
    if (rx_more || wifi_sdio_card_irq()) service();   // rx_more: a burst cut by the budget
}

int wifi_tx_data(const void *frame, size_t len)
{
    NET_GUARD;
    if (w.st != S_UP || (w.state != WIFI_CONNECTED && !(w.state == WIFI_CONNECTING && link_up))) return -1;
    return tx_frame(CH_DATA, frame, len, 1, 0) ? -1 : 0;
}

void wifi_set_eapol_handler(void (*rx)(const uint8_t *frame, size_t len)) {
    NET_GUARD; eapol_rx = rx; }

// The supplicant (wifi_wpa.c, S_UP context) finished the 4-way handshake / gave up.
void wifi_wpa_connected(void)
{
    NET_GUARD;
    if (w.state == WIFI_CONNECTED) {             // re-keyed with a new AP after a roam
        wlog("re-keyed after roaming, ", w.s.ssid);
        return;
    }
    if (w.state != WIFI_CONNECTING) return;
    w.state = WIFI_CONNECTED;
    pin_done();
    w.s.join_ms = (uint32_t)((read_cntpct() - (join_deadline - (uint64_t)read_cntfrq() * 15)) * 1000 / read_cntfrq());
    pm_pending = 1;
    wifi_netif_link(1);
    wlog("connected (WPA2) to ", w.s.ssid);
    up_at = read_cntpct();
}

void wifi_wpa_failed(const char *why)
{
    NET_GUARD;
    if (w.state != WIFI_CONNECTING) return;
    if (!strcmp(why, "wrong password")) w.s.auth_failed = 1;
    ops_drop_join();
    op_ioctl_set(WLC_DISASSOC, 0, 0, 0, 0);
    lost_link(why);
}

// A queued join command failed (OPF_CRIT): the join is over.
static void join_refused(const char *what)
{
    ops_drop_join();
    if (w.state != WIFI_CONNECTING) return;
    pin_failed();
    w.state = WIFI_READY;
    w.s.join_failed = 1;
    wifi_wpa_reset();
    wlog("join refused by the firmware: ", what);
}

const char *wifi_state_name(int s)
{
    static const char *n[] = { "off", "no hardware", "no firmware", "starting", "ready",
                               "scanning", "connecting", "connected", "error" };
    return (s >= 0 && s <= WIFI_ERROR) ? n[s] : "?";
}

// ---- networks (docs/wifi-design.md 10, W3: scan + open networks) ---------
int wifi_scan_start(void)
{
    NET_GUARD;
    if (w.st != S_UP || scan_busy || w.state == WIFI_CONNECTING) return -1;
    // brcmf_escan_params_le: version, action (1 start), sync_id, then
    // brcmf_scan_params_le (ssid 36, bssid 6, bss_type, scan_type, nprobes,
    // active/passive/home time, channel_num = 0: all channels) = 72 bytes.
    uint8_t q[72];
    memset(q, 0, sizeof q);
    uint32_t v = 1; memcpy(q, &v, 4);
    uint16_t a = 1; memcpy(q + 4, &a, 2);
    scan_sync++; memcpy(q + 6, &scan_sync, 2);
    memset(q + 8 + 36, 0xFF, 6);                             // bssid: broadcast
    q[8 + 42] = 2;                                           // bss_type any
    q[8 + 43] = 0;                                           // active scan
    int32_t m1 = -1;
    for (int i = 0; i < 4; i++) memcpy(q + 8 + 44 + 4 * i, &m1, 4);   // nprobes, times: defaults
    nbss = 0;
    ncand = 0; cand_at = 0;
    scan_busy = 1;
    scan_deadline = deadline_ms(10000);
    int e = wifi_iovar_set("escan", q, sizeof q);
    if (e) { scan_busy = 0; char b[16]; snprintf(b, sizeof b, "%d", e); wlog("escan failed ", b); return -1; }
    wlog("scanning", 0);
    return 0;
}

int wifi_scan_busy(void) {
    NET_GUARD; return scan_busy; }
int wifi_scan_count(void) {
    NET_GUARD; return scan_busy ? 0 : nbss; }
int wifi_scan_get(int i, struct wifi_bss *o)
{
    NET_GUARD;
    if (scan_busy || i < 0 || i >= nbss) return -1;
    *o = bss[i];
    return 0;
}


int wifi_join(const char *ssid, const char *pass)
{
    NET_GUARD;
    size_t sl = ssid ? strlen(ssid) : 0;
    if (w.st != S_UP || !sl || sl > 32) return -1;
    if (!rj.internal) rj.on = 0;                             // the user chose: stop rejoining
    if (w.state == WIFI_CONNECTED || w.state == WIFI_CONNECTING) wifi_leave();
    int sec = pass && pass[0] ? WIFI_SEC_WPA2 : WIFI_SEC_OPEN;
    for (int i = 0; i < nbss; i++) if (!strcmp(bss[i].ssid, ssid)) sec = bss[i].sec;
    if (sec == WIFI_SEC_WEP || sec == WIFI_SEC_ENTERPRISE) return -1;
    if (sec == WIFI_SEC_WPA3) return -1;                     // W7
    // Queued (ops_step, one command per frame): INFRA, AUTH, the security
    // iovars, then the SSID. A refusal ends the join (join_refused).
    uint32_t infra = 1, auth = 0, zero = 0;
    ops_drop_join();
    op_ioctl_set(WLC_SET_INFRA, &infra, 4, OPF_JOIN | OPF_CRIT | OPF_LOGFAIL, 0);
    op_ioctl_set(WLC_SET_AUTH, &auth, 4, OPF_JOIN | OPF_CRIT | OPF_LOGFAIL, 0);
    if (sec == WIFI_SEC_OPEN) {
        wifi_join_iovar("wsec", &zero, 4, 0);
        wifi_join_iovar("wpa_auth", &zero, 4, 0);
    } else if (wifi_wpa_prepare(ssid, pass, sec)) {
        ops_drop_join();
        return -1;                                           // no supplicant yet / bad passphrase
    }
    join_sec = sec == WIFI_SEC_OPEN ? WIFI_SEC_OPEN : WIFI_SEC_WPA2;
    memset(w.s.ssid, 0, sizeof w.s.ssid);
    memcpy(w.s.ssid, ssid, sl);
    w.s.join_failed = 0;
    w.s.auth_failed = 0;
    w.s.join_ms = 0;
    link_up = ssid_ok = 0;
    w.state = WIFI_CONNECTING;
    join_deadline = deadline_ms(15000);
    for (int i = 0; i < nbss; i++)
        if (!strcmp(bss[i].ssid, ssid)) { w.s.rssi = bss[i].rssi; w.s.channel = bss[i].channel; }
    // Which band (wifi_pick.c), from a fresh scan: a 5 GHz pick pins the
    // join to that BSS and channel (brcmf_join_params: the SSID, then
    // brcmf_assoc_params_le: bssid, pad, chanspec_num, chanspec_list[1]).
    // Anything else joins by SSID alone, as before, and the firmware picks.
    int pin = -1;
    pin_done();
    if (!no_pin_once && cands_fresh()) {
        uint8_t sk[NSKIP][6];
        int ns = 0;
        for (int i = 0; i < NSKIP; i++) if (skips[i].until > read_cntpct()) memcpy(sk[ns++], skips[i].mac, 6);
        char why[64];
        int i = wifi_pick_bss(cands, ncand, ssid, sec == WIFI_SEC_OPEN, (const uint8_t (*)[6])sk, ns, why, sizeof why);
        if (i >= 0) {
            const struct wifi_cand *c = &cands[i];
            int five = wifi_ch_is_5g(c->channel);
            char b[140];
            snprintf(b, sizeof b, "pick %s GHz ch%u ..%02x:%02x %d dBm: %s%s", five ? "5" : "2.4", c->channel,
                     c->bssid[4], c->bssid[5], c->rssi, why, five ? " (pinned)" : " (by SSID)");
            wlog(b, 0);
            if (five) pin = i;
        } else wlog("pick: ", why);
    }
    no_pin_once = 0;
    uint8_t s[52];
    memset(s, 0, sizeof s);
    uint32_t l32 = (uint32_t)sl; memcpy(s, &l32, 4);
    memcpy(s + 4, ssid, sl);
    size_t slen = 36;
    if (pin >= 0) {
        const struct wifi_cand *c = &cands[pin];
        memcpy(s + 36, c->bssid, 6);
        uint32_t one = 1; memcpy(s + 44, &one, 4);
        uint16_t cs = wifi_chanspec20(c->channel, io_type); memcpy(s + 48, &cs, 2);
        slen = sizeof s;
        w.s.rssi = c->rssi; w.s.channel = c->channel;
        join_pinned = 1;
        memcpy(pin_bssid, c->bssid, 6);
        snprintf(retry_pass, sizeof retry_pass, "%s", pass ? pass : "");
    }
    if (op_ioctl_set(WLC_SET_SSID, s, slen, OPF_JOIN | OPF_CRIT | OPF_LOGFAIL, 0)) {
        pin_done();
        ops_drop_join(); w.state = WIFI_READY; w.s.join_failed = 1; return -1;
    }
    wlog("joining ", w.s.ssid);
    return 0;
}

void wifi_leave(void)
{
    NET_GUARD;
    if (w.st != S_UP) return;
    if (!rj.internal) rj.on = 0;
    ops_drop_join();
    pin_done();
    move_scan = 0;
    if (w.state == WIFI_CONNECTED || w.state == WIFI_CONNECTING) {
        op_ioctl_set(WLC_DISASSOC, 0, 0, 0, 0);
        w.state = WIFI_READY;
        link_up = 0;
        wpa_link_pending = 0;
        wifi_wpa_reset();
        wifi_netif_link(0);
        wlog("left ", w.s.ssid);
    }
}

const char *wifi_joined_ssid(void) {
    NET_GUARD; return w.state == WIFI_CONNECTED ? w.s.ssid : ""; }
const char *wifi_rejoining(void) {
    NET_GUARD; return rj.on ? rj.ssid : ""; }

// The mini-dash's Wi-Fi switch, saved in wifi.json. Off: leave, power the
// chip down (WL_ON low), no SDIO traffic at all. On: the bring-up again
// (about 0.8 s of time-sliced steps), then the remembered network.
int  wifi_enabled(void) {
    NET_GUARD; return !user_off; }
void wifi_set_enabled(int on)
{
    NET_GUARD;
    on = on != 0;
    wifi_store_set_enabled(on);
    if (!on && !user_off) {
        if (w.st == S_UP) wifi_leave();
        rj.on = 0;
        pin_done();
        move_scan = 0; move_at = 0; cand_at = 0; ncand = 0;
        if (w.fw_open) { f_close(&w.fw); w.fw_open = 0; }
        scan_busy = 0; nbss = 0;
        link_up = pm_pending = wpa_link_pending = 0;
        stats_at = 0;
        remember_at = 0;
        ops_reset();
        wifi_wpa_reset();
        wifi_netif_link(0);
        if (w.st != S_IDLE && w.st != S_WAIT_DRIVE) wifi_sdio_power_off();
        w.state = WIFI_OFF; w.st = S_IDLE; user_off = 1;
        w.s.ssid[0] = 0; w.s.join_failed = w.s.auth_failed = 0;
        wlog("turned off", 0);
    } else if (on && user_off) {
        user_off = 0;
        autojoin_done = 0;
        w.max_us = w.max_st = w.max_read_us = 0;
        memset(w.step_us, 0, sizeof w.step_us);
        w.s.error[0] = 0;
        w.state = WIFI_STARTING; w.st = S_WAIT_DRIVE;
        wlog("turned on", 0);
    }
}
void wifi_rejoin_start(const char *ssid)
{
    NET_GUARD;
    if (!ssid || !ssid[0]) return;
    rejoin_arm(ssid, 0);
}
const char *wifi_country(void) {
    NET_GUARD; return country_cc; }
int  wifi_set_country(const char *cc)
{
    NET_GUARD;
    if (!cc || !cc[0] || !cc[1] || cc[2]) return -1;
    if (cc[0] == country_cc[0] && cc[1] == country_cc[1]) return 0;   // already in force (autojoin's re-apply)
    country_cc[0] = cc[0]; country_cc[1] = cc[1];
    if (w.st != S_UP) return 0;                  // the bring-up applies it before WLC_UP
    // The firmware settles 11n/11ac and the channels from the country only
    // while down (XX left nmode 0: legacy rates): leave, down, country,
    // modes, up, and rejoin a remembered network.
    char ssid[33] = "";
    int was = w.state == WIFI_CONNECTED || w.state == WIFI_CONNECTING;
    if (was) memcpy(ssid, w.s.ssid, sizeof ssid);
    rj.internal = 1; wifi_leave(); rj.internal = 0;
    rj.on = 0;
    uint32_t z = 0, one = 1;
    wifi_ioctl_set(WLC_DOWN, &z, 4);
    int e = set_country(country_cc);
    modes_check();
    if (wifi_ioctl_set(WLC_UP, &one, 4)) wlog("WLC_UP failed", 0);
    wlog("country changed, radio restarted: ", country_cc);
    cand_at = 0;                                 // channels may differ: scan again
    if (was && ssid[0] && wifi_store_known(ssid)) rejoin_arm(ssid, 500);
    return e;
}


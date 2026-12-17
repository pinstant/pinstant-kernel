// wifi_pick.c - which BSS of a network to join (wifi_pick.h). Pure logic:
// host-tested in test/wifi_pick_host. GPL-2.0-or-later (this project).
//
// Rule: among the BSSes with the network's SSID and a security the join can
// use, the strongest 5 GHz one wins when it is at least WIFI_PICK_5G_GOOD,
// or at least WIFI_PICK_5G_FLOOR and within WIFI_PICK_5G_DELTA dB of the
// strongest 2.4 GHz one; otherwise the strongest BSS of either band.

#include <stdio.h>
#include <string.h>
#include "wifi.h"
#include "wifi_pick.h"

int wifi_cand_add(struct wifi_cand *c, int n, int max, const struct wifi_cand *x)
{
    for (int i = 0; i < n; i++)
        if (!memcmp(c[i].bssid, x->bssid, 6)) { if (x->rssi > c[i].rssi) c[i] = *x; return n; }
    if (n < max) c[n++] = *x;
    return n;
}

static int usable(const struct wifi_cand *x, const char *ssid, int open, const uint8_t (*skip)[6], int nskip)
{
    if (strcmp(x->ssid, ssid)) return 0;
    if (x->rssi >= 0 || x->rssi < -110) return 0;            // no reading
    if (open ? x->sec != WIFI_SEC_OPEN : (x->sec != WIFI_SEC_WPA2 && x->sec != WIFI_SEC_WPA2_WPA3)) return 0;
    for (int k = 0; k < nskip; k++) if (!memcmp(skip[k], x->bssid, 6)) return 0;
    return 1;
}

// The strongest usable BSS on each band (-1 none).
static void best_per_band(const struct wifi_cand *c, int n, const char *ssid, int open,
                          const uint8_t (*skip)[6], int nskip, int *b2, int *b5)
{
    *b2 = *b5 = -1;
    for (int i = 0; i < n; i++) {
        if (!usable(&c[i], ssid, open, skip, nskip)) continue;
        int *b = wifi_ch_is_5g(c[i].channel) ? b5 : b2;
        if (*b < 0 || c[i].rssi > c[*b].rssi) *b = i;
    }
}

int wifi_pick_bss(const struct wifi_cand *c, int n, const char *ssid, int open,
                  const uint8_t (*skip)[6], int nskip, char *why, size_t whylen)
{
    int b2, b5;
    best_per_band(c, n, ssid, open, skip, nskip, &b2, &b5);
    char dummy[4];
    if (!why) { why = dummy; whylen = sizeof dummy; }
    why[0] = 0;
    if (b5 < 0 && b2 < 0) { snprintf(why, whylen, "not in the scan"); return -1; }
    if (b5 < 0) { snprintf(why, whylen, "no 5 GHz BSS"); return b2; }
    if (b2 < 0) { snprintf(why, whylen, "5 GHz only"); return b5; }
    int r5 = c[b5].rssi, r2 = c[b2].rssi;
    if (r5 >= WIFI_PICK_5G_GOOD) {
        snprintf(why, whylen, "5 GHz good (>= %d), 2.4 GHz %d ch%u", WIFI_PICK_5G_GOOD, r2, c[b2].channel);
        return b5;
    }
    if (r5 >= WIFI_PICK_5G_FLOOR && r5 >= r2 - WIFI_PICK_5G_DELTA) {
        snprintf(why, whylen, "5 GHz within %d dB of 2.4 GHz %d ch%u", WIFI_PICK_5G_DELTA, r2, c[b2].channel);
        return b5;
    }
    snprintf(why, whylen, "5 GHz too weak (%d ch%u)", r5, c[b5].channel);
    return r5 > r2 ? b5 : b2;
}

int wifi_pick_move(const struct wifi_cand *c, int n, const char *ssid, int open, unsigned cur_channel,
                   const uint8_t (*skip)[6], int nskip, char *why, size_t whylen)
{
    char dummy[4];
    if (!why) { why = dummy; whylen = sizeof dummy; }
    why[0] = 0;
    if (wifi_ch_is_5g(cur_channel)) { snprintf(why, whylen, "already on 5 GHz"); return -1; }
    int b2, b5;
    best_per_band(c, n, ssid, open, skip, nskip, &b2, &b5);
    if (b5 < 0) { snprintf(why, whylen, "no 5 GHz BSS"); return -1; }
    if (c[b5].rssi < WIFI_PICK_MOVE_MIN) { snprintf(why, whylen, "5 GHz %d < %d", c[b5].rssi, WIFI_PICK_MOVE_MIN); return -1; }
    snprintf(why, whylen, "5 GHz %d >= %d", c[b5].rssi, WIFI_PICK_MOVE_MIN);
    return b5;
}

uint16_t wifi_chanspec20(unsigned channel, uint32_t iotype)
{
    channel &= 0xFF;
    if (iotype == 1)                                          // 11n: band 2G 0x2000 / 5G 0x1000, BW20 0x0800, SB none 0x0300
        return (uint16_t)(channel | 0x0300 | 0x0800 | (wifi_ch_is_5g(channel) ? 0x1000 : 0x2000));
    return (uint16_t)(channel | 0x1000 | (wifi_ch_is_5g(channel) ? 0xC000 : 0x0000));   // 11ac: BW20 0x1000
}

// Timezone -> country, for the countries the mini-dash offers. Exact names
// first, then whole areas ("Australia/", "US/").
const char *wifi_cc_from_tz(const char *tz)
{
    static const struct { const char *tz, *cc; } m[] = {
        { "Europe/London", "GB" }, { "Europe/Belfast", "GB" }, { "Europe/Guernsey", "GB" },
        { "Europe/Jersey", "GB" }, { "Europe/Isle_of_Man", "GB" }, { "GB", "GB" }, { "GB-Eire", "GB" },
        { "Europe/Dublin", "IE" }, { "Eire", "IE" }, { "Europe/Paris", "FR" }, { "Europe/Berlin", "DE" },
        { "Europe/Madrid", "ES" }, { "Atlantic/Canary", "ES" }, { "Europe/Rome", "IT" },
        { "Europe/Amsterdam", "NL" }, { "Europe/Brussels", "BE" }, { "Europe/Vienna", "AT" },
        { "Europe/Zurich", "CH" }, { "Europe/Stockholm", "SE" }, { "Europe/Oslo", "NO" },
        { "Europe/Copenhagen", "DK" }, { "Europe/Helsinki", "FI" }, { "Europe/Warsaw", "PL" },
        { "Europe/Prague", "CZ" }, { "Europe/Lisbon", "PT" }, { "Europe/Athens", "GR" },
        { "Europe/Istanbul", "TR" }, { "Asia/Jerusalem", "IL" }, { "Asia/Tel_Aviv", "IL" },
        { "Asia/Tokyo", "JP" }, { "Japan", "JP" }, { "Asia/Seoul", "KR" }, { "Asia/Shanghai", "CN" },
        { "Asia/Hong_Kong", "HK" }, { "Asia/Singapore", "SG" }, { "Asia/Taipei", "TW" },
        { "Asia/Kolkata", "IN" }, { "Asia/Calcutta", "IN" }, { "Pacific/Auckland", "NZ" }, { "NZ", "NZ" },
        { "Africa/Johannesburg", "ZA" }, { "America/Sao_Paulo", "BR" }, { "America/Mexico_City", "MX" },
        { "America/Toronto", "CA" }, { "America/Vancouver", "CA" }, { "America/Edmonton", "CA" },
        { "America/Winnipeg", "CA" }, { "America/Halifax", "CA" }, { "America/St_Johns", "CA" },
        { "America/Regina", "CA" }, { "America/Montreal", "CA" },
        { "America/New_York", "US" }, { "America/Chicago", "US" }, { "America/Denver", "US" },
        { "America/Los_Angeles", "US" }, { "America/Phoenix", "US" }, { "America/Anchorage", "US" },
        { "America/Detroit", "US" }, { "Pacific/Honolulu", "US" },
    };
    static const struct { const char *pre, *cc; } a[] = {
        { "Australia/", "AU" }, { "US/", "US" }, { "Canada/", "CA" }, { "Brazil/", "BR" },
    };
    if (!tz || !tz[0]) return "XX";
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) if (!strcmp(tz, m[i].tz)) return m[i].cc;
    for (unsigned i = 0; i < sizeof a / sizeof a[0]; i++) if (!strncmp(tz, a[i].pre, strlen(a[i].pre))) return a[i].cc;
    return "XX";
}

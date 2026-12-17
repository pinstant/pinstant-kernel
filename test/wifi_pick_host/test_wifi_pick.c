// test_wifi_pick.c - host tests for src/kernel/wifi_pick.c: which BSS of a
// network to join (5 GHz when good), moving off 2.4 GHz, chanspecs.
// GPL-2.0-or-later. From the repo root:
//   sh test/wifi_pick_host/run.sh
#include <stdio.h>
#include <string.h>
#include "../../src/kernel/wifi.h"
#include "../../src/kernel/wifi_pick.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static struct wifi_cand mk(const char *ssid, int last, int rssi, int ch, int sec)
{
    struct wifi_cand c;
    memset(&c, 0, sizeof c);
    snprintf(c.ssid, sizeof c.ssid, "%s", ssid);
    c.bssid[0] = 0x24; c.bssid[5] = (uint8_t)last;
    c.rssi = (int16_t)rssi; c.channel = (uint8_t)ch; c.sec = (uint8_t)sec;
    return c;
}

#define WW "Wonderland Willows"
#define W2 WIFI_SEC_WPA2

int main(void)
{
    char why[64];
    struct wifi_cand c[16];
    int n;

    // The UDR7 case: 2.4 GHz -47 on ch6, 5 GHz -58 on ch40 -> 5 GHz.
    n = 0;
    c[n++] = mk("Neighbour", 1, -40, 1, W2);
    c[n++] = mk(WW, 2, -47, 6, W2);
    c[n++] = mk(WW, 3, -58, 40, W2);
    int i = wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why);
    CHECK(i == 2);
    CHECK(strstr(why, "good") != 0);

    // 5 GHz weaker than -70 but within 15 dB of 2.4 -> still 5 GHz.
    c[2].rssi = -74; c[1].rssi = -62;
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 2);
    CHECK(strstr(why, "within") != 0);

    // 5 GHz -74, 2.4 GHz -50 (24 dB apart) -> 2.4 GHz.
    c[1].rssi = -50;
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 1);
    CHECK(strstr(why, "too weak") != 0);

    // Below the floor even if within the delta -> 2.4 GHz.
    c[2].rssi = -82; c[1].rssi = -75;
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 1);

    // Exactly at the threshold: -70 is "good".
    c[2].rssi = -70; c[1].rssi = -30;
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 2);

    // 2.4-only network: the strongest 2.4 GHz BSS, "no 5 GHz BSS".
    n = 0;
    c[n++] = mk(WW, 1, -70, 1, W2);
    c[n++] = mk(WW, 2, -55, 11, W2);
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 1);
    CHECK(!strcmp(why, "no 5 GHz BSS"));

    // 5 GHz only.
    n = 0;
    c[n++] = mk(WW, 1, -85, 36, W2);
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 0);

    // Not in the scan / other SSID only.
    n = 0;
    c[n++] = mk("Other", 1, -40, 36, W2);
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == -1);
    CHECK(wifi_pick_bss(c, 0, WW, 0, 0, 0, 0, 0) == -1);

    // Security must match: a WPA3-only 5 GHz BSS is no use to a WPA2 join;
    // WPA2/WPA3 transition is; an open join wants open.
    n = 0;
    c[n++] = mk(WW, 1, -50, 6, W2);
    c[n++] = mk(WW, 2, -45, 44, WIFI_SEC_WPA3);
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 0);
    c[1].sec = WIFI_SEC_WPA2_WPA3;
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 1);
    CHECK(wifi_pick_bss(c, n, WW, 1, 0, 0, why, sizeof why) == -1);
    c[0].sec = WIFI_SEC_OPEN;
    CHECK(wifi_pick_bss(c, n, WW, 1, 0, 0, why, sizeof why) == 0);

    // Several 5 GHz BSSes (mesh): the strongest; a skipped one is left out
    // (it just failed), and with every 5 GHz skipped 2.4 GHz wins.
    n = 0;
    c[n++] = mk(WW, 1, -47, 6, W2);
    c[n++] = mk(WW, 2, -66, 36, W2);
    c[n++] = mk(WW, 3, -60, 100, W2);                     // DFS channel: fine once seen
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 2);
    uint8_t skip[2][6];
    memcpy(skip[0], c[2].bssid, 6);
    CHECK(wifi_pick_bss(c, n, WW, 0, (const uint8_t (*)[6])skip, 1, why, sizeof why) == 1);
    memcpy(skip[1], c[1].bssid, 6);
    CHECK(wifi_pick_bss(c, n, WW, 0, (const uint8_t (*)[6])skip, 2, why, sizeof why) == 0);

    // A missing reading (0 dBm) never wins.
    n = 0;
    c[n++] = mk(WW, 1, -60, 6, W2);
    c[n++] = mk(WW, 2, 0, 40, W2);
    CHECK(wifi_pick_bss(c, n, WW, 0, 0, 0, why, sizeof why) == 0);

    // Moving off 2.4 GHz: only to a 5 GHz BSS at least -67; never from 5 GHz.
    n = 0;
    c[n++] = mk(WW, 1, -47, 6, W2);
    c[n++] = mk(WW, 2, -60, 40, W2);
    CHECK(wifi_pick_move(c, n, WW, 0, 6, 0, 0, why, sizeof why) == 1);
    CHECK(wifi_pick_move(c, n, WW, 0, 40, 0, 0, why, sizeof why) == -1);
    CHECK(!strcmp(why, "already on 5 GHz"));
    c[1].rssi = -68;
    CHECK(wifi_pick_move(c, n, WW, 0, 6, 0, 0, why, sizeof why) == -1);
    c[1].rssi = -67;
    CHECK(wifi_pick_move(c, n, WW, 0, 6, 0, 0, why, sizeof why) == 1);
    CHECK(wifi_pick_move(c, 1, WW, 0, 6, 0, 0, why, sizeof why) == -1);   // no 5 GHz
    memcpy(skip[0], c[1].bssid, 6);
    CHECK(wifi_pick_move(c, n, WW, 0, 6, (const uint8_t (*)[6])skip, 1, why, sizeof why) == -1);

    // Candidate list: one row per BSSID, the strongest reading kept, capped.
    struct wifi_cand l[3];
    int k = 0;
    struct wifi_cand x = mk(WW, 1, -60, 40, W2);
    k = wifi_cand_add(l, k, 3, &x);
    x.rssi = -55; k = wifi_cand_add(l, k, 3, &x);
    x.rssi = -70; k = wifi_cand_add(l, k, 3, &x);
    CHECK(k == 1 && l[0].rssi == -55);
    x = mk(WW, 2, -50, 6, W2); k = wifi_cand_add(l, k, 3, &x);
    x = mk(WW, 3, -50, 6, W2); k = wifi_cand_add(l, k, 3, &x);
    x = mk(WW, 4, -50, 6, W2); k = wifi_cand_add(l, k, 3, &x);
    CHECK(k == 3);

    // Chanspecs (brcmu_d11.c): 802.11ac and 802.11n encodings, 20 MHz.
    CHECK(wifi_chanspec20(6, 2) == 0x1006);
    CHECK(wifi_chanspec20(40, 2) == 0xD028);
    CHECK(wifi_chanspec20(140, 2) == 0xD08C);
    CHECK(wifi_chanspec20(6, 1) == 0x2B06);
    CHECK(wifi_chanspec20(40, 1) == 0x1B28);

    // Default country from the timezone; XX when unknown, unset or UTC.
    CHECK(!strcmp(wifi_cc_from_tz("Europe/London"), "GB"));
    CHECK(!strcmp(wifi_cc_from_tz("Europe/Dublin"), "IE"));
    CHECK(!strcmp(wifi_cc_from_tz("America/New_York"), "US"));
    CHECK(!strcmp(wifi_cc_from_tz("Australia/Sydney"), "AU"));
    CHECK(!strcmp(wifi_cc_from_tz("US/Pacific"), "US"));
    CHECK(!strcmp(wifi_cc_from_tz("UTC"), "XX"));
    CHECK(!strcmp(wifi_cc_from_tz("Etc/GMT"), "XX"));
    CHECK(!strcmp(wifi_cc_from_tz("Mars/Olympus"), "XX"));
    CHECK(!strcmp(wifi_cc_from_tz(""), "XX"));
    CHECK(!strcmp(wifi_cc_from_tz(0), "XX"));

    printf("wifi_pick: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

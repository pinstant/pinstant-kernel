// wifi_pick.h - which BSS of a network to join: prefer 5 GHz when its signal
// is good (the 2.4 GHz band is usually crowded and slow). Pure logic, no
// firmware: host-tested in test/wifi_pick_host. GPL-2.0-or-later (this project).
#ifndef WIFI_PICK_H
#define WIFI_PICK_H

#include <stdint.h>
#include <stddef.h>

// One BSS (access point radio) from a scan: every one, not one per SSID.
struct wifi_cand {
    char     ssid[33];
    uint8_t  bssid[6];
    int16_t  rssi;          // dBm
    uint8_t  channel;       // control channel: 1-14 = 2.4 GHz, above = 5 GHz
    uint8_t  sec;           // enum wifi_sec
};

#define WIFI_PICK_5G_GOOD   (-70)   // a 5 GHz BSS at or above this wins
#define WIFI_PICK_5G_FLOOR  (-80)   // below this 5 GHz never wins...
#define WIFI_PICK_5G_DELTA  15      // ...else it wins within this many dB of the best 2.4 GHz
#define WIFI_PICK_MOVE_MIN  (-67)   // connected on 2.4 GHz: move only to a 5 GHz this strong

static inline int wifi_ch_is_5g(unsigned ch) { return ch > 14; }

// Add a scan result to a candidate list (one row per BSSID, strongest
// reading kept). Returns the new count.
int wifi_cand_add(struct wifi_cand *c, int n, int max, const struct wifi_cand *x);

// The BSS to join for ssid with security class open (1) or WPA2-PSK (0),
// skipping the nskip BSSIDs in skip (ones that just failed). -1 when none
// matches. why (may be 0) says why, for the log.
int wifi_pick_bss(const struct wifi_cand *c, int n, const char *ssid, int open,
                  const uint8_t (*skip)[6], int nskip, char *why, size_t whylen);

// Connected to ssid on cur_channel: the 5 GHz BSS worth moving to, or -1
// (already on 5 GHz, or none strong enough).
int wifi_pick_move(const struct wifi_cand *c, int n, const char *ssid, int open, unsigned cur_channel,
                   const uint8_t (*skip)[6], int nskip, char *why, size_t whylen);

// The Wi-Fi country for an IANA timezone ("Europe/London" -> "GB"), for
// consoles whose wifi.json has none; "XX" (worldwide) when unknown or UTC.
const char *wifi_cc_from_tz(const char *tz);

// A 20 MHz chanspec for a control channel. iotype: the firmware's
// WLC_GET_VERSION (1 = 802.11n encoding, 2 = 802.11ac encoding).
uint16_t wifi_chanspec20(unsigned channel, uint32_t iotype);

#endif

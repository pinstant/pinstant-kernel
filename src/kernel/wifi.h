// wifi.h - onboard Wi-Fi (Pi 400: CYW43456 on SDIO). Public kernel API.
// docs/wifi-design.md. GPL-2.0-or-later (this project). Agent G.
//
// Bring-up runs as a time-sliced state machine from the main loop: it never
// blocks boot, and does nothing until the system drive with the firmware
// (system/firmware/wlan/) is mounted.
#ifndef WIFI_H
#define WIFI_H

#include <stdint.h>
#include <stddef.h>

enum wifi_state {
    WIFI_OFF = 0,          // not started / disabled
    WIFI_NO_HW,            // no chip answered, or unsupported chip
    WIFI_NO_FIRMWARE,      // system/firmware/wlan missing or bad
    WIFI_STARTING,         // power, SDIO, firmware upload, boot
    WIFI_READY,            // firmware up, not associated
    WIFI_SCANNING,
    WIFI_CONNECTING,       // join + handshake
    WIFI_CONNECTED,        // link up (DHCP is the net stack's job)
    WIFI_ERROR,            // bring-up failed; wifi_status().error says why
};

struct wifi_status {
    int      state;                 // enum wifi_state
    uint16_t chip;                  // 0x4345
    uint8_t  chiprev;               // 6 = 43455, 9 = 43456
    uint8_t  mac[6];
    uint32_t sd_clock_hz;
    uint32_t up_ms;                 // power-on -> firmware ready (0 until ready)
    char     fw_version[96];        // "wl0: ... version 7.45.96.252 ..."
    char     caps[192];             // firmware "cap" iovar
    char     error[64];
    uint32_t rx_frames, tx_frames, rx_events, ctl_timeouts;
    // network (W3)
    char     ssid[33];              // joined / joining
    int16_t  rssi;                  // dBm at join (scan), 0 unknown
    uint8_t  channel;
    uint8_t  join_failed;           // the last join failed (wrong key, AP gone, timeout)
    uint8_t  auth_failed;           // ...because the key was wrong (4-way MIC): ask for the password
    uint32_t join_ms;               // SET_SSID -> link up
};

void wifi_kernel_init(void);        // once, after net_kernel_init (cheap: just arms)
void wifi_kernel_frame(void);       // every main-loop frame; bounded time per call
void wifi_status(struct wifi_status *out);
const char *wifi_state_name(int state);

// Firmware control (valid once state >= WIFI_READY). 0 ok, < 0 error,
// > 0 firmware error code.
int  wifi_iovar_get(const char *name, void *buf, size_t len);
int  wifi_iovar_set(const char *name, const void *buf, size_t len);
// Queue a join's iovar (sent after the leave, before the SSID; one firmware
// command per frame). critical: a refusal ends the join. 0 queued.
int wifi_join_iovar(const char *name, const void *v, size_t len, int critical);
int  wifi_iovar_set_int(const char *name, uint32_t v);
int  wifi_ioctl_get(uint32_t cmd, void *buf, size_t len);
int  wifi_ioctl_set(uint32_t cmd, const void *buf, size_t len);

// ---- networks (the mini-dash Wi-Fi page, src/kernel/sysui_wifi.c) ----------
enum wifi_sec { WIFI_SEC_OPEN = 0, WIFI_SEC_WEP, WIFI_SEC_WPA2, WIFI_SEC_WPA3, WIFI_SEC_WPA2_WPA3, WIFI_SEC_ENTERPRISE };
struct wifi_bss {
    char     ssid[33];              // NUL-terminated; "" for hidden networks
    uint8_t  bssid[6];
    int16_t  rssi;                  // dBm
    uint8_t  channel;
    uint8_t  sec;                   // enum wifi_sec
};
int  wifi_scan_start(void);         // 0 started; < 0 not ready / busy
int  wifi_scan_busy(void);          // 1 while a scan runs
int  wifi_scan_count(void);         // results of the last scan, strongest first
int  wifi_scan_get(int i, struct wifi_bss *out);   // 0 ok, < 0 bad index
// Join a network (pass = passphrase, "" for open). Asynchronous: watch
// wifi_status().state. 0 started, < 0 refused (not ready, unsupported security).
int  wifi_join(const char *ssid, const char *pass);
void wifi_leave(void);
const char *wifi_joined_ssid(void); // "" when not connected
// Join a remembered network (wifi.json) and keep retrying with backoff (1, 2,
// 5, 10, 30 s, then every 60 s) until connected; also armed by itself when
// the AP drops a connected link. A user wifi_join / wifi_leave stops it.
void wifi_rejoin_start(const char *ssid);
const char *wifi_rejoining(void);   // the SSID being rejoined, "" when not
// The Wi-Fi switch (saved as "enabled" in wifi.json): off powers the chip down.
void wifi_set_enabled(int on);
int  wifi_enabled(void);
// Regulatory country (ISO 3166 alpha-2, "XX" = worldwide safe set).
const char *wifi_country(void);
int  wifi_set_country(const char *cc);

// ---- glue to the network stack (src/net/wifi_netif.c) ---------------------
void wifi_service(void);            // net.c's wifi_poll: service the chip if it signalled
int  wifi_tx_data(const void *frame, size_t len);   // Ethernet frame; 0 sent, -1 no link / no credit
// Implemented by wifi_netif.c (weak no-ops in wifi.c without the net stack):
void wifi_netif_attach(void);       // firmware up: add the netif (link down)
void wifi_netif_link(int up);
void wifi_netif_input(const uint8_t *frame, size_t len);
// W4: EAPOL frames (ethertype 0x888E) go to the host supplicant.
void wifi_set_eapol_handler(void (*rx)(const uint8_t *frame, size_t len));

// ---- host WPA2 supplicant (wifi_wpa.c), driven by wifi.c ------------------------
int  wifi_wpa_prepare(const char *ssid, const char *pass, int sec);   // PMK + firmware wsec; 0 ok
void wifi_wpa_link(const uint8_t ap[6], const uint8_t *assoc_req_ies, size_t n);
void wifi_wpa_poll(void);           // handle queued EAPOL frames (S_UP context)
void wifi_wpa_reset(void);          // forget keys (disconnect)
int  wifi_wpa_pmk(uint8_t out[32]);
// Remembered networks, system/wifi.json (wifi_store.c): derived keys only.
void wifi_store_remember(const char *ssid, int wpa2, const uint8_t pmk[32]);
int  wifi_store_forget(const char *ssid);      // 0 forgotten, -1 not remembered
int  wifi_store_known(const char *ssid);       // 1 if remembered
int  wifi_store_names(char out[][33], int max);  // remembered SSIDs (no keys): count
void wifi_store_autojoin(void);                // once, when the driver is up
int  wifi_store_join(const char *ssid);        // join with the stored key: 0 started, -1 unknown, -2 refused
int  wifi_store_get_country(char out[3]);       // the saved country: 0 found, -1 none
int  wifi_store_set_country(const char *cc);   // sets nothing in the driver: call wifi_set_country too
void wifi_store_set_enabled(int on);
int  wifi_store_enabled(void);                 // 1 unless wifi.json says "enabled":false
// ...and back into wifi.c:
void wifi_wpa_connected(void);
void wifi_wpa_failed(const char *why);

#endif

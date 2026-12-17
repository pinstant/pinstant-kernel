/* WFI1 - shell-only Wi-Fi control. Query boot->get_abi(PIN_WIFI_ABI,
 * sizeof(struct pin_wifi_api)). Optional. Embedded shells bind the same
 * table directly. No borrowed buffers, retained passwords or exported keys.
 * SPDX-License-Identifier: MIT */
#ifndef PIN_WIFI_H
#define PIN_WIFI_H
#include <stdint.h>
#define PIN_WIFI_ABI 0x31494657u
enum { PIN_WFI_IDLE, PIN_WFI_SCANNING, PIN_WFI_JOINING, PIN_WFI_UP,
       PIN_WFI_DISABLED, PIN_WFI_UNAVAILABLE };
enum { PIN_WFI_UNSUPPORTED, PIN_WFI_OPEN, PIN_WFI_PSK };
struct pin_wifi_status {
    uint32_t state, count;
    int32_t rssi;
    char ssid[33], address[16];
    uint8_t reserved[3];
};
struct pin_wifi_ap {
    char ssid[33];
    uint8_t security, saved, channel;
    int32_t rssi;
};
struct pin_wifi_api {
    uint32_t major, minor, size, reserved;
    /* 0 on success, negative on failure. Poll status after scan/join.
     * Results are indexed from zero, strongest first, until next scan.
     * SSIDs are NUL-terminated, up to 32 bytes. NULL pass requests a
     * saved key, "" an open network, otherwise 8-63 printable ASCII. */
    int (*status)(struct pin_wifi_status *out);
    int (*scan)(void);
    int (*get)(uint32_t index, struct pin_wifi_ap *out);
    int (*join)(const char *ssid, const char *pass);
    int (*leave)(void);
};
#endif

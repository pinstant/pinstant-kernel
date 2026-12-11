// bt_pads.c - Bluetooth DS4 / Switch Pro report adaptation (see bt_pads.h).
// Report layouts follow the public descriptions of these controllers (the
// same facts the USB decoders in gamepad.c use). GPL-2.0-or-later. Agent G.
#include <string.h>
#include "bt_pads.h"

uint32_t bt_crc32(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

size_t btpad_input(int kind, const uint8_t *p, size_t n, uint8_t *out, size_t cap)
{
    if (n < 2 || p[0] != HIDP_DATA_IN) return 0;
    p++; n--;
    if (kind == BTPAD_DS4) {
        if (p[0] == 0x01) {                          // basic report: the USB layout's first bytes
            if (n < 10 || cap < n) return 0;
            memcpy(out, p, n);
            return n;
        }
        if (p[0] == 0x11) {                          // full report: two extra bytes, then the USB layout
            if (n < 13 || cap < n - 2) return 0;
            out[0] = 0x01;
            memcpy(out + 1, p + 3, n - 3);
            return n - 2;
        }
        return 0;
    }
    if (kind == BTPAD_SWITCH) {
        if (p[0] != 0x30 || n < 12 || cap < n) return 0;   // full report, same as over USB
        memcpy(out, p, n);
        return n;
    }
    return 0;
}

size_t ds4_enable_full(uint8_t *out, size_t cap)
{
    if (cap < 2) return 0;
    out[0] = HIDP_GET_FEATURE; out[1] = 0x05;        // the Bluetooth calibration report (Linux hid-playstation); 0x02 is USB's
    return 2;
}

size_t ds4_output(uint8_t *out, size_t cap, uint8_t small, uint8_t big, uint8_t r, uint8_t g, uint8_t b)
{
    if (cap < 79) return 0;
    memset(out, 0, 79);
    out[0] = HIDP_DATA_OUT;
    out[1] = 0x11;
    out[2] = 0xC4;                                   // HID + CRC32, 4 ms input-report interval
    out[4] = 0x07;                                   // rumble + light bar + flash
    out[7] = small; out[8] = big;
    out[9] = r; out[10] = g; out[11] = b;
    uint32_t c = bt_crc32(0, out, 75);               // over the HIDP byte and the report
    out[75] = (uint8_t)c; out[76] = (uint8_t)(c >> 8); out[77] = (uint8_t)(c >> 16); out[78] = (uint8_t)(c >> 24);
    return 79;
}

size_t sw_subcmd(uint8_t *out, size_t cap, uint8_t *counter, uint8_t id, const uint8_t *args, size_t alen)
{
    static const uint8_t neutral[8] = { 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40 };
    if (cap < 12 + alen) return 0;
    out[0] = HIDP_DATA_OUT;
    out[1] = 0x01;
    out[2] = (uint8_t)((*counter)++ & 0x0F);
    memcpy(out + 3, neutral, 8);
    out[11] = id;
    if (alen) memcpy(out + 12, args, alen);
    return 12 + alen;
}

int sw_reply(const uint8_t *p, size_t n, uint8_t *id, uint8_t *ack)
{
    // A1 21 timer battery buttons(3) sticks(6) vibrator ack subcmd ...
    if (n < 16 || p[0] != HIDP_DATA_IN || p[1] != 0x21) return -1;
    *ack = p[14]; *id = p[15];
    return 0;
}

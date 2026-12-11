// test_bt_pads.c - host tests for src/kernel/bt/bt_pads.c. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include "bt_pads.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

int main(void)
{
    uint8_t o[128];
    // CRC32 check value ("123456789" -> cbf43926)
    check(bt_crc32(0, (const uint8_t *)"123456789", 9) == 0xCBF43926u, "CRC32 check value");

    // DS4 full report 0x11: A1 11 c0 00 | LX LY RX RY buttons...
    uint8_t ds[80] = { 0xA1, 0x11, 0xC0, 0x00, 0x80, 0x7F, 0x10, 0xF0, 0x28, 0x01, 0x00, 0x40, 0xFF };
    size_t n = btpad_input(BTPAD_DS4, ds, 79, o, sizeof o);
    check(n == 76 && o[0] == 0x01 && o[1] == 0x80 && o[3] == 0x10 && o[5] == 0x28 && o[8] == 0x40 && o[9] == 0xFF,
          "DS4 0x11 -> USB 0x01 layout (sticks, buttons, triggers)");
    uint8_t basic[] = { 0xA1, 0x01, 0x80, 0x80, 0x80, 0x80, 0x08, 0x00, 0x00, 0x00, 0x00 };
    n = btpad_input(BTPAD_DS4, basic, sizeof basic, o, sizeof o);
    check(n == 10 && o[0] == 0x01 && o[5] == 0x08, "DS4 basic 0x01 passes through");
    check(btpad_input(BTPAD_DS4, ds, 10, o, sizeof o) == 0, "short 0x11 refused");
    uint8_t other[] = { 0xA2, 0x11, 0, 0 };
    check(btpad_input(BTPAD_DS4, other, sizeof other, o, sizeof o) == 0, "not an input frame");

    // Switch 0x30
    uint8_t sw[50] = { 0xA1, 0x30, 0x10, 0x8E, 0x04, 0x00, 0x00, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80 };
    n = btpad_input(BTPAD_SWITCH, sw, 50, o, sizeof o);
    check(n == 49 && o[0] == 0x30 && o[3] == 0x04, "Switch 0x30 passes through (USB layout)");
    uint8_t rep21[20] = { 0xA1, 0x21, 0x05, 0x8E, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0x03 };
    uint8_t id, ack;
    check(btpad_input(BTPAD_SWITCH, rep21, 20, o, sizeof o) == 0 && sw_reply(rep21, 20, &id, &ack) == 0 && id == 0x03 && ack == 0x80,
          "subcommand reply recognised, not passed as input");

    // outputs
    check(ds4_enable_full(o, sizeof o) == 2 && o[0] == 0x43 && o[1] == 0x05, "DS4 full-report request");
    n = ds4_output(o, sizeof o, 10, 200, 0, 0, 64);
    uint32_t c = (uint32_t)o[75] | (uint32_t)o[76] << 8 | (uint32_t)o[77] << 16 | (uint32_t)o[78] << 24;
    check(n == 79 && o[0] == 0xA2 && o[1] == 0x11 && o[2] == 0xC4 && o[7] == 10 && o[8] == 200 && o[11] == 64 && c == bt_crc32(0, o, 75),
          "DS4 output 0x11 with its CRC");
    uint8_t cnt = 15, mode = 0x30;
    n = sw_subcmd(o, sizeof o, &cnt, SW_SC_MODE, &mode, 1);
    check(n == 13 && o[0] == 0xA2 && o[1] == 0x01 && o[2] == 15 && o[11] == 0x03 && o[12] == 0x30 && cnt == 16, "Switch subcommand frame");
    n = sw_subcmd(o, sizeof o, &cnt, SW_SC_LEDS, &mode, 1);
    check(o[2] == 0, "counter wraps at 16");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}

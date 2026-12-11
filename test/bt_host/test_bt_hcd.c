// test_bt_hcd.c - host tests for src/kernel/bt/bt_hcd.c. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include "bt_hcd.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

int main(void)
{
    // two write-RAM records (address + data) and a launch
    const uint8_t f[] = { 0x4C, 0xFC, 0x06, 0x00, 0x00, 0x21, 0x00, 0xAA, 0xBB,
                          0x4C, 0xFC, 0x05, 0x02, 0x00, 0x21, 0x00, 0xCC,
                          0x4E, 0xFC, 0x04, 0xFF, 0xFF, 0xFF, 0xFF };
    size_t off = 0;
    struct hcd_cmd c;
    check(hcd_next(f, sizeof f, &off, &c) == 1 && c.opcode == 0xFC4C && c.len == 6 && c.params[4] == 0xAA, "first record");
    check(hcd_next(f, sizeof f, &off, &c) == 1 && c.len == 5, "second record");
    check(hcd_next(f, sizeof f, &off, &c) == 1 && c.opcode == HCD_LAUNCH_RAM, "launch record");
    check(hcd_next(f, sizeof f, &off, &c) == 0, "clean end");
    check(hcd_check(f, sizeof f) == 3, "check: 3 records");
    check(hcd_check(f, sizeof f - 1) == -1, "truncated file refused");
    check(hcd_check(f, 17) == -2, "no launch record");
    check(hcd_check(f, 0) == -2, "empty file");
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}

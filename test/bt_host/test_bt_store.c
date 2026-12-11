// test_bt_store.c - host tests for src/kernel/bt/bt_store.c. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include "bt_store.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

int main(void)
{
    struct bts s, r;
    bts_init(&s);
    uint8_t a1[6] = { 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 }, a2[6] = { 1, 2, 3, 4, 5, 6 }, k[16];
    for (int i = 0; i < 16; i++) k[i] = (uint8_t)(0xA0 + i);
    char as[18]; bts_addr_str(a1, as);
    check(!strcmp(as, "11:22:33:44:55:66"), "address printed most significant first");
    uint8_t back[6];
    check(bts_addr_parse(as, back) == 0 && !memcmp(back, a1, 6) && bts_addr_parse("11:22:33:44:55", back) == -1, "address round trip; bad refused");

    bts_remember(&s, a1, k, 4);
    bts_set_info(&s, a1, "Wireless \"Controller\"", "ds4", 1733400000);
    bts_remember(&s, a2, k, 5);
    check(s.n == 2 && !memcmp(s.d[0].addr, a2, 6), "most recent first");
    bts_remember(&s, a1, k, 4);
    check(!memcmp(s.d[0].addr, a1, 6) && s.n == 2, "re-pair moves it first, no duplicate");

    char js[4096];
    size_t n = bts_format(&s, js, sizeof js);
    check(n < sizeof js && strstr(js, "\"addr\":\"11:22:33:44:55:66\"") && strstr(js, "a0a1a2a3"), "format: address and key");
    check(bts_parse(&r, js, n) == 0 && r.n == 2 && !memcmp(r.d[0].key, k, 16) && r.d[0].key_type == 4 &&
          !strcmp(r.d[0].name, "Wireless \"Controller\"") && !strcmp(r.d[0].kind, "ds4") && r.d[0].last == 1733400000,
          "parse(format(x)) == x");
    check(bts_find(&r, a2) && bts_find(&r, a2)->key_type == 5, "find");

    // bad entries are skipped, good ones kept
    const char *bad = "{\"version\":1,\"enabled\":false,\"devices\":["
                      "{\"addr\":\"zz:22:33:44:55:66\",\"key\":\"a0a1a2a3a4a5a6a7a8a9aaabacadaeaf\",\"key_type\":4},"
                      "{\"addr\":\"11:22:33:44:55:66\",\"key\":\"short\",\"key_type\":4},"
                      "{\"addr\":\"11:22:33:44:55:66\",\"key\":\"a0a1a2a3a4a5a6a7a8a9aaabacadaeaf\"},"
                      "{\"addr\":\"01:02:03:04:05:06\",\"key\":\"000102030405060708090a0b0c0d0e0f\",\"key_type\":4},"
                      "{\"addr\":\"01:02:03:04:05:06\",\"key\":\"ffffffffffffffffffffffffffffffff\",\"key_type\":4}]}";
    check(bts_parse(&r, bad, strlen(bad)) == 0 && r.n == 1 && !r.enabled && r.d[0].key[1] == 1, "bad address / key / type skipped; duplicates: the first wins");
    check(bts_parse(&r, "[1,2]", 5) == -1 && bts_parse(&r, "", 0) == -1, "not an object");

    // forget and the limit
    check(bts_forget(&s, a1) == 0 && s.n == 1 && bts_forget(&s, a1) == -1, "forget");
    for (int i = 0; i < 10; i++) { uint8_t a[6] = { (uint8_t)i, 9, 9, 9, 9, 9 }; bts_remember(&s, a, k, 4); }
    uint8_t first[6] = { 0, 9, 9, 9, 9, 9 }, last[6] = { 9, 9, 9, 9, 9, 9 };
    check(s.n == BTS_MAX && !bts_find(&s, first) && bts_find(&s, last), "eight kept, oldest dropped");

    // formatting into a too-small buffer reports the needed size
    char small[16];
    size_t need = bts_format(&s, small, sizeof small);
    check(need > sizeof small && strlen(small) == sizeof small - 1, "short buffer: truncated, full size returned");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}

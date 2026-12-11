// wifi_crypto_test.c - known-answer tests for src/kernel/wifi_crypto.c
// (FIPS 180-4, IEEE 802.11 annex J, FIPS 197, RFC 3394). One line, repo root:
//   cc -O2 -Wall -Isrc/kernel -o build/wifi_crypto_test test/wifi_crypto_test.c src/kernel/wifi_crypto.c && ./build/wifi_crypto_test
#include <stdio.h>
#include <string.h>
#include "../src/kernel/wifi_crypto.h"

static int fails;

static void hex(const char *s, uint8_t *o, size_t n)
{
    for (size_t i = 0; i < n; i++) { unsigned v; sscanf(s + 2 * i, "%2x", &v); o[i] = (uint8_t)v; }
}

static void check(const char *name, const uint8_t *got, const char *want_hex, size_t n)
{
    uint8_t want[128];
    hex(want_hex, want, n);
    int ok = !memcmp(got, want, n);
    printf("%s  %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) fails++;
}

int main(void)
{
    uint8_t out[128], k[32], in[64];

    wc_sha1("abc", 3, out);
    check("sha1 abc", out, "a9993e364706816aba3e25717850c26c9cd0d89d", 20);

    wc_pmk("password", (const uint8_t *)"IEEE", 4, out);
    check("pmk password/IEEE", out, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", 32);
    wc_pmk("ThisIsAPassword", (const uint8_t *)"ThisIsASSID", 11, out);
    check("pmk ThisIsAPassword/ThisIsASSID", out, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af", 32);

    memset(k, 0x0b, 20);
    wc_prf(k, 20, "prefix", (const uint8_t *)"Hi There", 8, out, 64);
    check("prf-512 annex J", out, "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee"
                                  "75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a", 64);

    hex("000102030405060708090a0b0c0d0e0f", k, 16);
    hex("00112233445566778899aabbccddeeff", in, 16);
    wc_aes128_encrypt(k, in, out);
    check("aes128 encrypt", out, "69c4e0d86a7b0430d8cdb78070b4c55a", 16);
    wc_aes128_decrypt(k, out, out);
    check("aes128 decrypt", out, "00112233445566778899aabbccddeeff", 16);

    hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", in, 24);
    int r = wc_aes_unwrap(k, in, 24, out);
    check("rfc3394 unwrap", out, "00112233445566778899aabbccddeeff", 16);
    if (r) { printf("FAIL  rfc3394 integrity\n"); fails++; }
    in[3] ^= 1;
    if (wc_aes_unwrap(k, in, 24, out) == 0) { printf("FAIL  rfc3394 tamper detected\n"); fails++; }
    else printf("ok    rfc3394 tamper detected\n");

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}

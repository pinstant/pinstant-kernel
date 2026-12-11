// wifi_crypto.h - the primitives WPA2-Personal needs on the host (the
// Pi 400's firmware has no in-dongle supplicant): SHA-1, HMAC-SHA1, PBKDF2
// (passphrase -> PMK), the 802.11 PRF (PMK -> PTK), AES-128 and RFC 3394 key
// unwrap (GTK). Written from the specs (FIPS 180-4, RFC 2104/2898/3394,
// FIPS 197, IEEE 802.11-2020 12.7.1.2). GPL-2.0-or-later (this project). Agent G.
#ifndef WIFI_CRYPTO_H
#define WIFI_CRYPTO_H

#include <stdint.h>
#include <stddef.h>

void wc_sha1(const void *data, size_t n, uint8_t out[20]);
void wc_hmac_sha1(const uint8_t *key, size_t kn, const void *data, size_t n, uint8_t out[20]);
// HMAC over two concatenated pieces (EAPOL MIC: frame with the MIC zeroed).
void wc_hmac_sha1_2(const uint8_t *key, size_t kn, const void *a, size_t an,
                    const void *b, size_t bn, uint8_t out[20]);
// WPA passphrase (8..63 chars) + SSID -> 32-byte PMK (PBKDF2-HMAC-SHA1, 4096).
// ~8200 SHA-1 blocks: a few ms on the A72; run it outside game frames.
void wc_pmk(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]);
// PRF-n (802.11 12.7.1.2): out_len bytes from key, label, data.
void wc_prf(const uint8_t *key, size_t kn, const char *label, const uint8_t *data, size_t dn,
            uint8_t *out, size_t out_len);
// RFC 3394 AES key unwrap with a 128-bit KEK. in_len = 8 * (n + 1).
// 0 ok, -1 integrity check failed.
int  wc_aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t in_len, uint8_t *out);
// One AES-128 block (exposed for the tests).
void wc_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void wc_aes128_decrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
// Overwrite secrets (not optimised away).
void wc_wipe(void *p, size_t n);

#endif

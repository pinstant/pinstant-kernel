// wifi_crypto.c - see wifi_crypto.h. GPL-2.0-or-later (this project). Agent G.
#include <string.h>
#include "wifi_crypto.h"

void wc_wipe(void *p, size_t n)
{
    volatile uint8_t *v = p;
    while (n--) *v++ = 0;
}

// ---- SHA-1 (FIPS 180-4) ---------------------------------------------------------
struct sha1 { uint32_t h[5]; uint64_t len; uint8_t buf[64]; size_t n; };

static inline uint32_t rol(uint32_t x, int s) { return x << s | x >> (32 - s); }

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t wv[80];
    for (int i = 0; i < 16; i++)
        wv[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) wv[i] = rol(wv[i - 3] ^ wv[i - 8] ^ wv[i - 14] ^ wv[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else             { f = b ^ c ^ d;                   k = 0xCA62C1D6; }
        uint32_t t = rol(a, 5) + f + e + k + wv[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static void sha1_init(struct sha1 *s)
{
    s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE; s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
    s->len = 0; s->n = 0;
}

static void sha1_update(struct sha1 *s, const void *data, size_t n)
{
    const uint8_t *p = data;
    s->len += n;
    while (n) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, p, k);
        s->n += k; p += k; n -= k;
        if (s->n == 64) { sha1_block(s->h, s->buf); s->n = 0; }
    }
}

static void sha1_final(struct sha1 *s, uint8_t out[20])
{
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80;
    sha1_update(s, &pad, 1);
    uint8_t z = 0;
    while (s->n != 56) sha1_update(s, &z, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(s, l, 8);
    for (int i = 0; i < 5; i++) {
        out[4 * i] = (uint8_t)(s->h[i] >> 24); out[4 * i + 1] = (uint8_t)(s->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8); out[4 * i + 3] = (uint8_t)s->h[i];
    }
    wc_wipe(s, sizeof *s);
}

void wc_sha1(const void *data, size_t n, uint8_t out[20])
{
    struct sha1 s;
    sha1_init(&s); sha1_update(&s, data, n); sha1_final(&s, out);
}

// ---- HMAC-SHA1 (RFC 2104) ------------------------------------------------------------
void wc_hmac_sha1_2(const uint8_t *key, size_t kn, const void *a, size_t an,
                    const void *b, size_t bn, uint8_t out[20])
{
    uint8_t k[64], t[20];
    memset(k, 0, sizeof k);
    if (kn > 64) wc_sha1(key, kn, k); else memcpy(k, key, kn);
    struct sha1 s;
    for (int i = 0; i < 64; i++) k[i] ^= 0x36;
    sha1_init(&s); sha1_update(&s, k, 64);
    if (an) sha1_update(&s, a, an);
    if (bn) sha1_update(&s, b, bn);
    sha1_final(&s, t);
    for (int i = 0; i < 64; i++) k[i] ^= 0x36 ^ 0x5C;
    sha1_init(&s); sha1_update(&s, k, 64); sha1_update(&s, t, 20); sha1_final(&s, out);
    wc_wipe(k, sizeof k); wc_wipe(t, sizeof t);
}

void wc_hmac_sha1(const uint8_t *key, size_t kn, const void *data, size_t n, uint8_t out[20])
{
    wc_hmac_sha1_2(key, kn, data, n, 0, 0, out);
}

// ---- PBKDF2 (RFC 2898) for the PMK ----------------------------------------------------------
void wc_pmk(const char *pass, const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32])
{
    size_t pn = strlen(pass);
    uint8_t salt[36], u[20], t[20];
    for (uint32_t blk = 1; blk <= 2; blk++) {
        memcpy(salt, ssid, ssid_len);
        salt[ssid_len] = (uint8_t)(blk >> 24); salt[ssid_len + 1] = (uint8_t)(blk >> 16);
        salt[ssid_len + 2] = (uint8_t)(blk >> 8); salt[ssid_len + 3] = (uint8_t)blk;
        wc_hmac_sha1((const uint8_t *)pass, pn, salt, ssid_len + 4, u);
        memcpy(t, u, 20);
        for (int i = 1; i < 4096; i++) {
            wc_hmac_sha1((const uint8_t *)pass, pn, u, 20, u);
            for (int j = 0; j < 20; j++) t[j] ^= u[j];
        }
        memcpy(pmk + (blk - 1) * 20, t, blk == 1 ? 20 : 12);
    }
    wc_wipe(u, sizeof u); wc_wipe(t, sizeof t);
}

// ---- PRF (802.11 12.7.1.2): HMAC-SHA1(K, label || 0 || data || i) ------------------------------
void wc_prf(const uint8_t *key, size_t kn, const char *label, const uint8_t *data, size_t dn,
            uint8_t *out, size_t out_len)
{
    uint8_t buf[128], h[20];
    size_t ln = strlen(label);
    if (ln + 1 + dn + 1 > sizeof buf) return;
    memcpy(buf, label, ln);
    buf[ln] = 0;
    memcpy(buf + ln + 1, data, dn);
    size_t pos = 0;
    for (uint8_t i = 0; pos < out_len; i++) {
        buf[ln + 1 + dn] = i;
        wc_hmac_sha1(key, kn, buf, ln + 1 + dn + 1, h);
        size_t k = out_len - pos < 20 ? out_len - pos : 20;
        memcpy(out + pos, h, k);
        pos += k;
    }
    wc_wipe(h, sizeof h);
}

// ---- AES-128 (FIPS 197), table-free S-box built once ---------------------------------------------
static uint8_t sbox[256], isbox[256];
static int aes_ready;

static uint8_t xt(uint8_t x) { return (uint8_t)(x << 1 ^ (x & 0x80 ? 0x1B : 0)); }
static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b) { if (b & 1) r ^= a; a = xt(a); b >>= 1; }
    return r;
}

static void aes_init(void)
{
    // S(x) = affine(x^-1); inverse by brute force over GF(2^8) (once).
    for (int x = 0; x < 256; x++) {
        uint8_t inv = 0;
        if (x) for (int y = 1; y < 256; y++) if (gmul((uint8_t)x, (uint8_t)y) == 1) { inv = (uint8_t)y; break; }
        uint8_t s = inv, r = inv;
        for (int i = 0; i < 4; i++) { r = (uint8_t)(r << 1 | r >> 7); s ^= r; }
        s ^= 0x63;
        sbox[x] = s;
        isbox[s] = (uint8_t)x;
    }
    aes_ready = 1;
}

static void expand(const uint8_t key[16], uint8_t rk[176])
{
    if (!aes_ready) aes_init();
    memcpy(rk, key, 16);
    uint8_t rc = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = { rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1] };
        if (i % 16 == 0) {
            uint8_t a = t[0];
            t[0] = (uint8_t)(sbox[t[1]] ^ rc); t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[a];
            rc = xt(rc);
        }
        for (int j = 0; j < 4; j++) rk[i + j] = rk[i - 16 + j] ^ t[j];
    }
}

void wc_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t rk[176], s[16], t[16];
    expand(key, rk);
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[i];
    for (int r = 1; r <= 10; r++) {
        for (int i = 0; i < 16; i++) t[i] = sbox[s[(i + 4 * (i % 4)) % 16]];   // SubBytes + ShiftRows
        if (r < 10)
            for (int c = 0; c < 4; c++) {                                       // MixColumns
                uint8_t *q = t + 4 * c, a0 = q[0], a1 = q[1], a2 = q[2], a3 = q[3];
                q[0] = (uint8_t)(xt(a0) ^ xt(a1) ^ a1 ^ a2 ^ a3);
                q[1] = (uint8_t)(a0 ^ xt(a1) ^ xt(a2) ^ a2 ^ a3);
                q[2] = (uint8_t)(a0 ^ a1 ^ xt(a2) ^ xt(a3) ^ a3);
                q[3] = (uint8_t)(xt(a0) ^ a0 ^ a1 ^ a2 ^ xt(a3));
            }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ rk[16 * r + i];
    }
    memcpy(out, s, 16);
    wc_wipe(rk, sizeof rk); wc_wipe(s, sizeof s); wc_wipe(t, sizeof t);
}

void wc_aes128_decrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t rk[176], s[16], t[16];
    expand(key, rk);
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[160 + i];
    for (int r = 9; r >= 0; r--) {
        for (int i = 0; i < 16; i++) t[(i + 4 * (i % 4)) % 16] = isbox[s[i]];   // InvShiftRows + InvSubBytes
        for (int i = 0; i < 16; i++) t[i] ^= rk[16 * r + i];
        if (r > 0)
            for (int c = 0; c < 4; c++) {                                       // InvMixColumns
                uint8_t *q = t + 4 * c, a0 = q[0], a1 = q[1], a2 = q[2], a3 = q[3];
                q[0] = (uint8_t)(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
                q[1] = (uint8_t)(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
                q[2] = (uint8_t)(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
                q[3] = (uint8_t)(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
            }
        memcpy(s, t, 16);
    }
    memcpy(out, s, 16);
    wc_wipe(rk, sizeof rk); wc_wipe(s, sizeof s); wc_wipe(t, sizeof t);
}

// ---- RFC 3394 key unwrap ----------------------------------------------------------------------------
int wc_aes_unwrap(const uint8_t kek[16], const uint8_t *in, size_t in_len, uint8_t *out)
{
    if (in_len < 24 || in_len % 8) return -1;
    size_t n = in_len / 8 - 1;
    uint8_t a[8], b[16];
    memcpy(a, in, 8);
    memmove(out, in + 8, 8 * n);
    for (int j = 5; j >= 0; j--)
        for (size_t i = n; i >= 1; i--) {
            uint64_t t = (uint64_t)n * (uint64_t)j + i;
            memcpy(b, a, 8);
            for (int k = 0; k < 8; k++) b[7 - k] ^= (uint8_t)(t >> (8 * k));
            memcpy(b + 8, out + 8 * (i - 1), 8);
            wc_aes128_decrypt(kek, b, b);
            memcpy(a, b, 8);
            memcpy(out + 8 * (i - 1), b + 8, 8);
        }
    wc_wipe(b, sizeof b);
    for (int k = 0; k < 8; k++) if (a[k] != 0xA6) return -1;
    return 0;
}

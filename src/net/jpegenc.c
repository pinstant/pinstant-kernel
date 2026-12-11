// jpegenc.c - small baseline JPEG encoder (see jpegenc.h). (agent H)
// Written from the JPEG standard (ITU T.81: Annex K tables, F.1.2 coding)
// and the AAN scaled DCT. GPL-2.0-or-later.
#include "jpegenc.h"
#include <string.h>

static const uint8_t zz[64] = {        // zigzag index -> natural (row-major) index
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

static const uint8_t q_lum[64] = {     // K.1, natural order
    16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56,
    14, 17, 22, 29, 51, 87, 80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99 };
static const uint8_t q_chr[64] = {     // K.2
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99 };

// K.3 Huffman tables: codes per length 1..16, then the symbols
static const uint8_t dc_lum_n[16] = { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t dc_chr_n[16] = { 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0 };
static const uint8_t dc_val[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
static const uint8_t ac_lum_n[16] = { 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d };
static const uint8_t ac_lum_v[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32,
    0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16,
    0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94,
    0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8,
    0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa };
static const uint8_t ac_chr_n[16] = { 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77 };
static const uint8_t ac_chr_v[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81,
    0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34,
    0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92,
    0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6,
    0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa };

struct huff { uint16_t code[256]; uint8_t size[256]; };
static struct huff h_dc[2], h_ac[2];
static int h_ready;
static uint8_t ztab[64];

static void huff_build(struct huff *h, const uint8_t n[16], const uint8_t *v)
{
    uint16_t code = 0;
    int k = 0;
    memset(h, 0, sizeof *h);
    for (int len = 1; len <= 16; len++) {
        for (int i = 0; i < n[len - 1]; i++, k++) { h->code[v[k]] = code++; h->size[v[k]] = (uint8_t)len; }
        code <<= 1;
    }
}

static void huff_init(void)
{
    if (h_ready) return;
    huff_build(&h_dc[0], dc_lum_n, dc_val);
    huff_build(&h_dc[1], dc_chr_n, dc_val);
    huff_build(&h_ac[0], ac_lum_n, ac_lum_v);
    huff_build(&h_ac[1], ac_chr_n, ac_chr_v);
    for (int k = 0; k < 64; k++) ztab[k] = (uint8_t)((zz[k] & 7) * 8 + (zz[k] >> 3));   // zigzag k -> transposed result
    h_ready = 1;
}

// ---- output ----
static void put8(struct jpe *e, uint8_t b)
{
    if (e->len < e->cap) e->out[e->len++] = b; else e->overflow = 1;
}
static void put16(struct jpe *e, unsigned v) { put8(e, (uint8_t)(v >> 8)); put8(e, (uint8_t)v); }

static void put_bits(struct jpe *e, uint32_t code, int size)
{
    e->bits = (e->bits << size) | (code & ((1u << size) - 1));
    e->nbits += size;
    while (e->nbits >= 8) {
        uint8_t b = (uint8_t)(e->bits >> (e->nbits - 8));
        put8(e, b);
        if (b == 0xFF) put8(e, 0);
        e->nbits -= 8;
    }
    e->bits &= (1u << e->nbits) - 1;
}

static void put_dht(struct jpe *e, int cls_id, const uint8_t n[16], const uint8_t *v, int nv)
{
    put8(e, (uint8_t)cls_id);
    for (int i = 0; i < 16; i++) put8(e, n[i]);
    for (int i = 0; i < nv; i++) put8(e, v[i]);
}

int jpe_begin(struct jpe *e, const uint32_t *px, int w, int h, int pitch, int quality, uint8_t *out, uint32_t cap)
{
    static const float aasf[8] = { 1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f };
    huff_init();
    memset(e, 0, sizeof *e);
    e->px = px; e->w = w; e->h = h; e->pitch = pitch; e->out = out; e->cap = cap;
    if (w <= 0 || h <= 0 || w > 65535 || h > 65535) return -1;
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    int scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;
    uint8_t qt[2][64];
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < 64; i++) {
            int q = ((t ? q_chr : q_lum)[i] * scale + 50) / 100;
            q = q < 1 ? 1 : q > 255 ? 255 : q;
            qt[t][i] = (uint8_t)q;
            e->fdtbl[t][(i & 7) * 8 + (i >> 3)] = 1.0f / ((float)q * aasf[i >> 3] * aasf[i & 7] * 8.0f);   // transposed (see block)
        }
    put16(e, 0xFFD8);                                   // SOI
    put16(e, 0xFFE0); put16(e, 16);                     // APP0 JFIF 1.1, no density
    put8(e, 'J'); put8(e, 'F'); put8(e, 'I'); put8(e, 'F'); put8(e, 0);
    put16(e, 0x0101); put8(e, 0); put16(e, 1); put16(e, 1); put8(e, 0); put8(e, 0);
    put16(e, 0xFFDB); put16(e, 2 + 2 * 65);             // DQT, both tables, zigzag order
    for (int t = 0; t < 2; t++) { put8(e, (uint8_t)t); for (int i = 0; i < 64; i++) put8(e, qt[t][zz[i]]); }
    put16(e, 0xFFC0); put16(e, 17); put8(e, 8);         // SOF0
    put16(e, (unsigned)h); put16(e, (unsigned)w); put8(e, 3);
    put8(e, 1); put8(e, 0x22); put8(e, 0);              // Y 2x2
    put8(e, 2); put8(e, 0x11); put8(e, 1);              // Cb
    put8(e, 3); put8(e, 0x11); put8(e, 1);              // Cr
    put16(e, 0xFFC4); put16(e, 2 + 4 * 17 + 12 + 12 + 162 + 162);   // DHT
    put_dht(e, 0x00, dc_lum_n, dc_val, 12);
    put_dht(e, 0x10, ac_lum_n, ac_lum_v, 162);
    put_dht(e, 0x01, dc_chr_n, dc_val, 12);
    put_dht(e, 0x11, ac_chr_n, ac_chr_v, 162);
    put16(e, 0xFFDA); put16(e, 12); put8(e, 3);         // SOS
    put8(e, 1); put8(e, 0x00); put8(e, 2); put8(e, 0x11); put8(e, 3); put8(e, 0x11);
    put8(e, 0); put8(e, 63); put8(e, 0);
    return e->overflow ? -1 : 0;
}

// ---- one block ----
// 4-lane vectors (NEON on the Pi, SSE on the host test). An 8x8 block is
// 8 rows of two vectors; a pass of the AAN butterflies over whole rows does
// the 1-D DCT of all 8 columns at once. Transpose, again for the rows: the
// result is the coefficient block transposed (qtab / ztab account for it).
typedef float f4 __attribute__((vector_size(16)));
typedef int32_t i4 __attribute__((vector_size(16)));
typedef uint32_t u4 __attribute__((vector_size(16), aligned(4)));

struct blk { f4 r[8][2]; };

static inline f4 splat(float v) { return (f4){ v, v, v, v }; }

static void dct_pass(struct blk *b)
{
    const f4 c707 = splat(0.707106781f), c382 = splat(0.382683433f), c541 = splat(0.541196100f), c1306 = splat(1.306562965f);
    for (int h = 0; h < 2; h++) {
        f4 t0 = b->r[0][h] + b->r[7][h], t7 = b->r[0][h] - b->r[7][h];
        f4 t1 = b->r[1][h] + b->r[6][h], t6 = b->r[1][h] - b->r[6][h];
        f4 t2 = b->r[2][h] + b->r[5][h], t5 = b->r[2][h] - b->r[5][h];
        f4 t3 = b->r[3][h] + b->r[4][h], t4 = b->r[3][h] - b->r[4][h];
        f4 t10 = t0 + t3, t13 = t0 - t3, t11 = t1 + t2, t12 = t1 - t2;
        b->r[0][h] = t10 + t11;
        b->r[4][h] = t10 - t11;
        f4 z1 = (t12 + t13) * c707;
        b->r[2][h] = t13 + z1;
        b->r[6][h] = t13 - z1;
        t10 = t4 + t5; t11 = t5 + t6; t12 = t6 + t7;
        f4 z5 = (t10 - t12) * c382;
        f4 z2 = c541 * t10 + z5, z4 = c1306 * t12 + z5, z3 = t11 * c707;
        f4 z11 = t7 + z3, z13 = t7 - z3;
        b->r[5][h] = z13 + z2;
        b->r[3][h] = z13 - z2;
        b->r[1][h] = z11 + z4;
        b->r[7][h] = z11 - z4;
    }
}

static inline void tr4(f4 *a, f4 *b, f4 *c, f4 *d)
{
    f4 t0 = __builtin_shufflevector(*a, *b, 0, 4, 1, 5), t1 = __builtin_shufflevector(*a, *b, 2, 6, 3, 7);
    f4 t2 = __builtin_shufflevector(*c, *d, 0, 4, 1, 5), t3 = __builtin_shufflevector(*c, *d, 2, 6, 3, 7);
    *a = __builtin_shufflevector(t0, t2, 0, 1, 4, 5);
    *b = __builtin_shufflevector(t0, t2, 2, 3, 6, 7);
    *c = __builtin_shufflevector(t1, t3, 0, 1, 4, 5);
    *d = __builtin_shufflevector(t1, t3, 2, 3, 6, 7);
}

static void transpose(struct blk *b)
{
    tr4(&b->r[0][0], &b->r[1][0], &b->r[2][0], &b->r[3][0]);
    tr4(&b->r[4][1], &b->r[5][1], &b->r[6][1], &b->r[7][1]);
    tr4(&b->r[0][1], &b->r[1][1], &b->r[2][1], &b->r[3][1]);
    tr4(&b->r[4][0], &b->r[5][0], &b->r[6][0], &b->r[7][0]);
    for (int i = 0; i < 4; i++) { f4 t = b->r[i][1]; b->r[i][1] = b->r[4 + i][0]; b->r[4 + i][0] = t; }
}


static void put_value(struct jpe *e, const struct huff *h, int sym_hi, int v)
{
    int a = v < 0 ? -v : v, n = 32 - __builtin_clz((unsigned)a | 1) - (a == 0);
    put_bits(e, h->code[sym_hi | n], h->size[sym_hi | n]);
    if (n) put_bits(e, (uint32_t)(v < 0 ? v - 1 : v), n);
}

static void block(struct jpe *e, struct blk *b, int t, int comp)
{
    dct_pass(b);
    transpose(b);
    dct_pass(b);
    int32_t qn[64];                     // quantised, transposed layout
    const f4 *ft = (const f4 *)e->fdtbl[t];
    const f4 half = splat(16384.5f);
    for (int r = 0; r < 8; r++)
        for (int h = 0; h < 2; h++) {
            i4 q = __builtin_convertvector(b->r[r][h] * ft[r * 2 + h] + half, i4) - 16384;   // round half up
            memcpy(&qn[r * 8 + h * 4], &q, sizeof q);
        }
    int q[64];
    int last = 0;
    for (int k = 0; k < 64; k++) { q[k] = qn[ztab[k]]; if (q[k]) last = k; }
    int diff = q[0] - e->dc[comp];
    e->dc[comp] = q[0];
    {
        int a = diff < 0 ? -diff : diff, n = a ? 32 - __builtin_clz((unsigned)a) : 0;
        put_bits(e, h_dc[t].code[n], h_dc[t].size[n]);
        if (n) put_bits(e, (uint32_t)(diff < 0 ? diff - 1 : diff), n);
    }
    const struct huff *h = &h_ac[t];
    int run = 0;
    for (int i = 1; i <= last; i++) {
        if (!q[i]) { run++; continue; }
        while (run > 15) { put_bits(e, h->code[0xF0], h->size[0xF0]); run -= 16; }
        put_value(e, h, run << 4, q[i]);
        run = 0;
    }
    if (last < 63) put_bits(e, h->code[0x00], h->size[0x00]);   // EOB
}

// One 16x16 MCU at (mx, my) pixels: 4 Y blocks, then Cb and Cr (2x2 averaged).
static void mcu(struct jpe *e, int mx, int my)
{
    struct blk Y[4], cb, cr;
    const f4 kyr = splat(0.299f), kyg = splat(0.587f), kyb = splat(0.114f), k128 = splat(128.0f);
    const f4 kbr = splat(-0.168736f * 0.25f), kbg = splat(-0.331264f * 0.25f), kbb = splat(0.5f * 0.25f);
    const f4 krr = splat(0.5f * 0.25f), krg = splat(-0.418688f * 0.25f), krb = splat(-0.081312f * 0.25f);
    const u4 m255 = { 255, 255, 255, 255 };
    int edge = mx + 16 > e->w || my + 16 > e->h;
    for (int y = 0; y < 16; y += 2) {
        f4 sb[2][4], sr[2][4];          // per row of the pair: cb, cr of 16 pixels
        for (int yy = 0; yy < 2; yy++) {
            int sy = my + y + yy < e->h ? my + y + yy : e->h - 1;
            const uint32_t *row = e->px + (long)sy * e->pitch + mx;
            uint32_t tmp[16];
            if (edge) {
                for (int x = 0; x < 16; x++) tmp[x] = e->px[(long)sy * e->pitch + (mx + x < e->w ? mx + x : e->w - 1)];
                row = tmp;
            }
            for (int v = 0; v < 4; v++) {
                u4 p;
                memcpy(&p, row + v * 4, 16);
                f4 r = __builtin_convertvector((p >> 16) & m255, f4);
                f4 g = __builtin_convertvector((p >> 8) & m255, f4);
                f4 b = __builtin_convertvector(p & m255, f4);
                Y[((y + yy) >> 3) * 2 + (v >> 1)].r[(y + yy) & 7][v & 1] = kyr * r + kyg * g + kyb * b - k128;
                sb[yy][v] = kbr * r + kbg * g + kbb * b;
                sr[yy][v] = krr * r + krg * g + krb * b;
            }
        }
        // 2x2 sums: rows added, then neighbouring lanes
        for (int v = 0; v < 4; v += 2) {
            f4 b0 = sb[0][v] + sb[1][v], b1 = sb[0][v + 1] + sb[1][v + 1];
            f4 r0 = sr[0][v] + sr[1][v], r1 = sr[0][v + 1] + sr[1][v + 1];
            cb.r[y >> 1][v >> 1] = __builtin_shufflevector(b0, b1, 0, 2, 4, 6) + __builtin_shufflevector(b0, b1, 1, 3, 5, 7);
            cr.r[y >> 1][v >> 1] = __builtin_shufflevector(r0, r1, 0, 2, 4, 6) + __builtin_shufflevector(r0, r1, 1, 3, 5, 7);
        }
    }
    for (int k = 0; k < 4; k++) block(e, &Y[k], 0, 0);
    block(e, &cb, 1, 1);
    block(e, &cr, 1, 2);
}

int jpe_rows(struct jpe *e, int rows)
{
    int total = jpe_mcu_rows(e);
    for (; rows > 0 && e->mcu_y < total; rows--, e->mcu_y++)
        for (int mx = 0; mx < e->w; mx += 16) mcu(e, mx, e->mcu_y * 16);
    if (e->overflow) return -1;
    if (e->mcu_y < total) return 0;
    if (e->nbits) put_bits(e, 0x7F, 8 - e->nbits);      // pad with 1 bits
    put16(e, 0xFFD9);                                   // EOI
    return e->overflow ? -1 : 1;
}

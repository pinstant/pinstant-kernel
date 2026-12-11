// aac_test.c - host tests for the AAC decoder ABI (src/kernel/aacdec.c on
// faad2). sh test/aac_host/run.sh runs:
//   aac_test check            fixtures, API errors, reset, release
//   aac_test fuzz N SEED      N mutated / random ASCs and packets (ASan, UBSan)
//   aac_test bench FILE.adts  decode speed and decoder memory
//   aac_test dump FILE.adts OUT.f32   interleaved float PCM (for comparing
//                                     with another decoder)
// SPDX-License-Identifier: GPL-2.0-or-later
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include "pin_abi.h"
#include "aacdec.h"

#include "fx_mono44.inc"
#include "fx_st48.inc"
#include "fx_s51.inc"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ------------------------------------------------------------ ADTS split
#define MAX_AU 512
struct stream { uint8_t asc[2]; int n; const uint8_t *au[MAX_AU]; uint32_t len[MAX_AU]; };

static int adts_split(const uint8_t *b, size_t n, struct stream *s)
{
    size_t p = 0;
    s->n = 0;
    while (p + 7 <= n && s->n < MAX_AU) {
        if (b[p] != 0xFF || (b[p + 1] & 0xF6) != 0xF0) return -1;
        int crc_absent = b[p + 1] & 1;
        unsigned prof = b[p + 2] >> 6, sfi = (b[p + 2] >> 2) & 15;
        unsigned ch = ((b[p + 2] & 1) << 2) | (b[p + 3] >> 6);
        size_t fl = ((size_t)(b[p + 3] & 3) << 11) | ((size_t)b[p + 4] << 3) | (b[p + 5] >> 5);
        size_t hl = crc_absent ? 7 : 9;
        if (fl < hl || p + fl > n) return -1;
        unsigned ot = prof + 1;
        s->asc[0] = (uint8_t)(ot << 3 | sfi >> 1);
        s->asc[1] = (uint8_t)((sfi & 1) << 7 | ch << 3);
        s->au[s->n] = b + p + hl;
        s->len[s->n] = (uint32_t)(fl - hl);
        s->n++;
        p += fl;
    }
    return s->n;
}

// -------------------------------------------------- sine fit (SNR in dB)
static double sine_snr(const float *x, int stride, int n, double f, double rate, double *amp)
{
    // least squares x ~ a sin + b cos + c
    double S[3][3] = {{0}}, R[3] = {0};
    for (int i = 0; i < n; i++) {
        double w = 2 * M_PI * f * i / rate, v[3] = { sin(w), cos(w), 1 };
        for (int j = 0; j < 3; j++) { R[j] += v[j] * x[i * stride]; for (int k = 0; k < 3; k++) S[j][k] += v[j] * v[k]; }
    }
    // solve 3x3 by Cramer
    double d = S[0][0] * (S[1][1] * S[2][2] - S[1][2] * S[2][1]) - S[0][1] * (S[1][0] * S[2][2] - S[1][2] * S[2][0]) +
               S[0][2] * (S[1][0] * S[2][1] - S[1][1] * S[2][0]);
    double c[3];
    for (int j = 0; j < 3; j++) {
        double M[3][3];
        memcpy(M, S, sizeof M);
        for (int i = 0; i < 3; i++) M[i][j] = R[i];
        c[j] = (M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0])) / d;
    }
    double ps = 0, pe = 0;
    for (int i = 0; i < n; i++) {
        double w = 2 * M_PI * f * i / rate, y = c[0] * sin(w) + c[1] * cos(w) + c[2];
        ps += y * y;
        pe += (x[i * stride] - y) * (x[i * stride] - y);
    }
    *amp = sqrt(c[0] * c[0] + c[1] * c[1]);
    return 10 * log10(ps / (pe + 1e-30));
}

static int P1, P2;                         // two "programs"

// Decodes a whole stream; returns per-channel samples, PCM in *out (malloc).
static long decode_all(const struct stream *s, uint32_t fmt, float **out, struct pin_aac_info *inf, struct pin_aac_frame *last)
{
    int h = aac_abi_open(&P1, s->asc, 2, fmt, inf);
    if (h < 0) return h;
    size_t cap = (size_t)s->n * PIN_AAC_MAX_PCM_BYTES;
    uint8_t *pcm = malloc(cap), *w = pcm;
    long total = 0;
    for (int i = 0; i < s->n; i++) {
        struct pin_aac_frame fr;
        int64_t r = aac_abi_decode(&P1, h, s->au[i], s->len[i], w, PIN_AAC_MAX_PCM_BYTES, &fr);
        if (r < 0) { printf("  frame %d: %lld (faad error %u)\n", i, (long long)r, fr.error); free(pcm); aac_abi_close(&P1, h); return r; }
        w += (size_t)r * fr.channels * (fmt == PIN_AAC_FMT_S16 ? 2 : 4);
        total += (long)r;
        if (last) *last = fr;
    }
    aac_abi_close(&P1, h);
    *out = (float *)pcm;
    return total;
}

static void check_tone(const char *name, const uint8_t *b, size_t n, uint32_t rate, int ch, const double *freq)
{
    struct stream s;
    CHECK(adts_split(b, n, &s) > 10, "%s: ADTS split", name);
    float *pcm = 0;
    struct pin_aac_info inf;
    struct pin_aac_frame fr;
    long ns = decode_all(&s, PIN_AAC_FMT_F32, &pcm, &inf, &fr);
    CHECK(ns > 0, "%s: decode %ld", name, ns);
    if (ns <= 0) return;
    CHECK(inf.sample_rate == rate && inf.channels == ch && inf.object_type == 2 && inf.frame_samples == 1024,
          "%s: info %u Hz %u ch type %u frame %u", name, inf.sample_rate, inf.channels, inf.object_type, inf.frame_samples);
    CHECK(fr.sample_rate == rate && fr.channels == ch && fr.samples == 1024, "%s: frame %u Hz %u ch %u", name,
          fr.sample_rate, fr.channels, fr.samples);
    for (int c = 0; c < ch; c++) {
        double amp, snr = sine_snr(pcm + 4096 * ch + c, ch, (int)ns - 8192, freq[c], rate, &amp);
        printf("  %s ch%d: %.0f Hz amplitude %.4f, SNR %.1f dB\n", name, c, freq[c], amp, snr);
        CHECK(snr > 40 && amp > 0.02, "%s ch%d: SNR %.1f amp %.4f", name, c, snr, amp);
    }
    // the same stream as s16 matches the float output
    float *p16 = 0;
    long n16 = decode_all(&s, PIN_AAC_FMT_S16, &p16, 0, 0);
    CHECK(n16 == ns, "%s: s16 samples %ld", name, n16);
    if (n16 == ns) {
        const int16_t *q = (const int16_t *)p16;
        int bad = 0;
        for (long i = 0; i < ns * ch; i++) {
            float f = pcm[i] * 32768.0f;
            f = f > 32767 ? 32767 : f < -32768 ? -32768 : f;
            if (fabsf(f - q[i]) > 1.5f) bad++;
        }
        CHECK(bad == 0, "%s: %d s16 samples differ from float", name, bad);
    }
    free(p16);
    free(pcm);
}

static void check(void)
{
    static const double f1[] = { 1000 }, f2[] = { 440, 1000 }, f51[] = { 440, 440 };
    check_tone("mono44", fx_mono44, sizeof fx_mono44, 44100, 1, f1);
    check_tone("st48", fx_st48, sizeof fx_st48, 48000, 2, f2);
    check_tone("5.1->stereo", fx_s51, sizeof fx_s51, 48000, 2, f51);

    struct stream s;
    adts_split(fx_st48, sizeof fx_st48, &s);
    static uint8_t pcm[PIN_AAC_MAX_PCM_BYTES], ref[10][PIN_AAC_MAX_PCM_BYTES];
    struct pin_aac_info inf;
    // argument checks
    CHECK(aac_abi_open(&P1, 0, 2, 0, &inf) == PIN_E_INVAL, "NULL asc");
    CHECK(aac_abi_open(&P1, s.asc, 1, 0, &inf) == PIN_E_INVAL, "asc_len 1");
    CHECK(aac_abi_open(&P1, s.asc, PIN_AAC_MAX_ASC + 1, 0, &inf) == PIN_E_INVAL, "asc_len too big");
    CHECK(aac_abi_open(&P1, s.asc, 2, 2, &inf) == PIN_E_INVAL, "flags 2");
    static const uint8_t bad_asc[] = { 0xFF, 0xFF, 0xFF, 0xFF }, pce_asc[] = { 0x12, 0x00 }, ch8_asc[] = { 0x11, 0xB8 };
    CHECK(aac_abi_open(&P1, bad_asc, 4, 0, &inf) == PIN_E_INVAL, "garbage asc");
    CHECK(aac_abi_open(&P1, pce_asc, 2, 0, &inf) == PIN_E_NOTSUP, "PCE asc");
    CHECK(aac_abi_open(&P1, ch8_asc, 2, 0, &inf) == PIN_E_NOTSUP, "7.1 asc");

    int h = aac_abi_open(&P1, s.asc, 2, PIN_AAC_FMT_F32, &inf);
    CHECK(h >= 0, "open %d", h);
    CHECK(aac_abi_decode(&P2, h, s.au[0], s.len[0], pcm, sizeof pcm, 0) == PIN_E_BADF, "other program's handle");
    CHECK(aac_abi_decode(&P1, h + 1, s.au[0], s.len[0], pcm, sizeof pcm, 0) == PIN_E_BADF, "wrong handle");
    CHECK(aac_abi_decode(&P1, -1, s.au[0], s.len[0], pcm, sizeof pcm, 0) == PIN_E_BADF, "handle -1");
    CHECK(aac_abi_decode(&P1, h, s.au[0], 0, pcm, sizeof pcm, 0) == PIN_E_INVAL, "len 0");
    CHECK(aac_abi_decode(&P1, h, s.au[0], PIN_AAC_MAX_PACKET + 1, pcm, sizeof pcm, 0) == PIN_E_INVAL, "len too big");
    CHECK(aac_abi_decode(&P1, h, 0, 10, pcm, sizeof pcm, 0) == PIN_E_INVAL, "NULL packet");
    CHECK(aac_abi_decode(&P1, h, s.au[0], s.len[0], 0, sizeof pcm, 0) == PIN_E_INVAL, "NULL pcm");
    // faad2's decoder delay: the first packet after open or reset gives no samples
    CHECK(aac_abi_decode(&P1, h, s.au[0], s.len[0], pcm, sizeof pcm, 0) == 0, "first packet");
    CHECK(aac_abi_decode(&P1, h, s.au[1], s.len[1], pcm, 1024 * 2 * 4 - 1, 0) == PIN_E_INVAL, "pcm too small");
    CHECK(aac_abi_reset(&P1, h) == 0, "reset");
    // determinism: 10 frames, reset, the same 10 frames again
    for (int i = 0; i < 10; i++) CHECK(aac_abi_decode(&P1, h, s.au[i], s.len[i], ref[i], sizeof ref[i], 0) == (i ? 1024 : 0), "ref frame %d", i);
    CHECK(aac_abi_reset(&P1, h) == 0, "reset 2");
    int same = 1;
    for (int i = 0; i < 10; i++) {
        CHECK(aac_abi_decode(&P1, h, s.au[i], s.len[i], pcm, sizeof pcm, 0) == (i ? 1024 : 0), "frame %d after reset", i);
        if (memcmp(pcm, ref[i], 1024 * 2 * 4)) same = 0;
    }
    CHECK(same, "output after reset differs");
    // a damaged packet is an error, and the stream carries on
    uint8_t junk[300];
    for (int i = 0; i < 300; i++) junk[i] = (uint8_t)(i * 37 + 11);
    struct pin_aac_frame fr;
    int64_t r = aac_abi_decode(&P1, h, junk, sizeof junk, pcm, sizeof pcm, &fr);
    CHECK(r == PIN_E_IO || r >= 0, "junk packet: %lld", (long long)r);
    printf("  junk packet: %lld, faad error %u\n", (long long)r, fr.error);
    int ok = 0;
    for (int i = 10; i < 20; i++) ok += aac_abi_decode(&P1, h, s.au[i], s.len[i], pcm, sizeof pcm, 0) == 1024;
    CHECK(ok >= 9, "only %d of 10 frames decoded after junk", ok);
    CHECK(aac_abi_close(&P2, h) == PIN_E_BADF, "close by another program");
    CHECK(aac_abi_close(&P1, h) == 0, "close");
    CHECK(aac_abi_close(&P1, h) == PIN_E_BADF, "close twice");
    CHECK(aac_abi_reset(&P1, h) == PIN_E_BADF, "reset after close");

    // limits: 4 per program, 8 in all; release frees them
    int hs[8];
    for (int i = 0; i < 4; i++) CHECK((hs[i] = aac_abi_open(&P1, s.asc, 2, 0, 0)) >= 0, "open P1 #%d", i);
    CHECK(aac_abi_open(&P1, s.asc, 2, 0, 0) == PIN_E_NOMEM, "5th decoder of one program");
    for (int i = 4; i < 8; i++) CHECK((hs[i] = aac_abi_open(&P2, s.asc, 2, 0, 0)) >= 0, "open P2 #%d", i);
    int P3;
    CHECK(aac_abi_open(&P3, s.asc, 2, 0, 0) == PIN_E_NOMEM, "9th decoder");
    aac_abi_release(&P1);
    CHECK(aac_abi_decode(&P1, hs[0], s.au[0], s.len[0], pcm, sizeof pcm, 0) == PIN_E_BADF, "handle after release");
    CHECK(aac_abi_decode(&P2, hs[4], s.au[0], s.len[0], pcm, sizeof pcm, 0) == 0 &&
          aac_abi_decode(&P2, hs[4], s.au[1], s.len[1], pcm, sizeof pcm, 0) == 1024, "P2 unaffected by P1's release");
    h = aac_abi_open(&P3, s.asc, 2, 0, 0);
    CHECK(h >= 0 && h != hs[0], "reopen gets a new handle value (%d, old %d)", h, hs[0]);
    aac_abi_release(&P2);
    aac_abi_release(&P3);
}

// --------------------------------------------------------------- fuzzing
static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }
static uint32_t rn(uint32_t n) { return n ? rnd() % n : 0; }

struct bw { uint8_t *b; int bit; };
static void put(struct bw *w, uint32_t v, int n)
{
    while (n--) { if ((v >> n) & 1) w->b[w->bit >> 3] |= (uint8_t)(0x80 >> (w->bit & 7)); w->bit++; }
}

// A random-ish AudioSpecificConfig: LC/Main/LTP/SBR/PS/ER/LD shapes, sometimes junk.
static uint32_t make_asc(uint8_t *a, const struct stream *base)
{
    memset(a, 0, PIN_AAC_MAX_ASC);
    uint32_t k = rn(10);
    if (k < 3) { memcpy(a, base->asc, 2); if (k == 2) a[rn(2)] ^= (uint8_t)(1u << rn(8)); return 2; }
    if (k == 9) { uint32_t n = 2 + rn(20); for (uint32_t i = 0; i < n; i++) a[i] = (uint8_t)rnd(); return n; }
    static const uint8_t ots[] = { 1, 2, 4, 5, 17, 19, 20, 22, 23, 29, 39, 2, 5, 29 };
    struct bw w = { a, 0 };
    uint32_t ot = ots[rn(sizeof ots)], sfi = rn(4) ? 3 + rn(9) : rn(16), ch = rn(4) ? 1 + rn(2) : rn(8);
    put(&w, ot, 5); put(&w, sfi, 4); if (sfi == 15) put(&w, 44100, 24);
    put(&w, ch, 4);
    if (ot == 5 || ot == 29) { put(&w, rn(4) ? 3 + rn(6) : rn(16), 4); put(&w, rn(4) ? 2 : rn(32), 5); }
    put(&w, rn(4) == 0, 1); put(&w, rn(8) == 0, 1); put(&w, ot >= 17 || rn(8) == 0, 1);   // GASpecificConfig
    if (ot >= 17) put(&w, rnd(), 4);                                     // ER flags + extension3
    if (ot == 23 || ot == 39) put(&w, rn(4), 2);                         // epConfig
    if (rn(3) == 0) { put(&w, 0x2b7, 11); put(&w, 5, 5); put(&w, 1, 1); put(&w, rn(16), 4);
                      if (rn(2)) { put(&w, 0x548, 11); put(&w, 1, 1); } }  // backward-compatible SBR/PS
    uint32_t n = (uint32_t)(w.bit + 7) / 8 + rn(3);
    return n < 2 ? 2 : n > PIN_AAC_MAX_ASC ? PIN_AAC_MAX_ASC : n;
}

static uint32_t make_packet(uint8_t *p, const struct stream *s)
{
    uint32_t k = rn(10), n;
    if (k == 0) { n = 1 + rn(PIN_AAC_MAX_PACKET); for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)rnd(); return n; }
    int i = (int)rn((uint32_t)s->n);
    n = s->len[i];
    memcpy(p, s->au[i], n);
    if (k == 1) return n;                                            // clean
    uint32_t m = 1 + rn(k < 5 ? 3 : 40);
    for (uint32_t j = 0; j < m; j++) {
        switch (rn(6)) {
        case 0: case 1: p[rn(n)] ^= (uint8_t)(1u << rn(8)); break;      // bit flips
        case 2: p[rn(n)] = (uint8_t)rnd(); break;
        case 3: if (n > 1) n = 1 + rn(n); break;                         // truncate
        case 4: { uint32_t add = rn(200); if (n + add > PIN_AAC_MAX_PACKET) add = 0;
                  for (uint32_t q = 0; q < add; q++) p[n + q] = (uint8_t)rnd();
                  n += add; } break;
        case 5: { int o = (int)rn((uint32_t)s->n); uint32_t at = rn(n), l = s->len[o];      // splice
                  if (at + l > PIN_AAC_MAX_PACKET) l = PIN_AAC_MAX_PACKET - at;
                  memcpy(p + at, s->au[o], l); if (at + l > n) n = at + l; } break;
        }
    }
    return n;
}

static void fuzz(long iters, uint64_t seed)
{
    struct stream st[3];
    adts_split(fx_mono44, sizeof fx_mono44, &st[0]);
    adts_split(fx_st48, sizeof fx_st48, &st[1]);
    adts_split(fx_s51, sizeof fx_s51, &st[2]);
    rs ^= seed * 0x9E3779B97F4A7C15ull;
    static uint8_t pkt[PIN_AAC_MAX_PACKET], pcm[PIN_AAC_MAX_PCM_BYTES];
    long opened = 0, decoded = 0, errors = 0, frames = 0;
    for (long it = 0; it < iters; it++) {
        const struct stream *s = &st[rn(3)];
        uint8_t asc[PIN_AAC_MAX_ASC];
        uint32_t al = make_asc(asc, s);
        struct pin_aac_info inf;
        int h = aac_abi_open(&P1, asc, al, rn(2), &inf);
        if (h < 0) continue;
        opened++;
        CHECK(inf.channels >= 1 && inf.channels <= 2 && inf.sample_rate > 0 && inf.sample_rate <= 96000,
              "fuzz: info %u ch %u Hz", inf.channels, inf.sample_rate);
        int np = 1 + (int)rn(24);
        for (int i = 0; i < np; i++) {
            uint32_t n = make_packet(pkt, s);
            struct pin_aac_frame fr;
            int64_t r = aac_abi_decode(&P1, h, pkt, n, pcm, rn(8) ? sizeof pcm : rn(sizeof pcm), &fr);
            frames++;
            if (r >= 0) {
                decoded++;
                CHECK(r <= PIN_AAC_MAX_SAMPLES && (r == 0 || (fr.channels >= 1 && fr.channels <= 2)),
                      "fuzz: %lld samples, %u ch", (long long)r, fr.channels);
            } else {
                errors++;
                CHECK(r == PIN_E_IO || r == PIN_E_NOTSUP || r == PIN_E_INVAL, "fuzz: decode %lld", (long long)r);
            }
            if (rn(30) == 0) aac_abi_reset(&P1, h);
        }
        if (rn(4)) aac_abi_close(&P1, h); else aac_abi_release(&P1);
        if (fails > 20) break;
    }
    printf("  fuzz: %ld configs, %ld opened, %ld packets: %ld decoded, %ld errors\n", iters, opened, frames, decoded, errors);
}

// ------------------------------------------------------------ bench/dump
static uint8_t *load(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n);
    if (fread(b, 1, *n, f) != *n) exit(2);
    fclose(f);
    return b;
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "check")) {
        check();
    } else if (argc >= 4 && !strcmp(argv[1], "fuzz")) {
        fuzz(atol(argv[2]), strtoull(argv[3], 0, 0));
    } else if (argc >= 3 && (!strcmp(argv[1], "bench") || !strcmp(argv[1], "dump"))) {
        size_t n;
        uint8_t *b = load(argv[2], &n);
        static struct stream s;
        if (adts_split(b, n, &s) <= 0) { printf("not ADTS\n"); return 2; }
        if (argv[1][0] == 'd') {
            float *pcm;
            struct pin_aac_info inf;
            long ns = decode_all(&s, PIN_AAC_FMT_F32, &pcm, &inf, 0);
            if (ns < 0) return 1;
            FILE *o = fopen(argv[3], "wb");
            fwrite(pcm, 4 * inf.channels, (size_t)ns, o);
            fclose(o);
            printf("%ld samples x %u ch at %u Hz\n", ns, inf.channels, inf.sample_rate);
            return 0;
        }
#ifdef __GLIBC__
        size_t m0 = mallinfo2().uordblks;
#endif
        struct pin_aac_info inf;
        int h = aac_abi_open(&P1, s.asc, 2, 0, &inf);
#ifdef __GLIBC__
        printf("decoder after open: %zu bytes\n", mallinfo2().uordblks - m0);
#endif
        static uint8_t pcm[PIN_AAC_MAX_PCM_BYTES];
        double t = now(), worst = 0;
        int reps = 200;
        long fr = 0;
        for (int k = 0; k < reps; k++) {
            aac_abi_reset(&P1, h);
            for (int i = 0; i < s.n; i++) {
                double t1 = now();
                aac_abi_decode(&P1, h, s.au[i], s.len[i], pcm, sizeof pcm, 0);
                t1 = now() - t1;
                if (t1 > worst && k > 0) worst = t1;
                fr++;
            }
        }
        t = now() - t;
#ifdef __GLIBC__
        printf("decoder after decoding: %zu bytes\n", mallinfo2().uordblks - m0);
#endif
        printf("%u Hz %u ch: %.1f us/frame (worst %.1f), %.0fx real time\n", inf.sample_rate, inf.channels,
               t / fr * 1e6, worst * 1e6, (double)fr * 1024 / inf.sample_rate / t);
        aac_abi_close(&P1, h);
        return 0;
    } else {
        printf("usage: aac_test check | fuzz N SEED | bench FILE.adts | dump FILE.adts OUT.f32\n");
        return 2;
    }
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}

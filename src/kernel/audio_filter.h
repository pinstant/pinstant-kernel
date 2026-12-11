// audio_filter.h - the owner filter's signal path: one low-pass per voice
// with a moving cutoff and gain (docs/audio-filter.md). audio.c decides the
// targets (ax_owner_filter); this file is only the arithmetic, so the host
// test can run it on its own. GPL-2.0-or-later.
//
// Filter: 4-pole Butterworth (24 dB/octave) as two trapezoidal ("zero delay
// feedback") state-variable sections. That form keeps its state in signal
// units, so the cutoff can move every 32 frames without a step in the
// output, and it is stable at every cutoff. Integer only: s16 samples with
// 11 fraction bits in 32-bit states, Q30 coefficients, 32x32->64 multiplies.
// Silence in gives exact silence out a few ms later (no denormals to fear).
//
// A voice's filter is in one of three conditions:
//   off      (on == 0)   the voice is mixed exactly as without this file
//   running  (on == 1)   filter + gain, ramping or settled
//   closed   (closed)    settled at gain 0: output is 0, nothing is computed
// Between "off" and "running" the filtered signal is cross-faded with the
// dry one over FLT_XF frames at the top cutoff, so engaging and releasing
// the filter cannot click.
#ifndef AUDIO_FILTER_H
#define AUDIO_FILTER_H
#include <stdint.h>
#include "audio_filter_tab.inc"

#define FLT_FB       11                         // fraction bits of the filter state
#define FLT_SUB      32                         // frames between coefficient updates
#define FLT_XF       128                        // dry <-> filtered cross-fade, frames
#define FLT_POS_MAX  ((FLT_STEPS - 1) << 8)     // cutoff position: table step x 256
#define FLT_GAIN_ONE 65536
#define FLT_IN_MAX   65535                      // input clamp (two times s16 full scale)

struct ax_flt {
    uint8_t  on, closed, sub, sub_left;         // sub: frame in the 32-frame block; sub_left: gain steps left in it
    uint16_t xf, xf_to;                         // filtered share 0..FLT_XF and where it is going
    int32_t  pos, pos0, pos1;                   // cutoff position now / at the ramp's start / target
    int32_t  g0, g1;                            // gain (Q16) at the ramp's start / target
    int32_t  gain, dgain, gain_end;             // Q24: now, per frame, at the end of this block
    uint32_t at, total;                         // ramp progress, frames this voice was mixed
    int32_t  a[2][3];                           // the two sections' coefficients (Q30)
    int32_t  s[2][2][2];                        // [channel][section] { ic1eq, ic2eq }
};

static inline int32_t flt_mul(int32_t a, int32_t x)
{
    return (int32_t)(((int64_t)a * x + (1 << 29)) >> 30);
}

// Coefficients for f->pos: linear between the two neighbouring table steps.
static inline void flt_coeffs(struct ax_flt *f)
{
    int32_t p = f->pos < 0 ? 0 : f->pos > FLT_POS_MAX ? FLT_POS_MAX : f->pos;
    int i = p >> 8, fr = p & 255;
    if (i >= FLT_STEPS - 1) { i = FLT_STEPS - 2; fr = 256; }
    for (int s = 0; s < 2; s++)
        for (int k = 0; k < 3; k++) {
            int32_t a = flt_tab[i][s][k], b = flt_tab[i + 1][s][k];
            f->a[s][k] = a + (int32_t)(((int64_t)(b - a) * fr) >> 8);
        }
}

// Cutoff position for a frequency in Hz (clamped to the table).
static inline int32_t flt_pos_of_hz(uint32_t hz)
{
    uint64_t h = (uint64_t)hz * 16;
    if (h <= flt_hz16[0]) return 0;
    if (h >= flt_hz16[FLT_STEPS - 1]) return FLT_POS_MAX;
    int i = 0;
    while (i < FLT_STEPS - 2 && flt_hz16[i + 1] <= h) i++;
    return (i << 8) + (int32_t)((h - flt_hz16[i]) * 256 / (flt_hz16[i + 1] - flt_hz16[i]));
}
static inline uint32_t flt_hz_of_pos(int32_t pos)
{
    if (pos <= 0) return flt_hz16[0] / 16;
    if (pos >= FLT_POS_MAX) return flt_hz16[FLT_STEPS - 1] / 16;
    int i = pos >> 8, fr = pos & 255;
    return (uint32_t)((flt_hz16[i] + (uint64_t)(flt_hz16[i + 1] - flt_hz16[i]) * fr / 256) / 16);
}

static inline int flt_is_open(int32_t pos, int32_t gain) { return pos >= FLT_POS_MAX && gain >= FLT_GAIN_ONE; }

static inline void flt_clear(struct ax_flt *f)
{
    for (int c = 0; c < 2; c++) for (int s = 0; s < 2; s++) f->s[c][s][0] = f->s[c][s][1] = 0;
}

// Be at (pos, gain) now, with no history: a voice that starts, or one that
// was not being mixed. Open = off.
static inline void flt_snap(struct ax_flt *f, int32_t pos, int32_t gain)
{
    *f = (struct ax_flt){ 0 };
    if (flt_is_open(pos, gain)) return;
    f->on = 1;
    f->pos = f->pos0 = f->pos1 = pos;
    f->g0 = f->g1 = gain;
    f->gain = f->gain_end = gain << 8;
    f->xf = f->xf_to = FLT_XF;
    f->at = f->total = 1;
    f->closed = gain <= 0;
    flt_coeffs(f);
}

// Go from wherever the voice is now to (pos, gain) over `frames` frames of
// its own audio. Reversing a ramp half way continues from the values in use.
static inline void flt_target(struct ax_flt *f, int32_t pos, int32_t gain, uint32_t frames)
{
    if (!f->on) {
        if (flt_is_open(pos, gain)) return;
        *f = (struct ax_flt){ 0 };
        f->on = 1;
        f->pos = FLT_POS_MAX;
        f->gain = f->gain_end = FLT_GAIN_ONE << 8;
        flt_coeffs(f);
    }
    if (f->closed) { f->closed = 0; flt_clear(f); f->gain = f->gain_end = 0; }
    f->pos0 = f->pos; f->g0 = f->gain >> 8;
    f->pos1 = pos; f->g1 = gain;
    f->at = 0; f->total = frames ? frames : 1;
    f->sub = 0; f->sub_left = 0; f->dgain = 0;
    f->xf_to = FLT_XF;
}

// Every FLT_SUB frames: where the ramp is, the coefficients for the next
// block and its gain slope. Not inline: it runs once per 32 frames.
static __attribute__((noinline)) void flt_update(struct ax_flt *f)
{
    if (f->at < f->total) {
        uint32_t n = f->total - f->at;
        if (n > FLT_SUB) n = FLT_SUB;
        f->at += n;
        f->pos = f->pos0 + (int32_t)((int64_t)(f->pos1 - f->pos0) * f->at / f->total);
        f->gain_end = (f->g0 + (int32_t)((int64_t)(f->g1 - f->g0) * f->at / f->total)) << 8;
        f->dgain = (f->gain_end - f->gain) / (int32_t)n;
        f->sub_left = (uint8_t)n;
        flt_coeffs(f);
        return;
    }
    if (f->sub_left) return;                    // (the last block's gain steps are still running)
    f->pos = f->pos1; f->gain = f->gain_end = f->g1 << 8; f->dgain = 0;
    if (f->g1 <= 0) { f->closed = 1; flt_clear(f); return; }             // shut: silent from here
    if (flt_is_open(f->pos1, f->g1)) f->xf_to = 0;                       // open: fade back to the dry signal
}

// One stereo frame, in place. Only called while f->on.
static inline void flt_frame(struct ax_flt *f, int32_t *l, int32_t *r)
{
    if (f->closed) { *l = *r = 0; return; }
    if (!f->sub) {
        flt_update(f);
        if (f->closed) { *l = *r = 0; return; }
    }
    f->sub = (uint8_t)((f->sub + 1) & (FLT_SUB - 1));
    int32_t in[2] = { *l, *r }, g = f->gain >> 8;
    for (int c = 0; c < 2; c++) {
        int32_t x = in[c] > FLT_IN_MAX ? FLT_IN_MAX : in[c] < -FLT_IN_MAX ? -FLT_IN_MAX : in[c];
        x *= 1 << FLT_FB;
        for (int s = 0; s < 2; s++) {
            int32_t *st = f->s[c][s];
            const int32_t *a = f->a[s];
            int32_t v3 = x - st[1];
            int32_t v1 = flt_mul(a[0], st[0]) + flt_mul(a[1], v3);
            int32_t v2 = st[1] + flt_mul(a[1], st[0]) + flt_mul(a[2], v3);
            st[0] = 2 * v1 - st[0];
            st[1] = 2 * v2 - st[1];
            x = v2;
        }
        int32_t y = (x + (1 << (FLT_FB - 1))) >> FLT_FB;
        if (f->xf != FLT_XF) y = in[c] + (int32_t)(((int64_t)(y - in[c]) * f->xf) >> 7);
        in[c] = (int32_t)(((int64_t)y * g) >> 16);
    }
    *l = in[0]; *r = in[1];
    if (f->sub_left) { f->gain += f->dgain; if (!--f->sub_left) f->gain = f->gain_end; }
    if (f->xf != f->xf_to) {
        f->xf = (uint16_t)(f->xf < f->xf_to ? f->xf + 1 : f->xf - 1);
        if (!f->xf && f->at >= f->total) { f->on = 0; flt_clear(f); }   // released: bypass from the next frame
    }
}

#endif

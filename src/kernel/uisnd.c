// uisnd.c - the Pinstant UI sound set, synthesised (see uisnd.h).
//
// Every sound is a few sine "notes": optional pitch glide, a couple of soft
// harmonics, a short linear attack and an exponential decay, and a 3 ms
// fade at the very end so nothing clicks. Levels are low (navigation must
// never be louder than a game): peaks around -14 dBFS, boot/launch -10 dBFS.
// Pitches sit in one key (C major) so sounds that overlap still agree.
//
// Two identical copies: Pi400ConsoleProject src/kernel/uisnd.c (kernel
// mixer) and PinstantSDK runtime/libpinshell/uisnd.c (shells).
// SPDX-License-Identifier: MIT
#include "uisnd.h"

#define MS(x) ((int)((x) * UISND_RATE / 1000))

struct note {
    float start_ms, len_ms;
    float f0, f1;            // Hz at start / end (glide; f1 = f0 for none)
    float amp;               // 0..1 of full scale
    float attack_ms, tau_ms; // linear attack, exponential decay time constant
    float h2, h3;            // 2nd / 3rd harmonic levels (relative)
};

struct sound { float len_ms; int n; const struct note *notes; };

static const struct note s_move[] = {
    { 0, 28, 1568, 1568, 0.16f, 0.8f, 7, 0.10f, 0 },                 // G6 tick
};
static const struct note s_select[] = {
    { 0, 40, 1046.5f, 1046.5f, 0.18f, 1.5f, 14, 0.15f, 0.04f },      // C6
    { 32, 60, 1568, 1568, 0.18f, 1.5f, 20, 0.15f, 0.04f },           // G6
};
static const struct note s_back[] = {
    { 0, 40, 1568, 1568, 0.15f, 1.5f, 14, 0.15f, 0.04f },            // G6
    { 32, 60, 1046.5f, 1046.5f, 0.15f, 1.5f, 20, 0.15f, 0.04f },     // C6
};
static const struct note s_tab[] = {
    { 0, 55, 1175, 1397, 0.15f, 2, 16, 0.05f, 0.12f },               // D6 -> F6 swish
};
static const struct note s_error[] = {
    { 0, 75, 196, 196, 0.22f, 3, 40, 0.35f, 0.25f },                 // G3, twice
    { 100, 80, 185, 185, 0.22f, 3, 40, 0.35f, 0.25f },               // a little flat: "no"
};
static const struct note s_launch[] = {
    { 0, 220, 659.3f, 659.3f, 0.16f, 2, 90, 0.20f, 0.05f },          // E5
    { 70, 220, 987.8f, 987.8f, 0.16f, 2, 90, 0.20f, 0.05f },         // B5
    { 140, 380, 1318.5f, 1318.5f, 0.18f, 2, 140, 0.20f, 0.05f },     // E6
    { 140, 380, 1975.5f, 1975.5f, 0.05f, 6, 160, 0, 0 },             // B6 shimmer
};
static const struct note s_boot[] = {
    { 0, 260, 523.3f, 523.3f, 0.20f, 3, 120, 0.25f, 0.06f },         // C5
    { 150, 260, 659.3f, 659.3f, 0.20f, 3, 120, 0.25f, 0.06f },       // E5
    { 300, 260, 784.0f, 784.0f, 0.20f, 3, 120, 0.25f, 0.06f },       // G5
    { 450, 520, 1046.5f, 1046.5f, 0.22f, 3, 220, 0.25f, 0.06f },     // C6
    { 450, 520, 523.3f, 523.3f, 0.08f, 20, 260, 0, 0 },              // C5 bed
};

#define N(a) (int)(sizeof a / sizeof a[0])
static const struct sound sounds[UISND_COUNT] = {
    [UISND_MOVE]   = {  30, N(s_move),   s_move },
    [UISND_SELECT] = {  95, N(s_select), s_select },
    [UISND_BACK]   = {  95, N(s_back),   s_back },
    [UISND_TAB]    = {  58, N(s_tab),    s_tab },
    [UISND_ERROR]  = { 185, N(s_error),  s_error },
    [UISND_LAUNCH] = { 530, N(s_launch), s_launch },
    [UISND_BOOT]   = { 980, N(s_boot),   s_boot },
};

// sin(2*pi*t), t in turns; parabolic approximation with one correction
// step (error < 0.1 %), so no libm is needed.
static float sin_turns(float t)
{
    t -= (float)(int)t;
    if (t < 0) t += 1;
    float x = 2 * t - 1;                                 // sin(pi*x) = -sin(2*pi*t)
    float y = 4 * x * (1 - (x < 0 ? -x : x));            // parabola, exact at 0, +-.5, +-1
    y = 0.225f * (y * (y < 0 ? -y : y) - y) + y;
    return -y;
}

int uisnd_frames(int id)
{
    if (id < 0 || id >= UISND_COUNT) return 0;
    return MS(sounds[id].len_ms);
}

void uisnd_render(int id, int16_t *out)
{
    int n = uisnd_frames(id);
    if (!n) return;
    const struct sound *s = &sounds[id];
    static float acc[MS(1000)];                          // longest sound < 1 s
    if (n > MS(1000)) n = MS(1000);
    for (int i = 0; i < n; i++) acc[i] = 0;
    for (int k = 0; k < s->n; k++) {
        const struct note *nt = &s->notes[k];
        int a = MS(nt->start_ms), len = MS(nt->len_ms), att = MS(nt->attack_ms);
        if (att < 1) att = 1;
        float decay = 1.0f - 1.0f / (nt->tau_ms * UISND_RATE / 1000);
        float env = 1, ph = 0;
        for (int i = 0; i < len && a + i < n; i++) {
            float u = (float)i / (float)len;
            float f = nt->f0 + (nt->f1 - nt->f0) * u;
            ph += f / UISND_RATE;
            if (ph >= 1) ph -= 1;
            float w = sin_turns(ph) + nt->h2 * sin_turns(ph * 2) + nt->h3 * sin_turns(ph * 3);
            float g = i < att ? (float)i / (float)att : env;
            if (i >= att) env *= decay;
            int tail = len - i;                              // 3 ms fade-out of the note
            if (tail < MS(3)) g *= (float)tail / (float)MS(3);
            acc[a + i] += w * g * nt->amp;
        }
    }
    for (int i = 0; i < n; i++) {
        float x = acc[i];
        int tail = n - i;
        if (tail < MS(3)) x *= (float)tail / (float)MS(3);
        int v = (int)(x * 32767.0f);
        out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

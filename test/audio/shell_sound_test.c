// Host test for libpinshell's UI sound mixer (PinstantSDK
// runtime/libpinshell/shell_sound.c) over a fake audio stream. Built by
// test/audio/build.sh when the SDK sits next to this project.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "uisnd.h"

void pin_shell_ui_sound(int id);
void pin_shell_ui_sound_level(int percent);
void ps_sound_poll(void);

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Fake stream: a queue of up to 4096 frames that "plays" when advanced.
static int16_t out[200000];
static int written, played, opens, maxq, real;
int psa_audio_open(uint32_t rate, uint32_t ch, uint32_t buf) { opens++; return rate == 48000 && ch == 1 && buf >= 256 ? 0 : -1; }
int psa_audio_queued(void) { return written - played; }
int psa_audio_write(const int16_t *f, uint32_t n)
{
    int room = 4096 - (written - played);
    int k = (int)n < room ? (int)n : room;
    memcpy(out + written, f, (size_t)k * 2);
    written += k;
    real += k;
    if (written - played > maxq) maxq = written - played;
    return k;
}
static void play(int n) { played += n; if (played > written) { written = played; } }   // underrun = silence (gap)

int main(void)
{
    static int16_t ref[48000];
    pin_shell_ui_sound(UISND_SELECT);
    CHECK(opens == 1, "stream opened once (%d)", opens);
    CHECK(written > 0 && written <= 1600, "first write at once, small (%d)", written);
    int n = uisnd_frames(UISND_SELECT);
    while (played < n + 2000) { play(800); ps_sound_poll(); }        // 60 Hz frames
    uisnd_render(UISND_SELECT, ref);
    int diff = 0;
    for (int i = 0; i < n; i++) if (abs(out[i] - ref[i]) > diff) diff = abs(out[i] - ref[i]);
    CHECK(diff == 0, "select sound written unchanged (max diff %d)", diff);
    CHECK(maxq <= 1600 + 512, "queue kept short (%d)", maxq);
    int after = real;
    for (int k = 0; k < 10; k++) { play(800); ps_sound_poll(); }
    CHECK(real == after, "nothing written while idle (%d)", real - after);

    // A sound started while another plays is mixed in (sum) right after
    // what is already queued (at most TARGET frames late).
    int at = written;
    pin_shell_ui_sound(UISND_LAUNCH);
    int t0 = written - at;                               // where MOVE can start
    pin_shell_ui_sound(UISND_MOVE);
    for (int k = 0; k < 60; k++) { play(800); ps_sound_poll(); }
    static int16_t a[48000], b[48000];
    uisnd_render(UISND_LAUNCH, a); uisnd_render(UISND_MOVE, b);
    int bad = 0;
    for (int i = 0; i < uisnd_frames(UISND_LAUNCH); i++) {
        int want = a[i] + (i >= t0 && i - t0 < uisnd_frames(UISND_MOVE) ? b[i - t0] : 0);
        if (abs(out[at + i] - want) > 1) bad++;
    }
    CHECK(t0 > 0 && t0 <= 1600 && bad == 0, "launch + move mixed (move from %d, %d bad)", t0, bad);

    // Rapid repeats never pile up: 20 moves in one frame -> at most 3 voices.
    for (int k = 0; k < 10; k++) { play(800); ps_sound_poll(); }
    at = written;
    for (int k = 0; k < 20; k++) pin_shell_ui_sound(UISND_MOVE);
    for (int k = 0; k < 10; k++) { play(800); ps_sound_poll(); }
    int peak = 0;
    for (int i = at; i < written; i++) if (abs(out[i]) > peak) peak = abs(out[i]);
    int one = 0;
    for (int i = 0; i < uisnd_frames(UISND_MOVE); i++) if (abs(b[i]) > one) one = abs(b[i]);
    CHECK(peak <= 3 * one + 3, "20 repeats capped at 3 voices (peak %d, one %d)", peak, one);

    // Level 0 = off; bad ids ignored.
    for (int k = 0; k < 10; k++) { play(800); ps_sound_poll(); }
    at = real;
    pin_shell_ui_sound_level(0);
    pin_shell_ui_sound(UISND_ERROR);
    pin_shell_ui_sound_level(100);
    pin_shell_ui_sound(-1);
    pin_shell_ui_sound(UISND_COUNT);
    ps_sound_poll();
    CHECK(real == at, "level 0 / bad id: silent (%d)", real - at);

    printf(fails ? "shell_sound_test: %d FAILED\n" : "shell_sound_test: all passed\n", fails);
    return fails != 0;
}

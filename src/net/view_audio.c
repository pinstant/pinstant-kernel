// GPL-2.0-or-later. No codec, file I/O or blocking work on the console.
#include "view_audio.h"
#include "../kernel/audio_monitor.h"
#include <stdio.h>
#include <string.h>
#define CREDITS 4u
#define CREDIT_STALL_MS 200u
static struct {
    int on, sending, stalled, waiting, starting;
    uint32_t credits, no_credit_at;
    uint8_t data[VIEW_AUDIO_BYTES]; // immutable until TCP accepts the whole packet
} A;
static void le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void le32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (i * 8));
}
int view_audio_open(void) {
    if (A.on)
        return -1;
    memset(&A, 0, sizeof A);
    A.on = 1;
    A.starting = 1;
    A.credits = CREDITS;
    audio_monitor_set(1);
    return 0;
}
void view_audio_close(void) {
    audio_monitor_set(0);
    A.on = 0;
    A.sending = 0;
    A.credits = 0;
}
int view_audio_hello(char *out, int cap) {
    return snprintf(out, (size_t)cap, "audio 1 48000 2 s16le 960");
}
void view_audio_msg(const uint8_t *m, uint32_t bytes, uint32_t now) {
    if (!A.on || A.stalled || !m || bytes != 1 || m[0] != 'a')
        return;
    if (A.credits < CREDITS)
        A.credits++;
    A.waiting = A.credits < CREDITS;
    A.no_credit_at = now;
}
void view_audio_work(uint32_t now) {
    if (A.on && A.starting) {
        A.starting = 0;
        A.waiting = 1;
        A.no_credit_at = now;
    }
    if (!A.on || !A.waiting || A.stalled)
        return;
    if ((uint32_t)(now - A.no_credit_at) >= CREDIT_STALL_MS) {
        audio_monitor_set(0);
        A.stalled = 1;
    }
}
int view_audio_frame(const uint8_t **data, uint32_t *bytes, uint32_t now) {
    view_audio_work(now);
    if (!A.on || A.sending || !A.credits || A.stalled)
        return 0;
    static struct audio_monitor_packet packet; // one network owner; avoid a 4 KiB stack frame
    if (!audio_monitor_take(&packet))
        return 0;
    uint8_t *p = A.data;
    memcpy(p, "PAUD", 4);
    le32(p + 4, packet.sequence);
    le32(p + 8, AUDIO_MONITOR_RATE);
    le16(p + 12, 2);
    le16(p + 14, 16);
    le32(p + 16, AUDIO_MONITOR_FRAMES);
    le32(p + 20, packet.flags);
    le32(p + 24, (uint32_t)packet.first_frame);
    le32(p + 28, (uint32_t)(packet.first_frame >> 32));
    for (unsigned i = 0; i < AUDIO_MONITOR_FRAMES * 2; i++)
        le16(p + VIEW_AUDIO_HEADER + i * 2, (uint16_t)packet.pcm[i]);
    A.sending = 1;
    A.credits--;
    if (!A.waiting) {
        A.waiting = 1;
        A.no_credit_at = now;
    }
    *data = A.data;
    *bytes = sizeof A.data;
    return 1;
}
void view_audio_sent(void) { A.sending = 0; }

int view_audio_busy(void) {
    return A.on && !A.stalled && A.credits && !A.sending && audio_monitor_pending();
}

int view_audio_stalled(void) { return A.on && A.stalled; }

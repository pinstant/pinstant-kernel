// Fully decoded file sounds. No filesystem or decoding work runs in the mixer.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "soundfile.h"
#include "audenc.h"
#include <stdlib.h>
#include <string.h>
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }
static int wave(const uint8_t *p, uint32_t n, struct sound_file_pcm *o)
{
    if (n < 12 || memcmp(p + 8, "WAVE", 4)) return PIN_E_INVAL;
    uint32_t end = le32(p + 4);
    if (end < 4 || end > n - 8) return PIN_E_INVAL;
    end += 8;
    uint32_t fmt = 0, channels = 0, rate = 0, bpf = 0, count = 0;
    const uint8_t *pcm = 0;
    for (uint32_t pos = 12; pos < end;) {
        if (end - pos < 8) return PIN_E_INVAL;
        uint32_t len = le32(p + pos + 4); const uint8_t *chunk = p + pos;
        pos += 8;
        if (len > end - pos) return PIN_E_INVAL;
        if (!memcmp(chunk, "fmt ", 4)) {
            if (len < 16 || fmt) return PIN_E_INVAL;
            unsigned tag = le16(p + pos), bits = le16(p + pos + 14);
            fmt = tag == 1 && bits == 8 ? PIN_AUDIO_U8 : tag == 1 && bits == 16 ? PIN_AUDIO_S16 :
                  tag == 3 && bits == 32 ? PIN_AUDIO_F32 : 0;
            channels = le16(p + pos + 2); rate = le32(p + pos + 4);
            if (!fmt || channels < 1 || channels > 2 || rate < 8000 || rate > 96000) return PIN_E_NOTSUP;
            bpf = channels * (bits / 8);
            if (le16(p + pos + 12) != bpf || le32(p + pos + 8) != rate * bpf) return PIN_E_INVAL;
        } else if (!memcmp(chunk, "data", 4)) {
            if (pcm) return PIN_E_INVAL;
            pcm = p + pos; count = len;
        }
        pos += len;
        if (len & 1) { if (pos == end) return PIN_E_INVAL; pos++; }
    }
    if (!fmt || !pcm || !count || count % bpf || count > SOUND_FILE_PCM_MAX) return PIN_E_INVAL;
    o->data = malloc(count);
    if (!o->data) return PIN_E_NOMEM;
    memcpy(o->data, pcm, count); o->bytes = count;
    o->fmt = (struct pin_audio_fmt){ .rate = rate, .channels = (uint16_t)channels, .format = (uint16_t)fmt };
    return 0;
}
int sound_file_decode(const void *data, uint32_t bytes, struct sound_file_pcm *out)
{
    if (!out) return PIN_E_INVAL;
    memset(out, 0, sizeof *out);
    if (!data || bytes < 12 || bytes > SOUND_FILE_INPUT_MAX) return PIN_E_INVAL;
    const uint8_t *p = data;
    if (!memcmp(p, "RIFF", 4)) return wave(p, bytes, out);
    if (memcmp(p, "OggS", 4)) return PIN_E_NOTSUP;
    struct enc *e = enc_new(PIN_AUDIO_ENC_VORBIS);
    if (!e) return PIN_E_NOMEM;
    struct enc_src s = { p, bytes, 0, bytes, 1 };
    uint8_t *pcm = 0; uint32_t used = 0, cap = 0, rate = 0; int error = PIN_E_INVAL;
    for (;;) {
        const int16_t *block = 0; uint32_t hz = 0; uint64_t before = s.head;
        int n = enc_decode(e, &s, &block, &hz);
        if (n == ENC_DONE) { if (used) error = 0; break; }
        if (n <= 0) { if (n != ENC_AGAIN || s.head == before) break; continue; }
        if (!block || hz < 8000 || hz > 96000 || (rate && hz != rate) || (unsigned)n > ENC_MAX_FRAMES) break;
        uint32_t count = (uint32_t)n * 4;
        if (count > SOUND_FILE_PCM_MAX - used) { error = PIN_E_NOMEM; break; }
        if (used + count > cap) {
            uint32_t next = cap ? cap * 2 : 65536;
            if (next > SOUND_FILE_PCM_MAX) next = SOUND_FILE_PCM_MAX;
            void *q = realloc(pcm, next);
            if (!q) { error = PIN_E_NOMEM; break; }
            pcm = q; cap = next;
        }
        memcpy(pcm + used, block, count); used += count; rate = hz;
    }
    enc_free(e);
    if (error) { free(pcm); return error; }
    void *exact = realloc(pcm, used); // ownership accounting matches the allocation, not growth capacity
    if (!exact) { free(pcm); return PIN_E_NOMEM; }
    pcm = exact;
    out->data = pcm; out->bytes = used;
    out->fmt = (struct pin_audio_fmt){ .rate = rate, .channels = 2, .format = PIN_AUDIO_S16 };
    return 0;
}

// One selected Ogg Opus logical stream, mono/stereo mapping family0.
// Pages and packets are buffered incrementally, including rings smaller than
// an Ogg page. No allocations or callbacks run from the mixer interrupt.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "opus_stream.h"
#include "../opus/include/opus.h"
#include <stdlib.h>
#include <string.h>
#define OG_PAGE_MAX (27 + 255 + 255 * 255)
#define OG_PACKET_MAX 65536
struct opus_stream {
    OpusDecoder *decoder;
    uint8_t page[OG_PAGE_MAX], packet[OG_PACKET_MAX];
    int16_t pcm[5760 * 2];
    uint32_t have, need, payload, segment, packet_n;
    uint32_t serial, sequence, skip;
    uint64_t decoded;
    int headers, channels, ready, selected, discard, bad, seeked, eos;
};
static uint32_t u32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }
static uint32_t og_crc(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0;
    for (uint32_t i = 0; i < n; i++) {
        crc ^= (uint32_t)(i >= 22 && i < 26 ? 0 : p[i]) << 24;
        for (int k = 0; k < 8; k++) crc = crc & 0x80000000u ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
    return crc;
}
static uint32_t pull(struct enc_src *s, uint8_t *p, uint32_t n)
{
    uint64_t avail = s->limit - s->head;
    if (n > avail) n = (uint32_t)avail;
    for (uint32_t k = 0; k < n; k++) p[k] = s->ring[(s->head + k) % s->size];
    s->head += n;
    return n;
}
struct opus_stream *opus_stream_new(void)
{
    struct opus_stream *o = calloc(1, sizeof *o);
    if (o) {
        int error;
        o->decoder = opus_decoder_create(48000, 2, &error); // allocate maximum channel state before IRQ-time decoding
        if (!o->decoder) { free(o); return 0; }
        o->need = 27;
    }
    return o;
}
void opus_stream_free(struct opus_stream *o)
{
    if (!o) return;
    if (o->decoder) opus_decoder_destroy(o->decoder);
    free(o);
}
void opus_stream_reset(struct opus_stream *o, int seek)
{
    if (!o) return;
    if (!seek || !o->headers) {
        // Buffers are overwritten before use. Keep the preallocated decoder,
        // and reset only framing metadata at a track boundary.
        memset(&o->have, 0, sizeof *o - (size_t)((uint8_t *)&o->have - (uint8_t *)o));
        opus_decoder_init(o->decoder, 48000, 2);
    } else {
        opus_decoder_ctl(o->decoder, OPUS_RESET_STATE);
        o->have = o->payload = o->segment = o->packet_n = o->ready = o->discard = o->bad = o->eos = 0;
        o->skip = 0; o->decoded = 0; o->seeked = 1;
    }
    o->need = 27;
}
// 1 complete page, 0 needs more bytes, -1 consumed invalid framing (retry).
static int page_read(struct opus_stream *o, struct enc_src *s)
{
    if (o->ready) return 1;
    o->have += pull(s, o->page + o->have, o->need - o->have);
    if (o->have < o->need) return 0;
    if (memcmp(o->page, "OggS", 4) || o->page[4] != 0) {
        memmove(o->page, o->page + 1, --o->have); o->need = 27;
        o->packet_n = 0; o->discard = 1;
        return -1;
    }
    if (o->need == 27) { o->need += o->page[26]; if (o->have < o->need) return -1; }
    uint32_t header = 27u + o->page[26], body = 0;
    for (uint32_t k = 27; k < header; k++) body += o->page[k];
    o->need = header + body;
    if (o->have < o->need) return -1;
    if (og_crc(o->page, o->need) != u32(o->page + 22)) {
        o->have = 0; o->need = 27; o->packet_n = 0; o->discard = 1;
        return -1;
    }
    uint32_t serial = u32(o->page + 14), sequence = u32(o->page + 18);
    if (!o->selected) { o->serial = serial; o->selected = 1; o->sequence = sequence; }
    if (serial != o->serial) { o->have = 0; o->need = 27; return -1; }
    if (sequence != o->sequence) { o->packet_n = 0; o->discard = 1; if (o->decoder) opus_decoder_ctl(o->decoder, OPUS_RESET_STATE); }
    o->sequence = sequence + 1;
    if (!(o->page[5] & 1)) { o->packet_n = 0; o->discard = 0; }
    else if (!o->packet_n) o->discard = 1;
    o->payload = header; o->segment = 0; o->ready = 1;
    return 1;
}
static int packet_decode(struct opus_stream *o, int last, const int16_t **out, uint32_t *rate)
{
    uint32_t n = o->packet_n;
    o->packet_n = 0;
    if (!o->headers) {
        const uint8_t *p = o->packet;
        if (n < 19 || memcmp(p, "OpusHead", 8) || p[8] > 15 || p[9] < 1 || p[9] > 2 || p[18]) { o->bad = 1; return ENC_AGAIN; }
        o->channels = p[9]; o->skip = p[10] | (uint32_t)p[11] << 8;
        if (opus_decoder_init(o->decoder, 48000, o->channels) != OPUS_OK) { o->bad = 1; return ENC_AGAIN; }
        int gain = (int16_t)(p[16] | (unsigned)p[17] << 8);
        opus_decoder_ctl(o->decoder, OPUS_SET_GAIN(gain));
        o->headers = 1; return ENC_AGAIN;
    }
    if (o->headers == 1) {
        if (n < 16 || memcmp(o->packet, "OpusTags", 8)) o->bad = 1;
        else o->headers = 2;
        return ENC_AGAIN;
    }
    int frames = opus_decode(o->decoder, o->packet, (opus_int32)n, o->pcm, 5760, 0);
    if (frames <= 0) return ENC_AGAIN;
    uint32_t count = (uint32_t)frames;
    if (last && (o->page[5] & 4) && !o->seeked) {
        uint64_t end = u64(o->page + 6);
        if (end != UINT64_MAX && end < o->decoded + count) count = end > o->decoded ? (uint32_t)(end - o->decoded) : 0;
    }
    o->decoded += (uint32_t)frames;
    uint32_t skip = o->skip < count ? o->skip : count;
    o->skip -= skip; count -= skip;
    if (!count) return ENC_AGAIN;
    if (o->channels == 1) {
        if (skip) memmove(o->pcm, o->pcm + skip, count * 2);
        for (uint32_t k = count; k--;) o->pcm[2 * k] = o->pcm[2 * k + 1] = o->pcm[k];
    } else if (skip) memmove(o->pcm, o->pcm + 2 * skip, count * 4);
    *out = o->pcm; *rate = 48000;
    return (int)count;
}
int opus_stream_decode(struct opus_stream *o, struct enc_src *s, const int16_t **out, uint32_t *rate)
{
    if (!o || !s->size) return ENC_DONE;
    if (o->bad || o->eos) { s->head = s->limit; return s->final ? ENC_DONE : ENC_MORE; }
    uint64_t before = s->head;
    // Bound framing work per call even for malicious zero-length segments/pages.
    for (int work = 0; work < 512; work++) {
        int r = page_read(o, s);
        if (!r) return s->final ? ENC_DONE : s->head != before ? ENC_AGAIN : ENC_MORE;
        if (r < 0) { if (s->head == s->limit) return s->final ? ENC_DONE : ENC_AGAIN; continue; }
        while (o->segment < o->page[26]) {
            uint32_t len = o->page[27 + o->segment++];
            if (!o->discard && len <= OG_PACKET_MAX - o->packet_n) {
                memcpy(o->packet + o->packet_n, o->page + o->payload, len); o->packet_n += len;
            } else { o->packet_n = 0; o->discard = 1; }
            o->payload += len;
            if (len == 255) continue;
            if (o->discard) { o->discard = 0; continue; }
            int last = 1;
            for (uint32_t k = o->segment; k < o->page[26]; k++) if (o->page[27 + k] < 255) { last = 0; break; }
            int n = packet_decode(o, last, out, rate);
            if (n > 0 || o->bad) return n;
        }
        o->eos = (o->page[5] & 4) != 0;
        o->have = o->ready = 0; o->need = 27;
        if (o->eos) return ENC_DONE;
    }
    return ENC_AGAIN;
}
int opus_stream_snapshot(const struct opus_stream *o,int (*put)(const void *,uint64_t))
{
    if(!o||!o->decoder)return -1;
    struct opus_stream *copy=malloc(sizeof *copy);
    if(!copy)return -1;
    *copy=*o;copy->decoder=0;
    uint32_t h[3]={0x4f505331u,sizeof *copy,(uint32_t)opus_decoder_get_size(2)};
    int r=put(h,sizeof h)||put(copy,sizeof *copy)||put(o->decoder,h[2]);
    free(copy);return r?-1:0;
}
struct opus_stream *opus_stream_restore(int (*get)(void *,uint64_t))
{
    uint32_t h[3];
    if(get(h,sizeof h)||h[0]!=0x4f505331u||h[1]!=sizeof(struct opus_stream)||h[2]!=(uint32_t)opus_decoder_get_size(2))return 0;
    struct opus_stream *o=opus_stream_new();if(!o)return 0;
    OpusDecoder *decoder=o->decoder;
    if(get(o,sizeof *o)||o->decoder){o->decoder=decoder;opus_stream_free(o);return 0;}
    o->decoder=decoder;
    if(o->have>OG_PAGE_MAX||o->need<27||o->need>OG_PAGE_MAX||o->have>o->need||o->packet_n>OG_PACKET_MAX||
       o->headers<0||o->headers>2||(o->headers?(o->channels<1||o->channels>2):o->channels!=0)||
       (unsigned)o->ready>1||(unsigned)o->selected>1||(unsigned)o->discard>1||(unsigned)o->bad>1||(unsigned)o->seeked>1||(unsigned)o->eos>1||
       o->skip>65535||o->decoded>UINT64_MAX-5760||
       (o->ready&&(o->have!=o->need||o->payload>o->need||o->segment>o->page[26])))goto bad;
    int channels=o->headers?o->channels:2;
    if(opus_decoder_init(decoder,48000,channels)!=OPUS_OK)goto bad;
    // libopus1.6.1's contiguous decoder state starts with CELT/SILK offsets,
    // channel count and sample rate. Validate these and the immutable CELT
    // mode pointer against a fresh instance before using restored state.
    int expected[4],actual[4];void *mode;
    memcpy(expected,decoder,sizeof expected);
    if(expected[0]<0||(uint32_t)expected[0]>h[2]-sizeof(void *))goto bad;
    memcpy(&mode,(uint8_t *)decoder+expected[0],sizeof mode);
    if(get(decoder,h[2]))goto bad;
    memcpy(actual,decoder,sizeof actual);
    void *restored_mode=0;
    if(memcmp(expected,actual,sizeof actual))goto bad;
    memcpy(&restored_mode,(uint8_t *)decoder+expected[0],sizeof restored_mode);
    if(restored_mode!=mode)goto bad;
    return o;
bad:
    opus_stream_free(o);return 0;
}

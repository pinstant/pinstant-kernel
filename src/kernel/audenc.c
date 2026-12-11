// audenc.c - decoders for programs' encoded audio streams (audenc.h).
//
// The program's ring holds compressed bytes; audio.c hands each call the
// part that may be used (up to a track marker or what is written so far).
// Every decoder copies what it reads into its own buffer first, so a
// program changing its ring meanwhile only garbles its own audio. Output is
// always stereo s16 (mono doubled; more channels: the first two).
//
//   MP3   minimp3 (CC0). Gapless: the LAME / Xing tag's encoder delay and
//         padding are cut (exact, as LAME and iTunes write them).
//   FLAC  dr_flac (public domain / MIT-0). Metadata blocks (pictures too)
//         are skipped here as they arrive, so they may be bigger than the
//         ring; dr_flac sees "fLaC" + STREAMINFO + frames. Exact.
//   AAC   faad2 (GPL-2.0+, USE_AAC), ADTS frames. No delay info in ADTS.
//   Vorbis stb_vorbis pushdata (public domain / MIT), Ogg. The last page's
//         end trim (granule position) is not applied.
// After a flush (seek) MP3 / AAC / Vorbis resync by themselves; FLAC looks
// for the next frame sync code and lets dr_flac's CRC-8 check confirm it.
// Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#include "audenc.h"
#include "opus_stream.h"
#include "codec_state.h"
#include "../codec/codec_vorbis_state.h"
#include "pin_abi.h"
#include <stdlib.h>
#include <string.h>

#include "../codec/minimp3.h"
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_WCHAR
#include "../codec/dr_flac.h"
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PULLDATA_API
#include "../codec/stb_vorbis.c"
#ifndef USE_AAC
#define USE_AAC 0
#endif
#if USE_AAC
#include "neaacdec.h"
#include "../codec/codec_aac_state.h"
#endif

int mp3_vbrtag(const uint8_t *frame, int frame_size, uint32_t *frames, int *delay, int *padding);
int mp3_frame_samples(const uint8_t *hdr);

#define LIN      (72 * 1024)                // a linear copy of the input (a whole Ogg page fits)
#define VB_ARENA (384 * 1024)               // stb_vorbis's memory (no malloc)

enum { FL_SIG, FL_META, FL_FRAMES, FL_SYNC };

struct enc {
    struct opus_stream *opus;
    uint32_t fmt;
    uint64_t skip;                          // bytes to drop as they arrive (ID3v2, FLAC metadata)
    int16_t  out[ENC_MAX_FRAMES * 2];
    uint8_t  lin[LIN];
    // MP3
    mp3dec_t mp3;
    int      mp3_first, mp3_bounded;
    uint64_t mp3_skip, mp3_left;            // samples (per channel)
    // FLAC
    drflac  *fl;
    int      fl_st, fl_info;
    uint8_t  fl_hdr[42];                    // "fLaC" + STREAMINFO (last), what dr_flac reads first
    uint32_t fl_pos, fl_need;
    struct enc_src *fl_src;
    // Vorbis
    stb_vorbis *vb;
    char    *vb_mem;
#if USE_AAC
    NeAACDecHandle aac;
    int      aac_ok;
#endif
};

int enc_supported(uint32_t f)
{
    return f == PIN_AUDIO_ENC_MP3 || f == PIN_AUDIO_ENC_FLAC || f == PIN_AUDIO_ENC_VORBIS ||
           (USE_AAC && f == PIN_AUDIO_ENC_AAC) || f == PIN_AUDIO_ENC_OPUS;
}

// ---- helpers -------------------------------------------------------------
static uint32_t peek(const struct enc_src *s, uint8_t *d, uint32_t n)
{
    uint64_t av = s->limit - s->head;
    if (n > av) n = (uint32_t)av;
    uint32_t at = (uint32_t)(s->head % s->size), first = s->size - at < n ? s->size - at : n;
    memcpy(d, s->ring + at, first);
    memcpy(d + first, s->ring, n - first);
    return n;
}

static uint32_t stereo(struct enc *e, const int16_t *in, uint32_t frames, int ch)
{
    if (frames > ENC_MAX_FRAMES) frames = ENC_MAX_FRAMES;
    for (uint32_t i = 0; i < frames; i++) {
        e->out[2 * i] = in[(size_t)i * ch];
        e->out[2 * i + 1] = in[(size_t)i * ch + (ch > 1)];
    }
    return frames;
}

// An ID3v2 tag at the start of a track: its size, or 0.
static uint64_t id3_size(const uint8_t *b, uint32_t n)
{
    if (n < 10 || b[0] != 'I' || b[1] != 'D' || b[2] != '3') return 0;
    if ((b[6] | b[7] | b[8] | b[9]) & 0x80) return 0;
    return 10 + ((uint64_t)b[6] << 21 | (uint64_t)b[7] << 14 | (uint64_t)b[8] << 7 | b[9]) + ((b[5] & 0x10) ? 10 : 0);
}

// ---- MP3 -------------------------------------------------------------------
static int dec_mp3(struct enc *e, struct enc_src *s, const int16_t **out, uint32_t *rate)
{
    const uint32_t want = 16384;
    uint32_t n = peek(s, e->lin, want);
    if (!n) return s->final ? ENC_DONE : ENC_MORE;
    if (e->mp3_first) {
        if (n < 10 && !s->final) return ENC_MORE;
        uint64_t t = id3_size(e->lin, n);
        if (t) { e->skip = t; return ENC_AGAIN; }
    }
    mp3dec_frame_info_t fi;
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    int smp = mp3dec_decode_frame(&e->mp3, e->lin, (int)n, pcm, &fi);
    if (!fi.frame_bytes) {
        if (s->final) { s->head = s->limit; return ENC_DONE; }
        if (n == want || n >= s->size) { s->head += n > 2048 ? n - 2048 : n; return ENC_AGAIN; }   // 16 KB (or a full ring) without a frame: junk
        return ENC_MORE;
    }
    if (e->mp3_first && smp > 0) {
        e->mp3_first = 0;
        const uint8_t *fr = e->lin + fi.frame_offset;
        uint32_t frames = 0;
        int delay = 0, pad = 0;
        int t = mp3_vbrtag(fr, fi.frame_bytes - fi.frame_offset, &frames, &delay, &pad);
        if (t) {                                                     // the tag's frame plays nothing
            if (t > 0) {
                uint64_t tot = (uint64_t)frames * (uint64_t)mp3_frame_samples(fr);
                uint64_t d = delay > 0 ? (uint64_t)delay : 0, p = pad > 0 ? (uint64_t)pad : 0;
                e->mp3_skip = d;
                if (tot > d + p) { e->mp3_left = tot - d - p; e->mp3_bounded = 1; }
            }
            s->head += (uint64_t)fi.frame_bytes;
            return ENC_AGAIN;
        }
    }
    s->head += (uint64_t)fi.frame_bytes;
    if (smp <= 0) return ENC_AGAIN;
    uint32_t cnt = (uint32_t)smp, first = 0;
    if (e->mp3_skip) {
        uint32_t k = e->mp3_skip < cnt ? (uint32_t)e->mp3_skip : cnt;
        first = k; cnt -= k; e->mp3_skip -= k;
    }
    if (e->mp3_bounded) {
        if (cnt > e->mp3_left) cnt = (uint32_t)e->mp3_left;
        e->mp3_left -= cnt;
    }
    if (!cnt) return ENC_AGAIN;
    *rate = (uint32_t)fi.hz;
    *out = e->out;
    return (int)stereo(e, pcm + (size_t)first * fi.channels, cnt, fi.channels);
}

// ---- FLAC ------------------------------------------------------------------
static size_t fl_read(void *u, void *buf, size_t n)
{
    struct enc *e = u;
    uint8_t *b = buf;
    size_t got = 0;
    while (e->fl_pos < sizeof e->fl_hdr && got < n) b[got++] = e->fl_hdr[e->fl_pos++];
    if (got < n && e->fl_src) {
        uint32_t k = peek(e->fl_src, b + got, (uint32_t)(n - got > 0x40000000 ? 0x40000000 : n - got));
        e->fl_src->head += k;
        got += k;
    }
    return got;
}
static drflac_bool32 fl_seek(void *u, int off, drflac_seek_origin o)
{
    struct enc *e = u;
    struct enc_src *s = e->fl_src;
    if (o != DRFLAC_SEEK_CUR || off < 0 || !s || e->fl_pos < sizeof e->fl_hdr) return DRFLAC_FALSE;
    if ((uint64_t)off > s->limit - s->head) return DRFLAC_FALSE;
    s->head += (uint64_t)off;
    return DRFLAC_TRUE;
}
static void *fl_alloc(size_t n,void *u){(void)u;return pin_codec_alloc(n);}
static void *fl_realloc(void *p,size_t n,void *u){(void)u;return pin_codec_realloc(p,n);}
static void fl_free(void *p,void *u){(void)u;pin_codec_free(p);}
static const drflac_allocation_callbacks fl_allocator={0,fl_alloc,fl_realloc,fl_free};

static int dec_flac(struct enc *e, struct enc_src *s, const int16_t **out, uint32_t *rate)
{
    uint64_t av = s->limit - s->head;
    uint8_t *b = e->lin;
    switch (e->fl_st) {
    case FL_SIG: {
        uint32_t n = peek(s, b, 10);
        if (n < 10 && !s->final) return ENC_MORE;
        uint64_t t = id3_size(b, n);
        if (t) { e->skip = t; return ENC_AGAIN; }
        if (n >= 4 && !memcmp(b, "fLaC", 4)) { s->head += 4; e->fl_st = FL_META; return ENC_AGAIN; }
        if (s->final) { s->head = s->limit; return ENC_DONE; }
        e->fl_st = FL_SYNC;                                          // no header: find a frame
        return ENC_AGAIN;
    }
    case FL_META: {
        uint32_t n = peek(s, b, 38);
        if (n < 4) { if (!s->final) return ENC_MORE; s->head = s->limit; return ENC_DONE; }
        int last = b[0] & 0x80, type = b[0] & 0x7f;
        uint32_t len = (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
        if (type == 0) {
            if (len != 34) { s->head = s->final ? s->limit : s->head + 4 + len; return s->final ? ENC_DONE : ENC_AGAIN; }
            if (n < 38) { if (!s->final) return ENC_MORE; s->head = s->limit; return ENC_DONE; }
            memcpy(e->fl_hdr, "fLaC", 4);
            e->fl_hdr[4] = 0x80; e->fl_hdr[5] = 0; e->fl_hdr[6] = 0; e->fl_hdr[7] = 34;
            memcpy(e->fl_hdr + 8, b + 4, 34);
            e->fl_hdr[8 + 13] &= 0xF0;                                // total samples: unknown (we may seek)
            e->fl_hdr[8 + 14] = e->fl_hdr[8 + 15] = e->fl_hdr[8 + 16] = e->fl_hdr[8 + 17] = 0;
            uint32_t maxf = (uint32_t)b[4 + 7] << 16 | (uint32_t)b[4 + 8] << 8 | b[4 + 9];
            e->fl_need = (maxf ? 2 * maxf : 64 * 1024) + 8192;
            if (e->fl_need < 32 * 1024) e->fl_need = 32 * 1024;
            e->fl_info = 1;
            s->head += 38;
        } else {
            s->head += 4;
            e->skip = len;
        }
        if (last) e->fl_st = e->fl_info ? FL_FRAMES : FL_SYNC;
        return ENC_AGAIN;
    }
    case FL_SYNC: {
        if (!e->fl_info) {                                          // nothing to decode with
            s->head = s->final ? s->limit : s->head + av;
            return s->final ? ENC_DONE : ENC_MORE;
        }
        uint32_t n = peek(s, b, 16384);
        for (uint32_t k = 0; k + 1 < n; k++)
            if (b[k] == 0xFF && (b[k + 1] & 0xFE) == 0xF8) { s->head += k; e->fl_st = FL_FRAMES; return ENC_AGAIN; }
        if (s->final) { s->head = s->limit; return ENC_DONE; }
        if (n > 1) s->head += n - 1;
        return ENC_MORE;
    }
    default: break;
    }
    // FL_FRAMES
    if (!av && s->final && !e->fl) return ENC_DONE;                  // (an open dr_flac may still hold a frame in its cache)
    uint64_t need = e->fl_need < s->size / 4 * 3 ? e->fl_need : s->size / 4 * 3;
    if (!s->final && av < need) return ENC_MORE;                      // a whole frame (+ dr_flac's cache) is there
    int opened = 0;
    uint64_t at = s->head;
    e->fl_src = s;
    if (!e->fl) {
        e->fl_pos = 0;
        e->fl = drflac_open(fl_read, fl_seek, 0, e, &fl_allocator);
        opened = 1;
    }
    uint64_t got = 0;
    int ch = 0;
    if (e->fl) {
        ch = e->fl->channels;
        uint32_t want = ENC_MAX_FRAMES;
        if ((uint64_t)want * (uint32_t)ch * 2 > LIN) want = LIN / ((uint32_t)ch * 2);
        got = drflac_read_pcm_frames_s16(e->fl, want, (drflac_int16 *)(void *)b);
    }
    e->fl_src = 0;
    if (!got) {
        if (e->fl) { drflac_close(e->fl); e->fl = 0; }
        if (s->final) { s->head = s->limit; return ENC_DONE; }
        if (opened) s->head = at + 1;                               // not a frame after all: look on
        e->fl_st = FL_SYNC;
        return ENC_AGAIN;
    }
    *rate = e->fl->sampleRate;
    *out = e->out;
    return (int)stereo(e, (const int16_t *)(const void *)b, (uint32_t)got, ch);
}

// ---- Vorbis ----------------------------------------------------------------
static int dec_vorbis(struct enc *e, struct enc_src *s, const int16_t **out, uint32_t *rate)
{
    uint64_t av = s->limit - s->head;
    if (!av) return s->final ? ENC_DONE : ENC_MORE;
    if (!e->vb) {
        uint32_t n = peek(s, e->lin, LIN);
        int used = 0, err = 0;
        stb_vorbis_alloc a = { e->vb_mem, VB_ARENA };
        e->vb = stb_vorbis_open_pushdata(e->lin, (int)n, &used, &err, &a);
        if (!e->vb) {
            if (err == VORBIS_need_more_data && !s->final && n < LIN && av < s->size) return ENC_MORE;
            s->head = s->final ? s->limit : s->head + n;            // not Vorbis (or too big): drop it
            return s->final ? ENC_DONE : ENC_AGAIN;
        }
        s->head += (uint64_t)used;
        return ENC_AGAIN;
    }
    int ch = 0, samples = 0;
    float **pcm = 0;
    uint32_t n = peek(s, e->lin, 16384);
    int used = stb_vorbis_decode_frame_pushdata(e->vb, e->lin, (int)n, &ch, &pcm, &samples);
    if (!used && n < av) {
        n = peek(s, e->lin, LIN);
        used = stb_vorbis_decode_frame_pushdata(e->vb, e->lin, (int)n, &ch, &pcm, &samples);
    }
    if (!used) {
        if (s->final) { s->head = s->limit; return ENC_DONE; }
        if (n == LIN || av >= s->size) { s->head += n; return ENC_AGAIN; }   // more than a page, or a full ring: junk
        return ENC_MORE;
    }
    s->head += (uint64_t)used;
    if (samples <= 0 || ch <= 0) return ENC_AGAIN;
    uint32_t f = samples > ENC_MAX_FRAMES ? ENC_MAX_FRAMES : (uint32_t)samples;
    for (uint32_t i = 0; i < f; i++)
        for (int c = 0; c < 2; c++) {
            float x = pcm[ch > 1 ? c : 0][i] * 32767.0f;
            e->out[2 * i + c] = (int16_t)(x >= 32767.0f ? 32767 : x <= -32768.0f ? -32768 : (int)x);
        }
    *rate = stb_vorbis_get_info(e->vb).sample_rate;
    *out = e->out;
    return (int)f;
}

// ---- AAC (ADTS) --------------------------------------------------------------
#if USE_AAC
static void aac_open(struct enc *e)
{
    e->aac = NeAACDecOpen();
    e->aac_ok = 0;
    if (!e->aac) return;
    NeAACDecConfigurationPtr c = NeAACDecGetCurrentConfiguration(e->aac);
    c->outputFormat = FAAD_FMT_16BIT;
    c->downMatrix = 1;
    c->defObjectType = LC;
    NeAACDecSetConfiguration(e->aac, c);
}
static int dec_aac(struct enc *e, struct enc_src *s, const int16_t **out, uint32_t *rate)
{
    if (!e->aac) { s->head = s->limit; return s->final ? ENC_DONE : ENC_MORE; }
    uint32_t n = peek(s, e->lin, 8192);
    if (!n) return s->final ? ENC_DONE : ENC_MORE;
    uint8_t *b = e->lin;
    uint32_t k = 0;
    while (k + 1 < n && !(b[k] == 0xFF && (b[k + 1] & 0xF6) == 0xF0)) k++;
    if (k + 1 >= n) {
        if (s->final) { s->head = s->limit; return ENC_DONE; }
        if (n > 1) s->head += n - 1;
        return ENC_MORE;
    }
    if (k) { s->head += k; return ENC_AGAIN; }
    if (n < 7) { if (s->final) { s->head = s->limit; return ENC_DONE; } return ENC_MORE; }
    uint32_t flen = ((uint32_t)(b[3] & 3) << 11) | ((uint32_t)b[4] << 3) | (b[5] >> 5);
    if (flen < 7) { s->head += 1; return ENC_AGAIN; }
    if (n < flen) {
        if (s->final) { s->head = s->limit; return ENC_DONE; }
        if (n >= s->size || n == 8192) { s->head += 1; return ENC_AGAIN; }  // can't be a frame: resync
        return ENC_MORE;
    }
    if (!e->aac_ok) {
        unsigned long r = 0;
        unsigned char c = 0;
        long x = NeAACDecInit(e->aac, b, n, &r, &c);
        if (x < 0) { s->head += 1; return ENC_AGAIN; }
        e->aac_ok = 1;
        s->head += (uint64_t)x;
        return ENC_AGAIN;
    }
    NeAACDecFrameInfo fi;
    memset(&fi, 0, sizeof fi);
    void *pcm = NeAACDecDecode(e->aac, &fi, b, flen);
    if (fi.error) { s->head += 1; return ENC_AGAIN; }
    s->head += fi.bytesconsumed ? fi.bytesconsumed : flen;
    if (!pcm || !fi.samples || !fi.channels) return ENC_AGAIN;
    *rate = (uint32_t)fi.samplerate;
    *out = e->out;
    return (int)stereo(e, pcm, (uint32_t)(fi.samples / fi.channels), fi.channels);
}
#endif

// ---- the interface -----------------------------------------------------------
struct enc *enc_new(uint32_t format)
{
    if (!enc_supported(format)) return 0;
    struct enc *e = calloc(1, sizeof *e);
    if (!e) return 0;
    e->fmt = format;
    if (format == PIN_AUDIO_ENC_OPUS && !(e->opus = opus_stream_new())) { free(e); return 0; }
    if (format == PIN_AUDIO_ENC_VORBIS && !(e->vb_mem = pin_codec_alloc(VB_ARENA))) { free(e); return 0; }
#if USE_AAC
    if (format == PIN_AUDIO_ENC_AAC) { aac_open(e); if (!e->aac) { free(e); return 0; } }
#endif
    enc_track(e);
    return e;
}

void enc_track(struct enc *e)
{
    if (e->opus) opus_stream_reset(e->opus, 0);
    e->skip = 0;
    mp3dec_init(&e->mp3);
    e->mp3_first = 1; e->mp3_bounded = 0; e->mp3_skip = e->mp3_left = 0;
    if (e->fl) { drflac_close(e->fl); e->fl = 0; }
    e->fl_st = FL_SIG; e->fl_info = 0;
    if (e->vb) { stb_vorbis_close(e->vb); e->vb = 0; }
#if USE_AAC
    if (e->fmt == PIN_AUDIO_ENC_AAC) { if (e->aac) NeAACDecClose(e->aac); aac_open(e); }
#endif
}

void enc_seek(struct enc *e)
{
    if (e->opus) opus_stream_reset(e->opus, 1);
    e->skip = 0;
    mp3dec_init(&e->mp3);
    e->mp3_first = 0; e->mp3_bounded = 0; e->mp3_skip = 0;          // (a seek: the end trim is lost)
    if (e->fl) { drflac_close(e->fl); e->fl = 0; }
    e->fl_st = e->fl_info ? FL_SYNC : FL_SIG;
    if (e->vb) stb_vorbis_flush_pushdata(e->vb);
#if USE_AAC
    if (e->aac && e->aac_ok) NeAACDecPostSeekReset(e->aac, 0);
#endif
}

void enc_free(struct enc *e)
{
    if (!e) return;
    opus_stream_free(e->opus);
    if (e->fl) drflac_close(e->fl);
    if (e->vb) stb_vorbis_close(e->vb);
#if USE_AAC
    if (e->aac) NeAACDecClose(e->aac);
#endif
    pin_codec_free(e->vb_mem);
    free(e);
}

int enc_decode(struct enc *e, struct enc_src *s, const int16_t **out, uint32_t *rate)
{
    if (e->skip) {
        uint64_t av = s->limit - s->head, k = e->skip < av ? e->skip : av;
        s->head += k;
        e->skip -= k;
        if (e->skip) { if (s->final) { e->skip = 0; return ENC_DONE; } return ENC_MORE; }
        return ENC_AGAIN;
    }
    switch (e->fmt) {
    case PIN_AUDIO_ENC_OPUS: return opus_stream_decode(e->opus, s, out, rate);
    case PIN_AUDIO_ENC_MP3:    return dec_mp3(e, s, out, rate);
    case PIN_AUDIO_ENC_FLAC:   return dec_flac(e, s, out, rate);
    case PIN_AUDIO_ENC_VORBIS: return dec_vorbis(e, s, out, rate);
#if USE_AAC
    case PIN_AUDIO_ENC_AAC:    return dec_aac(e, s, out, rate);
#endif
    default: s->head = s->limit; return s->final ? ENC_DONE : ENC_MORE;
    }
}

// Suspend already rejects a different kernel SHA256. Keep an inner layout/
// image guard too, and relocate only declared dynamic fields. Static codec
// tables remain valid on the matching fixed-address kernel image.
const uint8_t *suspend_kernel_hash(void) __attribute__((weak));
static void enc_build_guard(uint8_t out[32])
{
    if(suspend_kernel_hash){memcpy(out,suspend_kernel_hash(),32);return;}
    memset(out,0,32); // host harness: build stamp plus code anchor rejects another executable/ASLR image
    static const char stamp[]=__DATE__ " " __TIME__;
    memcpy(out,stamp,sizeof stamp<24?sizeof stamp:24);
    uintptr_t anchor=(uintptr_t)enc_decode;memcpy(out+24,&anchor,sizeof anchor);
}
enum { FLAC_STATE_ROOT=201,FLAC_STATE_BUFFER=202 };
static int fl_rebase(struct codec_graph *g,void *field)
{
    void *p;memcpy(&p,field,sizeof p);if(!p)return 0;
    uintptr_t a=(uintptr_t)p;
    for(unsigned k=0;k<codec_graph_count(g);k++){
        uintptr_t b=(uintptr_t)codec_graph_data(g,k,1);uint32_t n=codec_graph_size(g,k);
        if(a>=b&&a-b<n)return codec_graph_rebase(g,field,k,1);
    }
    return -1;
}
static int fl_graph_walk(struct codec_graph *g,struct enc *owner)
{
    if(codec_graph_type(g,0)!=FLAC_STATE_ROOT)return -1;
    drflac *f=codec_graph_data(g,0,sizeof *f);if(!f)return -1;
    if(f->container!=drflac_container_native||f->channels<1||f->channels>8||f->_oggbs||f->memoryStream.data)return -1;
    codec_graph_follow(g,&f->pDecodedSamplesAllocation,FLAC_STATE_BUFFER,1);
    if(codec_graph_count(g)>2)return -1;
    if(fl_rebase(g,&f->decodedSamples.pS32)||fl_rebase(g,&f->pSeekpoints))return -1;
    for(int k=0;k<8;k++)if(fl_rebase(g,&f->currentFLACFrame.subframes[k].samples.pS32))return -1;
    f->onMeta=0;f->pUserDataMD=0;f->allocationCallbacks=fl_allocator;
    f->bs.onRead=fl_read;f->bs.onSeek=fl_seek;f->bs.onTell=0;f->bs.pUserData=owner;
    return codec_graph_check(g);
}
struct enc_state_header {uint32_t magic,version,bytes,format,part,vb_offset;uint8_t build[32];};
int enc_snapshot(const struct enc *e,int (*put)(const void *,uint64_t))
{
    if(!e||!enc_supported(e->fmt)||e->fl_src)return -1;
    struct enc_state_header h={0x45435331u,1,sizeof *e,e->fmt,0,0,{0}};
    enc_build_guard(h.build);
    struct codec_graph *g=0;
    if(e->fmt==PIN_AUDIO_ENC_FLAC&&e->fl){
        h.part=1;g=codec_graph_new();size_t bytes=pin_codec_size(e->fl);
        if(!g||bytes>UINT32_MAX||codec_graph_add(g,e->fl,(uint32_t)bytes,FLAC_STATE_ROOT)<0||fl_graph_walk(g,(struct enc *)e))goto bad;
    }else if(e->fmt==PIN_AUDIO_ENC_VORBIS&&e->vb){
        uintptr_t off=(uintptr_t)e->vb-(uintptr_t)e->vb_mem;
        if(off>=VB_ARENA)goto bad;
        h.part=2;h.vb_offset=(uint32_t)off;g=codec_graph_new();
        if(!g||codec_graph_add(g,e->vb_mem,VB_ARENA,VORBIS_ARENA_NODE)!=0||
           codec_graph_add(g,(void *)e->lin,LIN,VORBIS_INPUT_NODE)!=1||codec_vorbis_graph_walk(g,h.vb_offset))goto bad;
#if USE_AAC
    }else if(e->fmt==PIN_AUDIO_ENC_AAC){
        h.part=3;g=codec_aac_graph(e->aac);if(!g)goto bad;
#endif
    }else if(e->fmt==PIN_AUDIO_ENC_OPUS){h.part=4;if(!e->opus)goto bad;}
    struct enc *copy=malloc(sizeof *copy);if(!copy)goto bad;
    *copy=*e;copy->opus=0;copy->fl=0;copy->fl_src=0;copy->vb=0;copy->vb_mem=0;
#if USE_AAC
    copy->aac=0;
#endif
    int r=put(&h,sizeof h)||put(copy,sizeof *copy);
    free(copy);
    if(!r&&g)r=codec_graph_save(g,put);
    if(!r&&h.part==4)r=opus_stream_snapshot(e->opus,put);
    codec_graph_delete(g);return r?-1:0;
bad:
    codec_graph_delete(g);return -1;
}
struct enc *enc_restore(int (*get)(void *,uint64_t))
{
    struct enc_state_header h;uint8_t build[32];enc_build_guard(build);
    if(get(&h,sizeof h)||h.magic!=0x45435331u||h.version!=1||h.bytes!=sizeof(struct enc)||!enc_supported(h.format)||
       memcmp(h.build,build,32)||h.part>4||
       (h.part==1&&h.format!=PIN_AUDIO_ENC_FLAC)||(h.part==2&&h.format!=PIN_AUDIO_ENC_VORBIS)||
       (h.part==3&&h.format!=PIN_AUDIO_ENC_AAC)||(h.part==4&&h.format!=PIN_AUDIO_ENC_OPUS)||
       (h.format==PIN_AUDIO_ENC_AAC&&h.part!=3)||(h.format==PIN_AUDIO_ENC_OPUS&&h.part!=4))return 0;
    struct enc *e=calloc(1,sizeof *e);if(!e)return 0;
    if(get(e,sizeof *e)||e->fmt!=h.format||e->opus||e->fl||e->fl_src||e->vb||e->vb_mem
#if USE_AAC
       ||e->aac
#endif
       ){free(e);return 0;}
    struct codec_graph *g=0;
    if(h.part==1){
        g=codec_graph_load(get);if(!g||fl_graph_walk(g,e))goto bad;
        e->fl=codec_graph_data(g,0,sizeof(drflac));codec_graph_release(g);g=0;
    }else if(h.part==2){
        g=codec_graph_load(get);
        if(!g||codec_graph_count(g)!=2||codec_graph_type(g,0)!=VORBIS_ARENA_NODE||
           codec_graph_size(g,0)!=VB_ARENA||codec_graph_type(g,1)!=VORBIS_INPUT_NODE||
           codec_graph_size(g,1)!=LIN||codec_graph_bind_external(g,1,e->lin,LIN)||codec_vorbis_graph_walk(g,h.vb_offset))goto bad;
        e->vb_mem=codec_graph_data(g,0,VB_ARENA);if(!e->vb_mem)goto bad;
        e->vb=(stb_vorbis *)(e->vb_mem+h.vb_offset);codec_graph_release(g);g=0;
#if USE_AAC
    }else if(h.part==3){
        g=codec_graph_load(get);if(!g||codec_aac_graph_walk(g))goto bad;
        e->aac=codec_graph_data(g,0,1);codec_graph_release(g);g=0;
#endif
    }else if(h.part==4){e->opus=opus_stream_restore(get);if(!e->opus)goto bad;}
    else if(e->fmt==PIN_AUDIO_ENC_VORBIS){e->vb_mem=pin_codec_alloc(VB_ARENA);if(!e->vb_mem)goto bad;}
    return e;
bad:
    // Before release, graph blocks still belong to the graph, not the decoder.
    codec_graph_delete(g);enc_free(e);return 0;
}

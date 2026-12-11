// aacdec.c - AAC decoding for programs (ABI rc10 entries 123..126). Agent E.
//
// The user's decision (2026-12-06): AAC is decoded by faad2 inside the OS,
// behind these calls, so apps of any licence use it without linking GPL code.
// faad2 2.11.4 lives in src/faad2 (GPL-2.0-or-later, upstream sources
// unchanged; build flags in build.sh). AAC patent pools may apply to
// distribution: docs/licence-audit.md section 6.
//
// Safety (the decoder runs in the kernel):
//   - one packet per call, at most PIN_AAC_MAX_PACKET bytes, copied into a
//     zero-padded kernel buffer before faad2 sees it;
//   - PCM is decoded into a kernel buffer of PIN_AAC_MAX_PCM_BYTES (faad2
//     checks the size before it writes) and copied out only when it fits the
//     caller's buffer; layouts that don't fit stereo after downmixing are
//     refused (PIN_E_NOTSUP);
//   - the AudioSpecificConfig is parsed and range-checked first;
//   - faad2 is host-fuzzed with ASan/UBSan (test/aac_host).
// Cost: one AAC-LC stereo frame is a few tens of microseconds on the A72,
// HE-AAC v2 a few hundred; the caller's time, not the kernel pump's.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "aacdec.h"
#include "pin_abi.h"
#include <stdlib.h>
#include <string.h>

#if USE_AAC
#include "neaacdec.h"

#ifndef AAC_HOST
void st_log(const char *fmt, ...);
#else
#define st_log(...) ((void)0)
#endif

#define AAC_SLOTS 8                  // system-wide; PIN_AAC_MAX_DECODERS per program
#define PKT_PAD   64                 // zero bytes after every packet

struct aac_slot {
    void          *owner;
    NeAACDecHandle d;
    uint32_t       gen, fmt;
    uint32_t       asc_len;
    uint8_t        asc[PIN_AAC_MAX_ASC];
    struct pin_aac_info info;
    uint8_t        pkt[PIN_AAC_MAX_PACKET + PKT_PAD];
    _Alignas(16) uint8_t pcm[PIN_AAC_MAX_PCM_BYTES];
};
static struct aac_slot *slots[AAC_SLOTS];
static uint32_t aac_gen;

static struct aac_slot *get(void *prog, int h)
{
    if (h < 0) return 0;
    unsigned i = (unsigned)h & 15u;
    if (i >= AAC_SLOTS) return 0;
    struct aac_slot *s = slots[i];
    if (!s || s->owner != prog || s->gen != ((unsigned)h >> 4)) return 0;
    return s;
}

// A fresh faad2 decoder for s->asc. 0 ok, else a PIN_E_*.
static int start(struct aac_slot *s)
{
    NeAACDecHandle d = NeAACDecOpen();
    if (!d) return PIN_E_NOMEM;
    NeAACDecConfigurationPtr c = NeAACDecGetCurrentConfiguration(d);
    c->defObjectType = LC;
    c->outputFormat = s->fmt == PIN_AAC_FMT_S16 ? FAAD_FMT_16BIT : FAAD_FMT_FLOAT;
    c->downMatrix = 1;                       // 5.1 -> stereo
    c->dontUpSampleImplicitSBR = 0;
    NeAACDecSetConfiguration(d, c);
    unsigned long rate = 0;
    unsigned char ch = 0;
    if (NeAACDecInit2(d, s->asc, s->asc_len, &rate, &ch) < 0 || rate == 0 || rate > 96000 || ch == 0) {
        NeAACDecClose(d);
        return PIN_E_INVAL;
    }
    s->d = d;
    s->info.sample_rate = (uint32_t)rate;
    s->info.channels = ch > 2 ? 2 : ch;      // after the downmix
    return 0;
}

int aac_abi_open(void *prog, const void *asc, uint32_t asc_len, uint32_t flags,
                 struct pin_aac_info *info)
{
    if (!asc || asc_len < 2 || asc_len > PIN_AAC_MAX_ASC || flags > PIN_AAC_FMT_S16) return PIN_E_INVAL;
    int mine = 0, free_i = -1;
    for (int i = 0; i < AAC_SLOTS; i++) {
        if (slots[i] && slots[i]->owner == prog) mine++;
        if (!slots[i] && free_i < 0) free_i = i;
    }
    if (mine >= PIN_AAC_MAX_DECODERS || free_i < 0) return PIN_E_NOMEM;

    uint8_t a[PIN_AAC_MAX_ASC];
    memcpy(a, asc, asc_len);
    mp4AudioSpecificConfig m;
    memset(&m, 0, sizeof m);
    if (NeAACDecAudioSpecificConfig(a, asc_len, &m) < 0) return PIN_E_INVAL;
    // Channel configurations beyond 5.1 (7: 7.1, 0: a PCE) don't downmix to stereo.
    if (m.channelsConfiguration == 0 || m.channelsConfiguration > 6) return PIN_E_NOTSUP;

    struct aac_slot *s = calloc(1, sizeof *s);
    if (!s) return PIN_E_NOMEM;
    s->owner = prog;
    s->fmt = flags;
    s->asc_len = asc_len;
    memcpy(s->asc, a, asc_len);
    s->info.object_type = m.objectTypeIndex;
    s->info.sbr = m.sbr_present_flag == 1;
    s->info.ps = m.ps_present_flag == 1;
    int r = start(s);
    if (r) { free(s); return r; }
    // Implicit SBR (rate <= 24 kHz) is upsampled to twice the rate: 2048 samples.
    s->info.frame_samples = (m.frameLengthFlag ? 960u : 1024u) *
                            (s->info.sample_rate > m.samplingFrequency ? 2u : 1u);
    if (++aac_gen >= (1u << 26)) aac_gen = 1;
    s->gen = aac_gen;
    slots[free_i] = s;
    if (info) *info = s->info;
    st_log("aac: open %d: type %u, %u Hz, %u ch%s%s", free_i, m.objectTypeIndex,
           s->info.sample_rate, s->info.channels, s->info.sbr ? ", SBR" : "", s->info.ps ? ", PS" : "");
    return (int)(s->gen << 4 | (unsigned)free_i);
}

int64_t aac_abi_decode(void *prog, int h, const void *pkt, uint32_t len,
                       void *pcm, uint32_t pcm_cap, struct pin_aac_frame *out)
{
    struct aac_slot *s = get(prog, h);
    if (!s) return PIN_E_BADF;
    if (!pkt || len == 0 || len > PIN_AAC_MAX_PACKET || !pcm) return PIN_E_INVAL;
    if (!s->d) {                                     // a failed reset: try again
        int r = start(s);
        if (r) return r;
    }
    memcpy(s->pkt, pkt, len);
    memset(s->pkt + len, 0, PKT_PAD);
    NeAACDecFrameInfo fi;
    memset(&fi, 0, sizeof fi);
    void *buf = s->pcm;
    NeAACDecDecode2(s->d, &fi, s->pkt, len, &buf, sizeof s->pcm);
    if (out) {
        memset(out, 0, sizeof *out);
        out->error = fi.error;
    }
    if (fi.error) {
        // 27: the frame has more channels than the stereo buffer holds.
        return fi.error == 27 ? PIN_E_NOTSUP : PIN_E_IO;
    }
    uint32_t ch = fi.channels;
    if (ch == 0 || ch > 2 || fi.samples % ch) return fi.samples ? PIN_E_NOTSUP : 0;
    uint32_t per_ch = (uint32_t)(fi.samples / ch);
    uint32_t bytes = (uint32_t)fi.samples * (s->fmt == PIN_AAC_FMT_S16 ? 2u : 4u);
    if (per_ch > PIN_AAC_MAX_SAMPLES || bytes > sizeof s->pcm) return PIN_E_IO;
    if (bytes > pcm_cap) return PIN_E_INVAL;          // ask for PIN_AAC_MAX_PCM_BYTES
    memcpy(pcm, s->pcm, bytes);
    if (out) {
        out->samples = per_ch;
        out->sample_rate = (uint32_t)fi.samplerate;
        out->channels = (uint8_t)ch;
        out->sbr = fi.sbr == 1 || fi.sbr == 2;
        out->ps = fi.ps;
    }
    return per_ch;
}

int aac_abi_reset(void *prog, int h)
{
    struct aac_slot *s = get(prog, h);
    if (!s) return PIN_E_BADF;
    // A full restart from the AudioSpecificConfig: no state survives a seek.
    if (s->d) NeAACDecClose(s->d);
    s->d = 0;
    return start(s);
}

int aac_abi_close(void *prog, int h)
{
    struct aac_slot *s = get(prog, h);
    if (!s) return PIN_E_BADF;
    if (s->d) NeAACDecClose(s->d);
    slots[(unsigned)h & 15u] = 0;
    free(s);
    return 0;
}

void aac_abi_release(void *prog)
{
    int n = 0;
    for (int i = 0; i < AAC_SLOTS; i++)
        if (slots[i] && slots[i]->owner == prog) {
            if (slots[i]->d) NeAACDecClose(slots[i]->d);
            free(slots[i]);
            slots[i] = 0;
            n++;
        }
    if (n) st_log("aac: closed %d decoder(s) left open", n);
}

#else   // kernels built without faad2 (USE_AAC=0)

int aac_abi_open(void *prog, const void *asc, uint32_t asc_len, uint32_t flags, struct pin_aac_info *info)
{ (void)prog; (void)asc; (void)asc_len; (void)flags; (void)info; return PIN_E_NOSYS; }
int64_t aac_abi_decode(void *prog, int h, const void *pkt, uint32_t len, void *pcm, uint32_t cap, struct pin_aac_frame *out)
{ (void)prog; (void)h; (void)pkt; (void)len; (void)pcm; (void)cap; (void)out; return PIN_E_NOSYS; }
int aac_abi_reset(void *prog, int h) { (void)prog; (void)h; return PIN_E_NOSYS; }
int aac_abi_close(void *prog, int h) { (void)prog; (void)h; return PIN_E_NOSYS; }
void aac_abi_release(void *prog) { (void)prog; }

#endif

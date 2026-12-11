// codecs.c - the third-party decoders behind encoded audio streams
// (src/kernel/audenc.c), built with warnings off (build.sh,
// group "codec"). Upstream files unchanged:
//   minimp3.h     lieff/minimp3 48e3a08 (CC0-1.0)
//   dr_flac.h     mackron/dr_libs dr_flac 0.13.5 (public domain / MIT-0)
//   stb_vorbis.c  nothings/stb stb_vorbis 1.25 (public domain / MIT): codec_vorbis.c
// Plus mp3_vbrtag(): minimp3_ex.h's mp3dec_check_vbrtag (CC0), which needs
// minimp3's internals. Agent H. SPDX-License-Identifier: GPL-2.0-or-later
// (this glue; the libraries keep their own terms, see above).
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

// Xing / Info / LAME tag of a track's first frame: 1 = a tag with a frame
// count (frames, encoder delay and padding in samples, decoder delay
// included), -1 = a tag without one, 0 = an audio frame.
int mp3_vbrtag(const uint8_t *frame, int frame_size, uint32_t *frames, int *delay, int *padding)
{
    static const char g_xing_tag[4] = { 'X', 'i', 'n', 'g' };
    static const char g_info_tag[4] = { 'I', 'n', 'f', 'o' };
    bs_t bs[1];
    L3_gr_info_t gr_info[4];
    size_t frame_size_u, tag_off;
    const uint8_t *tag;
    int flags;
    if (frame_size < (int)(HDR_SIZE + 8)) return 0;
    bs_init(bs, frame + HDR_SIZE, frame_size - HDR_SIZE);
    if (HDR_IS_CRC(frame)) get_bits(bs, 16);
    if (L3_read_side_info(bs, gr_info, frame) < 0) return 0;
    frame_size_u = (size_t)frame_size;
    tag_off = HDR_SIZE + bs->pos / 8;
    if (tag_off > frame_size_u || frame_size_u - tag_off < 8) return 0;
    tag = frame + tag_off;
    if (memcmp(g_xing_tag, tag, 4) && memcmp(g_info_tag, tag, 4)) return 0;
    flags = tag[7];
    if (!(flags & 1)) return -1;
    tag_off += 8;
    if (frame_size_u - tag_off < 4) return 0;
    tag = frame + tag_off;
    *frames = ((uint32_t)tag[0] << 24) | ((uint32_t)tag[1] << 16) | ((uint32_t)tag[2] << 8) | tag[3];
    tag_off += 4;
    if (flags & 2) { if (frame_size_u - tag_off < 4) return 0; tag_off += 4; }
    if (flags & 4) { if (frame_size_u - tag_off < 100) return 0; tag_off += 100; }
    if (flags & 8) { if (frame_size_u - tag_off < 4) return 0; tag_off += 4; }
    *delay = *padding = 0;
    if (frame_size_u - tag_off < 1) return 0;
    tag = frame + tag_off;
    if (*tag) {
        if (frame_size_u - tag_off <= 35) return 0;
        tag_off += 21;
        tag = frame + tag_off;
        *delay   = ((tag[0] << 4) | (tag[1] >> 4)) + (528 + 1);
        *padding = (((tag[1] & 0xF) << 8) | tag[2]) - (528 + 1);
    }
    return 1;
}
int mp3_frame_samples(const uint8_t *hdr) { return hdr_frame_samples(hdr); }

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_WCHAR
#include "dr_flac.h"

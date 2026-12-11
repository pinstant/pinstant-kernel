// still.h - the last-frame still of a suspended game: file layout, checks
// and the downscale. Pure: no hardware, no file system (liveview.c does the
// I/O); host-tested (test/still_host). docs/live-view.md.
// GPL-2.0-or-later. Agent D.
//
// File: /pinstant/suspend/<game id>/still.pst, beside suspend.pss
//
//   struct still_hdr (64 bytes, little-endian, plain)
//   data_bytes of pixel data: codec 0 = raw, 1 = one zstd frame
//
// Pixels are XRGB8888, top row first, width * 4 bytes per row. The file has
// its own magic and version and names nothing of the kernel that wrote it,
// so it stays readable across system updates (the snapshot beside it may
// not: suspend.c).
#ifndef STILL_H
#define STILL_H
#include <stdint.h>
#include <stddef.h>

// 960x540: half the frame each way (an exact 2x2 box), 2 MB raw. Sharp enough
// stretched across the dashboard's hero (2x; 640x360 was 3x and soft) and it
// still fits a 1024-wide texture; 1280x720 would need a 2048 one and 3.7 MB.
#define STILL_W        960
#define STILL_H_PX     540
#define STILL_FILE     "still.pst"
#define STILL_MAGIC    "PINSTIL1"
#define STILL_VERSION  1
#define STILL_FMT_XRGB8888 1
#define STILL_CODEC_RAW    0
#define STILL_CODEC_ZSTD   1
#define STILL_MAX_SIDE 1920              // a reader refuses anything larger

struct still_hdr {
    char     magic[8];                    // "PINSTIL1"
    uint32_t version;                     // STILL_VERSION: readers accept this major only
    uint32_t hdr_bytes;                   // 64 now; pixel data starts here (a later writer may grow it)
    uint32_t width, height;
    uint32_t format;                      // STILL_FMT_XRGB8888
    uint32_t codec;                       // STILL_CODEC_*
    uint32_t raw_bytes;                   // width * height * 4
    uint32_t data_bytes;                  // bytes of pixel data in the file
    uint32_t raw_sum;                     // still_sum() of the raw pixels
    uint32_t src_width, src_height;       // the frame it was made from (1920 x 1080)
    uint32_t _pad;
    int64_t  created_unix;                // seconds, 0 = unknown
};
_Static_assert(sizeof(struct still_hdr) == 64, "still header is 64 bytes");

// FNV-1a over the bytes: catches a truncated or damaged file.
uint32_t still_sum(const void *data, size_t n);

void still_hdr_fill(struct still_hdr *h, uint32_t w, uint32_t hgt, uint32_t codec, uint32_t data_bytes,
                    uint32_t raw_sum, uint32_t src_w, uint32_t src_h, int64_t created_unix);

// 0 = a header this reader can use and a file long enough for it; -1 not a
// still / another version / nonsense sizes / the file is too short.
int still_hdr_check(const struct still_hdr *h, uint64_t file_bytes);

// Area-average src (sw x sh, src_stride bytes per row) to dst (dw x dh,
// packed). Exact for whole-number ratios (1920x1080 -> 960x540 is a 2x2
// box); picks the nearest pixel when enlarging. Alpha comes out 0xFF.
void still_downscale(const uint32_t *src, unsigned sw, unsigned sh, unsigned src_stride,
                     uint32_t *dst, unsigned dw, unsigned dh);
#endif

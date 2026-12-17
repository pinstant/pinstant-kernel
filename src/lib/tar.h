// tar.h - streaming tar (ustar / pax / GNU long names) reader.
//
// Copyright (C) 2026 The Pinstant authors.
// SPDX-License-Identifier: MIT
//
// Push bytes in any chunk sizes (e.g. straight out of the zstd decoder) with
// tar_feed(); entries and their data come out through callbacks. Nothing is
// buffered beyond one 512-byte header (plus long-name/pax records <= 4 KB).
//
// API shared with the storage/loader code (src/kernel/games.c):
//     tar_reader tr; memset(&tr, 0, sizeof tr);
//     tr.on_entry = ...; tr.on_data = ...; tr.on_end = ...; tr.u = ctx;
//     tar_init(&tr);                    // keeps the callbacks
//     r = tar_feed(&tr, buf, n);        // 0 more, 1 end of archive, < 0 error
#ifndef LIB_TAR_H
#define LIB_TAR_H

#include <stdint.h>
#include <stddef.h>

#define TAR_PATH_MAX 256

enum { TAR_FILE = 0, TAR_HARDLINK = 1, TAR_SYMLINK = 2, TAR_DIR = 5, TAR_OTHER = 99 };

enum { TAR_OK = 0, TAR_END = 1, TAR_ERR_CHECKSUM = -1, TAR_ERR_FORMAT = -2,
       TAR_ERR_ABORTED = -3, TAR_ERR_TRUNCATED = -4, TAR_ERR_NAME = -5 };

typedef struct tar_reader tar_reader;
struct tar_reader {
    // callbacks (optional); return < 0 to abort the stream
    int  (*on_entry)(void *u, const char *path, uint64_t size, int type);  // type TAR_*
    int  (*on_data)(void *u, const void *p, size_t n);   // the entry's bytes, in order
    int  (*on_end)(void *u);                             // after each entry's last byte
    void *u;

    // current entry (readable from the callbacks)
    char     path[TAR_PATH_MAX];
    char     linkname[101];
    uint64_t size, off;
    uint32_t mode;
    int64_t  mtime;
    int      type;

    // private
    int      state;
    uint64_t remaining, pad;
    uint32_t hlen;
    uint8_t  hdr[512];
    int      zero_blocks;
    int      ext_kind;              // 'L' GNU long name, 'x' pax, ...
    uint32_t ext_len, ext_have;
    char     ext[4096];
    char     long_name[TAR_PATH_MAX];
    int64_t  pax_size;
};

void tar_init(tar_reader *t);
int  tar_feed(tar_reader *t, const void *data, size_t n);   // TAR_OK, TAR_END, or < 0
int  tar_finish(tar_reader *t);
// Bytes tar_feed can take before the next entry boundary (the rest of a
// header, or of an entry's data and padding): feeding at most this much
// runs at most one on_entry or one on_end. 0 = no boundary ahead.
size_t tar_span(const tar_reader *t);     // after the last byte: TAR_OK if the archive ended cleanly

#endif

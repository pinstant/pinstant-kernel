// tar.c - streaming tar reader (see tar.h).
//
// Copyright (C) 2026 The Pinstant authors.
// SPDX-License-Identifier: MIT

#include "tar.h"
#include <string.h>

enum { T_HDR, T_DATA, T_PAD, T_EXT, T_EXTPAD, T_END };

void tar_init(tar_reader *t)
{
    int (*a)(void *, const char *, uint64_t, int) = t->on_entry;
    int (*b)(void *, const void *, size_t) = t->on_data;
    int (*c)(void *) = t->on_end;
    void *u = t->u;
    memset(t, 0, sizeof *t);
    t->on_entry = a; t->on_data = b; t->on_end = c; t->u = u;
    t->state = T_HDR;
    t->pax_size = -1;
}

static uint64_t octal(const uint8_t *p, int n)
{
    if (p[0] & 0x80) {                              // GNU base-256
        uint64_t v = p[0] & 0x7F;
        for (int i = 1; i < n; i++) v = v << 8 | p[i];
        return v;
    }
    uint64_t v = 0;
    int i = 0;
    while (i < n && (p[i] == ' ' || p[i] == 0)) { if (!p[i]) return 0; i++; }
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (uint64_t)(p[i] - '0');
    return v;
}

static int checksum_ok(const uint8_t *h)
{
    uint64_t want = octal(h + 148, 8);
    uint32_t s = 0;
    for (int i = 0; i < 512; i++) s += (i >= 148 && i < 156) ? ' ' : h[i];
    return s == want;
}

static void copy_field(char *d, const uint8_t *s, int n)
{
    int i = 0;
    for (; i < n && s[i]; i++) d[i] = (char)s[i];
    d[i] = 0;
}

// Parse pax records "len key=value\n".
static void pax_parse(tar_reader *t)
{
    uint32_t i = 0;
    while (i < t->ext_have) {
        uint32_t len = 0, j = i;
        while (j < t->ext_have && t->ext[j] >= '0' && t->ext[j] <= '9') len = len * 10 + (uint32_t)(t->ext[j++] - '0');
        if (!len || i + len > t->ext_have || j >= t->ext_have || t->ext[j] != ' ') return;
        char *k = &t->ext[j + 1], *end = &t->ext[i + len - 1];    // end -> '\n'
        char *eq = memchr(k, '=', (size_t)(end - k));
        if (eq) {
            size_t kl = (size_t)(eq - k), vl = (size_t)(end - eq - 1);
            if (kl == 4 && !memcmp(k, "path", 4) && vl < sizeof t->long_name) {
                memcpy(t->long_name, eq + 1, vl); t->long_name[vl] = 0;
            } else if (kl == 4 && !memcmp(k, "size", 4)) {
                int64_t v = 0;
                for (char *p = eq + 1; p < end && *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
                t->pax_size = v;
            }
        }
        i += len;
    }
}

static int header(tar_reader *t)
{
    const uint8_t *h = t->hdr;
    int zero = 1;
    for (int i = 0; i < 512; i++) if (h[i]) { zero = 0; break; }
    if (zero) {
        if (++t->zero_blocks >= 2) { t->state = T_END; return TAR_END; }
        return TAR_OK;
    }
    if (t->zero_blocks) return TAR_ERR_FORMAT;
    if (!checksum_ok(h)) return TAR_ERR_CHECKSUM;
    char tf = (char)h[156];
    uint64_t size = octal(h + 124, 12);
    if (tf == 'L' || tf == 'x' || tf == 'K' || tf == 'g') {     // extended header records
        if (size >= sizeof t->ext) return TAR_ERR_NAME;
        t->ext_kind = tf;
        t->ext_len = (uint32_t)size; t->ext_have = 0;
        t->pad = (512 - size % 512) % 512;
        t->state = size ? T_EXT : T_HDR;
        return TAR_OK;
    }
    char *name = t->path;
    if (t->long_name[0]) {
        strcpy(name, t->long_name);
    } else {
        char pre[156], nm[101];
        copy_field(nm, h, 100);
        pre[0] = 0;
        if (!memcmp(h + 257, "ustar", 5)) copy_field(pre, h + 345, 155);
        if (pre[0]) {
            size_t pl = strlen(pre), nl = strlen(nm);
            if (pl + 1 + nl >= TAR_PATH_MAX) return TAR_ERR_NAME;
            memcpy(name, pre, pl); name[pl] = '/'; memcpy(name + pl + 1, nm, nl + 1);
        } else strcpy(name, nm);
    }
    copy_field(t->linkname, h + 157, 100);
    t->mode = (uint32_t)octal(h + 100, 8);
    t->mtime = (int64_t)octal(h + 136, 12);
    t->size = t->pax_size >= 0 ? (uint64_t)t->pax_size : size;
    switch (tf) {
    case '0': case 0: case '7': t->type = TAR_FILE; break;
    case '5': t->type = TAR_DIR; break;
    case '2': t->type = TAR_SYMLINK; break;
    case '1': t->type = TAR_HARDLINK; break;
    default:  t->type = TAR_OTHER; break;
    }
    if (t->type == TAR_SYMLINK || t->type == TAR_HARDLINK) t->size = 0;   // no data
    t->long_name[0] = 0; t->pax_size = -1;
    if (t->on_entry && t->on_entry(t->u, name, t->type == TAR_DIR ? 0 : t->size, t->type) < 0) return TAR_ERR_ABORTED;
    t->remaining = t->size;
    t->off = 0;
    t->pad = (512 - t->size % 512) % 512;
    if (t->size) t->state = T_DATA;
    else {
        if (t->on_end && t->on_end(t->u) < 0) return TAR_ERR_ABORTED;
        t->state = T_HDR;
    }
    return TAR_OK;
}

int tar_feed(tar_reader *t, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    while (n) {
        switch (t->state) {
        case T_END:
            return TAR_END;                         // trailing zero padding is ignored
        case T_HDR: {
            size_t k = 512 - t->hlen;
            if (k > n) k = n;
            memcpy(t->hdr + t->hlen, p, k);
            t->hlen += (uint32_t)k; p += k; n -= k;
            if (t->hlen == 512) {
                t->hlen = 0;
                int r = header(t);
                if (r) return r;
            }
            break;
        }
        case T_DATA: {
            size_t k = n;
            if (k > t->remaining) k = (size_t)t->remaining;
            if (t->type != TAR_DIR && t->on_data && t->on_data(t->u, p, k) < 0) return TAR_ERR_ABORTED;
            t->off += k; t->remaining -= k; p += k; n -= k;
            if (!t->remaining) {
                if (t->on_end && t->on_end(t->u) < 0) return TAR_ERR_ABORTED;
                t->state = t->pad ? T_PAD : T_HDR;
            }
            break;
        }
        case T_PAD: case T_EXTPAD: {
            size_t k = n;
            if (k > t->pad) k = (size_t)t->pad;
            t->pad -= k; p += k; n -= k;
            if (!t->pad) t->state = T_HDR;
            break;
        }
        case T_EXT: {
            size_t k = t->ext_len - t->ext_have;
            if (k > n) k = n;
            memcpy(t->ext + t->ext_have, p, k);
            t->ext_have += (uint32_t)k; p += k; n -= k;
            if (t->ext_have == t->ext_len) {
                t->ext[t->ext_have] = 0;
                if (t->ext_kind == 'L') {
                    size_t l = strnlen(t->ext, t->ext_have);
                    if (l >= sizeof t->long_name) return TAR_ERR_NAME;
                    memcpy(t->long_name, t->ext, l); t->long_name[l] = 0;
                } else if (t->ext_kind == 'x') pax_parse(t);
                t->state = t->pad ? T_EXTPAD : T_HDR;
            }
            break;
        }
        }
    }
    return t->state == T_END ? TAR_END : TAR_OK;
}

size_t tar_span(const tar_reader *t)
{
    switch (t->state) {
    case T_HDR: return 512 - t->hlen;
    case T_DATA: return t->remaining + t->pad > (uint64_t)SIZE_MAX ? SIZE_MAX : (size_t)(t->remaining + t->pad);
    case T_PAD: case T_EXTPAD: return (size_t)t->pad;
    case T_EXT: return t->ext_len - t->ext_have;
    default: return 0;
    }
}

int tar_finish(tar_reader *t)
{
    if (t->state == T_END) return TAR_OK;
    // Some writers emit a single zero block or none; accept a clean boundary.
    if (t->state == T_HDR && t->hlen == 0) return TAR_OK;
    return TAR_ERR_TRUNCATED;
}

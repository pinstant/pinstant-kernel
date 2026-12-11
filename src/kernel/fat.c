#include "fat.h"

#include <stdint.h>
#include "kstring.h"

// freestanding: map the standard names onto our static-inline helpers.
#define memcpy  kmemcpy
#define strlen  kstrlen
#ifndef size_t
typedef unsigned long size_t;
#endif

// --- FAT32 constants --------------------------------------------------------
#define FAT_EOF     0x0FFFFFF8UL
#define FAT_MASK    0x0FFFFFFFUL
#define ATTR_DIR    0x10
#define ATTR_RO     0x01
#define ATTR_ATTR   0x04
#define ATTR_LFN    0x08
#define ATTR_LABEL  0x08
#define ATTR_ARCHIVE 0x20
#define DELETED     0xE5
#define DOT         0x2E

// --- little-endian readers --------------------------------------------------
static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1]<<8)); }
static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

// --- state (the one small global) -------------------------------------------
typedef struct {
    fat_block_read_fn rd;
    uint16_t  sec_per_clus;
    uint32_t  fat_off;         // LBA of FAT #1
    uint32_t  data_off;        // LBA of first data sector
    uint32_t  root_cluster;    // FAT32: root dir is an ordinary cluster
    uint32_t  total_clusters;  // for chain-walk sanity bounds
} fat_state_t;

static fat_state_t S;

// Read n_bytes starting at byte offset `byte_lba` (a byte address into the
// volume, not a sector number). The callback is expected to read n_bytes at
// that byte offset, so we just forward.
static int read_lba(unsigned long byte_lba, unsigned char *buf, int n_bytes) {
    return S.rd(byte_lba, buf, n_bytes);
}

// Read one FAT32 entry (4 bytes) for a given cluster number.
static int fat_entry(uint32_t cluster, uint32_t *out) {
    unsigned long byte_off = (unsigned long)(cluster - 2) * 4;
    unsigned long lba = (unsigned long)S.fat_off * 512 + byte_off;
    unsigned char b[4];
    if (read_lba(lba, b, 4) != 0) return -1;
    *out = rd32(b) & FAT_MASK;
    return 0;
}

// LBA (byte) of the first sector of a cluster.
static unsigned long cluster_lba(uint32_t cluster) {
    return (unsigned long)S.data_off * 512 + (unsigned long)(cluster - 2) * S.sec_per_clus * 512;
}

// --- name helpers -----------------------------------------------------------
// Case-insensitive match of an 8.3 name (11 bytes) against a path segment.
static int name_match(const unsigned char *n83, const char *seg) {
    const unsigned char *stem = n83;
    const unsigned char *ext  = n83 + 8;
    int i = 0;
    // Match the 8-char stem. A space/'.' in the name means "end of stem".
    while (i < 8) {
        char c = (char)stem[i];
        if (c == ' ' || c == '.') c = '\0';
        char s = seg[i];
        if (s >= 'a' && s <= 'z') s = (char)(s - 'a' + 'A');
        if (c == '\0') {
            if (s == '\0' || s == '.') break;   // stem done; seg at end or '.'
            return 0;
        }
        if (c != s) return 0;
        i++;
    }
    // Skip a single dot separating stem and ext in the segment.
    if (seg[i] == '.') i++;
    // Match the 3-char ext.
    int j = 0;
    while (j < 3) {
        char c = (char)ext[j];
        if (c == ' ') c = '\0';
        char s = seg[i + j];
        if (s >= 'a' && s <= 'z') s = (char)(s - 'a' + 'A');
        if (c == '\0') { if (s == '\0') break; else return 0; }
        if (c != s) return 0;
        j++;
    }
    if (seg[i + j] != '\0') return 0;
    return 1;
}

// Start cluster of a directory entry: high word at offset 20, low word at 26.
static uint32_t dir_start_cluster(const unsigned char *ent) {
    return ((uint32_t)rd16(ent + 20) << 16) | rd16(ent + 26);
}

// Format an 8.3 name (11 bytes) into "NAME.EXT" (<=12 chars + NUL).
static void fmt_83(const unsigned char *n83, char out[13]) {
    int i = 0;
    for (int k = 0; k < 8 && n83[k] != ' '; k++) out[i++] = (char)n83[k];
    if (n83[8] != ' ') {
        out[i++] = '.';
        for (int k = 8; k < 11 && n83[k] != ' '; k++) out[i++] = (char)n83[k];
    }
    out[i] = '\0';
}

// Place the UTF-16 chars of one LFN entry into buf at their absolute
// position (entries are stored in reverse sequence order, so we use the
// sequence number to slot each 14-char part in). BMP only.
static void lfn_feed(char *buf, int *len, const unsigned char *ent) {
    int seq = ent[0] & 0x3F;            // part number (1-based)
    if (seq == 0) seq = 1;
    int base = (seq - 1) * 13;          // where this part's chars begin
    const unsigned char *src[3] = { ent + 1, ent + 14, ent + 24 };
    int per[3] = { 5, 5, 3 };
    int basepos[3] = { 0, 5, 10 };      // char offset within the part
    for (int blk = 0; blk < 3; blk++) {
        for (int k = 0; k < per[blk]; k++) {
            unsigned char lo = src[blk][k*2];
            unsigned char hi = src[blk][k*2+1];
            unsigned char ch = hi ? hi : lo;
            if (ch == 0x5A) ch = 0;                 // 'Z' filler
            if (ch >= 0x20 && ch <= 0x7E) {
                int pos = base + basepos[blk] + k;
                if (pos < 255) buf[pos] = (char)ch;
                if (pos + 1 > *len) *len = pos + 1;
            }
        }
    }
    buf[*len < 255 ? *len : 255] = 0;
}

// Is this a "real" entry (not LFN part / label / deleted / dot)?
static int entry_is_real(const unsigned char *ent) {
    if (ent[0] == 0x00 || ent[0] == DELETED) return 0;
    if ((ent[11] & ATTR_LFN)) return 0;             // LFN part
    if ((ent[11] & ATTR_LABEL)) return 0;           // volume label
    if (ent[0] == DOT) return 0;                    // . or ..
    return 1;
}

// --- public API -------------------------------------------------------------
int fat_init(const unsigned char *bs, fat_block_read_fn rd) {
    if (!bs || !rd) return -1;
    S.rd = rd;

    uint16_t bytes_per_sec = rd16(bs + 11);
    if (bytes_per_sec != 512) return -1;
    uint8_t  sec_per_clus  = bs[13];
    uint16_t reserved_secs = rd16(bs + 14);
    uint8_t  n_fats        = bs[16];
    uint16_t root_entries  = rd16(bs + 17);
    uint16_t total_secs_16 = rd16(bs + 19);
    uint32_t total_secs_32 = rd32(bs + 32);
    uint32_t fat_size      = rd32(bs + 36);
    uint32_t root_cluster  = rd32(bs + 44);

    // FAT32: root_entries == 0 and total_secs_16 == 0.
    if (root_entries != 0 || total_secs_16 != 0) return -1;
    if (fat_size == 0) return -1;
    if (root_cluster < 2) return -1;

    uint32_t total_secs = total_secs_32 ? total_secs_32 : total_secs_16;
    if (total_secs < 66106) {
        // Not a "real" FAT32 size, but allow small test images as long as the
        // data region still fits at least one cluster.
        if (total_secs < 32) return -1;
    }

    // LBA convention: the callback's LBA is relative to the boot sector you
    // passed (i.e. the partition start), so we ignore the BPB hidden-sectors
    // field and count from the partition.
    S.sec_per_clus = sec_per_clus;
    S.fat_off      = reserved_secs;
    S.data_off     = reserved_secs + (uint32_t)n_fats * fat_size;
    S.root_cluster = root_cluster;

    if (S.data_off >= total_secs) return -1;
    uint32_t data_secs = total_secs - S.data_off;
    S.total_clusters = data_secs / sec_per_clus;
    if (S.total_clusters == 0) return -1;
    return 0;
}

// Resolve a path to a directory cluster (root = "").
static int path_to_cluster(const char *path, uint32_t *out_cluster) {
    uint32_t cur = S.root_cluster;
    if (!path || path[0] == '\0') { *out_cluster = cur; return 0; }
    const char *p = path;
    while (*p == '/') p++;
    while (*p) {
        const char *seg_start = p;
        while (*p && *p != '/') p++;
        int seg_len = (int)(p - seg_start);
        while (*p == '/') p++;
        if (seg_len <= 0) continue;

        char seg[256];
        if (seg_len > (int)sizeof(seg) - 1) seg_len = (int)sizeof(seg) - 1;
        memcpy(seg, seg_start, (size_t)seg_len);
        seg[seg_len] = 0;

        int found = 0;
        uint32_t target = 0;
        uint32_t c = cur;
        uint32_t guard = 0;
        while (c >= 2 && c <= S.total_clusters + 1) {
            if (++guard > S.total_clusters) break;
            for (uint32_t s = 0; s < S.sec_per_clus && !found; s++) {
                unsigned long lba = cluster_lba(c) + s * 512;
                unsigned char sec[512];
                if (read_lba(lba, sec, 512) != 0) return -1;
                for (int e = 0; e < 16 && !found; e++) {
                    const unsigned char *ent = sec + e * 32;
                    if (ent[0] == 0x00) { found = -1; break; }
                    if (ent[0] == DELETED) continue;
                    if ((ent[11] & ATTR_LFN)) continue;
                    if ((ent[11] & ATTR_LABEL)) continue;
                    if (ent[0] == DOT) continue;
                    if (!(ent[11] & ATTR_DIR)) continue;
                    if (name_match(ent, seg)) { target = dir_start_cluster(ent); found = 1; }
                }
            }
            if (found) break;
            uint32_t next;
            if (fat_entry(c, &next) != 0) return -1;
            c = next;
        }
        if (!found) return -1;
        cur = target;
    }
    *out_cluster = cur;
    return 0;
}

// List names under a path.
int fat_dir_read(const char *path, char (*names)[13], int max, int *count) {
    if (!S.rd) return -1;
    uint32_t dir_cluster;
    if (path_to_cluster(path, &dir_cluster) != 0) { if (count) *count = 0; return -1; }

    int n = 0;
    char lfn[256];
    int lfn_len = 0;

    uint32_t c = dir_cluster;
    uint32_t guard = 0;
    int rc = 0;
    while (c >= 2 && c <= S.total_clusters + 1) {
        if (++guard > S.total_clusters) { rc = -1; break; }
        for (uint32_t s = 0; s < S.sec_per_clus; s++) {
            unsigned long lba = cluster_lba(c) + s * 512;
            unsigned char sec[512];
            if (read_lba(lba, sec, 512) != 0) { rc = -1; goto done; }
            for (int e = 0; e < 16; e++) {
                const unsigned char *ent = sec + e * 32;
                if (ent[0] == 0x00) { c = 1; goto done; }   // end of dir
                if (ent[0] == DELETED) continue;
                if (ent[11] & ATTR_LFN) { lfn_feed(lfn, &lfn_len, ent); continue; }
                if (!entry_is_real(ent)) continue;
                char name[13];
                if (lfn_len > 0) {
                    int copy = lfn_len < 12 ? lfn_len : 12;
                    memcpy(name, lfn, (size_t)copy);
                    name[copy] = 0;
                    lfn_len = 0;
                }
                else fmt_83(ent, name);
                if (n < max) memcpy(names[n], name, 13);
                n++;
            }
        }
        uint32_t next;
        if (fat_entry(c, &next) != 0) { rc = -1; break; }
        c = next;
    }
done:
    if (count) *count = n;
    return rc;
}

// --- file open/read (minimal, one file at a time) ---------------------------
typedef struct {
    uint32_t cluster;
    uint32_t size;
    uint32_t pos;
    int      open;
} file_state_t;

static file_state_t F;

int fat_file_open(const char *path, void **f) {
    if (!S.rd || !f) return -1;
    // Resolve the directory part of the path.
    char dirpart[256];
    const char *slash = path;
    while (slash && *slash) { if (*slash == '/') break; slash++; }
    int dlen = slash ? (int)(slash - path) : (int)strlen(path);
    if (dlen > (int)sizeof(dirpart) - 1) dlen = (int)sizeof(dirpart) - 1;
    memcpy(dirpart, path, (size_t)dlen);
    dirpart[dlen] = 0;

    uint32_t dir_cluster;
    if (path_to_cluster(dirpart, &dir_cluster) != 0) return -1;

    // The filename is the last segment.
    const char *fname = slash ? slash + 1 : path;
    while (*fname == '/') fname++;

    uint32_t c = dir_cluster;
    uint32_t guard = 0;
    int found = 0;
    while (c >= 2 && c <= S.total_clusters + 1) {
        if (++guard > S.total_clusters) break;
        for (uint32_t s = 0; s < S.sec_per_clus && !found; s++) {
            unsigned long lba = cluster_lba(c) + s * 512;
            unsigned char sec[512];
            if (read_lba(lba, sec, 512) != 0) return -1;
            for (int e = 0; e < 16 && !found; e++) {
                const unsigned char *ent = sec + e * 32;
                if (ent[0] == 0x00) { found = -1; break; }
                if (ent[0] == DELETED) continue;
                if ((ent[11] & ATTR_LFN)) continue;
                if ((ent[11] & ATTR_LABEL)) continue;
                if (ent[0] == DOT) continue;
                if (ent[11] & ATTR_DIR) continue;
                if (name_match(ent, fname)) {
                    F.cluster = dir_start_cluster(ent);
                    F.size = rd32(ent + 28);
                    F.pos = 0;
                    F.open = 1;
                    found = 1;
                }
            }
        }
        if (found) break;
        uint32_t next;
        if (fat_entry(c, &next) != 0) return -1;
        c = next;
    }
    if (!found) return -1;
    *f = (void*)&F;
    return 0;
}

int fat_file_read(void *f, unsigned char *buf, int n) {
    if (!f || !buf || n <= 0) return 0;
    file_state_t *fs = (file_state_t*)f;
    if (!fs->open) return -1;
    int got = 0;
    while (got < n) {
        uint32_t remain_in_file = fs->size - fs->pos;
        if (remain_in_file == 0) break;
        // Which cluster holds the current byte?
        uint32_t off_in_cluster = fs->pos % (S.sec_per_clus * 512);
        uint32_t cluster_idx = fs->pos / (S.sec_per_clus * 512);
        uint32_t cluster;
        // Walk the chain to the right cluster (simple: walk from start).
        cluster = fs->cluster;
        for (uint32_t i = 0; i < cluster_idx; i++) {
            uint32_t next;
            if (fat_entry(cluster, &next) != 0) return -1;
            if (next >= FAT_EOF) return -1;
            cluster = next;
        }
        unsigned long lba = cluster_lba(cluster) + off_in_cluster;
        int chunk = n - got;
        uint32_t room = S.sec_per_clus * 512 - off_in_cluster;
        if ((uint32_t)chunk > room) chunk = (int)room;
        if ((uint32_t)chunk > remain_in_file) chunk = (int)remain_in_file;
        if (read_lba(lba, buf + got, chunk) != 0) return -1;
        got += chunk;
        fs->pos += chunk;
    }
    return got;
}

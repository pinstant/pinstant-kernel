// test_fat.c - host test for the minimal FAT32 reader (src/kernel/fat.c).
//
// Builds a tiny FAT32 image in memory with a `games/` dir holding a few known
// 8.3 names (one via LFN) and a small file, then asserts fat_dir_read /
// fat_file_open / fat_file_read return exactly what we put in.
//
// Run:  ~/tools/zig/zig cc -O2 test/test_fat.c src/kernel/fat.c -o build/test_fat \
//         && ./build/test_fat

#include <stdio.h>
#include <string.h>

#include "../src/kernel/fat.h"

// --- in-memory image --------------------------------------------------------
// Layout (512-byte sectors, 8 sectors/cluster):
//   sector 0      boot sector
//   sector 32..63 FAT1
//   sector 64..95 FAT2
//   sector 96+    data region (cluster 2 = sector 96)
//   cluster 2     root dir
//   cluster 3     games dir
//   cluster 4     hello.txt (1 cluster)
#define SEC 512
#define SPB 8
#define NSEC (120u * SEC)   // 120 sectors total

static unsigned char img[NSEC];

static void put16(unsigned char *p, unsigned v) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; }
static void put32(unsigned char *p, unsigned v) {
    p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
}

// Write one 32-byte directory entry.
static void entry(unsigned char *e, const char *name8, const char *ext3,
                  unsigned attr, unsigned cluster, unsigned size) {
    memset(e, 0, 32);
    for (int i = 0; i < 8 && name8[i]; i++) e[i] = (unsigned char)name8[i];
    for (int i = 0; i < 3 && ext3[i]; i++) e[8 + i] = (unsigned char)ext3[i];
    e[11] = (unsigned char)attr;
    put16(e + 20, (cluster >> 16) & 0xffff);   // cluster high word
    put16(e + 26, cluster & 0xffff);           // cluster low word
    put32(e + 28, size);
}

// Write one LFN entry. seq: 1..n, 0x40 = last (first on disk). chars = UTF-16.
static void lfn_entry(unsigned char *e, unsigned seq, const char *chars, unsigned n) {
    memset(e, 0, 32);
    e[0] = (unsigned char)(seq | (seq == 1 ? 0x40 : 0));
    // chars go into blocks at offsets 1 (5), 14 (5), 24 (4)
    unsigned char *blk[3] = { e + 1, e + 14, e + 24 };
    unsigned cap[3] = { 5, 5, 4 };
    unsigned pos = 0;
    for (int b = 0; b < 3 && pos < n; b++) {
        for (unsigned k = 0; k < cap[b] && pos < n; k++, pos++) {
            blk[b][k * 2] = (unsigned char)chars[pos];
            blk[b][k * 2 + 1] = 0;
        }
    }
    e[11] = 0x0F;   // LFN attribute
}

static void build_image(void) {
    memset(img, 0, NSEC);

    // Boot sector (BPB).
    unsigned char *bs = img;
    bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90;
    put16(bs + 11, 512);        // bytes per sector
    bs[13] = SPB;               // sectors per cluster
    put32(bs + 14, 32);         // reserved sectors
    bs[16] = 2;                 // number of FATs
    put16(bs + 17, 0);          // root entries (0 => FAT32)
    put16(bs + 19, 0);          // total sectors 16 (0 => use 32)
    bs[21] = 0xF8;              // media
    put32(bs + 32, 120);        // total sectors 32
    put32(bs + 36, 32);         // sectors per FAT
    put32(bs + 44, 2);          // root cluster

    // FAT1 (sector 32): entries 0,1 = 0xFFFFFFF8; 2=root->3; 3=games->EOF; 4=file->EOF.
    unsigned char *fat = img + 32 * SEC;
    put32(fat + 0, 0x0FFFFFF8);
    put32(fat + 4, 0x0FFFFFFF);
    put32(fat + 8, 3);          // cluster 2 (root) -> cluster 3
    put32(fat + 12, 0x0FFFFFF8);// cluster 3 (games) -> EOF
    put32(fat + 16, 0x0FFFFFF8);// cluster 4 (file) -> EOF
    // FAT2 (sector 64) = copy.
    memcpy(img + 64 * SEC, fat, 32 * SEC);

    // Root dir (cluster 2 = sector 96): ., .., GAMES, README.TXT
    unsigned char *root = img + 96 * SEC;
    entry(root + 0, ".", "", 0x10, 2, 0);
    entry(root + 32, "..", "", 0x10, 2, 0);
    entry(root + 64, "GAMES", "", 0x10, 3, 0);
    entry(root + 96, "README", "TXT", 0x20, 4, 0);

    // Games dir (cluster 3 = sector 104):
    //   ., .., DOOM.EXE, PONG.BIN, TETRIS.BIN, [LFN] MARIO.EXE (8.3 MARIO1.EXE)
    unsigned char *games = img + 104 * SEC;
    entry(games + 0, ".", "", 0x10, 3, 0);
    entry(games + 32, "..", "", 0x10, 2, 0);
    entry(games + 64, "DOOM", "EXE", 0x20, 4, 12345);
    entry(games + 96, "PONG", "BIN", 0x20, 4, 678);
    entry(games + 128, "TETRIS", "BIN", 0x20, 4, 42);
    // Single LFN entry "MARIO.EXE" (9 chars, seq 1 + 0x40), then its 8.3.
    lfn_entry(games + 160, 1, "MARIO.EXE", 9);
    entry(games + 192, "MARIO1", "EXE", 0x20, 4, 9999);

    // hello.txt content (cluster 4 = sector 112): "Hello, FAT32!\n"
    memcpy(img + 112 * SEC, "Hello, FAT32!\n", 14);
}

// Block-read callback: read n_bytes at LBA (byte address) from the image.
static int block_read(unsigned long lba, unsigned char *buf, int n) {
    if (lba + (unsigned long)n > NSEC) return -1;
    memcpy(buf, img + lba, (size_t)n);
    return 0;
}

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (cond) { printf("  ok   %s\n", msg); } \
    else      { printf("  FAIL %s\n", msg); failures++; } \
} while (0)

int main(void) {
    build_image();

    printf("fat_init\n");
    int ok = fat_init(img, block_read);
    CHECK(ok == 0, "fat_init returns 0");

    // Bad boot sector (not FAT32) should fail.
    unsigned char bad[512];
    memset(bad, 0, 512);
    put16(bad + 11, 512);
    bad[13] = 8;
    put16(bad + 17, 512);   // root entries != 0 => FAT12/16
    CHECK(fat_init(bad, block_read) == -1, "fat_init rejects non-FAT32 BPB");
    // Re-init with the good image.
    ok = fat_init(img, block_read);
    CHECK(ok == 0, "fat_init (re-init) returns 0");

    printf("fat_dir_read(\"games\")\n");
    char names[16][13];
    int count = -1;
    int rc = fat_dir_read("games", names, 16, &count);
    CHECK(rc == 0, "fat_dir_read returns 0");
    CHECK(count == 4, "count == 4");
    const char *want[4] = { "DOOM.EXE", "PONG.BIN", "TETRIS.BIN", "MARIO.EXE" };
    for (int i = 0; i < 4; i++) {
        char msg[64];
        snprintf(msg, sizeof msg, "names[%d] == %s (got \"%s\")", i, want[i], names[i]);
        CHECK(strcmp(names[i], want[i]) == 0, msg);
    }

    printf("fat_dir_read(\"\")  [root]\n");
    char rnames[16][13];
    int rcount = -1;
    rc = fat_dir_read("", rnames, 16, &rcount);
    CHECK(rc == 0, "root read returns 0");
    CHECK(rcount == 2, "root count == 2");
    CHECK(strcmp(rnames[0], "GAMES") == 0, "root[0] == GAMES");
    CHECK(strcmp(rnames[1], "README.TXT") == 0, "root[1] == README.TXT");

    printf("fat_dir_read(\"nope\")  [missing]\n");
    char mnames[16][13];
    int mcount = 99;
    rc = fat_dir_read("nope", mnames, 16, &mcount);
    CHECK(rc == -1, "missing dir returns -1");
    CHECK(mcount == 0, "missing dir count == 0");

    printf("fat_file_open/read(\"games/DOOM.EXE\")\n");
    void *f = 0;
    rc = fat_file_open("games/DOOM.EXE", &f);
    CHECK(rc == 0, "fat_file_open returns 0");
    unsigned char buf[32];
    int got = fat_file_read(f, buf, 4);
    CHECK(got == 4, "fat_file_read got 4 bytes");
    CHECK(memcmp(buf, "Hell", 4) == 0, "first 4 bytes == \"Hell\"");
    // Read the rest.
    int got2 = fat_file_read(f, buf + 4, 10);
    CHECK(got2 == 10, "fat_file_read got remaining 10");
    CHECK(memcmp(buf, "Hello, FAT32!", 13) == 0, "full content matches");

    printf(failures ? "\n%d FAILURE(S)\n" : "\nALL PASS\n", failures);
    return failures ? 1 : 0;
}

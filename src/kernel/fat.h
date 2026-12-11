#ifndef FAT_H
#define FAT_H

// Minimal read-only FAT32 reader, kept pure so it runs on the Pi and on the
// host (x86_64) for tests. All disk I/O goes through a block-read callback:
//   rd(lba, buf, n_bytes) -> 0 on success, -1 on error.
//   `lba` is a byte offset into the volume (from the boot sector you passed).
//
// Usage:
//   int ok = fat_init(boot_sector_ptr, my_block_read);
//   char names[64][13]; int count;
//   fat_dir_read("games", names, 64, &count);   // 8.3 or LFN names, 13 chars
//
// Paths are relative to the volume root: "" or "/" = root, "games" = root dir.
// Names are returned upper-cased, NUL-terminated, max 12 chars + NUL.

typedef int (*fat_block_read_fn)(unsigned long lba, unsigned char *buf, int n_bytes);

int  fat_init(const unsigned char *boot_sector, fat_block_read_fn rd);
int  fat_dir_read(const char *path, char (*names)[13], int max, int *count);
int  fat_file_open(const char *path, void **f);
int  fat_file_read(void *f, unsigned char *buf, int n);

#endif

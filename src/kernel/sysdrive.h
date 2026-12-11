// sysdrive.h - the console's system drive (PLATFORM_PLAN.md 3a): a USB key
// with one FAT32 volume labelled PINSTANTSYS, mounted read-write as FatFs
// drive "1:" (drive 0 stays the SD game card, storage.c).
//
// Only a volume labelled PINSTANTSYS is ever mounted or written; any other
// USB disk (e.g. the KVM's virtual disk) is only read far enough to see its
// label, then ignored. GPL-2.0-or-later (this project).
#ifndef SYSDRIVE_H
#define SYSDRIVE_H

#include <stdint.h>

#define SYS_LABEL   "PINSTANTSYS"
#define SYS_DRV     "1:"                       // FatFs path prefix

void sysdrive_kernel_init(void);
void sysdrive_kernel_frame(void);              // once per frame (cheap when idle)
int  sysdrive_mounted(void);                   // 1 when "1:" is the PINSTANTSYS volume
uint32_t sysdrive_generation(void);            // changes on mount/unmount
// Wait (pumping USB + frames via `tick`) until the system drive is mounted
// or no USB disk can still turn into one, at most max_ms. 1 if mounted.
int  sysdrive_wait(uint32_t max_ms, void (*tick)(void));
void sysdrive_set_boot_mode(int boot_mode);    // fdt boot-mode: USB key, SD card p1 or either (sdpart.h)
int  sysdrive_on_sd(void);
int  sysdrive_use_sd_once(void (*tick)(void));  // sdtest.c: this boot with "1:" = the card's p1                     // 1 when "1:" is the SD card's partition 1 (single layout)
// Writes are queued in RAM and drained from sysdrive_kernel_frame without
// blocking. flush: wait until all of them are on the key, for as long as the
// key keeps finishing writes (gives up after stall_ms without progress);
// 1 = nothing left. pi_reboot calls it. pending: sectors still queued.
int  sysdrive_flush(uint32_t stall_ms);
// Just before that flush, at a stop: no more writes are accepted (FatFs
// loses the volume). Only pi_stop_prepare calls it; nothing undoes it.
void sysdrive_freeze(void);
int  sysdrive_write_pending(void);
uint32_t sysdrive_write_lost(void); /* monotonic lost-sector counter; migration must refuse if it changes */
// Metadata sector cache: reads served from RAM / from the key since boot.
void sysdrive_cache_stats(uint32_t *hits, uint32_t *misses);
// Since boot, for pinctl status: reads that went to the key (misses) and how
// long they took (a miss waits behind a write in flight), the slowest write.
struct sysdrive_io_stats {
    uint32_t hits, misses;             // sector-cache reads served from RAM / from the key
    uint32_t miss_ms_total, miss_ms_max;
    uint32_t miss_slow;                // misses over 100 ms
    uint32_t write_ms_max, writes_slow;   // writes over 50 ms
    uint32_t pending;                  // sectors still queued
    uint32_t behind_write, behind_ms_max;   // misses that had to wait for a write in flight
    uint32_t writes_held;              // times a write was held back for reads
};
void sysdrive_io_stats(struct sysdrive_io_stats *s);
// Start queued writes even while reads are going on (on: a job whose own
// reads would otherwise hold its writes back, e.g. the OS promotion).
void sysdrive_prefer_writes(int on);

// FatFs diskio for pdrv 1 (called from storage.c's disk_* dispatch).
int  sysdrive_disk_status(void);               // DSTATUS bits
int  sysdrive_disk_read(uint8_t *buf, uint64_t lba, uint32_t n);    // DRESULT
int  sysdrive_disk_write(const uint8_t *buf, uint64_t lba, uint32_t n);
int  sysdrive_disk_ioctl(uint8_t cmd, void *buf);

#endif

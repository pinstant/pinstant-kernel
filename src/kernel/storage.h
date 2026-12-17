// storage.h - SD card state for the UI (API v1, stable; append-only).
//
// Owner: storage + loader (agent A). The dashboard (dash.*, src/ui/) uses only
// what is declared here. PLATFORM_PLAN.md section 3 describes the card layout.
//
// Threading: everything runs on the main loop. storage_poll() is called once
// per frame and is cheap (one short SD command at most, ~1 s polling cadence
// while idle). Long jobs (format, adopt, install, mount + scan) run in steps;
// while one runs the state is CARD_BUSY and storage_progress() moves.
// A job that cannot be split (f_mkfs writing the FAT) calls the busy hook
// (storage_set_busy_hook) every ~30 ms so the main loop can still present a
// frame and feed the watchdog.
//
// GPL-2.0-or-later (this project).
#ifndef STORAGE_H
#define STORAGE_H

#include <stdint.h>
int storage_migration_available(void); /* no storage job and card mounted */

#define STORAGE_API_VERSION 1

typedef enum {
    CARD_NONE = 0,     // no card in the slot (or it was removed)
    CARD_BUSY,         // detecting / mounting / formatting / installing: wait
    CARD_UNREADABLE,   // card answers but holds no FAT32/exFAT volume -> offer Format
    CARD_FOREIGN,      // FAT32/exFAT without /pinstant -> offer "Use this card" or Format
    CARD_READY,        // pinstant card, games listed (games.h)
    CARD_NEWER,        // /pinstant/volume.json "format" newer than we support: read-only
    CARD_ERROR         // card failed (I/O errors, init failed); details in info.error
} card_state_t;

typedef enum {
    CARD_FS_NONE = 0,
    CARD_FS_FAT12, CARD_FS_FAT16, CARD_FS_FAT32, CARD_FS_EXFAT
} card_fs_t;

typedef struct {
    card_state_t state;
    card_fs_t    fs;
    uint64_t     size_bytes;      // whole card capacity (0 if unknown)
    uint64_t     free_bytes;      // free space on the volume (0 if not mounted)
    char         label[24];       // volume label (UTF-8), "" if none
    char         volume_id[40];   // /pinstant/volume.json "volume_id", "" if none
    int          format;          // /pinstant/volume.json "format" (0 = none)
    int          read_only;       // 1 when CARD_NEWER (or the card is write-protected)
    char         error[64];       // last error text for CARD_ERROR/UNREADABLE, else ""
    char         busy_text[48];   // what CARD_BUSY is doing ("Formatting..."), else ""
} storage_info_t;

// Call once at boot (after the MMU and the mailbox are up). Never blocks for
// long: the first card probe happens in storage_poll().
void storage_init(void);

// Call once per frame from the main loop. Cheap: at most one short SD command
// per call while idle; advances any running job by one step.
void storage_poll(void);
// (agent E) work an inbox install may do per storage_poll, in us (default
// 8000). The frame pump sets it small while a game runs.
void storage_set_slice_us(uint32_t us);
// sd-stall: core 0's chore. Once it has run, the inbox install's card work
// (its units: reads, decompression, FatFs writes) runs here in short slices
// instead of inside storage_poll, so a frame never waits on the card for
// it. storage_poll on the foreground still starts and finishes the job.
void storage_chore(void);

card_state_t storage_state(void);
void storage_info(storage_info_t *out);

// Increments whenever state/info changes (insert, remove, format done, ...),
// so the UI knows to refresh without diffing.
uint32_t storage_generation(void);

// Start a job. Return 0 if started, -1 if not allowed in the current state
// (e.g. no card, already busy, card is CARD_NEWER for adopt).
//   format: erase the card. FAT32 for cards <= 32 GB, exFAT above. Label
//           PINSTANT, then /pinstant/volume.json. The UI must have asked for
//           an explicit two-step confirmation before calling this.
//   adopt:  "Use this card": create /pinstant (+ volume.json) on an existing
//           FAT/exFAT volume, keeping every existing file.
int storage_format_async(void);
int storage_adopt_async(void);

// Progress of the running job: 0..1000 (permille), -1 when no job runs.
int storage_progress(void);
// Inbox installs ended so far (*count, may be NULL) and the last one's result
// (0 ok, else the error): a watcher sees an install end even if it was quick.
int storage_install_last(uint32_t *count);

// Optional: called every ~30 ms during long non-splittable work (and during
// game installs) so the caller can draw a progress frame + feed the watchdog.
// Must not start another storage job. NULL = none.
void storage_set_busy_hook(void (*hook)(void));
void (*storage_get_busy_hook(void))(void);
// (agent E) single SD layout (docs/single-drive.md): -1 = no probe has ended
// yet, 0 = no system card, 1 = a system card (p1 PINSTANTSYS, "0:" = p2).
int storage_system_card(void);
uint64_t storage_card_sectors(void);
int  storage_card_release(void);               // (sdtest.c) unmount for raw work on the whole card
void storage_card_reprobe(void);               // then probe it again, as if just inserted
int storage_write_pending(void); /* SD sector queue, shared by games and SD system partition */
int storage_write_flush(uint32_t stall_ms); /* explicit durable flush for shutdown/migration */

#endif

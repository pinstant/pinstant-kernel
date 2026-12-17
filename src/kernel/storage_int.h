// storage_int.h - internals shared by storage.c, games.c, loader.c, diskio.
// Not for the UI (use storage.h / games.h). GPL-2.0-or-later.
#ifndef STORAGE_INT_H
#define STORAGE_INT_H

#include <stdint.h>
#include <stddef.h>
#include "../fatfs/ff.h"
#include "games.h"

// Block device behind FatFs drive 0 (the EMMC2 card on the Pi; an image
// file in host tests).
typedef struct {
    void     (*probe_start)(void);
    int      (*probe_step)(void);      // EMMC2_BUSY/READY/NOCARD/FAIL (emmc2.h)
    int      (*alive)(void);
    void     (*stop)(void);
    int      (*read)(uint64_t lba, uint32_t n, void *buf);
    int      (*write)(uint64_t lba, uint32_t n, const void *buf);
    uint64_t (*sectors)(void);
    const char *(*error)(void);
    const char *(*desc)(void);
    int      (*identity)(uint8_t out[16]); /* optional; migration refuses when unavailable */
    int      (*write_start)(uint64_t lba, uint32_t n, const void *buf);
    int      (*write_poll)(void); /* 0 waiting, 1 durable, 2 progress, <0 failed */
} storage_dev_t;

void storage_set_dev(const storage_dev_t *dev);   // host tests; default = EMMC2
const storage_dev_t *storage_dev(void);

// time + log
uint64_t st_ms(void);                    // monotonic ms
uint64_t st_us(void);                    // monotonic us (agent E: install slices)
int64_t  st_wall_time(void);             // unix seconds, 0 = unknown
void     st_set_wall_time(int64_t unix_now);   // network: server Date header
void     st_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// long-running work: call often; runs the busy hook every ~30 ms
void     st_busy_tick(void);
void     st_set_progress(int permille);
void     st_set_busy_text(const char *s);

// file helpers (paths are FatFs paths, e.g. "/pinstant/state.json")
int  st_mkdir_p(const char *path);                       // FR_OK if exists
int  st_rm_rf(const char *path);                         // FR_OK if gone
int  st_write_atomic(const char *path, const void *data, size_t n);   // tmp + rename
// read whole file (recovering from an interrupted atomic write); malloc'd,
// NUL-terminated, *n = size. NULL if missing or larger than max.
void *st_read_file(const char *path, size_t max, size_t *n);
int  st_exists(const char *path);

int  storage_mounted(void);                // READY or NEWER and mounted
int  storage_fs_mounted(void);             // any volume mounted (incl. FOREIGN)
int  storage_installing(void);             // agent E: a sliced inbox install is running
int  storage_writable(void);               // READY (or installing): programs may write

// registry hooks (games.c)
void games_on_mount(int writable);       // card READY/NEWER mounted: recover + scan
void games_on_unmount(void);
// inside storage's job runner, once a frame: work until st_us() >= deadline_us
// (at least one unit). 1 = more to do, else FR_OK / an error (last_err).
int  games_install_step(uint64_t deadline_us);
// The finished install's games into the registry, read by its last step: no
// card I/O. 0 = done; -1 = nothing prepared (rescan with games_on_mount).
int  games_install_publish(void);
// storage.c: 1 = end the running install slice now (the foreground waits for the card)
int  st_install_yield(void);
int  games_inbox_scan(void);             // count /pinstant/inbox/*.tar.zst
int  games_internal(int i, game_info_t *info, const char **entry, int *type, uint64_t *perms);  // all apps (internal index)
int  games_all_count(void);              // games + shells + engines
int  games_find(const char *id);         // index or -1

#define PIN_DIR        "/pinstant"
#define PIN_VOLUME     "/pinstant/volume.json"
#define PIN_GAMES      "/pinstant/games"
#define PIN_SAVES      "/pinstant/saves"
#define PIN_MEDIA      "/pinstant/media"
#define PIN_CACHE      "/pinstant/cache"
#define PIN_INBOX      "/pinstant/inbox"
#define PIN_STATE      "/pinstant/state.json"
#define PIN_FORMAT     1                 // volume format this build supports

#endif

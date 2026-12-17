// appmgr.c - storage management for Settings > Storage (see appmgr.h).
// Owner: agent E. GPL-2.0-or-later (this project).
#include "appmgr.h"
#include "storage.h"
#include "storage_int.h"
#include "games.h"
#include "suspend.h"
#include "artcache.h"
#include "../fatfs/ff.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define CARD_TRASH  PIN_DIR "/trash"
#define KEY_TRASH   "1:/system/trash"
#define LOCAL_DIR   "1:/system/local"          // PIN_ROOT_LOCAL (abi.c)
#define BUDGET_MS   2                          // per frame, all walkers together
#define BUDGET_STEPS 256

int sysdrive_mounted(void) __attribute__((weak));
int sysdrive_on_sd(void) __attribute__((weak));
uint32_t sysdrive_generation(void) __attribute__((weak));
static int key_ok(void) { return sysdrive_mounted && sysdrive_mounted(); }

// ---------------------------------------------------------------- walker --
// Walks one folder tree a step (one directory entry) at a time. Count mode
// keeps the directories open; delete mode reopens the current directory for
// each step (FatFs: no deleting while a directory is being read) and removes
// the first entry it finds, folders last.
#define W_DEPTH 12
#define W_PATH  320
struct walker {
    int active, del, top, err;
    DIR d[W_DEPTH];                            // count mode
    size_t len[W_DEPTH];                       // path length of each level
    char path[W_PATH];
    uint64_t bytes;
    uint32_t files;
};

static void w_stop(struct walker *w)
{
    if (w->active && !w->del)
        for (int i = 0; i <= w->top; i++) f_closedir(&w->d[i]);
    w->active = 0;
}

static void w_start(struct walker *w, const char *root, int del)
{
    w_stop(w);
    w->del = del; w->top = 0; w->err = 0;
    snprintf(w->path, sizeof w->path, "%s", root);
    w->len[0] = strlen(w->path);
    FILINFO fi;
    if (f_stat(root, &fi) != FR_OK) return;    // nothing there: done at once
    if (!(fi.fattrib & AM_DIR)) {              // a plain file
        if (del) {
            if (fi.fattrib & AM_RDO) f_chmod(root, 0, AM_RDO);
            if (f_unlink(root) != FR_OK) w->err = 1;
        }
        w->bytes += fi.fsize; w->files++;
        return;
    }
    if (!del && f_opendir(&w->d[0], root) != FR_OK) { w->err = 1; return; }
    w->active = 1;
}

static int w_append(struct walker *w, const char *name)
{
    size_t l = w->len[w->top], n = strlen(name);
    if (l + 1 + n + 1 > sizeof w->path) return -1;
    w->path[l] = '/';
    memcpy(w->path + l + 1, name, n + 1);
    return 0;
}

// One entry. 1 = more to do, 0 = finished (w->err set on failure).
static int w_step(struct walker *w)
{
    if (!w->active) return 0;
    FILINFO fi;
    w->path[w->len[w->top]] = 0;
    if (w->del) {
        DIR d;
        FRESULT r = f_opendir(&d, w->path);
        if (r == FR_OK) { r = f_readdir(&d, &fi); f_closedir(&d); }
        if (r != FR_OK) { w->err = (int)r; w->active = 0; return 0; }
        if (!fi.fname[0]) {                                    // empty now: remove it, go up
            r = f_unlink(w->path);
            if (r != FR_OK) { w->err = (int)r; w->active = 0; return 0; }
            if (w->top == 0) { w->active = 0; return 0; }
            w->top--;
            return 1;
        }
        if (w_append(w, fi.fname)) { w->err = -1; w->active = 0; return 0; }
        if (fi.fattrib & AM_DIR) {
            if (w->top + 1 >= W_DEPTH) { w->err = -2; w->active = 0; return 0; }
            w->top++;
            w->len[w->top] = strlen(w->path);
            return 1;
        }
        if (fi.fattrib & AM_RDO) f_chmod(w->path, 0, AM_RDO);
        r = f_unlink(w->path);
        if (r != FR_OK) { w->err = (int)r; w->active = 0; return 0; }
        w->bytes += fi.fsize; w->files++;
        return 1;
    }
    FRESULT r = f_readdir(&w->d[w->top], &fi);
    if (r != FR_OK || !fi.fname[0]) {
        f_closedir(&w->d[w->top]);
        if (r != FR_OK) w->err = (int)r;
        if (w->top == 0) { w->active = 0; return 0; }
        w->top--;
        return 1;
    }
    if (fi.fattrib & AM_DIR) {
        if (w->top + 1 < W_DEPTH && !w_append(w, fi.fname) && f_opendir(&w->d[w->top + 1], w->path) == FR_OK) {
            w->top++;
            w->len[w->top] = strlen(w->path);
        }
        return 1;
    }
    w->bytes += fi.fsize; w->files++;
    return 1;
}

static uint32_t stamp;                         // unique trash names
static int to_trash(const char *src, const char *trash, const char *id, const char *what)
{
    FILINFO fi;
    if (f_stat(src, &fi) != FR_OK) return 0;   // nothing to move
    if (st_mkdir_p(trash) != FR_OK) return -1;
    char dst[200];
    snprintf(dst, sizeof dst, "%s/%s.%s.%u", trash, id, what, (unsigned)(++stamp + (uint32_t)st_ms()));
    return f_rename(src, dst) == FR_OK ? 1 : -1;
}

// ----------------------------------------------------------------- sizes --
#define U_MAX 96
static struct usage {
    char id[65];
    int state;                                 // 0 empty, 1 queued, 2 done
    int version;                               // manifest version counted
    uint64_t app, save, susp;
} uc[U_MAX];
static uint32_t uc_gen = ~0u;
static int u_cur = -1, u_phase, u_evict;
static struct walker uw;

static void usage_reset(void)
{
    w_stop(&uw);
    memset(uc, 0, sizeof uc);
    u_cur = -1;
}

static void usage_check_gen(void)
{
    uint32_t g = storage_generation();
    if (g != uc_gen) { uc_gen = g; usage_reset(); }
}

void appmgr_forget(const char *id)
{
    for (int i = 0; i < U_MAX; i++)
        if (uc[i].state && (!id || !strcmp(uc[i].id, id))) {
            if (i == u_cur) { w_stop(&uw); u_cur = -1; }
            uc[i].state = 0;
        }
}

static int app_version(const char *id)
{
    game_info_t gi;
    int i = games_find(id);
    return i >= 0 && games_internal(i, &gi, 0, 0, 0) == 0 ? gi.version : -1;
}

int appmgr_usage(const char *id, struct pin_app_usage *o)
{
    if (!id || !o || o->size < 8) return PIN_E_INVAL;
    usage_check_gen();
    if (!storage_mounted()) return PIN_E_NOENT;
    int v = app_version(id);
    if (v < 0) return PIN_E_NOENT;
    struct usage *e = 0;
    for (int i = 0; i < U_MAX; i++) if (uc[i].state && !strcmp(uc[i].id, id)) { e = &uc[i]; break; }
    if (e && e->state == 2 && e->version != v) { appmgr_forget(id); e = 0; }   // updated since
    if (e && e->state == 2) {
        struct pin_app_usage t;
        memset(&t, 0, sizeof t);
        t.device = PIN_DEV_CARD;
        t.app_bytes = e->app; t.save_bytes = e->save; t.suspend_bytes = e->susp;
        uint32_t n = o->size < sizeof t ? o->size : (uint32_t)sizeof t;
        t.size = n;
        memcpy(o, &t, n);
        return 0;
    }
    if (!e) {                                  // queue it
        for (int i = 0; i < U_MAX && !e; i++) if (!uc[i].state) e = &uc[i];
        if (!e) {                              // full: drop a counted one
            for (int k = 0; k < U_MAX && !e; k++) {
                u_evict = (u_evict + 1) % U_MAX;
                if (uc[u_evict].state == 2) e = &uc[u_evict];
            }
            if (!e) return PIN_E_AGAIN;
        }
        memset(e, 0, sizeof *e);
        snprintf(e->id, sizeof e->id, "%s", id);
        e->version = v;
        e->state = 1;
    }
    return PIN_E_AGAIN;
}

static void usage_root(char *p, size_t n, const char *id, int phase)
{
    snprintf(p, n, "%s/%s", phase == 0 ? PIN_GAMES : phase == 1 ? PIN_SAVES : SUSPEND_DIR, id);
}

// one walker step of the size counting; 0 = nothing to do
static int usage_step(void)
{
    if (u_cur < 0) {
        for (int i = 0; i < U_MAX; i++) if (uc[i].state == 1) { u_cur = i; break; }
        if (u_cur < 0) return 0;
        u_phase = 0;
        char p[160];
        usage_root(p, sizeof p, uc[u_cur].id, 0);
        uw.bytes = 0; uw.files = 0;
        w_start(&uw, p, 0);
    }
    if (w_step(&uw)) return 1;
    struct usage *e = &uc[u_cur];              // this folder done
    if (u_phase == 0) e->app = uw.bytes; else if (u_phase == 1) e->save = uw.bytes; else e->susp = uw.bytes;
    if (++u_phase > 2) { e->state = 2; u_cur = -1; return 1; }
    char p[160];
    usage_root(p, sizeof p, e->id, u_phase);
    uw.bytes = 0; uw.files = 0;
    w_start(&uw, p, 0);
    return 1;
}

// --------------------------------------------------------------- devices --
static struct { uint32_t gen; int ok; uint64_t size, free; } kf = { ~0u, 0, 0, 0 };

int appmgr_device(uint32_t i, struct pin_storage_device *o)
{
    if (!o || o->size < 8) return PIN_E_INVAL;
    struct pin_storage_device t;
    memset(&t, 0, sizeof t);
    if (i == 0) {
        storage_info_t si;
        storage_info(&si);
        t.kind = PIN_DEV_CARD;
        t.flags = storage_system_card() == 1 ? PIN_DEV_F_HOLDS_SYSTEM : 0;
        t.present = storage_mounted();
        t.read_only = t.present && si.read_only;
        t.can_install = t.present && !si.read_only;
        t.size_bytes = si.size_bytes;
        t.free_bytes = t.present ? si.free_bytes : 0;
        snprintf(t.label, sizeof t.label, "Game card");
    } else if (i == 1) {
        t.kind = PIN_DEV_SYSTEM;
        t.flags = sysdrive_on_sd && sysdrive_on_sd() ? PIN_DEV_F_HOLDS_SYSTEM : 0;
        t.present = key_ok();
        if (t.present) {
            uint32_t g = sysdrive_generation ? sysdrive_generation() : 0;
            if (g != kf.gen) {                 // FatFs keeps the free count after the first call
                FATFS *fs;
                DWORD fre;
                kf.gen = g;
                kf.ok = f_getfree("1:", &fre, &fs) == FR_OK;
                if (kf.ok) {
                    kf.size = (uint64_t)(fs->n_fatent - 2) * fs->csize * 512;
                    kf.free = (uint64_t)fre * fs->csize * 512;
                }
            }
            t.size_bytes = kf.ok ? kf.size : 0;
            t.free_bytes = kf.ok ? kf.free : 0;
        }
        t.can_install = 0;                     // apps run from the card only (for now)
        snprintf(t.label, sizeof t.label, "%s", t.flags ? "System partition" : "System key");
    } else {
        return PIN_E_NOENT;
    }
    uint32_t n = o->size < sizeof t ? o->size : (uint32_t)sizeof t;
    t.size = n;
    memcpy(o, &t, n);
    return 0;
}

// ------------------------------------------------------------ jobs + trash --
static struct {
    int state, progress, result;
    char text[48], error[64];
    int phase;                                 // 1 counting, 2 deleting
    int root;                                  // 0 card trash, 1 key trash
    uint32_t total;
} job;
static struct walker tw;                       // trash walker (job or quiet clean-up)
static int trash_dirty = 1, trash_cleaning;
static uint32_t trash_gen = ~0u;
static int job_finished, job_finished_result;

static const char *trash_root(int r) { return r == 0 ? CARD_TRASH : KEY_TRASH; }

static void title_of(const char *id, char *t, size_t n)
{
    game_info_t gi;
    int i = games_find(id);
    if (i >= 0 && games_internal(i, &gi, 0, 0, 0) == 0 && gi.title[0]) snprintf(t, n, "%s", gi.title);
    else snprintf(t, n, "%s", id);
}

// A request that can't start: reported like a failed job, so the UI can
// show why (job_status().error). Returns code.
static int refuse(int code, const char *fmt, const char *a)
{
    if (job.state == PIN_JOB_RUNNING) return code;   // keep the running job's status
    job.state = PIN_JOB_FAILED;
    job.result = code;
    job.progress = -1;
    job.text[0] = 0;
    snprintf(job.error, sizeof job.error, fmt, a);
    return code;
}

static void job_end(int result, const char *err)
{
    job.state = result ? PIN_JOB_FAILED : PIN_JOB_DONE;
    job.result = result;
    job.progress = result ? job.progress : 1000;
    snprintf(job.error, sizeof job.error, "%s", err ? err : "");
    job_finished = 1;
    job_finished_result = result;
    st_log("appmgr: %s: %s", job.text, result ? job.error : "done");
}

int appmgr_uninstall(const char *id, uint32_t flags)
{
    if (!id || !id[0]) return PIN_E_INVAL;
    if (job.state == PIN_JOB_RUNNING) return PIN_E_BUSY;
    if (!storage_mounted()) return refuse(PIN_E_IO, "%sThe game card is not ready", "");
    storage_info_t si;
    storage_info(&si);
    if (si.read_only) return refuse(PIN_E_ACCES, "%sThe game card is read-only", "");
    int gi = games_find(id);
    if (gi < 0) return PIN_E_NOENT;
    char title[40], users[40];
    title_of(id, title, sizeof title);
    if (appmgr_app_in_use(id)) return refuse(PIN_E_BUSY, "%s is running or suspended", title);
    int type = 0;
    games_internal(gi, 0, 0, &type, 0);
    if (type == 2 && games_engine_users(id, users, sizeof users) > 0)
        return refuse(PIN_E_BUSY, "%s uses this engine", users);

    char src[160];
    snprintf(src, sizeof src, "%s/%s", PIN_GAMES, id);
    if (to_trash(src, CARD_TRASH, id, "app") < 0) return refuse(PIN_E_IO, "%sCouldn't remove the app folder", "");
    snprintf(src, sizeof src, "%s/%s", SUSPEND_DIR, id);       // a snapshot this kernel can't restore
    to_trash(src, CARD_TRASH, id, "suspend");
    artcache_remove(id);                       // the screenshot kept as its card art
    if (!(flags & PIN_UNINSTALL_KEEP_SAVES)) {
        snprintf(src, sizeof src, "%s/%s", PIN_SAVES, id);
        to_trash(src, CARD_TRASH, id, "saves");
        if (key_ok()) {
            snprintf(src, sizeof src, "%s/%s", LOCAL_DIR, id);
            to_trash(src, KEY_TRASH, id, "local");
        }
    }
    games_path_changed(PIN_GAMES);
    games_rescan();                            // gone from app_scan now
    appmgr_forget(id);

    w_stop(&tw);                               // the job empties all trash, leftovers too
    trash_cleaning = 0;
    memset(&job, 0, sizeof job);
    job.state = PIN_JOB_RUNNING;
    job.progress = 0;
    snprintf(job.text, sizeof job.text, "Uninstalling %.34s", title);
    job.phase = 1; job.root = 0;
    tw.bytes = 0; tw.files = 0;
    w_start(&tw, trash_root(0), 0);
    st_log("appmgr: uninstalling %s%s", id, (flags & PIN_UNINSTALL_KEEP_SAVES) ? " (keeping saves)" : "");
    return 0;
}

int appmgr_move(const char *id, uint32_t device)
{
    if (!id) return PIN_E_INVAL;
    if (games_find(id) < 0) return PIN_E_NOENT;
    if (job.state == PIN_JOB_RUNNING) return PIN_E_BUSY;
    (void)device;                              // the card is the only device apps can live on today
    return PIN_E_INVAL;
}

int appmgr_clear_saves(const char *id)
{
    if (!id || !id[0] || strchr(id, '/') || strchr(id, '\\') || !strcmp(id, "..") || !strcmp(id, ".")) return PIN_E_INVAL;
    if (!storage_mounted()) return PIN_E_IO;
    char src[160], title[40];
    title_of(id, title, sizeof title);
    if (appmgr_app_in_use(id)) return refuse(PIN_E_BUSY, "%s is running or suspended", title);
    snprintf(src, sizeof src, "%s/%s", PIN_SAVES, id);
    int r = to_trash(src, CARD_TRASH, id, "saves");
    if (r == 0) return PIN_E_NOENT;
    if (r < 0) return PIN_E_IO;
    appmgr_forget(id);
    trash_dirty = 1;
    st_log("appmgr: cleared the saves of %s", id);
    return 0;
}

int appmgr_job(struct pin_job_status *o)
{
    if (!o || o->size < 8) return PIN_E_INVAL;
    struct pin_job_status t;
    memset(&t, 0, sizeof t);
    t.state = (uint32_t)job.state;
    t.progress = job.state == PIN_JOB_IDLE ? -1 : job.progress;
    t.result = job.result;
    snprintf(t.text, sizeof t.text, "%s", job.text);
    snprintf(t.error, sizeof t.error, "%s", job.error);
    uint32_t n = o->size < sizeof t ? o->size : (uint32_t)sizeof t;
    t.size = n;
    memcpy(o, &t, n);
    return 0;
}

// one step of the uninstall job: count everything in the trash, then delete it
static int job_step(void)
{
    if (w_step(&tw)) {
        if (job.phase == 2 && job.total) {
            uint32_t p = (uint32_t)((uint64_t)tw.files * 1000 / job.total);
            job.progress = (int)(p > 999 ? 999 : p);
        }
        return 1;
    }
    if (tw.err && job.phase == 2) {
        char e[64];
        snprintf(e, sizeof e, "Couldn't delete everything (error %d)", tw.err);
        job_end(PIN_E_IO, e);
        trash_dirty = 0;                       // retried after the next card change
        return 1;
    }
    if (job.root == 0 && key_ok()) {           // same phase on the key's trash
        job.root = 1;
        w_start(&tw, trash_root(1), job.phase == 2);
        return 1;
    }
    if (job.phase == 1) {                      // counted: now delete
        job.total = tw.files;
        job.phase = 2; job.root = 0;
        tw.bytes = 0; tw.files = 0;
        w_start(&tw, trash_root(0), 1);
        return 1;
    }
    job_end(0, 0);
    trash_dirty = 0;
    return 1;
}

// quiet clean-up of leftovers (clear_saves, an interrupted uninstall)
static int trash_step(void)
{
    if (!trash_cleaning) {
        if (!trash_dirty) return 0;
        trash_dirty = 0;
        trash_cleaning = 1;
        job.root = 0;
        tw.bytes = 0; tw.files = 0;
        w_start(&tw, trash_root(0), 1);
    }
    if (w_step(&tw)) return 1;
    if (tw.err) st_log("appmgr: trash clean-up stopped (error %d)", tw.err);
    if (!tw.err && job.root == 0 && key_ok()) {
        job.root = 1;
        w_start(&tw, trash_root(1), 1);
        return 1;
    }
    trash_cleaning = 0;
    return 1;
}

int appmgr_frame(int *result)
{
    usage_check_gen();
    uint32_t g = storage_generation();
    if (g != trash_gen) { trash_gen = g; trash_dirty = 1; }
    if (storage_state() == CARD_BUSY) return 0;  // the card's own jobs first
    if (!storage_mounted()) {
        if (job.state == PIN_JOB_RUNNING) { w_stop(&tw); job_end(PIN_E_IO, "The game card was removed"); }
        trash_cleaning = 0;
    } else {
        uint64_t t0 = st_ms();
        for (int n = 0; n < BUDGET_STEPS && st_ms() - t0 < BUDGET_MS; n++) {
            int busy = job.state == PIN_JOB_RUNNING ? job_step() : trash_step();
            busy |= usage_step();
            if (!busy) break;
        }
    }
    if (job_finished) {
        job_finished = 0;
        if (result) *result = job_finished_result;
        return 1;
    }
    return 0;
}

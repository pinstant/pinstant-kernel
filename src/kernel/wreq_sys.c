// wreq_sys.c - worker request ops, carried out on core 0 (wreq.h). GPL-2.0-or-later.
//
// Each op runs in core 0's chore loop with the owner's permissions and
// sandbox, as if the owner had made the call: files through the same
// sandbox paths as fs_open (abi_req_path), sockets through net_abi.c with
// the owner as the handle owner (so they are the program's sockets, closed
// by netabi_release at its exit). Subsystem locks are only ever TRIED: a
// lock somebody holds (an install slice holds L_FS for up to 8 ms) makes the
// op wait for the next pass instead of stalling audio and net on core 0.
// Big reads and writes move WREQ_CHUNK bytes per pass.
//
// Files opened through requests live in their own table (not the program's
// fds, which only its main thread touches), owned by the program and
// closed at its teardown.
#include <stdlib.h>
#include <string.h>
#include "wreq.h"
#include "loader_int.h"
#include "spin.h"
#include "rng.h"
#include "applife.h"
#include "suspend.h"
#include "storage_int.h"
#include "store_backup.h"
#include "../fatfs/ff.h"
#include "../net/net_abi.h"

#define WREQ_FILES 16
#define WREQ_CHUNK (16u << 10)

int abi_req_path(struct prog *p, uint32_t root, const char *path, char *out, size_t outsz, int write);
int abi_req_fr(int fr);
int64_t abi_req_fat_time(uint16_t d, uint16_t t);

struct wfile {
    struct prog *owner;
    uint32_t gen, dir, oflags;
    FIL f;
    DIR d;
};
static struct wfile *files[WREQ_FILES];
static uint32_t file_gen;

static struct wfile *file_get(struct prog *p, int64_t h)
{
    if (h <= 0) return 0;
    unsigned i = (unsigned)(h & 0xff);
    if (!i || i > WREQ_FILES) return 0;
    struct wfile *f = files[i - 1];
    return f && f->owner == p && (int64_t)f->gen == (h >> 8) ? f : 0;
}

static int is_write(uint32_t flags) { return (flags & (PIN_O_WRITE | PIN_O_CREATE | PIN_O_TRUNC | PIN_O_APPEND)) != 0; }

// ------------------------------------------------------------------ files --
static int64_t file_open(struct wreq_slot *s)
{
    struct prog *p = s->owner;
    uint32_t root = (uint32_t)s->r.a, flags = (uint32_t)s->r.b;
    int write = is_write(flags);
    char fp[300];
    int e = abi_req_path(p, root, s->str, fp, sizeof fp, write);
    if (e) return e;
    // stores.json changes take a protected snapshot first (store_backup.c),
    // which is the main thread's business: refused here.
    if (write && store_backup_is_store(fp)) return PIN_E_ACCES;
    unsigned slot = WREQ_FILES;
    for (unsigned i = 0; i < WREQ_FILES; i++) if (!files[i]) { slot = i; break; }
    if (slot == WREQ_FILES) return PIN_E_NOMEM;
    struct wfile *f = calloc(1, sizeof *f);
    if (!f) return PIN_E_NOMEM;
    FRESULT r;
    if (flags & PIN_O_DIRECTORY) {
        if (write) { free(f); return PIN_E_INVAL; }
        r = f_opendir(&f->d, fp);
        if (r) { free(f); return r == FR_NO_PATH ? PIN_E_NOENT : abi_req_fr(r); }
        f->dir = 1;
    } else {
        BYTE mode = 0;
        if (flags & PIN_O_READ) mode |= FA_READ;
        if (flags & (PIN_O_WRITE | PIN_O_APPEND | PIN_O_TRUNC)) mode |= FA_WRITE;
        if (!(mode & (FA_READ | FA_WRITE))) mode |= FA_READ;
        if (flags & PIN_O_CREATE) {
            mode |= (flags & PIN_O_EXCL) ? FA_CREATE_NEW : (flags & PIN_O_TRUNC) ? FA_CREATE_ALWAYS : FA_OPEN_ALWAYS;
            mode |= FA_WRITE;
        }
        r = f_open(&f->f, fp, mode);
        if (r) { free(f); return abi_req_fr(r); }
        if ((flags & PIN_O_TRUNC) && !(flags & PIN_O_CREATE)) f_truncate(&f->f);
        if (flags & PIN_O_APPEND) f_lseek(&f->f, f_size(&f->f));
    }
    f->owner = p;
    f->oflags = flags;
    f->gen = ++file_gen & 0x7fffff;
    if (!f->gen) f->gen = file_gen = 1;
    files[slot] = f;                                  // core 0 alone adds; teardown removes only its own
    return ((int64_t)f->gen << 8) | (slot + 1);
}

static int file_close(struct prog *p, int64_t h)
{
    struct wfile *f = file_get(p, h);
    if (!f) return PIN_E_BADF;
    FRESULT r = FR_OK;
    if (!p->card_gone) r = f->dir ? f_closedir(&f->d) : f_close(&f->f);
    files[(h & 0xff) - 1] = 0;
    free(f);
    return p->card_gone ? 0 : abi_req_fr(r);
}

// A chunk of a READ or WRITE: aux counts the bytes moved so far.
static int file_rw(struct wreq_slot *s)
{
    struct wfile *f = file_get(s->owner, s->r.a);
    if (!f || f->dir) { s->result = PIN_E_BADF; return WREQ_X_DONE; }
    if (s->owner->card_gone) { s->result = PIN_E_GONE; return WREQ_X_DONE; }
    uint64_t left = s->r.len - (uint64_t)s->aux;
    UINT k = left > WREQ_CHUNK ? WREQ_CHUNK : (UINT)left, n = 0;
    FRESULT r = FR_OK;
    if (s->r.op == PIN_REQ_FILE_READ) r = k ? f_read(&f->f, s->buf + s->aux, k, &n) : FR_OK;
    else {
        if (!is_write(f->oflags)) { s->result = PIN_E_BADF; return WREQ_X_DONE; }
        r = k ? f_write(&f->f, s->buf + s->aux, k, &n) : FR_OK;
    }
    if (r) {
        s->result = s->aux ? s->aux : abi_req_fr(r);
    } else {
        s->aux += n;
        if (n == k && (uint64_t)s->aux < s->r.len) return WREQ_X_AGAIN;
        s->result = s->aux;
        if (s->r.op == PIN_REQ_FILE_WRITE && !s->aux && s->r.len) s->result = PIN_E_NOSPC;
    }
    if (s->r.op == PIN_REQ_FILE_READ && s->result > 0) s->out_len = (uint32_t)s->result;
    return WREQ_X_DONE;
}

static int64_t file_seek(struct prog *p, int64_t h, int64_t off, int64_t whence)
{
    struct wfile *f = file_get(p, h);
    if (!f || f->dir) return PIN_E_BADF;
    int64_t base = whence == PIN_SEEK_SET ? 0 : whence == PIN_SEEK_CUR ? (int64_t)f_tell(&f->f) :
                   whence == PIN_SEEK_END ? (int64_t)f_size(&f->f) : -1;
    if (base < 0 || base + off < 0) return PIN_E_INVAL;
    FRESULT r = f_lseek(&f->f, (FSIZE_t)(base + off));
    return r ? abi_req_fr(r) : (int64_t)f_tell(&f->f);
}

static int64_t file_stat(struct wreq_slot *s)
{
    char fp[300];
    int e = abi_req_path(s->owner, (uint32_t)s->r.a, s->str, fp, sizeof fp, 0);
    if (e) return e;
    struct pin_stat *o = &s->out.st;
    memset(o, 0, sizeof *o);
    s->out_len = sizeof *o;
    if (!s->str[0]) { o->type = PIN_FT_DIR; return 0; }
    FILINFO fi;
    FRESULT r = f_stat(fp, &fi);
    if (r) { s->out_len = 0; return abi_req_fr(r); }
    o->size = fi.fsize;
    o->mtime_us = abi_req_fat_time(fi.fdate, fi.ftime);
    o->type = (fi.fattrib & AM_DIR) ? PIN_FT_DIR : PIN_FT_FILE;
    return 0;
}

static int64_t dir_read(struct wreq_slot *s)
{
    struct wfile *f = file_get(s->owner, s->r.a);
    if (!f || !f->dir) return PIN_E_BADF;
    FILINFO fi;
    for (;;) {
        FRESULT r = f_readdir(&f->d, &fi);
        if (r) return abi_req_fr(r);
        if (!fi.fname[0]) return 0;
        if (strcmp(fi.fname, ".verified")) break;      // installer marker, hidden as in fs_readdir
    }
    struct pin_dirent *o = &s->out.de;
    memset(o, 0, sizeof *o);
    size_t n = strlen(fi.fname);
    if (n > sizeof o->name - 1) n = sizeof o->name - 1;
    memcpy(o->name, fi.fname, n);
    o->size = fi.fsize;
    o->mtime_us = abi_req_fat_time(fi.fdate, fi.ftime);
    o->type = (fi.fattrib & AM_DIR) ? PIN_FT_DIR : PIN_FT_FILE;
    s->out_len = sizeof *o;
    return 1;
}

static int exec_file(struct wreq_slot *s)
{
    if (s->owner->card_gone && s->r.op != PIN_REQ_FILE_CLOSE) { s->result = PIN_E_GONE; return WREQ_X_DONE; }
    if (spin_live && !spin_trylock(L_FS)) return WREQ_X_BUSY;
    int x = WREQ_X_DONE;
    switch (s->r.op) {
    case PIN_REQ_FILE_OPEN: s->result = file_open(s); break;
    case PIN_REQ_FILE_CLOSE: s->result = file_close(s->owner, s->r.a); break;
    case PIN_REQ_FILE_READ: case PIN_REQ_FILE_WRITE: x = file_rw(s); break;
    case PIN_REQ_FILE_SEEK: s->result = file_seek(s->owner, s->r.a, s->r.b, s->r.c); break;
    case PIN_REQ_FILE_STAT: s->result = file_stat(s); break;
    case PIN_REQ_DIR_READ: s->result = dir_read(s); break;
    }
    if (spin_live) spin_unlock(L_FS);
    return x;
}

// -------------------------------------------------------------------- net --
static int exec_net(struct wreq_slot *s, uint64_t now)
{
    // The full "net" permission: "multiplayer"-only programs keep their
    // store-host checks on the main thread's calls.
    if (!(s->owner->perms & PIN_PERM_NET)) { s->result = PIN_E_ACCES; return WREQ_X_DONE; }
    if (spin_live && !spin_trylock(L_NET)) return WREQ_X_BUSY;
    const void *o = s->owner;
    int h = (int)s->r.a, x = WREQ_X_DONE;
    int64_t r;
    switch (s->r.op) {
    case PIN_REQ_NET_RESOLVE:
        if (!s->aux) {
            r = netabi_resolve_start(o, s->str);
            if (r < 0) { s->result = r; break; }
            s->aux = r + 1;
        }
        r = netabi_resolve_result(o, (int)s->aux - 1, &s->out.ip);
        if (r == 0) {
            if (now < s->deadline) { x = WREQ_X_BLOCKED; break; }
            netabi_resolve_cancel(o, (int)s->aux - 1);
            r = PIN_E_TIMEDOUT;
        }
        s->aux = 0;                                   // done or failed: the handle is gone
        s->result = r;
        s->out_len = r == 1 ? sizeof s->out.ip : 0;
        break;
    case PIN_REQ_NET_CONNECT:
        s->result = s->r.b <= 0 || s->r.b > 65535 ? PIN_E_INVAL : netabi_tcp_connect(o, (uint32_t)s->r.a, (uint16_t)s->r.b);
        break;
    case PIN_REQ_NET_STATE:
        s->result = netabi_state(o, h);
        if (s->result == PIN_NET_S_CONNECTING) x = WREQ_X_BLOCKED;
        break;
    case PIN_REQ_NET_SEND:
        s->result = netabi_send(o, h, s->buf, s->r.len);
        if (s->result == 0 && s->r.len) x = WREQ_X_BLOCKED;
        break;
    case PIN_REQ_NET_RECV:
        s->result = netabi_recv(o, h, s->buf, s->r.len);
        if (s->result == 0 && s->r.len) x = WREQ_X_BLOCKED;
        s->out_len = s->result > 0 ? (uint32_t)s->result : 0;
        break;
    case PIN_REQ_NET_CLOSE:
        s->result = s->r.b ? netabi_abort(o, h) : netabi_close(o, h);
        break;
    }
    if (spin_live) spin_unlock(L_NET);
    return x;
}

// ------------------------------------------------------------------ entry --
int wreq_exec(struct wreq_slot *s, uint64_t now)
{
    switch (s->r.op) {
    case PIN_REQ_FILE_OPEN: case PIN_REQ_FILE_CLOSE: case PIN_REQ_FILE_READ: case PIN_REQ_FILE_WRITE:
    case PIN_REQ_FILE_SEEK: case PIN_REQ_FILE_STAT: case PIN_REQ_DIR_READ:
        return exec_file(s);
    case PIN_REQ_NET_RESOLVE: case PIN_REQ_NET_CONNECT: case PIN_REQ_NET_STATE: case PIN_REQ_NET_SEND:
    case PIN_REQ_NET_RECV: case PIN_REQ_NET_CLOSE:
        return exec_net(s, now);
    case PIN_REQ_TIME_UTC: {
        int64_t t = st_wall_time();
        if (!t) { s->out.t = (int64_t)abi_prog_time_us(s->owner); s->result = PIN_TIME_UNKNOWN; }
        else {
            extern int nettime_source(void) __attribute__((weak));
            s->out.t = t * 1000000;
            s->result = nettime_source && nettime_source() ? PIN_TIME_SYNCED : PIN_TIME_ESTIMATED;
        }
        s->out_len = sizeof s->out.t;
        return WREQ_X_DONE;
    }
    case PIN_REQ_SUSPEND_LIST: {                      // app_suspend_list for a worker: reads the card (L_FS)
        if (!(s->owner->perms & PIN_PERM_APPS_MANAGE)) { s->result = PIN_E_ACCES; return WREQ_X_DONE; }
        if (spin_live && !spin_trylock(L_FS)) return WREQ_X_BUSY;
        struct applife_susp *items = malloc(sizeof *items * (ABI_SUSP_CAP + 1));
        uint32_t max = (uint32_t)(s->r.len / sizeof(struct pin_suspend_entry));
        s->result = items ? abi_suspend_list_fill(items, ABI_SUSP_CAP, (struct pin_suspend_entry *)s->buf, max, (uint32_t)s->r.a) : PIN_E_NOMEM;
        free(items);
        if (spin_live) spin_unlock(L_FS);
        int64_t got = s->result < 0 ? 0 : s->result - s->r.a;
        if (got < 0) got = 0;
        if (got > max) got = max;
        s->out_len = (uint32_t)got * sizeof(struct pin_suspend_entry);
        return WREQ_X_DONE;
    }
    case PIN_REQ_RANDOM: {
        int r = s->r.len ? rng_read(s->buf, (size_t)s->r.len) : 0;
        s->result = r == RNG_NOT_READY ? PIN_E_AGAIN : r ? PIN_E_IO : (int64_t)s->r.len;
        s->out_len = s->result > 0 ? (uint32_t)s->result : 0;
        return WREQ_X_DONE;
    }
    }
    s->result = PIN_E_INVAL;
    return WREQ_X_DONE;
}

int wreq_drop(struct wreq_slot *s)
{
    if (s->r.op != PIN_REQ_NET_RESOLVE || !s->aux) return WREQ_X_DONE;
    if (spin_live && !spin_trylock(L_NET)) return WREQ_X_BUSY;
    netabi_resolve_cancel(s->owner, (int)s->aux - 1);
    s->aux = 0;
    if (spin_live) spin_unlock(L_NET);
    return WREQ_X_DONE;
}

void wreq_sys_owner_gone(struct prog *p)
{
    // Teardown, after wreq_owner_gone made sure core 0 runs nothing of p.
    for (unsigned i = 0; i < WREQ_FILES; i++) {
        struct wfile *f = files[i];
        if (!f || f->owner != p) continue;
        if (!p->card_gone) { if (f->dir) f_closedir(&f->d); else f_close(&f->f); }   // FatFs takes L_FS
        files[i] = 0;
        free(f);
    }
}

void wreq_kick(void) { __asm__ volatile("sev" ::: "memory"); }

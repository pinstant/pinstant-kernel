// sysupdate.c - install the latest dashboard from the default store onto the
// system drive (PLATFORM_PLAN.md 3a, "Core image" v1.9d): the recovery
// screen's sysboot_install_latest().
//
//   1. GET <store>/api/v1/system/updates?shell=<id>:<installed|0>[&os=org.pinstant.os:<v>]&channel=dev
//      (X-Pinstant-ABI: <major>.<minor>) -> shell.latest.full {url, size, sha256}
//   2. download it to 1:/system/tmp/shell.tar.zst (sha256 + size checked)
//   3. zstd + tar into 1:/system/tmp/unpack/, every file checked against the
//      manifest (same rules as mkbootdrive.py unpack_package / verify_pkg)
//   4. rename to 1:/system/shells/<id>/<version>/, write system/shell.json
// The caller's progress(pct) draws a frame and pumps the network; it is
// called all the time while waiting, so the screen keeps animating.
// Host test: test/sysupdate_host (-DSYSUPDATE_HOST).
// Always built. GPL-2.0-or-later (this project).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dev_overlay.h"
#include "semver.h"
#include "sysupdate.h"
#include "sysboot.h"
#include "sysdrive.h"
#include "storage_int.h"
#include "pin_abi.h"
#include "../lib/json.h"
#include "../lib/sha256.h"
#include "../lib/tar.h"
#include "../lib/zstd.h"
#include "../lib/http.h"
#ifndef SYSUPDATE_HOST
#include "../net/ktls.h"
#endif
#ifndef SYSUPDATE_HOST
#include "kernel.h"
#include "../net/net.h"
void net_kernel_frame(void);
void net_kernel_idle(void);
#else
int sysupdate_host_online(void);       // the host harness
#endif

#define SYSP(p)        SYS_DRV p
#define STORES_JSON    SYSP("/system/stores.json")
#define SHELL_JSON     SYSP("/system/shell.json")
#define SHELLS_DIR     SYSP("/system/shells")
#define TMP_DIR        SYSP("/system/tmp")
#define TMP_PKG        TMP_DIR "/shell.tar.zst"
#define TMP_UNPACK     TMP_DIR "/unpack"

// ----------------------------------------------------------- store URL ---
static int url_ok(const char *u)          // http://host[:port] or https://host[:port] (ktls.c)
{
    size_t k = !strncmp(u, "http://", 7) ? 7 : !strncmp(u, "https://", 8) ? 8 : 0;
    if (!k || !u[k] || u[k] == '/') return 0;
    for (const char *c = u; *c; c++) if ((unsigned char)*c <= ' ' || *c == '"') return 0;
    return 1;
}

int sysupdate_store_url(char *out, size_t n)
{
    snprintf(out, n, "%s", SYSUPDATE_DEFAULT_STORE);
    size_t len;
    char *js = st_read_file(STORES_JSON, 64 * 1024, &len);
    if (!js) return 0;
    int from_file = 0;
    json_tok_t *t = malloc(sizeof *t * 512);
    int nt = t ? json_parse(js, len, t, 512) : -1;
    char u[200];
    if (nt > 0 && t[0].type == JSON_ARR && t[0].size > 0) {
        int e = json_arr_get(t, nt, 0, 0);
        if (e >= 0 && t[e].type == JSON_OBJ && !json_get_str(js, t, nt, e, "url", u, sizeof u) && url_ok(u)) {
            size_t l = strlen(u);
            while (l > 7 && u[l - 1] == '/') u[--l] = 0;
            snprintf(out, n, "%s", u);
            from_file = 1;
        }
    }
    free(t);
    free(js);
    return from_file;
}

// ------------------------------------------------------- unpack + verify ---
typedef struct { char path[TAR_PATH_MAX]; uint64_t size; char sha[65]; } ent_t;
typedef struct {
    const char *root;
    ent_t *e;
    int n, cap;
    FIL f;
    int open;
    sha256_ctx sha;
    int err;                    // PIN_E_* once something failed
    char *why;
    size_t wsz;
} unp_t;

// relative, '/'-separated, no empty / "." / ".." parts, no '\\' or ':'
static int safe_rel(const char *p)
{
    if (!p[0] || p[0] == '/' || strlen(p) > 200) return 0;
    for (const char *s = p; *s; ) {
        const char *e = s;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - s);
        if (!n || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return 0;
        for (const char *q = s; q < e; q++) if (*q == '\\' || *q == ':' || (unsigned char)*q < 32) return 0;
        s = *e ? e + 1 : e;
    }
    return 1;
}

static int u_fail(unp_t *s, int err, const char *msg, const char *arg)
{
    if (!s->err) { s->err = err; snprintf(s->why, s->wsz, "%s%s%.60s", msg, arg ? " " : "", arg ? arg : ""); }
    return -1;
}

static int u_entry(void *u, const char *path, uint64_t size, int type)
{
    unp_t *s = u;
    while (path[0] == '.' && path[1] == '/') path += 2;
    char rel[TAR_PATH_MAX];
    snprintf(rel, sizeof rel, "%s", path);
    size_t L = strlen(rel);
    while (L && rel[L - 1] == '/') rel[--L] = 0;
    if (!L || !strcmp(rel, ".")) return 0;                     // the root entry
    if (!safe_rel(rel)) return u_fail(s, PIN_E_ACCES, "unsafe path in package:", rel);
    char full[TAR_PATH_MAX + 64];
    snprintf(full, sizeof full, "%s/%s", s->root, rel);
    if (type == TAR_DIR) return st_mkdir_p(full) == FR_OK ? 0 : u_fail(s, PIN_E_IO, "mkdir failed:", rel);
    if (type != TAR_FILE) return 0;                            // links etc.: ignored (not extracted)
    for (int i = 0; i < s->n; i++) if (!strcmp(s->e[i].path, rel)) return u_fail(s, PIN_E_INVAL, "duplicate file", rel);
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 64;
        if (nc > 4096) return u_fail(s, PIN_E_INVAL, "too many files", 0);
        ent_t *ne = realloc(s->e, sizeof *ne * (size_t)nc);
        if (!ne) return u_fail(s, PIN_E_NOMEM, "out of memory", 0);
        s->e = ne; s->cap = nc;
    }
    char *slash = strrchr(full, '/');
    *slash = 0;
    if (st_mkdir_p(full) != FR_OK) return u_fail(s, PIN_E_IO, "mkdir failed:", rel);
    *slash = '/';
    FRESULT r = f_open(&s->f, full, FA_CREATE_ALWAYS | FA_WRITE);
    if (r != FR_OK) return u_fail(s, PIN_E_IO, "create failed:", rel);
    s->open = 1;
    ent_t *e = &s->e[s->n++];
    snprintf(e->path, sizeof e->path, "%s", rel);
    e->size = 0;
    e->sha[0] = 0;
    (void)size;
    sha256_init(&s->sha);
    return 0;
}

static int u_data(void *u, const void *p, size_t n)
{
    unp_t *s = u;
    if (!s->open) return 0;
    UINT bw = 0;
    FRESULT r = f_write(&s->f, p, (UINT)n, &bw);
    if (r != FR_OK || bw != n) return u_fail(s, r == FR_OK ? PIN_E_NOSPC : PIN_E_IO, r == FR_OK ? "the system drive is full" : "write failed", 0);
    sha256_update(&s->sha, p, n);
    s->e[s->n - 1].size += n;
    return 0;
}

static int u_end(void *u)
{
    unp_t *s = u;
    if (!s->open) return 0;
    s->open = 0;
    if (f_close(&s->f) != FR_OK) return u_fail(s, PIN_E_IO, "close failed", 0);
    uint8_t d[32];
    sha256_final(&s->sha, d);
    sha256_hex(d, s->e[s->n - 1].sha);
    return 0;
}

static ent_t *find_ent(unp_t *s, const char *path)
{
    for (int i = 0; i < s->n; i++) if (!strcmp(s->e[i].path, path)) return &s->e[i];
    return 0;
}

// Check the unpacked files against tmpdir/manifest.json. 0 ok.
static int check_manifest(unp_t *s, const char *want_id, const char *want_type, long *version)
{
    char p[TAR_PATH_MAX + 64];
    snprintf(p, sizeof p, "%s/manifest.json", s->root);
    if (!find_ent(s, "manifest.json")) return u_fail(s, PIN_E_INVAL, "package has no manifest.json", 0);
    size_t len;
    char *js = st_read_file(p, 256 * 1024, &len);
    if (!js) return u_fail(s, PIN_E_IO, "can't read manifest.json", 0);
    int maxt = 4096;
    json_tok_t *t = malloc(sizeof *t * (size_t)maxt);
    int nt = t ? json_parse(js, len, t, maxt) : -1;
    int rc = -1;
    char id[80] = "", type[16] = "", entry[TAR_PATH_MAX] = "game.elf";
    int64_t v = -1;
    if (nt <= 0 || t[0].type != JSON_OBJ) { u_fail(s, PIN_E_INVAL, "manifest.json unreadable", 0); goto out; }
    json_get_str(js, t, nt, 0, "id", id, sizeof id);
    json_get_str(js, t, nt, 0, "type", type, sizeof type);
    json_get_str(js, t, nt, 0, "entry", entry, sizeof entry);
    if (strcmp(id, want_id)) { u_fail(s, PIN_E_INVAL, "package is", id[0] ? id : "(no id)"); goto out; }
    if (strcmp(type, want_type)) { u_fail(s, PIN_E_INVAL, "wrong package type", type[0] ? type : "(none)"); goto out; }
    int is_os = !strcmp(want_type, "os");
    if (is_os) snprintf(entry, sizeof entry, "kernel8.img");
    if (json_get_int(js, t, nt, 0, "version", &v) || v < 0 || v > 999999999) { u_fail(s, PIN_E_INVAL, "manifest: bad version", 0); goto out; }
    int fa = json_obj_get(js, t, nt, 0, "files");
    if (fa < 0 || t[fa].type != JSON_ARR || !t[fa].size) { u_fail(s, PIN_E_INVAL, "manifest has no files", 0); goto out; }
    int listed = 0, entry_listed = 0;
    for (int k = 0; k < t[fa].size; k++) {
        int o = json_arr_get(t, nt, fa, k);
        char rel[TAR_PATH_MAX], hex[72];
        int64_t size = -1;
        if (o < 0 || json_get_str(js, t, nt, o, "path", rel, sizeof rel) || json_get_str(js, t, nt, o, "sha256", hex, sizeof hex) ||
            json_get_int(js, t, nt, o, "size", &size) || !safe_rel(rel)) { u_fail(s, PIN_E_INVAL, "manifest: bad files entry", 0); goto out; }
        for (char *q = hex; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q - 'A' + 'a');
        if (!strcmp(rel, "manifest.json")) continue;
        ent_t *e = find_ent(s, rel);
        if (!e) { u_fail(s, PIN_E_INVAL, "missing file", rel); goto out; }
        if ((int64_t)e->size != size || strcmp(e->sha, hex)) { u_fail(s, PIN_E_INVAL, "sha256/size mismatch:", rel); goto out; }
        if (!strcmp(rel, entry)) entry_listed = 1;
        if (is_os && !strcmp(rel, "os.json")) listed |= 1 << 20;
        listed++;
    }
    // every extracted file but the manifest must be listed
    for (int i = 0; i < s->n; i++) {
        if (!strcmp(s->e[i].path, "manifest.json")) continue;
        int found = 0;
        for (int k = 0; k < t[fa].size && !found; k++) {
            int o = json_arr_get(t, nt, fa, k);
            int pv = o >= 0 ? json_obj_get(js, t, nt, o, "path") : -1;
            if (pv >= 0 && json_streq(js, &t[pv], s->e[i].path)) found = 1;
        }
        if (!found) { u_fail(s, PIN_E_INVAL, "file not in the manifest:", s->e[i].path); goto out; }
    }
    if (!entry_listed) { u_fail(s, PIN_E_INVAL, "entry not in files:", entry); goto out; }
    if (is_os && !(listed & (1 << 20))) { u_fail(s, PIN_E_INVAL, "OS package without os.json", 0); goto out; }
    *version = (long)v;
    (void)listed;
    rc = 0;
out:
    free(t);
    free(js);
    return rc;
}

static int unpack_pkg(const char *pkg, const char *tmpdir, const char *want_id, const char *want_type, long *version,
                      void (*tick)(int pct, void *ctx), void *ctx, char *why, size_t wsz);
int sysupdate_unpack_shell(const char *pkg, const char *tmpdir, const char *want_id, long *version,
                           void (*tick)(int pct, void *ctx), void *ctx, char *why, size_t wsz)
{
    return unpack_pkg(pkg, tmpdir, want_id, "shell", version, tick, ctx, why, wsz);
}
static int unpack_pkg(const char *pkg, const char *tmpdir, const char *want_id, const char *want_type, long *version,
                      void (*tick)(int pct, void *ctx), void *ctx, char *why, size_t wsz)
{
    unp_t s;
    memset(&s, 0, sizeof s);
    s.root = tmpdir; s.why = why; s.wsz = wsz;
    why[0] = 0;
    const size_t inSz = 64 * 1024, outSz = 128 * 1024;
    uint8_t *ib = malloc(inSz), *ob = malloc(outSz);
    ZSTD_DCtx *z = ZSTD_createDCtx();
    FIL in;
    int in_open = 0;
    size_t zr = 1;
    int tres = 0;
    if (!ib || !ob || !z) { u_fail(&s, PIN_E_NOMEM, "out of memory", 0); goto out; }
    ZSTD_DCtx_setParameter(z, ZSTD_d_windowLogMax, 27);
    if (st_rm_rf(tmpdir) != FR_OK || st_mkdir_p(tmpdir) != FR_OK) { u_fail(&s, PIN_E_IO, "can't make", tmpdir); goto out; }
    if (f_open(&in, pkg, FA_READ) != FR_OK) { u_fail(&s, PIN_E_IO, "can't open the download", 0); goto out; }
    in_open = 1;
    uint64_t total = f_size(&in), done = 0;
    tar_reader tr;
    memset(&tr, 0, sizeof tr);
    tr.on_entry = u_entry; tr.on_data = u_data; tr.on_end = u_end; tr.u = &s;
    tar_init(&tr);
    for (;;) {
        UINT br = 0;
        if (f_read(&in, ib, (UINT)inSz, &br) != FR_OK) { u_fail(&s, PIN_E_IO, "read error", 0); break; }
        if (!br) break;
        done += br;
        if (tick) tick(total ? (int)(done * 100 / total) : 0, ctx);
        ZSTD_inBuffer zi = { ib, br, 0 };
        while (zi.pos < zi.size && !s.err && tres == 0) {
            ZSTD_outBuffer zo = { ob, outSz, 0 };
            zr = ZSTD_decompressStream(z, &zo, &zi);
            if (ZSTD_isError(zr)) { u_fail(&s, PIN_E_INVAL, "zstd:", ZSTD_getErrorName(zr)); break; }
            if (zo.pos) tres = tar_feed(&tr, ob, zo.pos);
        }
        if (s.err || tres < 0) break;
    }
    if (s.open) { f_close(&s.f); s.open = 0; }
    if (s.err) goto out;
    if (tres < 0) { u_fail(&s, PIN_E_INVAL, "bad tar", 0); goto out; }
    if (zr != 0) { u_fail(&s, PIN_E_INVAL, "truncated package (zstd)", 0); goto out; }
    if (tres != TAR_END && tar_finish(&tr) != TAR_OK) { u_fail(&s, PIN_E_INVAL, "truncated package (tar)", 0); goto out; }
    check_manifest(&s, want_id, want_type, version);
out:
    if (in_open) f_close(&in);
    if (s.open) f_close(&s.f);
    ZSTD_freeDCtx(z);
    free(ib);
    free(ob);
    free(s.e);
    if (s.err) st_rm_rf(tmpdir);
    return s.err;
}

// -------------------------------------------------------------- install ---
typedef void (*progress_fn)(int pct, void *ctx);

static struct {
    http_req r;
    int done, err;
    char *mem; size_t mlen, mcap;           // memory sink (JSON answers)
    FIL f; int fopen;                       // file sink (the package)
    uint8_t *wbuf; size_t wlen;
    int werr;
    sha256_ctx sha;
    uint64_t got;
    char hdr[64];
} F;

static int online(void)
{
#ifdef SYSUPDATE_HOST
    return sysupdate_host_online();
#else
    struct net_status ns;
    net_status(&ns);
    return ns.has_ip;
#endif
}

static void pump(progress_fn progress, void *ctx, int pct)
{
    if (progress) { progress(pct, ctx); return; }
#ifndef SYSUPDATE_HOST
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
    net_kernel_frame();
    net_kernel_idle();
#else
    http_poll();
#endif
}

static int w_flush(void)
{
    if (!F.wlen) return 0;
    UINT bw = 0;
    FRESULT r = f_write(&F.f, F.wbuf, (UINT)F.wlen, &bw);
    if (r != FR_OK || bw != F.wlen) { F.werr = r == FR_OK ? PIN_E_NOSPC : PIN_E_IO; return -1; }
    F.wlen = 0;
    return 0;
}

#define WBUF (32 * 1024)
static int f_on_data(http_req *r, const void *d, size_t n)
{
    if (r->status != 200) return 0;                          // error body: ignored
    if (F.mem) {
        if (F.mlen + n >= F.mcap) { F.werr = PIN_E_NOMEM; return -1; }
        memcpy(F.mem + F.mlen, d, n);
        F.mlen += n;
        F.mem[F.mlen] = 0;
        return 0;
    }
    sha256_update(&F.sha, d, n);
    F.got += n;
    const uint8_t *p = d;
    while (n) {
        size_t k = WBUF - F.wlen;
        if (k > n) k = n;
        memcpy(F.wbuf + F.wlen, p, k);
        F.wlen += k; p += k; n -= k;
        if (F.wlen == WBUF && w_flush()) return -1;
    }
    return 0;
}
static void f_on_done(http_req *r, int err) { (void)r; F.done = 1; F.err = err; }

static int map_http(int e)
{
    switch (e) {
    case HTTP_OK: return 0;
    case HTTP_ERR_DNS: case HTTP_ERR_CONNECT: case HTTP_ERR_TIMEOUT: case HTTP_ERR_NOTRANSPORT: return PIN_E_NOTCONN;
    case HTTP_ERR_CLOSED: return PIN_E_RESET;
    case HTTP_ERR_MEM: return PIN_E_NOMEM;
    case HTTP_ERR_ABORTED: return F.werr ? F.werr : PIN_E_IO;
    case HTTP_ERR_URL: return PIN_E_INVAL;
    case HTTP_ERR_TLS: return PIN_E_ACCES;            // the server could not be verified
    }
    return PIN_E_IO;
}

static const char *http_err_name(int e)
{
    static const char *n[] = { "ok", "bad url", "name did not resolve", "connect failed", "timeout", "connection closed",
                               "bad response", "aborted", "cancelled", "no memory", "range", "busy", "no transport", "TLS" };
    return e <= 0 && e >= -13 ? n[-e] : "?";
}

// ... with the TLS reason (certificate, clock, ...) when there is one.
static const char *req_err_name(const http_req *r, int e)
{
#ifndef SYSUPDATE_HOST
    if (e == HTTP_ERR_TLS) return ktls_strerror(r->terr);
#endif
    (void)r;
    return http_err_name(e);
}

// GET url into the current sink; keeps pumping with pct moving pct0..pct1
// by received/expect. 0 = HTTP 200 complete; else PIN_E_*.
static int fetch(const char *url, progress_fn progress, void *ctx, int pct0, int pct1, uint64_t expect)
{
    http_req_init(&F.r, "GET", url);
    F.r.headers = F.hdr;
    F.r.on_data = f_on_data;
    F.r.on_done = f_on_done;
    F.r.timeout_ms = 15000;
    F.done = 0; F.err = 0; F.werr = 0; F.got = 0;
    int e = http_request(&F.r);
    if (e) { sysboot_log("install: GET %s: %s", url, http_err_name(e)); return map_http(e); }
    uint64_t t0 = st_ms();
    while (!F.done) {
        int pct = pct0;
        if (expect && pct1 > pct0) pct = pct0 + (int)((uint64_t)(pct1 - pct0) * (F.got < expect ? F.got : expect) / expect);
        pump(progress, ctx, pct);
        if (st_ms() - t0 > 15 * 60 * 1000) {                 // hard cap: never hang the recovery screen
            http_cancel(&F.r);
            sysboot_log("install: GET %s: gave up after 15 min", url);
            return PIN_E_TIMEDOUT;
        }
    }
    if (F.err) {
        sysboot_log("install: GET %s: %s (%llu bytes)", url, req_err_name(&F.r, F.err), (unsigned long long)F.got);
        return map_http(F.err);
    }
    if (F.r.status != 200) {
        sysboot_log("install: GET %s: HTTP %d", url, F.r.status);
        return F.r.status == 404 ? PIN_E_NOENT : PIN_E_IO;
    }
    return 0;
}

// Highest installed version of id (folder names), 0 = none.
static long installed_version(const char *id)
{
    char p[160];
    snprintf(p, sizeof p, SHELLS_DIR "/%s", id);
    DIR d;
    FILINFO fi;
    long best = 0;
    if (f_opendir(&d, p) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        char *e;
        long x = (fi.fattrib & AM_DIR) ? strtol(fi.fname, &e, 10) : -1;
        if (x > best && !*e) best = x;
    }
    f_closedir(&d);
    return best;
}

static long os_version_num(void)
{
    size_t len;
    char *js = st_read_file(SYSP("/os/current/os.json"), 8192, &len);
    if (!js) return -1;
    json_tok_t t[48];
    int nt = json_parse(js, len, t, 48);
    int64_t v = -1;
    if (nt <= 0 || json_get_int(js, t, nt, 0, "version", &v)) v = -1;
    free(js);
    return (long)v;
}

// os/current was put there by a PC (pinctl deploy-os writes "source": "pinctl"
// and version 0): a test kernel. The store's OS is never installed over it,
// whatever its version, or a test deploy would be "updated" away (2026-12-12:
// an OS 7 test kernel was replaced by the store's OS 6). A store install or a
// release package (mkbootdrive) clears it.
static int dev_running_next;                   // this boot is a tryboot of os/next (sysupdate_dev_state)
static int os_deployed_from_pc(void)
{
    size_t len;
    char *js = st_read_file(dev_running_next ? SYSP("/os/next/os.json") : SYSP("/os/current/os.json"), 8192, &len);
    if (!js) return 0;
    json_tok_t t[48];
    char src[24] = "";
    int nt = json_parse(js, len, t, 48);
    if (nt > 0) json_get_str(js, t, nt, 0, "source", src, sizeof src);
    free(js);
    return !strcmp(src, "pinctl");
}

// The OS version this kernel was built as: a kernel deployed from a PC has
// version 0 in os.json, and "never downgrade" needs its real one. Its semver
// (the project owner, 2026-12-12): major = the integer's line, so nothing goes backwards;
// fixes bump minor or patch. A PC-deployed build is "<semver>-dev.<yyyymmdd>
// +<commit>". Both come from the tree's VERSION file through build.sh, so
// every build knows its real version (7.0.0 - 7.1.0 hard-coded "7.0.0" / 7
// here and misnamed themselves); a build without them is refused.
#if !defined(PIN_OS_BUILT_VERSION) || !defined(PIN_OS_BUILT_SEMVER)
#ifdef SYSUPDATE_HOST
#define PIN_OS_BUILT_VERSION 7               // the host harness's fixtures
#define PIN_OS_BUILT_SEMVER "7.0.0"
#else
#error "PIN_OS_BUILT_VERSION / PIN_OS_BUILT_SEMVER missing: build with build.sh (it reads VERSION)"
#endif
#endif
#ifndef PIN_GIT_HASH
#define PIN_GIT_HASH ""
#endif
#define PIN_STR_(x) #x
#define PIN_STR(x) PIN_STR_(x)
// What this kernel was built as, findable in kernel8.img: mkbootdrive
// os-package refuses a package whose --version / --version-name differ.
const char pin_os_built_tag[] __attribute__((used)) =
    "PINSTANT-OS-BUILT:" PIN_STR(PIN_OS_BUILT_VERSION) " " PIN_OS_BUILT_SEMVER;
static void json_name(const char *path, char *out, size_t n);
static void dev_os_name(char *out, size_t n)
{
    (void)*(volatile const char *)pin_os_built_tag;    // keeps the tag through --gc-sections
    static const char *mon = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *d = __DATE__;                          // "Dec 12 2026"
    int m = 1;
    for (int i = 0; i < 12; i++) if (!strncmp(mon + 3 * i, d, 3)) m = i + 1;
    snprintf(out, n, PIN_OS_BUILT_SEMVER "-dev.%.4s%02d%02d%s%s", d + 7, m, atoi(d + 4),
             PIN_GIT_HASH[0] ? "+" : "", PIN_GIT_HASH);
}

// Settings > Developer: "Keep developer builds" (the dashboard writes
// system/config/dev_builds.json {"keep": 0|1}; absent = on). While on, the
// store's OS is not installed over a kernel deployed from a PC, nor the
// store's dashboard over a dashboard version that has no store origin
// record (pinctl deploy-shell or a copied shell). Off: normal updates, still
// never older than what runs.
#define DEV_BUILDS_JSON  SYSP("/system/config/dev_builds.json")
#define DEV_STATE_JSON   SYSP("/system/config/dev_builds_state.json")
static int keep_dev_builds(void)
{
    size_t len;
    char *js = st_read_file(DEV_BUILDS_JSON, 1024, &len);
    if (!js) return 1;
    json_tok_t t[8];
    int nt = json_parse(js, len, t, 8), k = 1;
    int i = nt > 0 && t[0].type == JSON_OBJ ? json_obj_get(js, t, nt, 0, "keep") : -1;
    if (i >= 0) { int b = 1; int64_t n = 1;
        if (!json_bool(js, &t[i], &b)) k = b; else if (!json_get_int(js, t, nt, 0, "keep", &n)) k = n != 0; }
    free(js);
    return k;
}

static int id_ok(const char *id)
{
    if (!id || !id[0] || strlen(id) > 79 || id[0] == '.') return 0;
    for (const char *c = id; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '-' || *c == '_')) return 0;
    return 1;
}

static void origin_put(const char *id, long v, const char *store, const char *sha, const char *how);
static progress_fn unpack_progress;          // unpack: 80..95 %
static void unpack_tick(int pct, void *ctx) { pump(unpack_progress, ctx, 80 + pct * 15 / 100); }

static int install(const char *id, progress_fn progress, void *ctx)
{
    char store[200], url[600], rel[400], sha[72], why[112];
    int from_file = sysupdate_store_url(store, sizeof store);
    long cur = installed_version(id), osv = os_version_num();
    snprintf(F.hdr, sizeof F.hdr, "X-Pinstant-ABI: %d.%d\r\n", PIN_ABI_MAJOR, PIN_ABI_MINOR);
    if (osv >= 0)
        snprintf(url, sizeof url, "%s/api/v1/system/updates?shell=%s:%ld&os=org.pinstant.os:%ld&channel=" SYSUPDATE_CHANNEL, store, id, cur, osv);
    else
        snprintf(url, sizeof url, "%s/api/v1/system/updates?shell=%s:%ld&channel=" SYSUPDATE_CHANNEL, store, id, cur);
    sysboot_log("install: %s: asking %s (%s) for the latest (installed %ld)", id, store, from_file ? "stores.json" : "built-in default", cur);

    // ---- 1. update check ----
    F.mcap = 64 * 1024;
    F.mem = malloc(F.mcap);
    if (!F.mem) return PIN_E_NOMEM;
    F.mlen = 0;
    F.mem[0] = 0;
    int r = fetch(url, progress, ctx, 0, 0, 0);
    int64_t size = -1, ver = -1;
    rel[0] = sha[0] = 0;
    if (!r) {
        json_tok_t *t = malloc(sizeof *t * 1024);
        int nt = t ? json_parse(F.mem, F.mlen, t, 1024) : -1;
        int sh = nt > 0 ? json_obj_get(F.mem, t, nt, 0, "shell") : -1;
        int lt = sh >= 0 && t[sh].type == JSON_OBJ ? json_obj_get(F.mem, t, nt, sh, "latest") : -1;
        int fu = lt >= 0 && t[lt].type == JSON_OBJ ? json_obj_get(F.mem, t, nt, lt, "full") : -1;
        char err[80] = "";
        if (sh >= 0 && t[sh].type == JSON_OBJ) json_get_str(F.mem, t, nt, sh, "error", err, sizeof err);
        if (fu < 0 || t[fu].type != JSON_OBJ || json_get_str(F.mem, t, nt, fu, "url", rel, sizeof rel) ||
            json_get_str(F.mem, t, nt, fu, "sha256", sha, sizeof sha) || json_get_int(F.mem, t, nt, fu, "size", &size) || size <= 0 ||
            strlen(sha) != 64) {
            sysboot_log("install: the store has no %s for this console%s%s", id, err[0] ? ": " : "", err);
            r = PIN_E_NOENT;
        } else {
            json_get_int(F.mem, t, nt, lt, "version", &ver);
            for (char *q = sha; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q - 'A' + 'a');
        }
        free(t);
    }
    free(F.mem);
    F.mem = 0;
    if (r) return r;
    if (rel[0] == '/') snprintf(url, sizeof url, "%s%s", store, rel);
    else if (url_ok(rel)) snprintf(url, sizeof url, "%s", rel);
    else { sysboot_log("install: bad package url %.80s", rel); return PIN_E_INVAL; }
    sysboot_log("install: %s %lld: %lld bytes, sha256 %.16s..., %s", id, (long long)ver, (long long)size, sha, url);

    // ---- 2. download ----
    if (st_mkdir_p(TMP_DIR) != FR_OK) { sysboot_log("install: can't make system/tmp"); return PIN_E_IO; }
    F.wbuf = malloc(WBUF);
    if (!F.wbuf) return PIN_E_NOMEM;
    F.wlen = 0;
    if (f_open(&F.f, TMP_PKG, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) { free(F.wbuf); F.wbuf = 0; sysboot_log("install: can't create %s", TMP_PKG); return PIN_E_IO; }
    F.fopen = 1;
    sha256_init(&F.sha);
    uint64_t t0 = st_ms();
    r = fetch(url, progress, ctx, 2, 80, (uint64_t)size);
    if (!r && w_flush()) r = F.werr;
    if (f_close(&F.f) != FR_OK && !r) r = PIN_E_IO;
    F.fopen = 0;
    free(F.wbuf);
    F.wbuf = 0;
    char hex[65] = "";
    if (!r) {
        uint8_t d[32];
        sha256_final(&F.sha, d);
        sha256_hex(d, hex);
        if (F.got != (uint64_t)size || strcmp(hex, sha)) {
            sysboot_log("install: download does not match the store: %llu bytes (want %lld), sha256 %.16s...",
                        (unsigned long long)F.got, (long long)size, hex);
            r = PIN_E_INVAL;
        }
    }
    if (r) { f_unlink(TMP_PKG); return r; }
    uint64_t ms = st_ms() - t0;
    sysboot_log("install: downloaded %llu bytes in %llu ms, sha256 ok", (unsigned long long)F.got, (unsigned long long)ms);

    // ---- 3. unpack + verify ----
    long v = -1;
    unpack_progress = progress;
    r = sysupdate_unpack_shell(TMP_PKG, TMP_UNPACK, id, &v, unpack_tick, ctx, why, sizeof why);
    f_unlink(TMP_PKG);
    if (r) { sysboot_log("install: package rejected: %s (%d)", why, r); return r; }
    pump(progress, ctx, 95);

    // ---- 4. move into place + shell.json ----
    char parent[160], dest[200];
    snprintf(parent, sizeof parent, SHELLS_DIR "/%s", id);
    snprintf(dest, sizeof dest, "%s/%ld", parent, v);
    int fr = st_mkdir_p(parent);
    if (fr == FR_OK) fr = st_rm_rf(dest);
    if (fr == FR_OK) fr = f_rename(TMP_UNPACK, dest);
    if (fr != FR_OK) { sysboot_log("install: moving into %s failed (%d)", dest, fr); st_rm_rf(TMP_UNPACK); return PIN_E_IO; }
    origin_put(id, v, store, sha, "recovery");
    char js[160];
    int n = snprintf(js, sizeof js, "{\"shell\": \"%s\", \"version\": \"latest\"}\n", id);
    fr = st_write_atomic(SHELL_JSON, js, (size_t)n);
    if (fr != FR_OK) { sysboot_log("install: writing system/shell.json failed (%d)", fr); return PIN_E_IO; }
    sysboot_log("install: %s %ld installed into %s (all files sha256-checked); shell.json -> latest", id, v, dest);
    pump(progress, ctx, 100);
    return 0;
}


// ============================================================ boot updates
// The user's §3a rule: every boot, check the default store for a newer
// dashboard (and OS) and install it automatically - without slowing the
// boot. So:
//   * sysupdate_frame() (from sysboot_frame, once the dashboard runs and has
//     an address) asks GET /api/v1/system/updates in the background, picks
//     the delta chain (else the full package), downloads it into RAM
//     (size + sha256 checked) and writes it to system/tmp/update/ one 32 KB
//     chunk per frame, pending.json last;
//   * the next boot installs it before the dashboard starts
//     (sysupdate_apply_pending): a delta is applied file by file with every
//     sha256 checked (PLATFORM_PLAN.md §5.1), a full package is unpacked
//     and checked against its manifest; then system/shells/<id>/<v>/ and
//     <v>.origin. The new version is on trial for that boot: if it does
//     not start, sysupdate_mark_failed() parks it and the previous one runs.
// Identity: <v>.origin = {"store", "version", "sha256" (the store's full
// package)} is written for every version installed from the store. A
// version folder without one (a local build, an older install) is checked
// against the store's package of that version when the store's latest is
// that same version: identical manifest -> adopted, else replaced.
// shell.json "pinned": true -> no dashboard update.

#define UPD_DIR      TMP_DIR "/update"
#define UPD_PENDING  UPD_DIR "/pending.json"
#define UPD_NODELTA  UPD_DIR "/nodelta"
#define UPD_MAXFILE  (64u << 20)
#define UPD_NFILES   8
#define UPD_CHUNK    (32 * 1024)

// ---- origin records ------------------------------------------------------
static void origin_path(char *p, size_t n, const char *id, long v, const char *ext)
{
    snprintf(p, n, SHELLS_DIR "/%s/%ld.%s", id, v, ext);
}
// sha (64 hex) recorded for <id>/<v> from store; 0 ok
static int origin_get(const char *id, long v, const char *store, char sha[72])
{
    char p[200];
    origin_path(p, sizeof p, id, v, "origin");
    size_t len;
    char *js = st_read_file(p, 4096, &len);
    if (!js) return -1;
    json_tok_t t[24];
    int nt = json_parse(js, len, t, 24), r = -1;
    char st[200] = "";
    if (nt > 0 && t[0].type == JSON_OBJ && !json_get_str(js, t, nt, 0, "store", st, sizeof st) &&
        !json_get_str(js, t, nt, 0, "sha256", sha, 72) && strlen(sha) == 64 && (!store || !strcmp(st, store)))
        r = 0;
    free(js);
    return r;
}
static void origin_put(const char *id, long v, const char *store, const char *sha, const char *how)
{
    char p[200], js[512];
    origin_path(p, sizeof p, id, v, "origin");
    int n = snprintf(js, sizeof js, "{\"store\": \"%s\", \"id\": \"%s\", \"version\": %ld, \"sha256\": \"%s\", \"via\": \"%s\", \"installed\": %lld}\n",
                     store, id, v, sha, how, (long long)st_wall_time());
    st_write_atomic(p, js, (size_t)n);
}
static int failed_has(const char *id, long v, const char *sha)
{
    char p[200];
    origin_path(p, sizeof p, id, v, "failed");
    size_t len;
    char *s = st_read_file(p, 256, &len);
    int r = s && len >= 64 && !strncmp(s, sha, 64);
    free(s);
    return r;
}

// ---- manifests (for the delta) ---------------------------------------------
typedef struct { char path[TAR_PATH_MAX]; uint64_t size; char sha[65]; int seen; } mfe_t;
typedef struct { char id[80]; long version; mfe_t *f; int n; char *raw; size_t raw_len; } mf_t;

static void mf_free(mf_t *m) { free(m->f); free(m->raw); memset(m, 0, sizeof *m); }
static int mf_parse(mf_t *m, char *js, size_t len)          // takes js
{
    memset(m, 0, sizeof *m);
    m->raw = js; m->raw_len = len;
    int maxt = (int)(len / 2) + 64;
    json_tok_t *t = malloc(sizeof *t * (size_t)maxt);
    int nt = t ? json_parse(js, len, t, maxt) : -1, r = -1;
    int64_t v = -1;
    if (nt <= 0 || t[0].type != JSON_OBJ || json_get_str(js, t, nt, 0, "id", m->id, sizeof m->id) ||
        json_get_int(js, t, nt, 0, "version", &v)) goto out;
    m->version = (long)v;
    int fa = json_obj_get(js, t, nt, 0, "files");
    if (fa < 0 || t[fa].type != JSON_ARR) goto out;
    m->f = calloc((size_t)t[fa].size + 1, sizeof *m->f);
    if (!m->f) goto out;
    for (int k = 0; k < t[fa].size; k++) {
        int o = json_arr_get(t, nt, fa, k);
        int64_t sz = -1;
        mfe_t *e = &m->f[m->n];
        if (o < 0 || json_get_str(js, t, nt, o, "path", e->path, sizeof e->path) || !safe_rel(e->path) ||
            json_get_str(js, t, nt, o, "sha256", e->sha, sizeof e->sha) || strlen(e->sha) != 64 ||
            json_get_int(js, t, nt, o, "size", &sz) || sz < 0) goto out;
        for (char *q = e->sha; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q - 'A' + 'a');
        if (!strcmp(e->path, "manifest.json")) continue;
        e->size = (uint64_t)sz;
        m->n++;
    }
    r = 0;
out:
    free(t);
    return r;
}
static mfe_t *mf_find(mf_t *m, const char *p)
{
    for (int i = 0; i < m->n; i++) if (!strcmp(m->f[i].path, p)) return &m->f[i];
    return 0;
}

// ---- writing a file with a running sha256 ------------------------------------
typedef struct { FIL f; int open; sha256_ctx sh; uint64_t n; } wf_t;
static int wf_open(wf_t *w, const char *path)
{
    char d[TAR_PATH_MAX + 80];
    snprintf(d, sizeof d, "%s", path);
    char *s = strrchr(d, '/');
    if (s) { *s = 0; if (st_mkdir_p(d) != FR_OK) return -1; }
    if (f_open(&w->f, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return -1;
    w->open = 1; w->n = 0;
    sha256_init(&w->sh);
    return 0;
}
static int wf_write(wf_t *w, const void *p, size_t n)
{
    UINT bw = 0;
    if (f_write(&w->f, p, (UINT)n, &bw) != FR_OK || bw != n) return -1;
    sha256_update(&w->sh, p, n);
    w->n += n;
    return 0;
}
static int wf_close(wf_t *w, char hex[65])
{
    if (!w->open) return -1;
    w->open = 0;
    uint8_t d[32];
    sha256_final(&w->sh, d);
    sha256_hex(d, hex);
    return f_close(&w->f) == FR_OK ? 0 : -1;
}

// ---- applying one delta (§5.1; port of the SDK's pinsys_install.c, MIT) ----
typedef struct { char path[TAR_PATH_MAX]; char from_sha[65], to_sha[65]; uint64_t to_size; int wl; int seen; } dp_t;
typedef struct {
    const char *id, *base, *out;
    mf_t basem, newm;
    int member, from, to, kind;            // kind: 0 skip, 1 json, 2 added, 3 patch
    char *buf; size_t blen, bcap;
    dp_t *added, *patched; int nadded, npatched;
    char (*unch)[TAR_PATH_MAX]; int nunch;
    dp_t *cur;
    wf_t w;
    uint8_t *old; size_t old_len;
    ZSTD_DCtx *dz;
    uint8_t *zout;
    char *why; size_t wsz;
    int err;
} dl_t;

static int dl_fail(dl_t *d, const char *fmt, const char *a)
{
    if (!d->err) { d->err = PIN_E_INVAL; snprintf(d->why, d->wsz, fmt, a ? a : ""); }
    return -1;
}
static dp_t *dp_find(dp_t *p, int n, const char *path)
{
    for (int i = 0; i < n; i++) if (!strcmp(p[i].path, path)) return &p[i];
    return 0;
}
static int dl_parse_json(dl_t *d)
{
    int maxt = (int)(d->blen / 2) + 64, r = -1;
    json_tok_t *t = malloc(sizeof *t * (size_t)maxt);
    int nt = t ? json_parse(d->buf, d->blen, t, maxt) : -1;
    char id[80] = "";
    int64_t fmt = 0, from = -1, to = -1;
    const char *js = d->buf;
    if (nt <= 0 || json_get_int(js, t, nt, 0, "format", &fmt) || fmt != 1 || json_get_str(js, t, nt, 0, "id", id, sizeof id) ||
        strcmp(id, d->id) || json_get_int(js, t, nt, 0, "from", &from) || json_get_int(js, t, nt, 0, "to", &to)) goto out;
    d->from = (int)from; d->to = (int)to;
    static const char *lists[3] = { "added", "unchanged", "patched" };
    for (int L = 0; L < 3; L++) {
        int a = json_obj_get(js, t, nt, 0, lists[L]);
        if (a < 0 || t[a].type != JSON_ARR) goto out;
        int cnt = t[a].size;
        if (L == 0) { d->added = calloc((size_t)cnt + 1, sizeof *d->added); if (!d->added) goto out; }
        if (L == 1) { d->unch = calloc((size_t)cnt + 1, sizeof *d->unch); if (!d->unch) goto out; }
        if (L == 2) { d->patched = calloc((size_t)cnt + 1, sizeof *d->patched); if (!d->patched) goto out; }
        for (int i = 0; i < cnt; i++) {
            int e = json_arr_get(t, nt, a, i);
            if (e < 0) goto out;
            if (L == 0) {
                dp_t *p = &d->added[d->nadded];
                if (json_str(js, &t[e], p->path, sizeof p->path) < 0 || !safe_rel(p->path)) goto out;
                d->nadded++;
            } else if (L == 1) {
                if (json_str(js, &t[e], d->unch[d->nunch], TAR_PATH_MAX) < 0 || !safe_rel(d->unch[d->nunch])) goto out;
                d->nunch++;
            } else {
                dp_t *p = &d->patched[d->npatched];
                int64_t sz = -1, wl = 27;
                if (json_get_str(js, t, nt, e, "path", p->path, sizeof p->path) || !safe_rel(p->path) ||
                    json_get_str(js, t, nt, e, "from_sha256", p->from_sha, sizeof p->from_sha) || strlen(p->from_sha) != 64 ||
                    json_get_str(js, t, nt, e, "to_sha256", p->to_sha, sizeof p->to_sha) || strlen(p->to_sha) != 64 ||
                    json_get_int(js, t, nt, e, "to_size", &sz) || sz < 0) goto out;
                json_get_int(js, t, nt, e, "window_log", &wl);
                p->to_size = (uint64_t)sz;
                p->wl = wl < 10 ? 10 : wl > 30 ? 30 : (int)wl;
                d->npatched++;
            }
        }
    }
    r = 0;
out:
    free(t);
    return r;
}

static int dl_entry(void *u, const char *path, uint64_t size, int type)
{
    dl_t *d = u;
    char p[TAR_PATH_MAX + 120];
    d->member++;
    d->kind = 0;
    if (type == TAR_DIR) return 0;
    if (type != TAR_FILE) return dl_fail(d, "delta: unexpected member %s", path);
    if (d->member <= 2) {
        if (strcmp(path, d->member == 1 ? "delta.json" : "manifest.json") || size > (4u << 20))
            return dl_fail(d, "delta: unexpected member %s", path);
        free(d->buf);
        d->buf = malloc((size_t)size + 1);
        d->blen = 0; d->bcap = (size_t)size;
        d->kind = 1;
        return d->buf ? 0 : dl_fail(d, "out of memory%s", 0);
    }
    if (!strncmp(path, "files/", 6)) {
        d->cur = dp_find(d->added, d->nadded, path + 6);
        if (!d->cur || d->cur->seen) return dl_fail(d, "delta: unexpected member %s", path);
        snprintf(p, sizeof p, "%s/%s", d->out, d->cur->path);
        if (wf_open(&d->w, p)) return dl_fail(d, "can't write %s", d->cur->path);
        d->kind = 2;
        return 0;
    }
    size_t n = strlen(path);
    if (!strncmp(path, "patches/", 8) && n > 12 && !strcmp(path + n - 4, ".zst")) {
        char rel[TAR_PATH_MAX];
        snprintf(rel, sizeof rel, "%.*s", (int)(n - 12), path + 8);
        d->cur = dp_find(d->patched, d->npatched, rel);
        if (!d->cur || d->cur->seen) return dl_fail(d, "delta: unexpected member %s", path);
        snprintf(p, sizeof p, "%s/%s", d->base, rel);
        free(d->old);
        d->old = st_read_file(p, 512u << 20, &d->old_len);
        if (!d->old) { d->old = malloc(1); d->old_len = 0; }    // missing/empty: the sha check decides
        uint8_t h[32]; char hex[65];
        sha256(d->old, d->old_len, h);
        sha256_hex(h, hex);
        if (strcmp(hex, d->cur->from_sha)) return dl_fail(d, "delta: the installed %s is not the store's", rel);
        if (!d->dz) d->dz = ZSTD_createDCtx();
        if (!d->zout) d->zout = malloc(ZSTD_DStreamOutSize());
        if (!d->dz || !d->zout) return dl_fail(d, "out of memory%s", 0);
        ZSTD_DCtx_reset(d->dz, ZSTD_reset_session_and_parameters);
        ZSTD_DCtx_setParameter(d->dz, ZSTD_d_windowLogMax, d->cur->wl);
        ZSTD_DCtx_refPrefix(d->dz, d->old, d->old_len);
        snprintf(p, sizeof p, "%s/%s", d->out, rel);
        if (wf_open(&d->w, p)) return dl_fail(d, "can't write %s", rel);
        d->kind = 3;
        return 0;
    }
    return dl_fail(d, "delta: unexpected member %s", path);
}
static int dl_data(void *u, const void *p, size_t n)
{
    dl_t *d = u;
    if (d->kind == 1) {
        if (d->blen + n > d->bcap) return dl_fail(d, "delta: bad json%s", 0);
        memcpy(d->buf + d->blen, p, n); d->blen += n; return 0;
    }
    if (d->kind == 2) return wf_write(&d->w, p, n) ? dl_fail(d, "write failed%s", 0) : 0;
    if (d->kind == 3) {
        ZSTD_inBuffer ib = { p, n, 0 };
        while (ib.pos < ib.size) {
            ZSTD_outBuffer ob = { d->zout, ZSTD_DStreamOutSize(), 0 };
            size_t zr = ZSTD_decompressStream(d->dz, &ob, &ib);
            if (ZSTD_isError(zr)) return dl_fail(d, "delta patch: %s", ZSTD_getErrorName(zr));
            if (ob.pos && wf_write(&d->w, d->zout, ob.pos)) return dl_fail(d, "write failed%s", 0);
        }
    }
    return 0;
}
static int dl_end(void *u)
{
    dl_t *d = u;
    if (d->kind == 1) {
        d->buf[d->blen] = 0;
        if (d->member == 1) {
            if (dl_parse_json(d)) return dl_fail(d, "delta: bad delta.json%s", 0);
            if (d->from != d->basem.version) return dl_fail(d, "delta: does not apply to the installed version%s", 0);
            free(d->buf); d->buf = 0;
        } else {
            char *js = d->buf; d->buf = 0;
            if (mf_parse(&d->newm, js, d->blen) || d->newm.version != d->to || strcmp(d->newm.id, d->id))
                return dl_fail(d, "delta: bad manifest.json%s", 0);
        }
        return 0;
    }
    if (d->kind == 2 || d->kind == 3) {
        char hex[65];
        if (wf_close(&d->w, hex)) return dl_fail(d, "close failed%s", 0);
        if (d->kind == 3) {
            if (d->w.n != d->cur->to_size || strcmp(hex, d->cur->to_sha)) return dl_fail(d, "delta: patched %s fails its sha256", d->cur->path);
            free(d->old); d->old = 0;
        } else {
            mfe_t *mf = mf_find(&d->newm, d->cur->path);
            if (!mf || mf->size != d->w.n || strcmp(mf->sha, hex)) return dl_fail(d, "delta: added %s fails its sha256", d->cur->path);
        }
        d->cur->seen = 1;
    }
    d->kind = 0;
    return 0;
}
static int copy_check(const char *from, const char *to, const mfe_t *mf)
{
    FIL in;
    if (f_open(&in, from, FA_READ) != FR_OK) return -1;
    wf_t w;
    if (wf_open(&w, to)) { f_close(&in); return -1; }
    uint8_t *buf = malloc(64 * 1024);
    int r = buf ? 0 : -1;
    while (!r) {
        UINT br = 0;
        if (f_read(&in, buf, 64 * 1024, &br) != FR_OK) { r = -1; break; }
        if (!br) break;
        if (wf_write(&w, buf, br)) r = -1;
    }
    f_close(&in);
    free(buf);
    char hex[65];
    if (wf_close(&w, hex)) r = -1;
    if (!r && (w.n != mf->size || strcmp(hex, mf->sha))) r = -2;
    return r;
}
// base dir (installed) + delta file -> out dir (a full version folder). 0 ok.
static int apply_delta(const char *id, const char *base, const char *out, const char *delta, char *why, size_t wsz)
{
    dl_t *d = calloc(1, sizeof *d);
    if (!d) return PIN_E_NOMEM;
    d->id = id; d->base = base; d->out = out; d->why = why; d->wsz = wsz;
    why[0] = 0;
    char p[TAR_PATH_MAX + 120], q[TAR_PATH_MAX + 120];
    snprintf(p, sizeof p, "%s/manifest.json", base);
    size_t len;
    char *js = st_read_file(p, 256 * 1024, &len);
    if (!js || mf_parse(&d->basem, js, len)) { dl_fail(d, "no installed manifest%s", 0); goto done; }
    st_rm_rf(out);
    if (st_mkdir_p(out) != FR_OK) { dl_fail(d, "can't make the staging folder%s", 0); goto done; }
    // stream: zstd -> tar -> dl_*
    {
        const size_t inSz = 64 * 1024, outSz = 128 * 1024;
        uint8_t *ib = malloc(inSz), *ob = malloc(outSz);
        ZSTD_DCtx *z = ZSTD_createDCtx();
        FIL in;
        size_t zr = 1;
        int tres = 0, inok = 0;
        if (!ib || !ob || !z) dl_fail(d, "out of memory%s", 0);
        else if (f_open(&in, delta, FA_READ) != FR_OK) dl_fail(d, "can't open the delta%s", 0);
        else {
            inok = 1;
            ZSTD_DCtx_setParameter(z, ZSTD_d_windowLogMax, 27);
            tar_reader tr;
            memset(&tr, 0, sizeof tr);
            tr.on_entry = dl_entry; tr.on_data = dl_data; tr.on_end = dl_end; tr.u = d;
            tar_init(&tr);
            for (;;) {
                UINT br = 0;
                if (f_read(&in, ib, (UINT)inSz, &br) != FR_OK) { dl_fail(d, "read error%s", 0); break; }
                if (!br) break;
                ZSTD_inBuffer zi = { ib, br, 0 };
                while (zi.pos < zi.size && !d->err && tres == 0) {
                    ZSTD_outBuffer zo = { ob, outSz, 0 };
                    zr = ZSTD_decompressStream(z, &zo, &zi);
                    if (ZSTD_isError(zr)) { dl_fail(d, "zstd: %s", ZSTD_getErrorName(zr)); break; }
                    if (zo.pos) tres = tar_feed(&tr, ob, zo.pos);
                }
                if (d->err || tres < 0) break;
#ifdef BOOT_WATCHDOG
                pi_watchdog_arm(15 << 16);
#endif
            }
            if (!d->err && (tres < 0 || zr != 0 || (tres != TAR_END && tar_finish(&tr) != TAR_OK))) dl_fail(d, "delta: truncated or bad tar%s", 0);
        }
        if (d->w.open) { char h[65]; wf_close(&d->w, h); }
        if (inok) f_close(&in);
        ZSTD_freeDCtx(z);
        free(ib); free(ob);
    }
    if (d->err) goto done;
    if (d->member < 2 || !d->newm.raw) { dl_fail(d, "delta: incomplete%s", 0); goto done; }
    for (int i = 0; i < d->nadded; i++) if (!d->added[i].seen) { dl_fail(d, "delta: %s missing", d->added[i].path); goto done; }
    for (int i = 0; i < d->npatched; i++) if (!d->patched[i].seen) { dl_fail(d, "delta: patch %s missing", d->patched[i].path); goto done; }
    for (int i = 0; i < d->nunch; i++) {
        mfe_t *mf = mf_find(&d->newm, d->unch[i]);
        if (!mf) { dl_fail(d, "delta: unchanged %s not in the manifest", d->unch[i]); goto done; }
        snprintf(p, sizeof p, "%s/%s", base, mf->path);
        snprintf(q, sizeof q, "%s/%s", out, mf->path);
        if (copy_check(p, q, mf)) { dl_fail(d, "delta: the installed %s is not the store's", mf->path); goto done; }
        mf->seen = 1;
    }
    for (int i = 0; i < d->newm.n; i++) {
        mfe_t *mf = &d->newm.f[i];
        if (!mf->seen && !dp_find(d->added, d->nadded, mf->path) && !dp_find(d->patched, d->npatched, mf->path)) {
            dl_fail(d, "delta: %s not provided", mf->path);
            goto done;
        }
    }
    snprintf(p, sizeof p, "%s/manifest.json", out);
    if (st_write_atomic(p, d->newm.raw, d->newm.raw_len) != FR_OK) dl_fail(d, "can't write manifest.json%s", 0);
done:
    {
        int r = d->err;
        if (r) st_rm_rf(out);
        free(d->buf); free(d->old); free(d->zout);
        if (d->dz) ZSTD_freeDCtx(d->dz);
        free(d->added); free(d->patched); free(d->unch);
        mf_free(&d->basem); mf_free(&d->newm);
        free(d);
        return r;
    }
}

// ---- background check + download ---------------------------------------------
enum { BU_WAIT, BU_CHECK, BU_GET, BU_WRITE, BU_DONE };
typedef struct { char url[420]; char sha[72]; int64_t size; char name[16]; uint8_t *data; } bf_t;
static struct {
    int st;
    uint64_t t_ok;               // when we may start
    http_req r; int done, err;
    char hdr[64], url[640], store[200];
    uint8_t *buf; size_t len, cap;
    // plan
    char id[80];
    long have, L, osv, os_have;
    char have_name[48], os_name[48];   // semver names (when both sides have one, they order equal integers)
    int have_origin, kind;       // kind 0 none, 1 full, 2 delta
    int os_deployed;             // os/current came from a PC (pinctl deploy-os)
    int keep_dev;                // Settings > Developer: keep developer builds (default on)
    char lsha[72], os_sha[72];
    bf_t f[UPD_NFILES]; int nf, i;
    int nshell;                  // f[0..nshell) = shell files, then the OS file
    // writing
    FIL w; int wopen; size_t woff;
} bu;

// The transfer card (xfer.c): "Downloading system update", then "Downloaded"
// with "Installs at the next restart" (or why it failed).
#ifndef SYSUPDATE_HOST
#include "xfer.h"
static uint32_t bu_xid;
static void bu_xfer(uint32_t state, const char *detail)
{
    if (bu.st != BU_GET && bu.st != BU_WRITE && !bu_xid) return;
    uint64_t total = 0, done = 0;
    for (int i = 0; i < bu.nf; i++) {
        total += (uint64_t)bu.f[i].size;
        if (bu.st == BU_WRITE || i < bu.i) done += (uint64_t)bu.f[i].size;
    }
    if (bu.st == BU_GET && bu.i < bu.nf) done += bu.len;
    if (!bu_xid) {
        if (state != PIN_XFER_RUNNING) return;
        bu_xid = xfer_new_id();
    }
    const char *what = bu.kind && bu.osv >= 0 ? "system update" : bu.osv >= 0 ? "OS update" : "dashboard update";
    xfer_report("", bu_xid, PIN_XFER_DOWNLOAD, state, 0, done, total, what, detail);
    if (state != PIN_XFER_RUNNING) bu_xid = 0;
}
#else
static void bu_xfer(uint32_t state, const char *detail) { (void)state; (void)detail; }
#define PIN_XFER_RUNNING 0u
#define PIN_XFER_DONE 1u
#define PIN_XFER_FAILED 2u
#endif

static int bu_data(http_req *r, const void *d, size_t n)
{
    (void)r;
    if (bu.r.status != 200) return 0;
    if (bu.len + n > bu.cap) return -1;
    memcpy(bu.buf + bu.len, d, n);
    bu.len += n;
    return 0;
}
static void bu_done(http_req *r, int err) { (void)r; bu.done = 1; bu.err = err; }
static int bu_get(const char *url, size_t cap)
{
    free(bu.buf);
    bu.buf = malloc(cap + 1);
    if (!bu.buf) return -1;
    bu.len = 0; bu.cap = cap;
    snprintf(bu.url, sizeof bu.url, "%s", url);
    http_req_init(&bu.r, "GET", bu.url);
    bu.r.headers = bu.hdr;
    bu.r.on_data = bu_data;
    bu.r.on_done = bu_done;
    bu.r.timeout_ms = 15000;
    bu.done = 0; bu.err = 0;
    int e = http_request(&bu.r);
    if (e) { sysboot_log("update: GET %s: %s", url, http_err_name(e)); return -1; }
    return 0;
}
static void bu_stop(const char *why)
{
    if (why) sysboot_log("update: %s", why);
    if (why) bu_xfer(PIN_XFER_FAILED, "It tries again at the next start");
    for (int i = 0; i < bu.nf; i++) { free(bu.f[i].data); bu.f[i].data = 0; }
    free(bu.buf); bu.buf = 0;
    if (bu.wopen) { f_close(&bu.w); bu.wopen = 0; }
    bu.st = BU_DONE;
}
static int abs_url(char *out, size_t n, const char *rel)
{
    if (rel[0] == '/') { snprintf(out, n, "%s%s", bu.store, rel); return 0; }
    if (url_ok(rel)) { snprintf(out, n, "%s", rel); return 0; }
    return -1;
}
// ---- an OS update's trial (the dashboard has <v>.failed / <v>.bad; this is the OS's) ----
// os-update.trial  = {"version", "sha256" (the store's package)}: written when
//                    an OS from the store is staged in os/next, gone once its
//                    outcome is known.
// os-update.failed = the same, for the version whose trial fell back to the
//                    system before: it is parked. That package is not
//                    downloaded or staged again, and neither is a dashboard
//                    update while the store's newest OS is the parked one
//                    (they are released together: this console stays on the
//                    whole previous system). A newer OS on the store is tried
//                    as usual, and staging it removes the record. A record
//                    that is missing or unreadable parks nothing.
#define OS_TRIAL   SYSP("/system/os-update.trial")
#define OS_FAILED  SYSP("/system/os-update.failed")
static long os_parked_v = -1;                // for the Status tab (no file read per frame)

static int osrec_read(const char *path, long *v, char sha[72])
{
    size_t len;
    char *js = st_read_file(path, 512, &len);
    if (!js) return -1;
    json_tok_t t[16];
    int nt = json_parse(js, len, t, 16), r = -1;
    int64_t ver = -1;
    sha[0] = 0;
    if (nt > 0 && t[0].type == JSON_OBJ && !json_get_int(js, t, nt, 0, "version", &ver) && ver >= 0 && ver <= 999999999 &&
        !json_get_str(js, t, nt, 0, "sha256", sha, 72) && strlen(sha) <= 64) { *v = (long)ver; r = 0; }
    free(js);
    return r;
}
static int osrec_write(const char *path, long v, const char *sha)
{
    char js[160];
    int n = snprintf(js, sizeof js, "{\"version\": %ld, \"sha256\": \"%.64s\"}\n", v, sha ? sha : "");
    return st_write_atomic(path, js, (size_t)n) == FR_OK ? 0 : -1;
}
static int os_parked(long v, const char *sha)
{
    long fv;
    char fs[72];
    return !osrec_read(OS_FAILED, &fv, fs) && fv == v && !strcmp(fs, sha ? sha : "");
}
static void pending_drop(void)
{
    char p[200];
    f_unlink(UPD_PENDING);
    for (int i = 0; i < UPD_NFILES; i++) { snprintf(p, sizeof p, UPD_DIR "/f%d.bin", i); f_unlink(p); }
}

// The Status tab's row: 1 and the version when an OS update is parked here.
int sysupdate_os_parked(char *ver, size_t n)
{
    if (os_parked_v < 0) return 0;
    if (ver && n) snprintf(ver, n, "%ld", os_parked_v);
    return 1;
}

// A PC is putting its own kernel into os/next or os/current (pinctl): what
// boots next is no longer the store's update, so its outcome says nothing.
void sysupdate_os_trial_forget(void)
{
    if (sysdrive_mounted() && st_exists(OS_TRIAL)) { f_unlink(OS_TRIAL); sysboot_log("update: the staged OS update was replaced by a deployed kernel: its trial record is dropped"); }
}

// Every ordinary boot (not a tryboot), before sysupdate_apply_pending.
// trial_failed: the last boot was a tryboot of os/next that did not get
// promoted (sysboot's marker). 1 = os/next holds a staged update whose trial
// never ran (power went between staging and the restart): tryboot into it.
// For the dashboard (Settings > System version rows): which of the running
// OS and dashboard are developer builds, and whether their updates are held.
// system/config/dev_builds_state.json, written every ordinary boot.
// The bottom-right version tag (dev_overlay.c) while the OS or the dashboard
// is a developer build: "OS 7.0.0-dev.20261212+948f949  |  Dash 32.0.0-dev.11n+d6c49b8",
// both parts whenever either is a dev build. Store builds: none.
static void json_name(const char *path, char *out, size_t n)
{
    size_t len;
    out[0] = 0;
    char *js = st_read_file(path, 16384, &len);
    if (!js) return;
    json_tok_t *t = malloc(sizeof(json_tok_t) * 1024);   // a shell manifest is ~200 tokens
    int nt = t ? json_parse(js, len, t, 1024) : -1;
    if (nt > 0) json_get_str(js, t, nt, 0, "version_name", out, n);
    free(t);
    free(js);
}
// The semver names of the running OS and dashboard: a developer build's is
// marked as a prerelease ("7.0.0-dev.20261212+948f949"; a dashboard whose
// manifest has a plain "32.0.0" shows "32.0.0-dev").
static void dev_names(int os_dev, int shell_dev, const char *id, long shell_v, char *osn, char *dn, size_t n)
{
    if (os_dev) dev_os_name(osn, n);
    else json_name(dev_running_next ? SYSP("/os/next/os.json") : SYSP("/os/current/os.json"), osn, n);
    if (!osn[0]) snprintf(osn, n, "%ld", os_version_num());
    dn[0] = 0;
    if (id && id[0] && shell_v > 0) {
        char p[200];
        snprintf(p, sizeof p, SHELLS_DIR "/%s/%ld/manifest.json", id, shell_v);
        json_name(p, dn, n);
        if (!dn[0]) snprintf(dn, n, "%ld", shell_v);
        if (shell_dev && !strchr(dn, '-') && semver_is(dn)) { size_t l = strlen(dn); snprintf(dn + l, n - l, "-dev"); }
    }
}
static void dev_tag_set(int os_dev, int shell_dev, const char *id, long shell_v, const char *osn, const char *dn)
{
#ifdef SYSUPDATE_HOST
    (void)os_dev; (void)shell_dev; (void)id; (void)shell_v; (void)osn; (void)dn;
#else
    (void)id;
    if (!os_dev && !shell_dev) { dev_overlay_set(""); return; }
    char t[128];
    int k = snprintf(t, sizeof t, "OS %s", osn[0] ? osn : "?");
    if (shell_v > 0 && k > 0 && k < (int)sizeof t)
        snprintf(t + k, sizeof t - (size_t)k, "  |  Dash %s", dn[0] ? dn : "?");
    dev_overlay_set(t);
#endif
}

static int shell_choice(char *id, size_t n, int *pinned);
void sysupdate_dev_state(int tryboot)
{
    if (!sysdrive_mounted()) return;
    dev_running_next = tryboot != 0;
    char id[80], sha[72], js[320];
    int pinned = 0, shell_dev = 0;
    long shell_v = 0;
    id[0] = 0;
    if (shell_choice(id, sizeof id, &pinned) == 0) {
        char store[200];
        long v = installed_version(id);
        sysupdate_store_url(store, sizeof store);
        shell_dev = v > 0 && origin_get(id, v, store, sha) != 0;
        shell_v = v;
    }
    int os_dev = os_deployed_from_pc();
    char osn[48], dn[48];
    dev_names(os_dev, shell_dev, shell_v > 0 ? id : 0, shell_v, osn, dn, sizeof osn);
    int n = snprintf(js, sizeof js, "{\"os_dev\": %d, \"shell_dev\": %d, \"keep\": %d, \"os_name\": \"%s\", \"shell_name\": \"%s\"}\n",
                     os_dev, shell_dev, keep_dev_builds(), osn, dn);
    if (n > 0 && n < (int)sizeof js) st_write_atomic(DEV_STATE_JSON, js, (size_t)n);
    dev_tag_set(os_dev, shell_dev, shell_v > 0 ? id : 0, shell_v, osn, dn);
}

int sysupdate_os_boot(int trial_failed)
{
    long v, fv;
    char sha[72], fs[72];
    if (!sysdrive_mounted()) return 0;
    os_parked_v = osrec_read(OS_FAILED, &fv, fs) ? -1 : fv;
    if (!st_exists(OS_TRIAL)) return 0;
    if (osrec_read(OS_TRIAL, &v, sha)) {
        sysboot_log("update: the OS trial record is unreadable: dropped (nothing is parked)");
        f_unlink(OS_TRIAL);
        return 0;
    }
    if (os_version_num() == v) {
        sysboot_log("update: OS %ld started and is the system now", v);
        f_unlink(OS_TRIAL);
        return 0;
    }
    if (trial_failed) {
        // the firmware is back on os/current. Park the version, and drop the
        // dashboard that was downloaded with it: it was released for that OS.
        if (osrec_write(OS_FAILED, v, sha)) sysboot_log("update: writing the parked-OS record failed");
        f_unlink(OS_TRIAL);
        pending_drop();
        f_unlink(SYSP("/os/next/kernel8.img"));
        f_unlink(SYSP("/os/next/os.json"));
        os_parked_v = v;
        sysboot_log("update: OS %ld did not start here (its trial fell back to the system before): parked. "
                    "It is not downloaded again; a newer OS on the store will be tried", v);
        return 0;
    }
    size_t len;
    char *js = st_read_file(SYSP("/os/next/os.json"), 8192, &len);
    json_tok_t t[48];
    int nt = js ? json_parse(js, len, t, 48) : -1;
    int64_t nv = -1;
    if (nt > 0) json_get_int(js, t, nt, 0, "version", &nv);
    free(js);
    if (nv == v && st_exists(SYSP("/os/next/kernel8.img"))) {
        sysboot_log("update: OS %ld is staged but its trial never ran: restarting into it now", v);
        return 1;
    }
    sysboot_log("update: OS %ld is no longer in os/next: its trial record is dropped", v);
    f_unlink(OS_TRIAL);
    return 0;
}

static int bf_add(const char *js, json_tok_t *t, int nt, int o)
{
    if (bu.nf >= UPD_NFILES || o < 0 || t[o].type != JSON_OBJ) return -1;
    bf_t *f = &bu.f[bu.nf];
    char rel[400];
    if (json_get_str(js, t, nt, o, "url", rel, sizeof rel) || abs_url(f->url, sizeof f->url, rel) ||
        json_get_str(js, t, nt, o, "sha256", f->sha, sizeof f->sha) || strlen(f->sha) != 64 ||
        json_get_int(js, t, nt, o, "size", &f->size) || f->size <= 0 || f->size > (int64_t)UPD_MAXFILE) return -1;
    for (char *q = f->sha; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q - 'A' + 'a');
    snprintf(f->name, sizeof f->name, "f%d.bin", bu.nf);
    bu.nf++;
    return 0;
}
static int nodelta(long from, long to)
{
    size_t n;
    char *s = st_read_file(UPD_NODELTA, 64, &n);
    long a = -1, b = -1;
    if (s) { char *e; a = strtol(s, &e, 10); b = strtol(e, 0, 10); free(s); }
    return a == from && b == to;
}

// The answer of /system/updates -> bu.f[] (what to fetch). 0 = something to do.
static int bu_plan(char *js, size_t len, int pinned)
{
    json_tok_t *t = malloc(sizeof *t * 2048);
    int nt = t ? json_parse(js, len, t, 2048) : -1, r = -1;
    if (nt <= 0 || t[0].type != JSON_OBJ) { sysboot_log("update: unreadable answer from %s", bu.store); goto out; }
    // the store's newest OS failed its trial here: nothing from this answer
    int os_held = 0;
    {
        int os = json_obj_get(js, t, nt, 0, "os");
        int lt = os >= 0 && t[os].type == JSON_OBJ ? json_obj_get(js, t, nt, os, "latest") : -1;
        int fu = lt >= 0 && t[lt].type == JSON_OBJ ? json_obj_get(js, t, nt, lt, "full") : -1;
        int64_t v = -1;
        char sha[72] = "";
        if (fu >= 0 && t[fu].type == JSON_OBJ && !json_get_int(js, t, nt, lt, "version", &v) && !json_get_str(js, t, nt, fu, "sha256", sha, sizeof sha)) {
            for (char *q = sha; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q - 'A' + 'a');
            if (v > bu.os_have && os_parked((long)v, sha)) {
                os_held = 1;
                sysboot_log("update: OS %lld failed its trial here before: not downloading it again, nor the dashboard released with it", (long long)v);
            }
        }
    }
    int sh = json_obj_get(js, t, nt, 0, "shell");
    if (sh >= 0 && t[sh].type == JSON_OBJ && !pinned && !os_held) {
        char err[96] = "";
        json_get_str(js, t, nt, sh, "error", err, sizeof err);
        int lt = json_obj_get(js, t, nt, sh, "latest");
        int fu = lt >= 0 && t[lt].type == JSON_OBJ ? json_obj_get(js, t, nt, lt, "full") : -1;
        int64_t L = -1;
        if (lt >= 0 && t[lt].type == JSON_OBJ) json_get_int(js, t, nt, lt, "version", &L);
        if (err[0] || fu < 0 || L < 0) {
            sysboot_log("update: %s: nothing on the store%s%s", bu.id, err[0] ? ": " : "", err);
        } else {
            bu.L = (long)L;
            char lname[48] = "";
            json_get_str(js, t, nt, lt, "version_name", lname, sizeof lname);
            json_get_str(js, t, nt, fu, "sha256", bu.lsha, sizeof bu.lsha);
            for (char *q = bu.lsha; *q; q++) if (*q >= 'A' && *q <= 'F') *q = (char)(*q - 'A' + 'a');
            int dl = json_obj_get(js, t, nt, sh, "deltas");
            int nd = dl >= 0 && t[dl].type == JSON_ARR ? t[dl].size : 0;
            if (bu.keep_dev && bu.have > 0 && !bu.have_origin) {
                sysboot_logq("update: %s %ld is a developer build (no store record): updates held (Settings > Developer)", bu.id, bu.have);
            } else if (failed_has(bu.id, bu.L, bu.lsha)) {
                sysboot_log("update: %s %ld failed to start here before: not installing it again", bu.id, bu.L);
            } else if (semver_newer(bu.L, lname, bu.have, bu.have_name)) {
                if (nd > 0 && nd < UPD_NFILES && bu.have > 0 && !nodelta(bu.have, bu.L)) {
                    bu.kind = 2;
                    for (int i = 0; i < nd; i++) if (bf_add(js, t, nt, json_arr_get(t, nt, dl, i))) { bu.nf = 0; bu.kind = 0; break; }
                }
                if (!bu.kind) { bu.kind = 1; if (bf_add(js, t, nt, fu)) { bu.nf = 0; bu.kind = 0; } }
            } else if (bu.L == bu.have && !bu.have_origin) {
                // our copy of that version was not installed from this store: fetch
                // the store's and compare (a local build reusing a published version)
                sysboot_log("update: %s %ld here has no store record: checking it against the store's package", bu.id, bu.L);
                bu.kind = 1;
                if (bf_add(js, t, nt, fu)) { bu.nf = 0; bu.kind = 0; }
            } else if (bu.L < bu.have) {
                sysboot_log("update: %s %ld here is newer than the store's %ld (local build): kept", bu.id, bu.have, bu.L);
            } else {
                sysboot_logq("update: %s %ld is the latest", bu.id, bu.have);
            }
        }
    } else if (pinned && !os_held) {
        sysboot_log("update: %s is pinned in shell.json: no dashboard update", bu.id);
    }
    bu.nshell = bu.nf;
    int os = json_obj_get(js, t, nt, 0, "os");
    if (os >= 0 && t[os].type == JSON_OBJ && !os_held && bu.os_deployed && bu.keep_dev) {
        sysboot_logq("update: os/current is a developer build (deployed from a PC): updates held (Settings > Developer)");
    } else if (os >= 0 && t[os].type == JSON_OBJ && !os_held) {
        int up = json_obj_get(js, t, nt, os, "update"), b = 0;
        int lt = json_obj_get(js, t, nt, os, "latest");
        int fu = lt >= 0 && t[lt].type == JSON_OBJ ? json_obj_get(js, t, nt, lt, "full") : -1;
        int64_t v = -1;
        char vname[48] = "";
        if (lt >= 0 && t[lt].type == JSON_OBJ) { json_get_int(js, t, nt, lt, "version", &v); json_get_str(js, t, nt, lt, "version_name", vname, sizeof vname); }
        if (up >= 0 && !json_bool(js, &t[up], &b) && b && fu >= 0 && semver_newer((long)v, vname, bu.os_have, bu.os_name)) {
            if (bf_add(js, t, nt, fu) == 0) {
                bu.osv = (long)v;
                snprintf(bu.os_sha, sizeof bu.os_sha, "%s", bu.f[bu.nf - 1].sha);
                sysboot_log("update: OS %ld available (installed %ld)", bu.osv, bu.os_have);
            }
        }
    }
    if (bu.kind)
        sysboot_log("update: %s %ld -> %ld via %s (%d file%s)", bu.id, bu.have, bu.L,
                    bu.kind == 2 ? "delta" : "full package", bu.nshell, bu.nshell == 1 ? "" : "s");
    r = bu.nf ? 0 : -1;
out:
    free(t);
    return r;
}

static int shell_choice(char *id, size_t n, int *pinned)
{
    size_t len;
    char *js = st_read_file(SHELL_JSON, 16384, &len);
    if (!js) return -1;
    json_tok_t t[32];
    int nt = json_parse(js, len, t, 32), r = -1;
    *pinned = 0;
    if (nt > 0 && t[0].type == JSON_OBJ && !json_get_str(js, t, nt, 0, "shell", id, n) && id_ok(id) && strcmp(id, "builtin")) {
        int pt = json_obj_get(js, t, nt, 0, "pinned");
        if (pt >= 0) json_bool(js, &t[pt], pinned);
        r = 0;
    }
    free(js);
    return r;
}

#ifdef SYSUPDATE_HOST
// Host test: the semver names of what is installed, for the next test_plan.
static char test_os_name[48], test_shell_name[48];
void sysupdate_test_names(const char *os_name, const char *shell_name)
{
    snprintf(test_os_name, sizeof test_os_name, "%s", os_name ? os_name : "");
    snprintf(test_shell_name, sizeof test_shell_name, "%s", shell_name ? shell_name : "");
}
// Host test: what the boot check would fetch for a store's answer.
// bit 0 = a dashboard, bit 1 = an OS.
int sysupdate_test_plan(const char *answer, long shell_have, long os_have)
{
    snprintf(bu.id, sizeof bu.id, "org.pinstant.dashboard");
    snprintf(bu.store, sizeof bu.store, "http://store.test");
    // test codes: shell_have < 0 = that version with no store record (a
    // developer build); os_have -2 = a PC-deployed kernel, -3 = the same with
    // "Keep developer builds" off (it then counts as PIN_OS_BUILT_VERSION)
    bu.have = shell_have < 0 ? -shell_have : shell_have; bu.have_origin = shell_have >= 0;
    bu.os_have = os_have; bu.os_deployed = os_have == -2 || os_have == -3; bu.keep_dev = os_have != -3;
    if (os_have == -2) bu.os_have = 0;
    if (os_have == -3) bu.os_have = PIN_OS_BUILT_VERSION;
    snprintf(bu.os_name, sizeof bu.os_name, "%s", test_os_name);
    snprintf(bu.have_name, sizeof bu.have_name, "%s", test_shell_name);
    bu.L = -1; bu.kind = 0; bu.nf = 0; bu.osv = -1;
    size_t n = strlen(answer);
    char *js = malloc(n + 1);
    memcpy(js, answer, n + 1);
    bu_plan(js, n, 0);
    free(js);
    return (bu.kind ? 1 : 0) | (bu.osv >= 0 ? 2 : 0);
}
#endif

static void bu_start(void)
{
    int pinned = 0;
    if (shell_choice(bu.id, sizeof bu.id, &pinned)) { bu_stop(0); return; }
    if (st_exists(UPD_PENDING)) { sysboot_logq("update: one is already waiting for the next boot"); bu_stop(0); return; }
    sysupdate_store_url(bu.store, sizeof bu.store);
    bu.have = installed_version(bu.id);
    char sha[72];
    bu.have_origin = bu.have > 0 && origin_get(bu.id, bu.have, bu.store, sha) == 0;
    bu.os_have = os_version_num();
    bu.os_deployed = os_deployed_from_pc();
    bu.keep_dev = keep_dev_builds();
    if (bu.os_deployed && bu.os_have < PIN_OS_BUILT_VERSION) bu.os_have = PIN_OS_BUILT_VERSION;   // never older than this kernel
    if (bu.os_deployed) dev_os_name(bu.os_name, sizeof bu.os_name);
    else json_name(SYSP("/os/current/os.json"), bu.os_name, sizeof bu.os_name);
    bu.have_name[0] = 0;
    if (bu.have > 0) {
        char mp[200];
        snprintf(mp, sizeof mp, SHELLS_DIR "/%s/%ld/manifest.json", bu.id, bu.have);
        json_name(mp, bu.have_name, sizeof bu.have_name);
    }
    snprintf(bu.hdr, sizeof bu.hdr, "X-Pinstant-ABI: %d.%d\r\n", PIN_ABI_MAJOR, PIN_ABI_MINOR);
    char url[640];
    if (bu.os_have >= 0)
        snprintf(url, sizeof url, "%s/api/v1/system/updates?shell=%s:%ld&os=org.pinstant.os:%ld&channel=" SYSUPDATE_CHANNEL,
                 bu.store, bu.id, bu.have, bu.os_have);
    else
        snprintf(url, sizeof url, "%s/api/v1/system/updates?shell=%s:%ld&channel=" SYSUPDATE_CHANNEL, bu.store, bu.id, bu.have);
    bu.L = -1; bu.kind = 0; bu.nf = 0; bu.osv = -1;
    bu.i = pinned;                         // carried to bu_plan
    if (bu_get(url, 256 * 1024)) { bu_stop("update check could not start"); return; }
    bu.st = BU_CHECK;
}

static void bu_write_pending(void)
{
    char js[1600];
    int n = snprintf(js, sizeof js, "{\"store\": \"%s\"", bu.store);
    if (bu.kind) {
        n += snprintf(js + n, sizeof js - (size_t)n, ", \"shell\": {\"id\": \"%s\", \"version\": %ld, \"sha256\": \"%s\", \"kind\": \"%s\", \"from\": %ld, \"files\": [",
                      bu.id, bu.L, bu.lsha, bu.kind == 2 ? "delta" : "full", bu.have);
        for (int i = 0; i < bu.nshell; i++) n += snprintf(js + n, sizeof js - (size_t)n, "%s\"%s\"", i ? ", " : "", bu.f[i].name);
        n += snprintf(js + n, sizeof js - (size_t)n, "]}");
    }
    if (bu.osv >= 0)
        n += snprintf(js + n, sizeof js - (size_t)n, ", \"os\": {\"version\": %ld, \"sha256\": \"%s\", \"file\": \"%s\"}",
                      bu.osv, bu.os_sha, bu.f[bu.nf - 1].name);
    n += snprintf(js + n, sizeof js - (size_t)n, "}\n");
    if (st_write_atomic(UPD_PENDING, js, (size_t)n) != FR_OK) { bu_stop("writing pending.json failed"); return; }
    uint64_t tot = 0;
    for (int i = 0; i < bu.nf; i++) tot += (uint64_t)bu.f[i].size;
    if (bu.kind) sysboot_log("update: %s %ld downloaded (%llu bytes); installs at the next boot", bu.id, bu.L, (unsigned long long)tot);
    if (bu.osv >= 0) sysboot_log("update: OS %ld downloaded; installs (tryboot) at the next boot", bu.osv);
    bu_xfer(PIN_XFER_DONE, "Installs at the next restart");
    bu_stop(0);
}

static int bu_started;
#ifdef SYSUPDATE_HOST
#define BU_SETTLE_MS 0
#else
#define BU_SETTLE_MS 3000
#endif
int sysupdate_busy(void) { return bu.st != BU_DONE; }
int sysupdate_migration_busy(void) { return bu.st != BU_WAIT && bu.st != BU_DONE; }
int sdmigrate_active(void) __attribute__((weak));
void sysupdate_rearm(void)               // check again (tests; a dashboard's "check now" later)
{
    if (bu.st != BU_DONE) return;
    memset(&bu, 0, sizeof bu);
    bu_started = 0;
}
void sysupdate_frame(void)
{
    if (sdmigrate_active && sdmigrate_active()) return;
    if (bu.st == BU_DONE) return;
    if (bu.st == BU_CHECK || bu.st == BU_GET) http_poll_budget(16 * 1024);
    switch (bu.st) {
    case BU_WAIT:
        if (!bu_started) { bu_started = 1; bu.t_ok = st_ms() + BU_SETTLE_MS; }   // let the dashboard settle first
        if (st_ms() < bu.t_ok || !online() || !sysdrive_mounted()) return;
        bu_start();
        return;
    case BU_CHECK: {
        if (!bu.done) return;
        if (bu.err || bu.r.status != 200) {
            char b[96];
            snprintf(b, sizeof b, "check failed (%s, HTTP %d)", req_err_name(&bu.r, bu.err), bu.r.status);
            bu_stop(b);
            return;
        }
        bu.buf[bu.len] = 0;
        int pinned = bu.i;
        char *js = (char *)bu.buf; size_t len = bu.len;
        bu.buf = 0;
        int r = bu_plan(js, len, pinned);
        free(js);
        if (r) { bu_stop(0); return; }
        bu.i = 0;
        if (bu_get(bu.f[0].url, (size_t)bu.f[0].size)) { bu_stop("download could not start"); return; }
        bu.st = BU_GET;
        return;
    }
    case BU_GET: {
        bu_xfer(PIN_XFER_RUNNING, 0);
        if (!bu.done) return;
        bf_t *f = &bu.f[bu.i];
        if (bu.err || bu.r.status != 200) {
            char b[160];
            snprintf(b, sizeof b, "download of %.80s failed (%s, HTTP %d)", f->url, req_err_name(&bu.r, bu.err), bu.r.status);
            bu_stop(b);
            return;
        }
        uint8_t d[32]; char hex[65];
        sha256(bu.buf, bu.len, d);
        sha256_hex(d, hex);
        if (bu.len != (size_t)f->size || strcmp(hex, f->sha)) {
            char b[160];
            snprintf(b, sizeof b, "download of %.80s does not match the store (%zu bytes, sha256 %.16s...)", f->url, bu.len, hex);
            bu_stop(b);
            return;
        }
        f->data = bu.buf; bu.buf = 0;
        if (++bu.i < bu.nf) {
            if (bu_get(bu.f[bu.i].url, (size_t)bu.f[bu.i].size)) bu_stop("download could not start");
            return;
        }
        if (st_rm_rf(UPD_DIR) != FR_OK || st_mkdir_p(UPD_DIR) != FR_OK) { bu_stop("can't make system/tmp/update"); return; }
        bu.i = 0; bu.woff = 0;
        bu.st = BU_WRITE;
        return;
    }
    case BU_WRITE: {                        // one chunk per frame
        bu_xfer(PIN_XFER_RUNNING, "Saving...");
        if (sysdrive_write_pending()) return;   // the last chunk is still going to the key (FatFs may read)
        bf_t *f = &bu.f[bu.i];
        char p[120];
        if (!bu.wopen) {
            snprintf(p, sizeof p, UPD_DIR "/%s", f->name);
            if (f_open(&bu.w, p, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) { bu_stop("can't write the download"); return; }
            bu.wopen = 1;
        }
        size_t k = (size_t)f->size - bu.woff;
        if (k > UPD_CHUNK) k = UPD_CHUNK;
        UINT bw = 0;
        if (k && (f_write(&bu.w, f->data + bu.woff, (UINT)k, &bw) != FR_OK || bw != k)) { bu_stop("writing the download failed (drive full?)"); return; }
        bu.woff += k;
        if (bu.woff < (size_t)f->size) return;
        f_close(&bu.w); bu.wopen = 0;
        free(f->data); f->data = 0;
        bu.woff = 0;
        if (++bu.i < bu.nf) return;
        bu_write_pending();
        return;
    }
    }
}

// ---- next boot: install what is waiting ---------------------------------------
// Put a staged folder in dest's place: dest -> dest.old, staged -> dest, then
// drop .old; a failed rename puts dest back. A power cut leaves either the
// old folder, or "<v>.old" with no <v>: sysboot lists integer names only, so
// .old never runs (the previous version does) and the next swap clears it.
static int swap_in(const char *staged, const char *dest)
{
    char old[220];
    snprintf(old, sizeof old, "%s.old", dest);
    st_rm_rf(old);
    int had = st_exists(dest);
    if (had && f_rename(dest, old) != FR_OK) return PIN_E_IO;
    if (f_rename(staged, dest) != FR_OK) { if (had) f_rename(old, dest); return PIN_E_IO; }
    if (had) st_rm_rf(old);
    return 0;
}
// how "local": a package pinctl deploy-shell staged (store "pinctl"). It
// always replaces the version folder (a local build of the same version
// usually has a different manifest, but a damaged folder may not), has no
// store origin (so it counts as a developer build), and clears that
// version's failed mark and parked copy so it is tried again.
static int place_version(const char *id, long v, const char *staged, const char *store, const char *sha, const char *how)
{
    char parent[160], dest[200], a[240];
    int local = !strcmp(how, "local");
    snprintf(parent, sizeof parent, SHELLS_DIR "/%s", id);
    snprintf(dest, sizeof dest, "%s/%ld", parent, v);
    if (st_mkdir_p(parent) != FR_OK) return PIN_E_IO;
    int had = st_exists(dest);
    if (had && !local) {
        size_t n1 = 0, n2 = 0;
        snprintf(a, sizeof a, "%s/manifest.json", dest);
        char *m1 = st_read_file(a, 256 * 1024, &n1);
        snprintf(a, sizeof a, "%s/manifest.json", staged);
        char *m2 = st_read_file(a, 256 * 1024, &n2);
        int same = m1 && m2 && n1 == n2 && !memcmp(m1, m2, n1);
        free(m1); free(m2);
        if (same) {
            st_rm_rf(staged);
            sysboot_log("update: %s %ld here is the store's (same manifest): recorded as such", id, v);
            origin_put(id, v, store, sha, "adopted");
            return 0;
        }
        sysboot_log("update: %s %ld here differs from the store's %ld: replaced by the store's", id, v, v);
    }
    if (swap_in(staged, dest)) { st_rm_rf(staged); return PIN_E_IO; }
    if (!local) { origin_put(id, v, store, sha, how); return 0; }
    origin_path(a, sizeof a, id, v, "origin");
    f_unlink(a);
    origin_path(a, sizeof a, id, v, "failed");
    f_unlink(a);
    snprintf(a, sizeof a, "%s.bad", dest);
    st_rm_rf(a);
    sysboot_log("update: %s %ld from pinctl %s (no store origin: a developer build)", id, v, had ? "replaced the one here" : "installed");
    return 0;
}

// ---- the root certificate bundle an OS package carries (agent C) ----
// An OS package may carry certs/cacert.pem (curl's extract of Mozilla's
// roots, MPL-2.0) + certs/README.md (its notice). Staging the OS installs
// them as system/certs/, where "net" programs may read the bundle
// (syspolicy.h) and the SDK's libpinhttp prefers it over its built-in roots
// when newer. Only a newer bundle (by its "as of" date) replaces the one
// installed: an older OS never brings back roots Mozilla has removed. A
// package without one leaves the installed bundle as it is.
#define CA_DIR      SYSP("/system/certs")
#define CA_FILE     CA_DIR "/cacert.pem"
#define CA_TMP      CA_FILE ".pin-tmp"
#define CA_NOTICE   CA_DIR "/README.md"

// The "Certificate data from Mozilla as of: Thu Dec  3 04:12:02 2026 GMT"
// date of a curl bundle as YYYYMMDD; 0 if there is none.
uint32_t sysupdate_ca_date(const char *s, size_t n)
{
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    static const char k[] = "as of: ";
    for (size_t i = 0; i + sizeof k - 1 + 24 <= n; i++) {
        if (memcmp(s + i, k, sizeof k - 1)) continue;
        const char *p = s + i + sizeof k - 1 + 4;          // skip "Thu "
        int m = 0;
        for (int j = 0; j < 12; j++) if (!memcmp(p, mon + 3 * j, 3)) m = j + 1;
        const char *q = p + 3, *e = s + n;
        while (q < e && *q == ' ') q++;
        int day = 0;
        while (q < e && *q >= '0' && *q <= '9') day = day * 10 + (*q++ - '0');
        while (q < e && *q == ' ') q++;
        while (q < e && *q != ' ') q++;                    // the time
        while (q < e && *q == ' ') q++;
        int year = 0;
        while (q < e && *q >= '0' && *q <= '9' && year < 100000) year = year * 10 + (*q++ - '0');
        if (!m || day < 1 || day > 31 || year < 2000 || year > 9999) return 0;
        return (uint32_t)(year * 10000 + m * 100 + day);
    }
    return 0;
}

static uint32_t ca_file_date(const char *path)
{
    FIL f;
    char b[1024];
    UINT br = 0;
    if (f_open(&f, path, FA_READ) != FR_OK) return 0;
    if (f_read(&f, b, sizeof b, &br) != FR_OK) br = 0;
    f_close(&f);
    return sysupdate_ca_date(b, br);
}

// Swap src in as dst: src -> dst.pin-tmp, unlink dst, rename (FatFs can't
// rename over a file). A cut between the last two leaves dst.pin-tmp,
// finished by the next ca_install().
static FRESULT ca_swap(const char *src, const char *dst)
{
    char tmp[120];
    snprintf(tmp, sizeof tmp, "%s.pin-tmp", dst);
    f_unlink(tmp);
    FRESULT r = f_rename(src, tmp);
    if (r != FR_OK) return r;
    r = f_unlink(dst);
    if (r != FR_OK && r != FR_NO_FILE) return r;
    return f_rename(tmp, dst);
}

// unpacked = the verified package folder. 1 installed, 0 kept, < 0 error.
static int ca_install(const char *unpacked)
{
    char src[200], note[200];
    if (!st_exists(CA_FILE) && st_exists(CA_TMP)) f_rename(CA_TMP, CA_FILE);   // an earlier swap cut short
    snprintf(src, sizeof src, "%s/certs/cacert.pem", unpacked);
    snprintf(note, sizeof note, "%s/certs/README.md", unpacked);
    if (!st_exists(src)) return 0;                         // older OS packages carry none
    uint32_t have = ca_file_date(CA_FILE), got = ca_file_date(src);
    if (!got) { sysboot_log("update: root bundle without a date: not installed"); return PIN_E_INVAL; }
    if (have >= got) { sysboot_log("update: root bundle %lu kept (package has %lu)", (unsigned long)have, (unsigned long)got); return 0; }
    if (st_mkdir_p(CA_DIR) != FR_OK) { sysboot_log("update: can't make system/certs"); return PIN_E_IO; }
    FRESULT r = ca_swap(src, CA_FILE);
    if (r != FR_OK) { sysboot_log("update: installing the root bundle failed (%d)", r); return PIN_E_IO; }
    if (st_exists(note)) ca_swap(note, CA_NOTICE);
    sysboot_log("update: root bundle %lu installed as system/certs/cacert.pem (was %lu)", (unsigned long)got, (unsigned long)have);
    return 1;
}

static int os_stage(const char *pkg, long want, const char *sha_pkg)
{
    char why[112];
    long v = -1;
    int r = unpack_pkg(pkg, TMP_DIR "/osunpack", "org.pinstant.os", "os", &v, 0, 0, why, sizeof why);
    if (r) { sysboot_log("update: OS package rejected: %s (%d)", why, r); return r; }
    if (v != want) { sysboot_log("update: OS package is version %ld, wanted %ld", v, want); st_rm_rf(TMP_DIR "/osunpack"); return PIN_E_INVAL; }
    st_mkdir_p(SYSP("/os/next"));
    f_unlink(SYSP("/os/next/kernel8.img"));
    f_unlink(SYSP("/os/next/os.json"));
    r = f_rename(TMP_DIR "/osunpack/kernel8.img", SYSP("/os/next/kernel8.img"));
    if (r == FR_OK) r = f_rename(TMP_DIR "/osunpack/os.json", SYSP("/os/next/os.json"));
    if (r == FR_OK) ca_install(TMP_DIR "/osunpack");     // agent C: system/certs/cacert.pem
    st_rm_rf(TMP_DIR "/osunpack");
    if (r != FR_OK) { sysboot_log("update: staging os/next failed (%d)", r); return PIN_E_IO; }
    // on trial from here: the record goes last, so a staging cut short is
    // simply done again from the download (pending.json is still there)
    f_unlink(OS_FAILED);                       // an older parked version: this one is newer
    os_parked_v = -1;
    if (osrec_write(OS_TRIAL, v, sha_pkg)) { sysboot_log("update: writing the OS trial record failed: OS %ld is not tried", v); return PIN_E_IO; }
    sysboot_log("update: OS %ld staged in os/next (all files sha256-checked)", v);
    return 0;
}

int sysupdate_apply_pending(char *id_out, size_t idn, long *v_out)
{
    *v_out = -1;
    if (!sysdrive_mounted()) return 0;
    size_t len;
    char *js = st_read_file(UPD_PENDING, 8192, &len);
    if (!js) return 0;
    int res = 0;
    json_tok_t *t = malloc(sizeof *t * 128);
    int nt = t ? json_parse(js, len, t, 128) : -1;
    char store[200] = "", p[200], why[112];
    if (nt <= 0 || t[0].type != JSON_OBJ || json_get_str(js, t, nt, 0, "store", store, sizeof store)) {
        sysboot_log("update: pending.json unreadable: dropped");
        goto out;
    }
    int sh = json_obj_get(js, t, nt, 0, "shell");
    // The OS first, by itself. A dashboard that was downloaded with an OS was
    // released for it, so it is installed only on that OS: it stays waiting
    // while the OS is tried (the dashboard here runs on the new kernel, which
    // is the supported direction), is installed on trial at the next ordinary
    // boot once the OS is the system, and is dropped with the OS if the trial
    // falls back (sysupdate_os_boot). The console is never left with a new
    // dashboard on a kernel it was not released for.
    int os = json_obj_get(js, t, nt, 0, "os"), shell_ok = 1;
    if (os >= 0 && t[os].type == JSON_OBJ) {
        char fn[32] = "", sha[72] = "";
        int64_t v = -1;
        json_get_str(js, t, nt, os, "file", fn, sizeof fn);
        json_get_str(js, t, nt, os, "sha256", sha, sizeof sha);
        json_get_int(js, t, nt, os, "version", &v);
        snprintf(p, sizeof p, UPD_DIR "/%s", fn);
        if (v >= 0 && v <= os_version_num()) {
            sysboot_logq("update: OS %lld is the system", (long long)v);
        } else if (v >= 0 && os_parked((long)v, sha)) {
            sysboot_log("update: OS %lld failed its trial here before: not staged again", (long long)v);
            shell_ok = 0;
        } else if (fn[0] && v >= 0 && os_stage(p, (long)v, sha) == 0) {
            res |= 2;
            if (sh >= 0 && t[sh].type == JSON_OBJ) {
                sysboot_log("update: the dashboard downloaded with OS %lld installs once that OS has started", (long long)v);
                free(t);
                free(js);
                return res;                        // pending.json and its files stay for that boot
            }
        } else {
            shell_ok = 0;                          // the OS could not be staged: the next check fetches both again
        }
    }
    if (sh >= 0 && t[sh].type == JSON_OBJ && !shell_ok) {
        sysboot_log("update: the dashboard downloaded with that OS is not installed either");
    } else if (sh >= 0 && t[sh].type == JSON_OBJ) {
        char id[80] = "", kind[8] = "", sha[72] = "";
        int64_t v = -1, from = -1;
        json_get_str(js, t, nt, sh, "id", id, sizeof id);
        json_get_str(js, t, nt, sh, "kind", kind, sizeof kind);
        json_get_str(js, t, nt, sh, "sha256", sha, sizeof sha);
        json_get_int(js, t, nt, sh, "version", &v);
        json_get_int(js, t, nt, sh, "from", &from);
        int fl = json_obj_get(js, t, nt, sh, "files");
        int nfile = fl >= 0 && t[fl].type == JSON_ARR ? t[fl].size : 0;
        int r = PIN_E_INVAL;
        uint64_t t0 = st_ms();
        if (!id_ok(id) || v < 0 || !nfile) {
            sysboot_log("update: pending shell entry unusable: dropped");
        } else if (!strcmp(kind, "delta")) {
            char base[200], st2[2][120];
            snprintf(base, sizeof base, SHELLS_DIR "/%s/%lld", id, (long long)from);
            snprintf(st2[0], sizeof st2[0], TMP_DIR "/d0");
            snprintf(st2[1], sizeof st2[1], TMP_DIR "/d1");
            const char *b = base;
            int cur = 0;
            r = 0;
            for (int i = 0; i < nfile && !r; i++) {
                char fn[32] = "";
                int e = json_arr_get(t, nt, fl, i);
                if (e < 0 || json_str(js, &t[e], fn, sizeof fn) < 0) { r = PIN_E_INVAL; break; }
                snprintf(p, sizeof p, UPD_DIR "/%s", fn);
                r = apply_delta(id, b, st2[cur], p, why, sizeof why);
                if (r) break;
                if (b != base) st_rm_rf(b);
                b = st2[cur];
                cur ^= 1;
            }
            if (!r) r = place_version(id, (long)v, b, store, sha, "delta");
            st_rm_rf(st2[0]); st_rm_rf(st2[1]);
            if (r) {
                sysboot_log("update: delta %lld -> %lld failed: %s (%d); the next check fetches the full package", (long long)from, (long long)v, why, r);
                char nd[48];
                int k = snprintf(nd, sizeof nd, "%lld %lld\n", (long long)from, (long long)v);
                st_write_atomic(UPD_NODELTA, nd, (size_t)k);
            }
        } else {
            char fn[32] = "";
            int e = json_arr_get(t, nt, fl, 0);
            long got = -1;
            if (e >= 0 && json_str(js, &t[e], fn, sizeof fn) >= 0) {
                snprintf(p, sizeof p, UPD_DIR "/%s", fn);
                r = unpack_pkg(p, TMP_UNPACK, id, "shell", &got, 0, 0, why, sizeof why);
                if (!r && got != v) { r = PIN_E_INVAL; snprintf(why, sizeof why, "package is version %ld, wanted %lld", got, (long long)v); }
                if (!r) r = place_version(id, got, TMP_UNPACK, store, sha, !strcmp(kind, "local") ? "local" : "full");
                st_rm_rf(TMP_UNPACK);
            }
            if (r) sysboot_log("update: %s %lld not installed: %s (%d)", id, (long long)v, why, r);
        }
        if (!r) {
            sysboot_log("update: %s %lld installed (%s, %llu ms); starting it on trial", id, (long long)v, kind, (unsigned long long)(st_ms() - t0));
            snprintf(id_out, idn, "%s", id);
            *v_out = (long)v;
            res |= 1;
        }
    }
out:
    free(t);
    free(js);
    // the downloads are used up either way (nodelta stays for the next check)
    pending_drop();
    return res;
}

// The version on trial did not start: park it so the previous one runs, and
// remember it so the store's same package isn't installed again.
void sysupdate_mark_failed(const char *id, long v)
{
    char sha[72] = "", p[200], q[200];
    if (origin_get(id, v, 0, sha)) sha[0] = 0;
    origin_path(p, sizeof p, id, v, "failed");
    st_write_atomic(p, sha, strlen(sha));
    snprintf(p, sizeof p, SHELLS_DIR "/%s/%ld", id, v);
    snprintf(q, sizeof q, SHELLS_DIR "/%s/%ld.bad", id, v);
    st_rm_rf(q);
    int r = f_rename(p, q);
    origin_path(p, sizeof p, id, v, "origin");
    f_unlink(p);
    sysboot_log("update: %s %ld did not start: moved to %ld.bad (%d); back to the previous version", id, v, v, r);
}

int sysboot_install_latest(const char *id, void (*progress)(int pct, void *ctx), void *ctx)
{
    if (!id_ok(id)) return PIN_E_INVAL;
    if (!sysdrive_mounted()) { sysboot_log("install: no system drive"); return PIN_E_NOENT; }
    if (!online()) { sysboot_log("install: %s: no network address yet", id); return PIN_E_NOTCONN; }
    int r = install(id, progress, ctx);
    if (F.fopen) { f_close(&F.f); F.fopen = 0; }
    free(F.wbuf); F.wbuf = 0;
    free(F.mem); F.mem = 0;
    if (r) {
        f_unlink(TMP_PKG);
        st_rm_rf(TMP_UNPACK);
        sysboot_log("install: %s FAILED (%d)", id, r);
    }
    return r;
}


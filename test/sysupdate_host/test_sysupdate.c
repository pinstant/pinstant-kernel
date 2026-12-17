// Host test of src/kernel/sysupdate.c (the recovery screen's "install the
// latest dashboard from the default store"): the real FatFs on a RAM disk as
// drive 1: (the system drive), the real HTTP client and verified production
// mbedTLS transport over host POSIX sockets, the public store (or supplied URL).
// Host socket/time/random/trust providers do not validate Pi kernel I/O.
// GPL-2.0-or-later (this project).
//
//   ./t <store-url> <local copy of a shell .tar.zst>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "../../src/kernel/storage_int.h"
#include "../../src/kernel/sysdrive.h"
#include "../../src/kernel/sysboot.h"
#include "../../src/kernel/sysupdate.h"
#include "../../src/kernel/pin_abi.h"
#include "../../src/fatfs/diskio.h"
#include "../../src/lib/http.h"

static int fails;
#define CHECK(c, ...) do { if (c) printf("  ok   "); else { printf("  FAIL "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

// ---- loader stubs (games.c) ----
const struct loader_engine_req *engine_req;
int loader_abi_supported(int major) { return major == 1; }
int loader_run(const char *id, const char *gd, const char *sd, const char *entry, int abi, char *err, size_t es)
{ (void)id; (void)gd; (void)sd; (void)entry; (void)abi; (void)err; (void)es; return 0; }
int loader_check_elf(const char *path, char *err, size_t es) { (void)path; (void)err; (void)es; return 0; }

// ---- drive 1: a RAM disk ----
#define NSEC (256u * 1024 * 2)          // 256 MB
static uint8_t *disk;
static int mounted;
int sysdrive_disk_status(void) { return 0; }
int sysdrive_disk_read(uint8_t *b, uint64_t lba, uint32_t n) { memcpy(b, disk + lba * 512, n * 512ull); return 0; }
int sysdrive_disk_write(const uint8_t *b, uint64_t lba, uint32_t n) { memcpy(disk + lba * 512, b, n * 512ull); return 0; }
int sysdrive_disk_ioctl(uint8_t cmd, void *b)
{
    if (cmd == GET_SECTOR_COUNT) *(LBA_t *)b = NSEC;
    else if (cmd == GET_SECTOR_SIZE) *(WORD *)b = 512;
    else if (cmd == GET_BLOCK_SIZE) *(DWORD *)b = 1;
    return 0;
}
int sysdrive_mounted(void) { return mounted; }
int sysdrive_write_pending(void) { return 0; }

void sysboot_logq(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("    [sys,q] ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
void sysboot_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("    [sys] ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

static int net_online = 1;
int sysupdate_host_online(void) { return net_online; }

// Verified mbedTLS transport, with host platform/socket providers.
#include "../../src/net/ktls.h"
int sysupdate_transport_probe(const char *url,int reject);

static int calls, last_pct = -1, pct_back;
static void progress(int pct, void *ctx)
{
    (void)ctx;
    calls++;
    if (pct < last_pct) pct_back++;
    last_pct = pct;
    http_poll();
    usleep(200);
}

static void put(const char *path, const char *s) { CHECK(st_write_atomic(path, s, strlen(s)) == FR_OK, "write %s", path); }

static int file_eq(const char *path, const char *want)
{
    size_t n;
    char *b = st_read_file(path, 4096, &n);
    int ok = b && !strcmp(b, want);
    if (b && !ok) printf("    %s = %s", path, b);
    free(b);
    return ok;
}

// A corrupt copy of a package on drive 1 must be refused by the unpacker.
static void copy_to_drive(const uint8_t *d, size_t n, const char *path)
{
    FIL f; UINT bw;
    f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE);
    f_write(&f, d, (UINT)n, &bw);
    f_close(&f);
}

// ---- boot updates: background check + download, install at the next boot ----
static void run_check(void)
{
    sysupdate_rearm();
    for (int i = 0; i < 200000 && sysupdate_busy(); i++) { sysupdate_frame(); http_poll(); usleep(100); }
    CHECK(!sysupdate_busy(), "background check finished");
}
static void boot_updates(const char *oldpkg, long oldv, const char *latest_s)
{
    long latest = atol(latest_s);
    char p[200], q[200], why[112], idb[80];
    long v = -1, tv = -1;
    size_t n;
    printf("boot update: v%ld installed without a store record -> delta to v%ld:\n", oldv, latest);
    st_rm_rf("1:/system/shells");
    st_rm_rf("1:/system/tmp");
    FILE *pf = fopen(oldpkg, "rb");
    static uint8_t pkg[16 << 20];
    size_t pn = pf ? fread(pkg, 1, sizeof pkg, pf) : 0;
    if (pf) fclose(pf);
    st_mkdir_p("1:/system/tmp");
    copy_to_drive(pkg, pn, "1:/system/tmp/old.tar.zst");
    snprintf(p, sizeof p, "1:/system/shells/org.pinstant.dashboard/%ld", oldv);
    st_mkdir_p("1:/system/shells/org.pinstant.dashboard");
    int r = sysupdate_unpack_shell("1:/system/tmp/old.tar.zst", p, "org.pinstant.dashboard", &v, 0, 0, why, sizeof why);
    CHECK(r == 0 && v == oldv, "v%ld put in place by hand (%d %s)", oldv, r, why);
    f_unlink("1:/system/tmp/old.tar.zst");
    put("1:/system/shell.json", "{\"shell\": \"org.pinstant.dashboard\", \"version\": \"latest\"}");
    run_check();
    char *pj = st_read_file("1:/system/tmp/update/pending.json", 8192, &n);
    CHECK(pj && strstr(pj, "\"kind\": \"delta\""), "pending.json: delta (%s)", pj ? pj : "none");
    free(pj);
    r = sysupdate_apply_pending(idb, sizeof idb, &tv);
    snprintf(q, sizeof q, "1:/system/shells/org.pinstant.dashboard/%ld/game.elf", latest);
    CHECK(r == 1 && tv == latest && st_exists(q), "next boot: v%ld installed from the delta (%d, trial v%ld)", latest, r, tv);
    snprintf(q, sizeof q, "1:/system/shells/org.pinstant.dashboard/%ld.origin", latest);
    CHECK(st_exists(q), "origin recorded");
    CHECK(!st_exists("1:/system/tmp/update/pending.json"), "pending used up");
    run_check();
    CHECK(!st_exists("1:/system/tmp/update/pending.json"), "second check: up to date, nothing downloaded");

    printf("boot update: a local build reusing v%ld is replaced by the store's:\n", latest);
    snprintf(q, sizeof q, "1:/system/shells/org.pinstant.dashboard/%ld.origin", latest);
    f_unlink(q);
    snprintf(p, sizeof p, "1:/system/shells/org.pinstant.dashboard/%ld/manifest.json", latest);
    size_t norig = 0;
    {   // a different local build of the same version: its manifest differs
        char *m = st_read_file(p, 256 * 1024, &n);
        norig = n;
        if (m) { char *m2 = malloc(n + 2); memcpy(m2, m, n); m2[n] = '\n'; st_write_atomic(p, m2, n + 1); free(m2); free(m); }
    }
    run_check();
    pj = st_read_file("1:/system/tmp/update/pending.json", 8192, &n);
    CHECK(pj && strstr(pj, "\"kind\": \"full\""), "pending.json: full package to compare");
    free(pj);
    size_t n0 = 0;
    r = sysupdate_apply_pending(idb, sizeof idb, &tv);
    char *m = st_read_file(p, 256 * 1024, &n0);
    CHECK(r == 1 && st_exists(q) && m && n0 == norig, "replaced by the store's v%ld, origin recorded (%d)", latest, r);
    free(m);

    printf("boot update: the new version fails to start -> parked, not fetched again:\n");
    sysupdate_mark_failed("org.pinstant.dashboard", latest);
    snprintf(q, sizeof q, "1:/system/shells/org.pinstant.dashboard/%ld.bad", latest);
    CHECK(st_exists(q), "moved to %ld.bad", latest);
    run_check();
    pj = st_read_file("1:/system/tmp/update/pending.json", 8192, &n);
    CHECK(!pj, "not downloaded again (%s)", pj ? pj : "");
    free(pj);
    printf("boot update: pinned -> nothing:\n");
    snprintf(q, sizeof q, "1:/system/shells/org.pinstant.dashboard/%ld.failed", latest);
    f_unlink(q);
    put("1:/system/shell.json", "{\"shell\": \"org.pinstant.dashboard\", \"version\": 2, \"pinned\": true}");
    run_check();
    CHECK(!st_exists("1:/system/tmp/update/pending.json"), "pinned: no download");
}

// ---- OS packages: kernel to os/next, root bundle to system/certs (agent C) ----
// ./t os <dir>: <dir>/os-10.tar.zst (the SDK's bundle), os-11 (an older
// bundle), os-12 (none), os-13 (a newer one), built by run_os.py with the
// SDK's mkbootdrive os-package; <dir>/cacert.pem = the SDK's bundle.
static uint8_t *host_read(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { *n = 0; return 0; }
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
static int apply_os(const char *dir, long v)
{
    char p[300], js[200];
    size_t n;
    snprintf(p, sizeof p, "%s/os-%ld.tar.zst", dir, v);
    uint8_t *b = host_read(p, &n);
    if (!b) { printf("    missing %s\n", p); return -1; }
    st_mkdir_p("1:/system/tmp/update");
    copy_to_drive(b, n, "1:/system/tmp/update/f0.bin");
    free(b);
    snprintf(js, sizeof js, "{\"store\": \"http://x\", \"os\": {\"file\": \"f0.bin\", \"version\": %ld, \"sha256\": \"\"}}", v);
    st_write_atomic("1:/system/tmp/update/pending.json", js, strlen(js));
    char id[80];
    long tv;
    return sysupdate_apply_pending(id, sizeof id, &tv);
}
#define SHA_A "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define SHA_B "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
// ---- pinctl deploy-shell (7.1.1): a local package staged as kind "local" ----
// ./t local <pkg.tar.zst>: offline. The package replaces the version folder
// atomically whatever is there (even a damaged copy with the same
// manifest), drops the store origin / failed mark / parked copy, and a
// leftover "<v>.old" from an interrupted swap is cleared.
static int stage_local(const uint8_t *pkg, size_t pn, long v)
{
    char js[300], id[80];
    long tv = -1;
    st_mkdir_p("1:/system/tmp/update");
    copy_to_drive(pkg, pn, "1:/system/tmp/update/f0.bin");
    snprintf(js, sizeof js, "{\"store\": \"pinctl\", \"shell\": {\"id\": \"org.pinstant.dashboard\", \"version\": %ld, \"sha256\": \"\", \"kind\": \"local\", \"from\": -1, \"files\": [\"f0.bin\"]}}\n", v);
    st_write_atomic("1:/system/tmp/update/pending.json", js, strlen(js));
    int r = sysupdate_apply_pending(id, sizeof id, &tv);
    return r == 1 && tv == v ? 0 : -1;
}
static void local_tests(const char *pkgpath)
{
    size_t pn = 0, n = 0;
    uint8_t *pkg = host_read(pkgpath, &pn);
    CHECK(pkg && pn, "read %s", pkgpath);
    if (!pkg) return;
    char why[112], p[200], q[200];
    long v = -1;
    st_mkdir_p("1:/system/tmp");
    copy_to_drive(pkg, pn, "1:/system/tmp/x.tar.zst");
    int r = sysupdate_unpack_shell("1:/system/tmp/x.tar.zst", "1:/system/tmp/ref", "org.pinstant.dashboard", &v, 0, 0, why, sizeof why);
    f_unlink("1:/system/tmp/x.tar.zst");
    CHECK(r == 0 && v > 0, "reference unpack (%d %s)", r, why);
    size_t elf_n = 0;
    char *elf = st_read_file("1:/system/tmp/ref/game.elf", 64u << 20, &elf_n);
    st_rm_rf("1:/system/tmp/ref");
    const char *D = "1:/system/shells/org.pinstant.dashboard";
    st_mkdir_p(D);

    printf("pinctl deploy-shell: nothing there -> installed, no origin:\n");
    CHECK(stage_local(pkg, pn, v) == 0, "installed v%ld", v);
    snprintf(p, sizeof p, "%s/%ld/game.elf", D, v);
    char *e2 = st_read_file(p, 64u << 20, &n);
    CHECK(e2 && n == elf_n && !memcmp(e2, elf, n), "game.elf is the package's");
    free(e2);
    snprintf(q, sizeof q, "%s/%ld.origin", D, v);
    CHECK(!st_exists(q), "no store origin (a developer build)");
    CHECK(!st_exists("1:/system/tmp/update/pending.json"), "pending used up");

    printf("pinctl deploy-shell: a damaged copy with the same manifest, origin, failed mark, parked copy, stale .old -> replaced:\n");
    put(p, "not an elf");                                   // same manifest.json, wrong game.elf
    put(q, "{\"store\": \"https://x\", \"sha256\": \"" SHA_A "\"}");
    snprintf(q, sizeof q, "%s/%ld.failed", D, v); put(q, SHA_A);
    snprintf(q, sizeof q, "%s/%ld.bad", D, v); st_mkdir_p(q);
    snprintf(q, sizeof q, "%s/%ld.old", D, v); st_mkdir_p(q);
    CHECK(stage_local(pkg, pn, v) == 0, "installed over it");
    e2 = st_read_file(p, 64u << 20, &n);
    CHECK(e2 && n == elf_n && !memcmp(e2, elf, n), "game.elf replaced (not adopted on the same manifest)");
    free(e2);
    const char *gone[] = { "origin", "failed", "bad", "old" };
    for (int i = 0; i < 4; i++) { snprintf(q, sizeof q, "%s/%ld.%s", D, v, gone[i]); CHECK(!st_exists(q), "%ld.%s gone", v, gone[i]); }

    printf("store update of the same version, same manifest -> still adopted (unchanged):\n");
    char js[300], id[80]; long tv;
    copy_to_drive(pkg, pn, "1:/system/tmp/update/f0.bin");
    snprintf(js, sizeof js, "{\"store\": \"https://x\", \"shell\": {\"id\": \"org.pinstant.dashboard\", \"version\": %ld, \"sha256\": \"" SHA_B "\", \"kind\": \"full\", \"from\": -1, \"files\": [\"f0.bin\"]}}\n", v);
    st_write_atomic("1:/system/tmp/update/pending.json", js, strlen(js));
    r = sysupdate_apply_pending(id, sizeof id, &tv);
    snprintf(q, sizeof q, "%s/%ld.origin", D, v);
    char *o = st_read_file(q, 4096, &n);
    CHECK(r == 1 && o && strstr(o, "adopted"), "adopted, origin recorded (%d)", r);
    free(o);
    free(elf);
    free(pkg);
}

// ---- an OS update's trial: parked when it falls back (sysupdate.c) ----
int sysupdate_test_plan(const char *answer, long shell_have, long os_have);
static void set_current(long v)
{
    char js[64];
    st_mkdir_p("1:/os/current");
    int n = snprintf(js, sizeof js, "{\"id\": \"org.pinstant.os\", \"version\": %ld}\n", v);
    st_write_atomic("1:/os/current/os.json", js, (size_t)n);
}
// pending.json as the boot check writes it: an OS, and optionally the dashboard downloaded with it
static int pend(const char *dir, long v, const char *sha, int with_shell)
{
    char p[300], js[400];
    size_t n;
    snprintf(p, sizeof p, "%s/os-%ld.tar.zst", dir, v);
    uint8_t *b = host_read(p, &n);
    if (!b) { printf("    missing %s\n", p); return -1; }
    st_mkdir_p("1:/system/tmp/update");
    copy_to_drive(b, n, "1:/system/tmp/update/f1.bin");
    free(b);
    if (with_shell) copy_to_drive((const uint8_t *)"not a package", 13, "1:/system/tmp/update/f0.bin");
    snprintf(js, sizeof js, "{\"store\": \"http://x\"%s, \"os\": {\"file\": \"f1.bin\", \"version\": %ld, \"sha256\": \"%s\"}}",
             with_shell ? ", \"shell\": {\"id\": \"org.pinstant.dashboard\", \"version\": 9, \"sha256\": \"" SHA_B "\", \"kind\": \"full\", \"from\": 3, \"files\": [\"f0.bin\"]}" : "",
             v, sha);
    st_write_atomic("1:/system/tmp/update/pending.json", js, strlen(js));
    char id[80];
    long tv = -1;
    int r = sysupdate_apply_pending(id, sizeof id, &tv);
    return r | (tv >= 0 ? 0x100 : 0);
}
static int plan_sh(long osv, const char *sha, long os_have, long shell_have);
static int plan(long osv, const char *sha, long os_have) { return plan_sh(osv, sha, os_have, 3); }
static int plan_sh(long osv, const char *sha, long os_have, long shell_have)
{
    char a[1200];
    snprintf(a, sizeof a, "{\"os\": {\"id\": \"org.pinstant.os\", \"current\": %ld, \"update\": true, \"latest\": {\"version\": %ld, \"full\": "
             "{\"version\": %ld, \"url\": \"/files/os-%ld.tar.zst\", \"size\": 1000, \"sha256\": \"%s\"}}}, "
             "\"shell\": {\"id\": \"org.pinstant.dashboard\", \"current\": 3, \"update\": true, \"latest\": {\"version\": 9, \"full\": "
             "{\"version\": 9, \"url\": \"/files/d-9.tar.zst\", \"size\": 2000, \"sha256\": \"" SHA_B "\"}}, \"deltas\": []}}",
             os_have, osv, osv, osv, sha);
    return sysupdate_test_plan(a, shell_have, os_have);
}
// Semver names: the store's (os, shell) and ours (sysupdate_test_names).
void sysupdate_test_names(const char *os_name, const char *shell_name);
static int plan_names(long osv, const char *osn, long os_have, const char *have_osn, long shv, const char *shn, long shell_have, const char *have_shn)
{
    char a[1400];
    snprintf(a, sizeof a, "{\"os\": {\"id\": \"org.pinstant.os\", \"update\": true, \"latest\": {\"version\": %ld, \"version_name\": \"%s\", \"full\": "
             "{\"version\": %ld, \"url\": \"/f/os.tar.zst\", \"size\": 1000, \"sha256\": \"" SHA_B "\"}}}, "
             "\"shell\": {\"id\": \"org.pinstant.dashboard\", \"update\": true, \"latest\": {\"version\": %ld, \"version_name\": \"%s\", \"full\": "
             "{\"version\": %ld, \"url\": \"/f/d.tar.zst\", \"size\": 2000, \"sha256\": \"" SHA_B "\"}}, \"deltas\": []}}",
             osv, osn, osv, shv, shn, shv);
    sysupdate_test_names(have_osn, have_shn);
    int r = sysupdate_test_plan(a, shell_have, os_have);
    sysupdate_test_names("", "");
    return r;
}
static int parked(void) { char v[16] = ""; return sysupdate_os_parked(v, sizeof v) ? atoi(v) : -1; }
#define TRIAL  "1:/system/os-update.trial"
#define FAILED "1:/system/os-update.failed"
#define PENDING "1:/system/tmp/update/pending.json"
static void os_trial_tests(const char *dir)
{
    int r;
    printf("OS trial: a store update that falls back is parked:\n");
    f_unlink(TRIAL);                                    // left by the bundle tests above (their OS 10 is staged)
    set_current(5);
    CHECK(sysupdate_os_boot(0) == 0 && parked() < 0, "nothing staged, nothing parked");
    CHECK(plan(10, SHA_A, 5) == 3, "the store has OS 10 + a dashboard: both are fetched");
    CHECK(plan(6, SHA_A, -2) == 1, "os/current deployed from a PC (pinctl, version 0): the store's OS 6 is not installed over it; the dashboard still is");
    CHECK(plan(6, SHA_A, -3) == 1, "Keep developer builds off: the store's OS 6 is still not installed over this OS 7 kernel (never older)");
    CHECK(plan(8, SHA_A, -3) == 3, "Keep developer builds off: the store's OS 8 is installed over the PC-deployed kernel");
    CHECK(plan_sh(10, SHA_A, 10, -3) == 0, "a dashboard 3 with no store record (developer build): the store's 9 is not installed while kept");
    printf("semver names (integers first; the same integer: prerelease < release):\n");
    CHECK(plan_names(7, "7.0.0", -3, "7.0.0-dev.20261212+948f949", 32, "32.0.0", 32, "32.0.0") == 2,
          "keep off: the store's OS 7.0.0 replaces a PC-deployed 7.0.0-dev of the same integer");
    CHECK(plan_names(7, "7.0.0", 7, "7.0.0", 32, "32.0.0", 32, "32.0.0-dev.11n+d6c49b8") == 1,
          "a store dashboard 32.0.0 over an installed 32.0.0-dev (with a store record)");
    CHECK(plan_names(7, "7.0.0-rc.1", 7, "7.0.0", 32, "32.0.0", 32, "32.0.0") == 0, "nothing newer: 7.0.0-rc.1 < 7.0.0, the same dashboard");
    CHECK(plan_names(7, "7.0.0", 7, "2026.12.12", 32, "32.0.0", 32, "2026.12.11n") == 0, "an old date-style name: the integers decide (equal: nothing)");
    CHECK(plan_names(8, "8.0.0-dev.1", 7, "7.0.0", 31, "31.9.9", 32, "32.0.0-dev") == 2, "integers first: OS 8 prerelease over 7; dashboard 31 never over 32");
    r = pend(dir, 10, SHA_A, 1);
    CHECK(r == 2, "OS 10 staged, the dashboard not installed in that boot (%#x)", r);
    CHECK(st_exists(TRIAL) && st_exists(PENDING) && st_exists("1:/system/tmp/update/f0.bin"), "trial record written; the dashboard download waits");
    CHECK(sysupdate_os_boot(1) == 0, "the trial fell back: no restart");
    CHECK(st_exists(FAILED) && !st_exists(TRIAL) && parked() == 10, "parked: os-update.failed, Status row for version %d", parked());
    CHECK(!st_exists(PENDING) && !st_exists("1:/system/tmp/update/f0.bin") && !st_exists("1:/system/tmp/update/f1.bin"),
          "the dashboard downloaded with it is dropped");
    CHECK(!st_exists("1:/os/next/kernel8.img") && !st_exists("1:/os/next/os.json"), "os/next emptied");
    CHECK(!st_exists("1:/system/shells/org.pinstant.dashboard/9"), "no new dashboard on the old system");
    CHECK(plan(10, SHA_A, 5) == 0, "the same OS 10 on the store: nothing is downloaded (nor its dashboard)");
    r = pend(dir, 10, SHA_A, 1);
    CHECK(r == 0 && !st_exists("1:/os/next/kernel8.img") && !st_exists(TRIAL), "a download of it that was already waiting is not staged (%#x)", r);
    CHECK(sysupdate_os_boot(0) == 0 && parked() == 10, "still parked after another boot");

    printf("OS trial: a newer version (or a re-published package) is tried again:\n");
    CHECK(plan(11, SHA_A, 5) == 3, "OS 11 on the store: fetched with its dashboard");
    CHECK(plan(10, SHA_B, 5) == 3, "OS 10 with another package hash: fetched");
    r = pend(dir, 11, SHA_A, 0);
    CHECK(r == 2 && st_exists(TRIAL) && !st_exists(FAILED) && parked() < 0, "OS 11 staged: the parked record is cleared (%#x)", r);
    set_current(11);                                    // its trial got healthy and was promoted
    CHECK(sysupdate_os_boot(0) == 0 && !st_exists(TRIAL) && !st_exists(FAILED) && parked() < 0, "it started: trial record gone, nothing parked");

    printf("OS trial: the dashboard installs once its OS is the system:\n");
    r = pend(dir, 12, SHA_A, 1);
    CHECK(r == 2 && st_exists(PENDING), "OS 12 staged, dashboard waiting (%#x)", r);
    set_current(12);
    CHECK(sysupdate_os_boot(0) == 0 && !st_exists(TRIAL), "OS 12 started");
    char id[80]; long tv = -1;
    r = sysupdate_apply_pending(id, sizeof id, &tv);
    CHECK(!(r & 2) && !st_exists(PENDING), "next boot: the OS is not staged again, the dashboard download is used (%#x)", r);

    printf("OS trial: power cut between staging and the trial:\n");
    r = pend(dir, 13, SHA_A, 1);
    CHECK(r == 2, "OS 13 staged (%#x)", r);
    CHECK(sysupdate_os_boot(0) == 1 && st_exists(TRIAL) && !st_exists(FAILED), "no trial ran: restart into os/next");
    CHECK(sysupdate_os_boot(0) == 1 && st_exists(PENDING), "and again after another cut; the dashboard still waits");
    CHECK(sysupdate_os_boot(1) == 0 && parked() == 13 && !st_exists(PENDING), "then the trial falls back: parked");
    // cut during staging, before the record: staged again from the download
    f_unlink(FAILED);
    st_mkdir_p("1:/os/next");
    copy_to_drive((const uint8_t *)"half", 4, "1:/os/next/kernel8.img");
    CHECK(sysupdate_os_boot(0) == 0, "a half-staged os/next without a record: no restart");
    r = pend(dir, 13, SHA_A, 0);
    CHECK(r == 2 && st_exists(TRIAL), "staged again from the download (%#x)", r);

    printf("OS trial: records missing or corrupt:\n");
    st_write_atomic(TRIAL, "\x01\x02 not json", 11);
    CHECK(sysupdate_os_boot(1) == 0 && !st_exists(TRIAL) && !st_exists(FAILED) && parked() < 0, "unreadable trial record: dropped, nothing parked");
    CHECK(sysupdate_os_boot(1) == 0 && !st_exists(FAILED), "a failed tryboot without a trial record (a kernel deployed from a PC): nothing parked");
    st_write_atomic(FAILED, "{\"version\": 13, \"sha", 20);
    CHECK(sysupdate_os_boot(0) == 0 && parked() < 0, "unreadable parked record: no Status row");
    CHECK(plan(13, SHA_A, 12) == 3, "unreadable parked record: the update is fetched (one more try)");
    st_write_atomic(FAILED, "{\"version\": 13, \"sha256\": \"" SHA_A "\"}", 27 + 64 + 2);
    CHECK(plan(13, SHA_A, 12) == 0 && plan(14, SHA_A, 12) == 3, "a good record parks 13 only");
    f_unlink(FAILED);

    printf("OS trial: os/next replaced before the trial:\n");
    r = pend(dir, 13, SHA_A, 0);
    CHECK(r == 2, "OS 13 staged (%#x)", r);
    sysupdate_os_trial_forget();
    CHECK(!st_exists(TRIAL) && sysupdate_os_boot(1) == 0 && !st_exists(FAILED), "a PC deployed its own kernel: that tryboot's failure parks nothing");
    r = pend(dir, 13, SHA_A, 0);
    st_write_atomic("1:/os/next/os.json", "{\"version\": 99}", 15);
    CHECK(sysupdate_os_boot(0) == 0 && !st_exists(TRIAL), "os/next holds another version: record dropped, no restart");
    f_unlink("1:/os/current/os.json");
}

static uint32_t installed_date(void)
{
    size_t n;
    char *b = st_read_file("1:/system/certs/cacert.pem", 1 << 20, &n);
    uint32_t d = b ? sysupdate_ca_date(b, n) : 0;
    free(b);
    return d;
}
static int os_tests(const char *dir)
{
    char p[300];
    size_t sn, dn;
    printf("bundle dates:\n");
    const char *h = "##\n## Certificate data from Mozilla as of: Thu Dec  3 04:12:02 2026 GMT\n##\n";
    CHECK(sysupdate_ca_date(h, strlen(h)) == 20261203, "curl header -> %u", sysupdate_ca_date(h, strlen(h)));
    const char *h2 = "## Certificate data from Mozilla as of: Mon Jan 15 00:00:00 2027 GMT\n";
    CHECK(sysupdate_ca_date(h2, strlen(h2)) == 20270115, "two-digit day -> %u", sysupdate_ca_date(h2, strlen(h2)));
    CHECK(sysupdate_ca_date(h, 30) == 0, "cut short -> 0");
    CHECK(sysupdate_ca_date("-----BEGIN CERTIFICATE-----", 27) == 0, "no header -> 0");
    const char *h3 = "## Certificate data from Mozilla as of: Thu Foo  3 04:12:02 2026 GMT\n";
    CHECK(sysupdate_ca_date(h3, strlen(h3)) == 0, "bad month -> 0");

    snprintf(p, sizeof p, "%s/cacert.pem", dir);
    uint8_t *sdk = host_read(p, &sn);
    CHECK(sdk && sn > 100000, "the SDK's bundle (%zu bytes)", sn);

    printf("OS 10 (the SDK's bundle) onto a drive without one:\n");
    int r = apply_os(dir, 10);
    CHECK(r & 2, "staged (%d)", r);
    CHECK(st_exists("1:/os/next/kernel8.img") && st_exists("1:/os/next/os.json"), "os/next: kernel8.img + os.json");
    CHECK(!st_exists("1:/os/next/certs"), "no certs/ in os/next");
    uint8_t *got = st_read_file("1:/system/certs/cacert.pem", 1 << 20, &dn);
    CHECK(got && dn == sn && !memcmp(got, sdk, sn), "system/certs/cacert.pem = the SDK's bundle (%zu bytes)", dn);
    free(got);
    CHECK(st_exists("1:/system/certs/README.md"), "system/certs/README.md (MPL-2.0 notice)");
    CHECK(!st_exists("1:/system/certs/cacert.pem.pin-tmp") && !st_exists("1:/system/tmp/osunpack"), "no temp files");
    size_t on;
    char *oj = st_read_file("1:/os/next/os.json", 8192, &on);
    CHECK(oj && strstr(oj, "\"ca_bundle\"") && strstr(oj, "\"2026-12-03\""), "os.json lists ca_bundle");
    free(oj);

    printf("OS 11 (an older bundle):\n");
    r = apply_os(dir, 11);
    CHECK((r & 2) && installed_date() == 20261203, "staged, bundle kept (%u)", installed_date());
    printf("OS 12 (no bundle):\n");
    r = apply_os(dir, 12);
    CHECK((r & 2) && installed_date() == 20261203, "staged, bundle kept (%u)", installed_date());
    printf("OS 13 (a newer bundle):\n");
    r = apply_os(dir, 13);
    CHECK((r & 2) && installed_date() == 20270115, "staged, bundle replaced (%u)", installed_date());
    CHECK(!st_exists("1:/system/certs/cacert.pem.pin-tmp"), "no temp file");

    printf("a swap cut short (only cacert.pem.pin-tmp left):\n");
    CHECK(f_rename("1:/system/certs/cacert.pem", "1:/system/certs/cacert.pem.pin-tmp") == FR_OK, "simulated");
    r = apply_os(dir, 12);
    CHECK((r & 2) && installed_date() == 20270115 && !st_exists("1:/system/certs/cacert.pem.pin-tmp"),
          "finished by the next OS install (%u)", installed_date());

    printf("an older OS again after the newer one:\n");
    r = apply_os(dir, 10);
    CHECK((r & 2) && installed_date() == 20270115, "no downgrade (%u)", installed_date());
    os_trial_tests(dir);
    free(sdk);
    return 0;
}

int main(int argc, char **argv)
{
    if(argc==3&&(!strcmp(argv[1],"probe")||!strcmp(argv[1],"reject")))
        return sysupdate_transport_probe(argv[2],!strcmp(argv[1],"reject"));
    if (argc == 3 && !strcmp(argv[1], "os")) {
        disk = calloc(NSEC, 512);
        static FATFS fs;
        static BYTE work[FF_MAX_SS * 4];
        MKFS_PARM opt = { FM_FAT32, 0, 0, 0, 0 };
        CHECK(f_mkfs("1:", &opt, work, sizeof work) == FR_OK, "mkfs drive 1");
        CHECK(f_mount(&fs, "1:", 1) == FR_OK, "mount drive 1");
        mounted = 1;
        os_tests(argv[2]);
        f_mount(0, "1:", 0);
        printf(fails ? "%d FAILED\n" : "all passed\n", fails);
        return fails != 0;
    }
    if (argc == 3 && !strcmp(argv[1], "local")) {
        disk = calloc(NSEC, 512);
        static FATFS fs;
        static BYTE work[FF_MAX_SS * 4];
        MKFS_PARM opt = { FM_FAT32, 0, 0, 0, 0 };
        CHECK(f_mkfs("1:", &opt, work, sizeof work) == FR_OK, "mkfs drive 1");
        CHECK(f_mount(&fs, "1:", 1) == FR_OK, "mount drive 1");
        mounted = 1;
        local_tests(argv[2]);
        f_mount(0, "1:", 0);
        printf(fails ? "%d FAILED\n" : "all passed\n", fails);
        return fails != 0;
    }
    if (argc < 3) { fprintf(stderr, "usage: t <store-url> <pkg.tar.zst> [<older pkg.tar.zst> <older version>]\n"); return 2; }
    const char *store = argv[1];
    disk = calloc(NSEC, 512);
    static FATFS fs;
    static BYTE work[FF_MAX_SS * 4];
    MKFS_PARM opt = { FM_FAT32, 0, 0, 0, 0 };
    CHECK(f_mkfs("1:", &opt, work, sizeof work) == FR_OK, "mkfs drive 1");
    CHECK(f_mount(&fs, "1:", 1) == FR_OK, "mount drive 1");
    mounted = 1;
    http_set_transport(ktls_transport());
    char u[200];

    printf("store url:\n");
    CHECK(sysupdate_store_url(u, sizeof u) == 0 && !strcmp(u, SYSUPDATE_DEFAULT_STORE), "no stores.json -> built-in default (%s)", u);
    st_mkdir_p("1:/system");
    put("1:/system/stores.json", "[{\"id\":\"\",\"name\":\"x\",\"url\":\"http://10.1.2.3:99/\",\"enabled\":true}]");
    CHECK(sysupdate_store_url(u, sizeof u) == 1 && !strcmp(u, "http://10.1.2.3:99"), "stores.json entry 0 (%s)", u);
    put("1:/system/stores.json", "[{\"id\":\"887cfe62-9518-4f05-8fc5-dc844b2ead5e\",\"url\":\"http://store.example.invalid:8095\"}]");
    CHECK(sysupdate_store_url(u, sizeof u) == 1 && !strcmp(u, "http://store.example.invalid:8095"), "a copy of the public store elsewhere keeps its address (%s)", u);
    put("1:/system/stores.json", "[{\"url\":\"https://pinstant.ezmuze.co.uk/\"}]");
    CHECK(sysupdate_store_url(u, sizeof u) == 1 && !strcmp(u, "https://pinstant.ezmuze.co.uk"), "https entry accepted (%s)", u);
    put("1:/system/stores.json", "[{\"url\":\"ftp://x\"}]");
    CHECK(sysupdate_store_url(u, sizeof u) == 0 && !strcmp(u, SYSUPDATE_DEFAULT_STORE), "bad url -> default");
    put("1:/system/stores.json", "garbage");
    CHECK(sysupdate_store_url(u, sizeof u) == 0, "unreadable -> default");

    printf("unpack + verify (local package):\n");
    FILE *pf = fopen(argv[2], "rb");
    static uint8_t pkg[16 << 20];
    size_t pn = pf ? fread(pkg, 1, sizeof pkg, pf) : 0;
    if (pf) fclose(pf);
    CHECK(pn > 1000, "read %s (%zu bytes)", argv[2], pn);
    char why[112];
    long v = -1;
    st_mkdir_p("1:/system/tmp");
    copy_to_drive(pkg, pn, "1:/system/tmp/p.tar.zst");
    int r = sysupdate_unpack_shell("1:/system/tmp/p.tar.zst", "1:/system/tmp/u", "org.pinstant.dashboard", &v, 0, 0, why, sizeof why);
    CHECK(r == 0 && v >= 1, "good package unpacks: %d v%ld %s", r, v, why);
    CHECK(st_exists("1:/system/tmp/u/game.elf") && st_exists("1:/system/tmp/u/manifest.json"), "files there");
    r = sysupdate_unpack_shell("1:/system/tmp/p.tar.zst", "1:/system/tmp/u", "org.other", &v, 0, 0, why, sizeof why);
    CHECK(r < 0 && !st_exists("1:/system/tmp/u"), "wrong id refused + cleaned: %d %s", r, why);
    copy_to_drive(pkg, pn / 2, "1:/system/tmp/p.tar.zst");
    r = sysupdate_unpack_shell("1:/system/tmp/p.tar.zst", "1:/system/tmp/u", "org.pinstant.dashboard", &v, 0, 0, why, sizeof why);
    CHECK(r < 0 && !st_exists("1:/system/tmp/u"), "truncated refused: %d %s", r, why);
    f_unlink("1:/system/tmp/p.tar.zst");

    printf("install, offline:\n");
    f_unlink("1:/system/stores.json");
    net_online = 0;
    r = sysboot_install_latest("org.pinstant.dashboard", progress, 0);
    CHECK(r == PIN_E_NOTCONN, "no address -> PIN_E_NOTCONN (%d)", r);
    net_online = 1;
    put("1:/system/stores.json", "[{\"url\":\"http://127.0.0.1:1\"}]");
    r = sysboot_install_latest("org.pinstant.dashboard", progress, 0);
    CHECK(r == PIN_E_NOTCONN, "connection refused -> PIN_E_NOTCONN (%d)", r);
    put("1:/system/stores.json", "[{\"url\":\"http://no-such-host.invalid\"}]");
    r = sysboot_install_latest("org.pinstant.dashboard", progress, 0);
    CHECK(r == PIN_E_NOTCONN, "DNS failure -> PIN_E_NOTCONN (%d)", r);
    CHECK(sysboot_install_latest("../x", progress, 0) == PIN_E_INVAL, "bad id refused");

    printf("install from %s:\n", store);
    char sj[300];
    snprintf(sj, sizeof sj, "[{\"id\":\"test-store\",\"name\":\"pinstant\",\"url\":\"%s\",\"enabled\":true}]", store);   // an id: the NAS is not the moved store
    put("1:/system/stores.json", sj);
    r = sysboot_install_latest("org.pinstant.nope", progress, 0);
    CHECK(r == PIN_E_NOENT, "unknown shell -> PIN_E_NOENT (%d)", r);
    calls = 0; last_pct = -1; pct_back = 0;
    r = sysboot_install_latest("org.pinstant.dashboard", progress, 0);
    CHECK(r == 0, "install latest dashboard: %d (%d progress calls, %d went backwards, last %d%%)", r, calls, pct_back, last_pct);
    CHECK(file_eq("1:/system/shell.json", "{\"shell\": \"org.pinstant.dashboard\", \"version\": \"latest\"}\n"), "shell.json");
    DIR d; FILINFO fi; char ver[32] = "";
    if (f_opendir(&d, "1:/system/shells/org.pinstant.dashboard") == FR_OK) {
        while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (fi.fattrib & AM_DIR) snprintf(ver, sizeof ver, "%s", fi.fname);
        f_closedir(&d);
    }
    char p[200];
    snprintf(p, sizeof p, "1:/system/shells/org.pinstant.dashboard/%s/game.elf", ver);
    CHECK(ver[0] && st_exists(p), "installed as shells/org.pinstant.dashboard/%s/", ver);
    CHECK(!st_exists("1:/system/tmp/unpack") && !st_exists("1:/system/tmp/shell.tar.zst"), "temp files gone");
    r = sysboot_install_latest("org.pinstant.dashboard", progress, 0);
    CHECK(r == 0 && st_exists(p), "reinstall over an installed version: %d", r);

    if (argc >= 5) boot_updates(argv[3], atol(argv[4]), ver);

    f_mount(0, "1:", 0);
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}

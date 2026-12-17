// sysboot.c - boot flow on the system drive (PLATFORM_PLAN.md 3a):
//   * which dashboard to run: system/shell.json -> system/shells/<id>/<ver>/
//     (sha256-verified against its manifest), fallback newest installed
//     version that verifies, then the built-in (in-kernel) dashboard;
//     Esc held at boot = built-in.
//   * OS A/B updates with the firmware's tryboot: sysboot_tryboot() reboots
//     into os/next once; a healthy boot (dashboard up 30 s) promotes it
//     (current -> previous, next -> current). A tryboot that never gets
//     healthy resets (watchdog / power) and the firmware boots os/current.
//   * everything is logged to system/update.log.
// Always built. GPL-2.0-or-later (this project).

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sysdrive.h"
#include "sdtest.h"            // one-shot single-SD test flags (agent E)
#include "sdpart.h"             // SDPART_SYS_SD_FIRST (agent E)
#include "sysboot.h"
#include "safestop.h"
#include "trypolicy.h"
#include "sysupdate.h"
#include "kernel.h"
#include "dbg.h"
#include "mb.h"
#include "fb.h"
#include "logo.h"
#include "boot_motion.h"
#include "kbd.h"
#include "loader.h"
#include "storage.h"
#include "storage_int.h"
#include "../lib/json.h"
#include "../lib/sha256.h"
#include "../lib/bootcfg.h"
#include "pin_abi.h"
#include "klog.h"
#include "bootimg.h"
#include "perfboot.h"
#include "clockgov.h"

// x0 at entry = the firmware's device tree (boot.S stores it here; .data so
// the BSS clear doesn't wipe it).
uint64_t boot_dtb_ptr __attribute__((section(".data"))) = 0;

#define SYSP(p)        SYS_DRV p
#define UPDATE_LOG     SYSP("/system/update.log")
#define SHELL_JSON     SYSP("/system/shell.json")
#define SHELLS_DIR     SYSP("/system/shells")
#define SYS_CONFIG     SYSP("/system/config")
#define TRY_MARKER     SYSP("/system/tryboot.pending")
#define TRY_CONFIRM    SYSP("/system/tryboot.confirm")   // a PC deployed it: promote only once it reaches us
#define HEALTHY_MS     30000
#define CONFIRM_MS     300000                            // unconfirmed this long: reboot into os/current

static struct {
    int tryboot;               // this boot is a firmware tryboot (os/next)
    int dtb_ok;
    uint32_t mb_flags;         // GET_REBOOT_FLAGS answer (diagnostic)
    uint64_t healthy_at;       // ms when the shell counts as healthy (0 = not armed)
    struct trystate ts;        // promotion policy (trypolicy.h): confirm, started, cancelled
    char trial_id[80];         // a dashboard version installed by this boot's update
    long trial_v;              // (-1 none): if it doesn't start, the previous one runs
} sb = { .trial_v = -1 };

static uint64_t ms_now(void) { return read_cntpct() * 1000ULL / read_cntfrq(); }

// ------------------------------------------------------------ update.log ---
// Routine boot lines (sysboot_logq) wait in RAM and go out with the next
// sysboot_log() line: the first write after power-up can take ~1.7 s on a
// cheap key (seen on the JetFlash), so a normal boot writes nothing.
static char logq[3072];
static size_t logq_n;
static void log_line(int queue, const char *fmt, va_list ap);
void sysboot_logq(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_line(1, fmt, ap);
    va_end(ap);
}
void sysboot_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_line(0, fmt, ap);
    va_end(ap);
}
static void log_line(int queue, const char *fmt, va_list ap)
{
    char msg[720], line[780];
    vsnprintf(msg, sizeof msg, fmt, ap);
    dbg_log2("sys: ", msg);
    if (!sysdrive_mounted()) return;
    int64_t t = st_wall_time();
    int n;
    if (t) {
        // civil time (same algorithm as storage.c)
        int64_t days = t / 86400, rem = t % 86400;
        days += 719468;
        int64_t era = (days >= 0 ? days : days - 146096) / 146097, doe = days - era * 146097;
        int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        int64_t mp = (5 * doy + 2) / 153;
        int d = (int)(doy - (153 * mp + 2) / 5 + 1), mo = (int)(mp < 10 ? mp + 3 : mp - 9);
        int y = (int)(yoe + era * 400 + (mo <= 2));
        n = snprintf(line, sizeof line, "%04d-%02d-%02dT%02d:%02d:%02dZ kernel: %s\n", y, mo, d,
                     (int)(rem / 3600), (int)(rem % 3600 / 60), (int)(rem % 60), msg);
    } else {
        n = snprintf(line, sizeof line, "boot+%llums kernel: %s\n", (unsigned long long)ms_now(), msg);
    }
    if (n >= (int)sizeof line) n = (int)sizeof line - 1;
    if (queue) {
        if (logq_n + (size_t)n < sizeof logq) { memcpy(logq + logq_n, line, (size_t)n); logq_n += (size_t)n; }
        return;
    }
    FIL f;
    if (f_open(&f, UPDATE_LOG, FA_OPEN_APPEND | FA_WRITE) != FR_OK) return;
    UINT bw;
    if (logq_n) { f_write(&f, logq, (UINT)logq_n, &bw); logq_n = 0; }
    f_write(&f, line, (UINT)n, &bw);
    f_close(&f);
}

// ----------------------------------------------------------------- tryboot --
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

// /chosen/bootloader/tryboot from the flattened device tree (-1 = no DTB /
// no property).
static int fdt_boot_mode = -1;     // /chosen/bootloader/boot-mode (1 SD, 2 network, 4 USB-MSD, ...)
static int fdt_boot_part = -1;     // /chosen/bootloader/partition (the partition the firmware booted from)
// The EEPROM bootloader's build (boot.img A/B needs one with boot_ramdisk):
static uint32_t fdt_bl_build, fdt_bl_caps;        // build-timestamp (unix s), capabilities
static char fdt_bl_ver[48];                       // version (git hash)
static int fdt_from_img;                          // /chosen/bootargs has pinstant.boot=img (boot.img A/B, bootimg.h)
static int fdt_tryboot(const uint8_t *fdt)
{
    if (!fdt || be32(fdt) != 0xd00dfeed) return -1;
    uint32_t total = be32(fdt + 4), off_struct = be32(fdt + 8), off_strings = be32(fdt + 12);
    if (total > (1u << 20) || off_struct >= total || off_strings >= total) return -1;
    const uint8_t *p = fdt + off_struct, *end = fdt + total;
    const char *strs = (const char *)fdt + off_strings;
    int depth = 0, in_chosen = 0, in_bl = 0;   // depth of /chosen and /chosen/bootloader
    int tb = -1, seen_bl = 0;
    while (p + 4 <= end) {
        uint32_t tok = be32(p); p += 4;
        if (tok == 1) {                                   // BEGIN_NODE
            const char *name = (const char *)p;
            size_t l = strlen(name);
            p += (l + 4) & ~3u;
            depth++;
            if (depth == 2 && !strcmp(name, "chosen")) in_chosen = depth;
            else if (in_chosen && depth == 3 && !strcmp(name, "bootloader")) { in_bl = depth; seen_bl = 1; }
        } else if (tok == 2) {                            // END_NODE
            if (in_bl == depth) in_bl = 0;
            if (in_chosen == depth) in_chosen = 0;
            depth--;
        } else if (tok == 3) {                            // PROP
            uint32_t len = be32(p), nameoff = be32(p + 4);
            const uint8_t *val = p + 8;
            p += 8 + ((len + 3) & ~3u);
            if (in_bl && depth == in_bl && !strcmp(strs + nameoff, "boot-mode") && len >= 4) fdt_boot_mode = (int)be32(val);
            if (in_bl && depth == in_bl && !strcmp(strs + nameoff, "partition") && len >= 4) fdt_boot_part = (int)be32(val);
            if (in_bl && depth == in_bl && !strcmp(strs + nameoff, "tryboot")) tb = len >= 4 ? (int)be32(val) : 1;
            if (in_bl && depth == in_bl && !strcmp(strs + nameoff, "build-timestamp") && len >= 4) fdt_bl_build = be32(val);
            if (in_chosen && !in_bl && depth == in_chosen && !strcmp(strs + nameoff, "bootargs") && len > 0) {
                static const char key[] = "pinstant.boot=img";
                for (uint32_t k = 0; k + sizeof key - 1 <= len; k++)
                    if (!memcmp(val + k, key, sizeof key - 1)) { fdt_from_img = 1; break; }
            }
            if (in_bl && depth == in_bl && !strcmp(strs + nameoff, "capabilities") && len >= 4) fdt_bl_caps = be32(val);
            if (in_bl && depth == in_bl && !strcmp(strs + nameoff, "version") && len > 0) {
                size_t n = len < sizeof fdt_bl_ver ? len : sizeof fdt_bl_ver - 1;
                memcpy(fdt_bl_ver, val, n);
                fdt_bl_ver[n] = 0;
                for (size_t k = 0; k < n; k++) if (fdt_bl_ver[k] && (fdt_bl_ver[k] < 32 || fdt_bl_ver[k] > 126)) fdt_bl_ver[k] = '?';
            }
        } else if (tok == 4) {                            // NOP
        } else break;                                     // 9 = END
    }
    return tb >= 0 ? tb : seen_bl ? 0 : -1;
}

static uint32_t mb_reboot_flags(int set, uint32_t v)
{
    mbox[0] = 7 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = set ? 0x00038064 : 0x00030064;   // SET / GET_REBOOT_FLAGS
    mbox[3] = 4; mbox[4] = 0; mbox[5] = v;
    mbox[6] = MBOX_TAG_LAST;
    if (!mbox_call(MBOX_CH_PROP)) return 0xffffffffu;
    return mbox[5];
}
uint32_t sysboot_set_tryboot_flag(void) { return mb_reboot_flags(1, 1); }   // perfboot.c: an overclock trial

static void os_version(const char *dir, char *out, size_t n)
{
    char p[64];
    snprintf(p, sizeof p, "%s/os.json", dir);
    size_t len;
    char *js = st_read_file(p, 8192, &len);
    snprintf(out, n, "?");
    if (!js) return;
    json_tok_t t[48];
    int nt = json_parse(js, len, t, 48);
    int64_t v;
    char vn[40] = "";
    if (nt > 0 && !json_get_int(js, t, nt, 0, "version", &v)) {
        json_get_str(js, t, nt, 0, "version_name", vn, sizeof vn);
        snprintf(out, n, "%lld%s%s%s", (long long)v, vn[0] ? " (" : "", vn, vn[0] ? ")" : "");
    }
    free(js);
}

int sysboot_is_tryboot(void) { return sb.tryboot; }

// A PC asked for this tryboot over the network (remote.c, before the
// reboot). The new kernel is promoted only once that PC reaches it again
// and confirms (sysboot_confirm): a kernel that boots fine but has lost the
// network (no Wi-Fi driver, a broken netif) must not become os/current on a
// console with no keyboard or KVM in reach.
void sysboot_mark_remote_tryboot(void)
{
    if (sysdrive_mounted()) st_write_atomic(TRY_CONFIRM, "remote", 6);
}

// POST /v1/os/confirm: 1 = confirmed now (promoted once healthy, or at the
// next reboot, whichever comes first), 2 = already confirmed or the
// promotion is under way, 0 = nothing to confirm (normal boot, or os/next
// was replaced). See trypolicy.h.
int sysboot_confirm(void)
{
    int r = try_confirm(&sb.ts);
    if (r == 1) sysboot_log("tryboot: confirmed by the deploying PC: promoting once healthy");
    return r;
}

static int tryboot_asked;                        // the player chose this at the console (the recovery screen)
int sysboot_tryboot(void)
{
    if (!sysdrive_mounted()) return -1;
    char v[64];
#if USE_BOOTIMG
    int im = bootimg_tryboot_prepare(v, sizeof v);   // tryboot.img (boot.img A/B) if one is waiting
    if (im < 0) return -3;
    if (!im)
#endif
    {
        if (!st_exists(SYSP("/os/next/kernel8.img"))) { sysboot_log("tryboot refused: os/next/kernel8.img missing"); return -2; }
        os_version(SYSP("/os/next"), v, sizeof v);
    }
    perfboot_cancel_trial();                   // tryboot.txt must be the os/next one again
    st_write_atomic(TRY_MARKER, v, strlen(v));
    uint32_t r = mb_reboot_flags(1, 1);
    sysboot_log("tryboot: rebooting into os/next %s (set_reboot_flags -> %u)", v, (unsigned)r);
    // The system drive stays mounted here: the stop may wait for a game (whose
    // own saves go to this drive), ask, or be put off, and the console goes on
    // running meanwhile. The unmount that used to be on this line is now where
    // every stop ends, pi_stop_prepare (kernel.c): finish a promotion, take
    // the volume from FatFs, flush the queued sectors, reset.
    // save-first: a running game reaches the card before the reset. Nobody at
    // the console asked for an update's restart, so it never asks and never
    // loses a game: one that can't be saved puts the restart off (safestop.h).
    safestop_request_stop(SAFESTOP_RESTART, tryboot_asked ? 0 : SAFESTOP_F_UNATTENDED);
    return 0;
}

// Copy src -> dst (dst replaced); sha256 of what was read back from dst
// into hex. 0 ok.
static int copy_file(const char *src, const char *dst, char hex[65])
{
    FIL a, b;
    if (f_open(&a, src, FA_READ) != FR_OK) return -1;
    if (f_open(&b, dst, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) { f_close(&a); return -2; }
    uint8_t *buf = malloc(64 * 1024);
    int rc = buf ? 0 : -3;
    while (!rc) {
        UINT br = 0, bw = 0;
        if (f_read(&a, buf, 64 * 1024, &br) != FR_OK) { rc = -4; break; }
        if (!br) break;
        if (f_write(&b, buf, br, &bw) != FR_OK || bw != br) rc = -5;
#ifdef BOOT_WATCHDOG
        pi_watchdog_arm(15 << 16);
#endif
    }
    f_close(&a);
    if (f_close(&b) != FR_OK && !rc) rc = -6;
    if (!rc && hex) {                                    // read back what landed on the drive
        sha256_ctx c;
        sha256_init(&c);
        if (f_open(&b, dst, FA_READ) != FR_OK) rc = -7;
        while (!rc) {
            UINT br = 0;
            if (f_read(&b, buf, 64 * 1024, &br) != FR_OK) { rc = -8; break; }
            if (!br) break;
            sha256_update(&c, buf, br);
        }
        if (rc != -7) f_close(&b);
        uint8_t d[32];
        sha256_final(&c, d);
        sha256_hex(d, hex);
    }
    free(buf);
    if (rc) f_unlink(dst);
    return rc;
}

// Recovery's "Start the previous system": os/previous (the OS before the last
// promotion) is copied to os/next and tried with tryboot, so it becomes
// os/current only if it starts and gets healthy; otherwise the firmware
// boots os/current again. A way back with only a keyboard (no PC, no KVM).
int sysboot_previous_os(char *v, size_t n)
{
    if (!sysdrive_mounted() || !st_exists(SYSP("/os/previous/kernel8.img"))) return 0;
    os_version(SYSP("/os/previous"), v, n);
    return 1;
}

int sysboot_try_previous_os(void)
{
    char v[64];
    if (!sysboot_previous_os(v, sizeof v)) return -1;
    st_mkdir_p(SYSP("/os/next"));
    int r = copy_file(SYSP("/os/previous/kernel8.img"), SYSP("/os/next/kernel8.img"), 0);
    if (r) { sysboot_log("recovery: copying os/previous to os/next failed (%d)", r); return -2; }
    f_unlink(SYSP("/os/next/os.json"));
    if (st_exists(SYSP("/os/previous/os.json"))) copy_file(SYSP("/os/previous/os.json"), SYSP("/os/next/os.json"), 0);
    sysboot_log("recovery: starting the previous system %s (tryboot: kept only if it starts)", v);
    tryboot_asked = 1;
    r = sysboot_tryboot();                               // no return on success
    tryboot_asked = 0;
    return r;
}

static void os_sha(const char *dir, char out[72])
{
    char p[64];
    snprintf(p, sizeof p, "%s/os.json", dir);
    size_t len;
    char *js = st_read_file(p, 8192, &len);
    out[0] = 0;
    if (!js) return;
    json_tok_t t[48];
    int nt = json_parse(js, len, t, 48);
    if (nt > 0) json_get_str(js, t, nt, 0, "sha256", out, 72);
    free(js);
}

// next -> current, current -> previous, crash-safe except for the two
// directory-entry writes that swap os/current/kernel8.img (a few ms):
//   1. os/previous = copy of os/current (current untouched)
//   2. os/current/kernel8.new = copy of os/next/kernel8.img, read back and
//      checked against os/next/os.json "sha256" (current untouched)
//   3. unlink current kernel8.img, rename kernel8.new -> kernel8.img
//   4. os.json (atomic), then empty os/next
// A boot that finds kernel8.new but no kernel8.img (step 3 interrupted;
// only reachable via netboot recovery) finishes the rename.
// ---- promotion, a little per frame --------------------------------------
// Promoting copies ~3 MB twice and reads it back once; done in one go that
// cost a visible hitch (127 ms frame seen by agent B). The copies now run
// as a job: one PROMO_CHUNK per sysboot_frame() call. The finish (stage 4,
// 67 ms on hardware in one frame) is split too (agent E): one directory
// operation or file per frame, each only once the write queue has drained,
// so the switch keeps its order on the key: check, swap kernel8.img, os.json,
// then empty os/next.
#define PROMO_CHUNK (32 * 1024)
static struct {
    int step;                  // 0 idle, 1 copy cur->prev, 2 copy next->cur.new, 3 verify, 4 check,
                               // 5 swap kernel8.img, 6 os.json, 7 os/next kernel8.img, 8 the rest
    FIL a, b;
    int open;                  // a/b open (1 = a+b, 2 = b only for verify)
    uint8_t *buf;
    sha256_ctx sh;
    char vn[64], vc[64], want[72], got[72];
    uint32_t steps, slow_us, slow_step;   // the longest single step (one frame's share)
} pj;

static void pj_close(void)
{
    if (pj.open == 1) { f_close(&pj.a); f_close(&pj.b); }
    if (pj.open == 2) f_close(&pj.b);
    pj.open = 0;
}
static void pj_fail(const char *what, int r)
{
    pj_close();
    f_unlink(SYSP("/os/current/kernel8.new"));
    sysboot_log("tryboot: PROMOTION FAILED %s (%d); os/current stays %s", what, r, pj.vc);
    sysdrive_prefer_writes(0);
    free(pj.buf); pj.buf = 0;
    pj.step = 0;
}
static int pj_open(const char *src, const char *dst)
{
    if (f_open(&pj.a, src, FA_READ) != FR_OK) return -1;
    if (f_open(&pj.b, dst, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) { f_close(&pj.a); return -2; }
    pj.open = 1;
    return 0;
}
// One chunk of the current copy: 1 = more to do, 0 = done, < 0 error.
static int pj_copy_chunk(void)
{
    UINT br = 0, bw = 0;
    if (f_read(&pj.a, pj.buf, PROMO_CHUNK, &br) != FR_OK) return -4;
    if (!br) {
        f_close(&pj.a);
        FRESULT c = f_close(&pj.b);
        pj.open = 0;
        return c == FR_OK ? 0 : -6;
    }
    if (f_write(&pj.b, pj.buf, br, &bw) != FR_OK || bw != br) return -5;
    return 1;
}

#if USE_BOOTIMG
static int img_try;                // running tryboot.img: its promotion is tryboot.img -> boot.img
#endif

static void promote_start(void)
{
#if USE_BOOTIMG
    if (img_try) {
        memset(&pj, 0, sizeof pj);
        if (bootimg_promote_begin() == 0) { pj.step = 20; sysdrive_prefer_writes(1); }
        return;
    }
#endif
    memset(&pj, 0, sizeof pj);
    os_version(SYSP("/os/next"), pj.vn, sizeof pj.vn);
    os_version(SYSP("/os/current"), pj.vc, sizeof pj.vc);
    os_sha(SYSP("/os/next"), pj.want);
    pj.buf = malloc(PROMO_CHUNK);
    if (!pj.buf) { sysboot_log("tryboot: PROMOTION FAILED (no memory); os/current stays %s", pj.vc); return; }
    int r = st_rm_rf(SYSP("/os/previous"));
    if (r == FR_OK) r = st_mkdir_p(SYSP("/os/previous"));
    if (r == FR_OK) r = pj_open(SYSP("/os/current/kernel8.img"), SYSP("/os/previous/kernel8.img"));
    if (r) { pj_fail("saving os/previous", r); return; }
    pj.step = 1;
    sysdrive_prefer_writes(1);                    // its own reads must not hold its writes back
    sysboot_log("tryboot: promoting os/next %s (in the background)", pj.vn);
}

static void promote_step(void);

// pi_reboot (kernel.c): a promotion under way is finished first, and a
// confirmed tryboot is promoted now; otherwise the reboot would bring back
// the old os/current (trypolicy.h).
void sysboot_before_reboot(void)
{
    int r = try_on_reboot(&sb.ts);
    if (sb.ts.tryboot && (!r || !sysdrive_mounted()))     // say why os/next is not kept (the firmware boots os/current)
        sysboot_log("tryboot: rebooting without promoting os/next (%s)",
                    sb.ts.cancelled ? "a deploy replaced it" : !sb.ts.confirmed ? "the PC never confirmed" : "no system drive");
    if (!r || !sysdrive_mounted()) return;
    if (r == 2) { sysboot_log("tryboot: rebooting before the health timer: promoting first (confirmed by the PC)"); promote_start(); }
    else if (pj.step) sysboot_log("tryboot: rebooting: finishing the promotion first");
    uint64_t t0 = read_cntpct();
    while (pj.step) {
#ifdef BOOT_WATCHDOG
        pi_watchdog_arm(15 << 16);
#endif
        promote_step();
        if ((read_cntpct() - t0) / read_cntfrq() > 120) { pj_fail("(took over 2 minutes at reboot)", -10); break; }
    }
}

// A kernel image is being deployed to os/current or os/next (remote.c):
// a promotion of this tryboot must not run now or later, or it would put
// os/next back over the deployed os/current (seen: "deploy-os --direct" from
// a tryboot kernel came back on the tryboot kernel), or read an os/next
// that is being replaced.
void sysboot_os_replaced(const char *slot)
{
#if USE_BOOTIMG
    // a boot.img promotion half done (boot.img moved aside) must not meet a
    // new tryboot.img: the next boot's repair would promote that untested
    // image. Finish it now (a few renames).
    if (pj.step == 20) {
        while (bootimg_promote_step() > 0) {}
        pj.step = 0;
        f_unlink(TRY_MARKER);
    }
#endif
    if (pj.step) {
        pj_close();
        f_unlink(SYSP("/os/current/kernel8.new"));
        free(pj.buf); pj.buf = 0;
        pj.step = 0;
        sysboot_log("tryboot: promotion cancelled: os/%s is being replaced", slot);
    } else if (sb.tryboot && !sb.ts.started && !sb.ts.cancelled) {
        sysboot_log("tryboot: no promotion this boot: os/%s is being replaced", slot);
    }
    sb.ts.cancelled = 1;
    sysdrive_prefer_writes(0);
    sysupdate_os_trial_forget();
}

static void promote_step(void)
{
    int r;
    switch (pj.step) {
#if USE_BOOTIMG
    case 20:                                             // boot.img A/B: one directory step per frame (bootimg.c)
        if (bootimg_promote_step() <= 0) { pj.step = 0; f_unlink(TRY_MARKER); sysdrive_prefer_writes(0); }
        return;
#endif
    case 1:                                              // os/current -> os/previous
        r = pj_copy_chunk();
        if (r < 0) { pj_fail("saving os/previous", r); return; }
        if (r) return;
        copy_file(SYSP("/os/current/os.json"), SYSP("/os/previous/os.json"), 0);   // small
        r = pj_open(SYSP("/os/next/kernel8.img"), SYSP("/os/current/kernel8.new"));
        if (r) { pj_fail("copying os/next", r); return; }
        pj.step = 2;
        return;
    case 2:                                              // os/next -> os/current/kernel8.new
        r = pj_copy_chunk();
        if (r < 0) { pj_fail("copying os/next", r); return; }
        if (r) return;
        if (f_open(&pj.b, SYSP("/os/current/kernel8.new"), FA_READ) != FR_OK) { pj_fail("verifying os/next", -7); return; }
        pj.open = 2;
        sha256_init(&pj.sh);
        pj.step = 3;
        return;
    case 3: {                                            // read back what landed on the drive
        UINT br = 0;
        if (f_read(&pj.b, pj.buf, PROMO_CHUNK, &br) != FR_OK) { pj_fail("verifying os/next", -8); return; }
        if (br) { sha256_update(&pj.sh, pj.buf, br); return; }
        pj_close();
        pj.step = 4;
        return;
    }
    case 4: {                                            // check what landed
        uint8_t d[32];
        sha256_final(&pj.sh, d);
        sha256_hex(d, pj.got);
        free(pj.buf); pj.buf = 0;
        if (pj.want[0] && strcmp(pj.want, pj.got)) {
            pj.step = 0;
            f_unlink(SYSP("/os/current/kernel8.new"));
            sysdrive_prefer_writes(0);
            sysboot_log("tryboot: PROMOTION FAILED copying os/next (sha256 mismatch); os/current stays %s", pj.vc);
            return;
        }
        pj.step = 5;
        return;
    }
    case 5:                                              // the switch itself: two directory-entry updates
        f_unlink(SYSP("/os/current/kernel8.img"));
        r = f_rename(SYSP("/os/current/kernel8.new"), SYSP("/os/current/kernel8.img"));
        if (r) { pj.step = 0; sysdrive_prefer_writes(0); sysboot_log("tryboot: PROMOTION rename failed (%d)!", r); return; }
        pj.step = 6;
        return;
    case 6: {                                            // its os.json
        size_t n;
        char *oj = st_read_file(SYSP("/os/next/os.json"), 8192, &n);
        if (oj) { st_write_atomic(SYSP("/os/current/os.json"), oj, n); free(oj); }
        pj.step = 7;
        return;
    }
    case 7:                                              // empty os/next (the image frees ~3 MB of clusters)
        f_unlink(SYSP("/os/next/kernel8.img"));
        pj.step = 8;
        return;
    case 8:
        f_unlink(SYSP("/os/next/os.json"));
        f_unlink(TRY_MARKER);
        pj.step = 0;
        sysdrive_prefer_writes(0);
        sysboot_log("tryboot: promoted os/next %s to os/current (sha256 %.16s..., verified); previous = %s",
                    pj.vn, pj.got, pj.vc);
        return;
    default:
        return;
    }
}


static void repair_current(void)
{
#if USE_BOOTIMG
    bootimg_repair();
#endif
    if (!st_exists(SYSP("/os/current/kernel8.img")) && st_exists(SYSP("/os/current/kernel8.new"))) {
        int r = f_rename(SYSP("/os/current/kernel8.new"), SYSP("/os/current/kernel8.img"));
        sysboot_log("boot: finished an interrupted promotion (kernel8.new -> kernel8.img: %d)", r);
    }
}

// ---- boot timeline --------------------------------------------------------
static struct { const char *what; uint64_t t; } bt[32];
static int bt_n, bt_logged, app_display_seen;
int sysboot_app_display_seen(void) { return app_display_seen; }
void sysboot_mark_at(const char *what, uint64_t ticks)
{
    if (bt_n < (int)(sizeof bt / sizeof bt[0])) { bt[bt_n].what = what; bt[bt_n].t = ticks ? ticks : read_cntpct(); bt_n++; }
}
void sysboot_shell_frame(void)
{
    if (!app_display_seen) {
        app_display_seen = 1;
        storage_set_busy_hook(0);                 // relinquish boot painter independently of trial timing
    }
    if (bt_logged || !sb.healthy_at) return;                 // only once a shell runs
    bt_logged = 1;
    // The installed shell owns the display now. Its first-frame handoff
    // permanently closes the startup ownership gate.
    // st_busy_tick feeds the watchdog independently of this optional hook.
    sysboot_mark("shell-frame");
    char line[700];
    int n = snprintf(line, sizeof line, "boottime:");
    uint64_t f = read_cntfrq();
    for (int i = 0; i < bt_n && n < (int)sizeof line - 32; i++)
        n += snprintf(line + n, sizeof line - n, " %s %llu", bt[i].what, (unsigned long long)(bt[i].t * 1000 / f));
    sysboot_logq("%s ms", line);
}

void sysboot_health_arm(void)
{
    if (!sb.healthy_at) sb.healthy_at = ms_now() + HEALTHY_MS;
}

// ------------------------------------------------------- previous log --
// After a warm reset the last boot's log is still in RAM (klog.c). Save it
// to 1:/system/logs/previous.log (and last-crash.log after a crash or a
// hang), a chunk per frame once the write queue is idle, so the console
// can be diagnosed without a screen (pinctl get, pinctl logs --previous).
#define LOGSAVE_DIR   SYS_DRV "/system/logs"
#define LOGSAVE_CHUNK 16384
static struct {
    int st;                    // 0 not yet, 1 writing previous.log, 2 last-crash.log, 3 done
    FIL f;
    uint64_t cur, head;
    uint32_t flags, seq;
    uint64_t end_ms;
} ls;

static const char *logsave_why(uint32_t f)
{
    return (f & KLOG_F_PANIC) ? "crash (CPU exception)" : (f & KLOG_F_REBOOT) ? "reboot (requested)"
         : "hang or reset (watchdog / reset line; no clean reboot)";
}

static int logsave_open(const char *name)
{
    char p[96];
    snprintf(p, sizeof p, LOGSAVE_DIR "/%s", name);
    if (f_open(&ls.f, p, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return -1;
    char h[200];
    int n = snprintf(h, sizeof h, "# previous boot (warm boot #%u since power-up) ended by %s after %llu.%03llu s; %llu log bytes\n",
                     ls.seq, logsave_why(ls.flags), (unsigned long long)(ls.end_ms / 1000), (unsigned long long)(ls.end_ms % 1000),
                     (unsigned long long)ls.head);
    UINT bw;
    f_write(&ls.f, h, (UINT)n, &bw);
    ls.cur = ls.head > KLOG_SIZE ? ls.head - KLOG_SIZE : 0;
    return 0;
}

static void logsave_frame(void)
{
    if (ls.st == 3 || !sysdrive_mounted() || sysdrive_write_pending()) return;
    if (ls.st == 0) {
        if (ms_now() < 5000) return;                     // let the boot's own reads go first
        if (!klog_prev_info(&ls.head, &ls.flags, &ls.seq, &ls.end_ms)) { ls.st = 3; return; }
        st_mkdir_p(LOGSAVE_DIR);
        if (logsave_open("previous.log")) { ls.st = 3; return; }
        ls.st = 1;
        sysboot_log("boot: previous boot ended by %s; its log is in system/logs/previous.log", logsave_why(ls.flags));
        return;
    }
    static char buf[LOGSAVE_CHUNK];
    size_t n = klog_prev_read(&ls.cur, buf, sizeof buf);
    UINT bw;
    if (n && f_write(&ls.f, buf, (UINT)n, &bw) == FR_OK && bw == n) return;
    f_close(&ls.f);
    if (ls.st == 1 && !(ls.flags & KLOG_F_REBOOT) && logsave_open("last-crash.log") == 0) { ls.st = 2; return; }
    ls.st = 3;
}

// Keys made before 2026-12-06 force VESA CVT 1080p60, which many TVs cannot
// lock to: CEA 1080p60 instead (bootcfg_cea1080). Keys made by older
// mkbootdrive set the HDMI mode for HDMI0 only; add the hdmi_*:1 lines (bootcfg.h) to config.txt and tryboot.txt, one file per
// frame, once this kernel has run healthy as os/current (an OS update
// brings the repair; after a tryboot, at the first normal boot).
static void cfg_repair_frame(void)
{
    static int st;                                   // 0 config.txt, 1 tryboot.txt, 2 done
    static int pak_left;                             // a file still names pak0.pak (unreadable counts too)
    static const char *const files[2] = { SYSP("/config.txt"), SYSP("/tryboot.txt") };
    // the overclock ceilings (perfboot.c) only once this repair is done: one writer of these files at a time
    perfboot_frame(sb.healthy_at && ms_now() >= sb.healthy_at, st >= 2 && !pj.step);
    if (st >= 2 || pj.step || !sysdrive_mounted() || sysdrive_write_pending()) return;
    if (sb.tryboot || !sb.healthy_at || ms_now() < sb.healthy_at) return;   // a tryboot: next boot
    size_t n = 0;
    char *in = st_exists(files[st]) ? st_read_file(files[st], 16384, &n) : 0;
    char *out = in ? malloc(n + 256) : 0;
    // CVT 1080p60 (173 MHz, many TVs roll) -> CEA 1080p60 first (bootcfg_cea1080)
    char *cea = in ? malloc(n + 1) : 0;
    size_t cn0 = cea ? bootcfg_cea1080(in, n, cea, n + 1) : 0;
    if (cn0) { free(in); in = cea; n = cn0; cea = 0; }
    free(cea);
    size_t m = out ? bootcfg_add_hdmi1(in, n, out, n + 256) : 0;
    // OS 7.2: the built-in Quake is retired; the firmware stops loading its pak
    // (bootcfg_drop_pak: only "initramfs pak0.pak <addr>" lines go, the rest stays)
    char *cur = m ? out : in;
    size_t cn = m ? m : n;
    size_t pk = cur ? bootcfg_drop_pak(cur, cn, cur, cn) : 0;
    if (pk) cn = pk;
    int r = 0;
    if (m || pk || cn0) {
        r = st_write_atomic(files[st], cur, cn);
        if (cn0) sysboot_log("boot: %s: HDMI mode now CEA 1080p60 (hdmi_group=1, hdmi_mode=16; was CVT): %d", files[st] + 2, r);
        if (m) sysboot_log("boot: %s: added the hdmi_*:1 lines (HDMI1 at 1920x1080): %d", files[st] + 2, r);
        if (pk) sysboot_log("boot: %s: removed the pak0.pak initramfs line (built-in Quake retired): %d", files[st] + 2, r);
    }
    if ((st_exists(files[st]) && !in) || (pk && r)) pak_left = 1;   // could not read it / the write failed: keep the pak
    free(out); free(in);
    st++;
    // Both files are free of it: the firmware will not look for sys:/pak0.pak
    // any more, and nothing else reads it (the packaged Quake has its own copy).
    if (st == 2 && !pak_left && st_exists(SYSP("/pak0.pak"))) {
        int u = f_unlink(SYSP("/pak0.pak"));
        sysboot_log("boot: removed sys:/pak0.pak (the retired built-in Quake's data): %d", u);
    }
}

void sysboot_frame(void)
{
    logsave_frame();
    cfg_repair_frame();
#if !defined(USE_SMP) || USE_SMP < 2
    clockgov_chore();                                    // no chore core: the governor ticks here (250 ms steps)
#endif
    if (sb.healthy_at && !sb.tryboot) sysupdate_frame();     // background update check (after the dashboard is up)
    if (pj.step) {                                       // a promotion in progress: one chunk
        if (!sysdrive_mounted()) { pj_fail("(system drive went away)", -9); return; }
        // Writes are queued (sysdrive.c); a read while one is on its way to
        // the key waits for the key (up to ~2 s on the stock key). So step
        // only once the queue has drained: the frame never waits.
        if (sysdrive_write_pending()) return;
        uint64_t t0 = read_cntpct();
        int st = pj.step;
        promote_step();
        uint32_t us = (uint32_t)((read_cntpct() - t0) * 1000000 / read_cntfrq());
        pj.steps++;
        if (us > pj.slow_us) { pj.slow_us = us; pj.slow_step = (uint32_t)st; }
        if (!pj.step)
            sysboot_log("tryboot: promotion took %u frames; slowest step %u us (stage %u)", pj.steps, pj.slow_us, pj.slow_step);
        return;
    }
    int act = try_frame(&sb.ts, sb.healthy_at && ms_now() >= sb.healthy_at, ms_now(), CONFIRM_MS);   // (uptime)
    if (act == TRY_START) { if (sysdrive_mounted()) promote_start(); return; }
    if (act == TRY_REVERT) {
        sysboot_log("tryboot: not confirmed by the deploying PC within %d s: rebooting into os/current", CONFIRM_MS / 1000);
        mb_reboot_flags(1, 0);                          // no tryboot on the way back (cleared at boot as well)
        safestop_request_stop(SAFESTOP_RESTART, SAFESTOP_F_UNATTENDED | SAFESTOP_F_TIMEOUT);   // the tryboot flag is one-shot: the firmware boots os/current (save-first; waits for a game that can't be saved)
    }
}

// --------------------------------------------------------- shell packages --
// Verify every file of the package in dir against its manifest. Fills the
// entry ELF name and the shell permissions. 0 ok.
static uint64_t perm_bit(const char *js, const json_tok_t *t)
{
    static const struct { const char *n; uint64_t b; } P[] = {
        { "storage.all", PIN_PERM_STORAGE_ALL }, { "apps.manage", PIN_PERM_APPS_MANAGE },
        { "net", PIN_PERM_NET }, { "saves.all", PIN_PERM_SAVES_ALL }, { "system", PIN_PERM_SYSTEM },
        { "input.inject", PIN_PERM_INPUT_INJECT } };
    for (unsigned i = 0; i < sizeof P / sizeof P[0]; i++) if (json_streq(js, t, P[i].n)) return P[i].b;
    return 0;
}

static int verify_pkg(const char *dir, const char *want_id, char *entry, size_t esz, uint64_t *perms, char *why, size_t wsz)
{
    char path[200];
    snprintf(path, sizeof path, "%s/manifest.json", dir);
    size_t len;
    char *js = st_read_file(path, 256 * 1024, &len);
    if (!js) { snprintf(why, wsz, "no manifest"); return -1; }
    int maxt = 2048;
    json_tok_t *t = malloc(sizeof *t * (size_t)maxt);
    int nt = t ? json_parse(js, len, t, maxt) : -1;
    int rc = -1;
    char id[80] = "", type[16] = "";
    if (nt <= 0) { snprintf(why, wsz, "manifest unreadable"); goto out; }
    json_get_str(js, t, nt, 0, "id", id, sizeof id);
    json_get_str(js, t, nt, 0, "type", type, sizeof type);
    if (strcmp(id, want_id)) { snprintf(why, wsz, "manifest id %s", id); goto out; }
    if (strcmp(type, "shell")) { snprintf(why, wsz, "not a shell (%s)", type); goto out; }
    snprintf(entry, esz, "game.elf");
    json_get_str(js, t, nt, 0, "entry", entry, esz);
    *perms = 0;
    int pa = json_obj_get(js, t, nt, 0, "permissions");
    if (pa >= 0 && t[pa].type == JSON_ARR)
        for (int k = 0; k < t[pa].size; k++) { int e = json_arr_get(t, nt, pa, k); if (e >= 0) *perms |= perm_bit(js, &t[e]); }
    int fa = json_obj_get(js, t, nt, 0, "files");
    if (fa < 0 || t[fa].type != JSON_ARR || !t[fa].size) { snprintf(why, wsz, "manifest has no files"); goto out; }
    int entry_listed = 0;
    uint8_t *buf = malloc(64 * 1024);
    if (!buf) { snprintf(why, wsz, "out of memory"); goto out; }
    for (int k = 0; k < t[fa].size; k++) {
        int o = json_arr_get(t, nt, fa, k);
        char rel[160], hex[72];
        int64_t size = -1;
        if (o < 0 || json_get_str(js, t, nt, o, "path", rel, sizeof rel) || json_get_str(js, t, nt, o, "sha256", hex, sizeof hex) ||
            json_get_int(js, t, nt, o, "size", &size) || strstr(rel, "..") || rel[0] == '/' || strchr(rel, ':')) {
            snprintf(why, wsz, "bad files[%d]", k); free(buf); goto out;
        }
        if (!strcmp(rel, entry)) entry_listed = 1;
        snprintf(path, sizeof path, "%s/%s", dir, rel);
        FIL f;
        if (f_open(&f, path, FA_READ) != FR_OK) { snprintf(why, wsz, "missing %s", rel); free(buf); goto out; }
        sha256_ctx c;
        sha256_init(&c);
        uint64_t got = 0, tr = 0, th = 0, tq;
        for (;;) {
            UINT br = 0;
            tq = read_cntpct();
            if (f_read(&f, buf, 64 * 1024, &br) != FR_OK) { br = 0; got = (uint64_t)-1; break; }
            tr += read_cntpct() - tq;
            if (!br) break;
            tq = read_cntpct();
            sha256_update(&c, buf, br);
            th += read_cntpct() - tq;
            got += br;
            st_busy_tick();
        }
        if (got > 256 * 1024)
            sysboot_logq("verify: %s %llu bytes: read %llu ms, sha256 %llu ms (cluster %u sectors)", rel, (unsigned long long)got,
                        (unsigned long long)(tr * 1000 / read_cntfrq()), (unsigned long long)(th * 1000 / read_cntfrq()), (unsigned)f.obj.fs->csize);
        f_close(&f);
        uint8_t d[32];
        char h[65];
        sha256_final(&c, d);
        sha256_hex(d, h);
        if (got != (uint64_t)size || strcmp(h, hex)) { snprintf(why, wsz, "sha256/size mismatch: %s", rel); free(buf); goto out; }
    }
    free(buf);
    if (!entry_listed) { snprintf(why, wsz, "entry %s not in files", entry); goto out; }
    rc = 0;
out:
    free(t);
    free(js);
    return rc;
}

// Installed versions of shell `id` (integer folder names), newest first.
static int list_versions(const char *id, long *v, int max)
{
    char p[160];
    snprintf(p, sizeof p, SHELLS_DIR "/%s", id);
    DIR d;
    FILINFO fi;
    int n = 0;
    if (max <= 0 || f_opendir(&d, p) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (!(fi.fattrib & AM_DIR)) continue;
        char *e;
        long x = strtol(fi.fname, &e, 10);
        if (*e || x < 0) continue;
        if (n < max) v[n++] = x;
        else {
            int oldest = 0;
            for (int i = 1; i < n; i++) if (v[i] < v[oldest]) oldest = i;
            if (x > v[oldest]) v[oldest] = x;
        }
    }
    f_closedir(&d);
    for (int i = 0; i < n; i++)                          // sort descending
        for (int j = i + 1; j < n; j++) if (v[j] > v[i]) { long x = v[i]; v[i] = v[j]; v[j] = x; }
    return n;
}

// Explicit pins are independent of the bounded newest-version fallback list.
static int include_requested_version(long *v, int n, int capacity, long wanted)
{
    if (wanted < 0) return n;
    for (int i = 0; i < n; i++) if (v[i] == wanted) return n;
    if (n < capacity) v[n++] = wanted;
    return n;
}

static void rec_set(sysboot_recovery_t *rc, int reason, const char *detail)
{
    rc->reason = reason;
    snprintf(rc->detail, sizeof rc->detail, "%s", detail ? detail : "");
}

// Other installed versions of id that verify (newest first), skipping skip.
static void rec_prev(sysboot_recovery_t *rc, const char *id, long skip)
{
    long vers[16];
    char dir[200], entry[64], why[96];
    uint64_t perms;
    int nv = list_versions(id, vers, 16);
    rc->n_prev = 0;
    for (int i = 0; i < nv && rc->n_prev < 8; i++) {
        if (vers[i] == skip) continue;
        snprintf(dir, sizeof dir, SHELLS_DIR "/%s/%ld", id, vers[i]);
        if (verify_pkg(dir, id, entry, sizeof entry, &perms, why, sizeof why) == 0) rc->prev[rc->n_prev++] = vers[i];
    }
}

// Decide the shell. 0 = ELF shell in out->dir; else SYSREC_* (rc filled).
static int pick_shell(sysboot_shell_t *out, sysboot_recovery_t *rc)
{
    size_t len;
    char *js = st_read_file(SHELL_JSON, 16384, &len);
    char id[80] = "builtin", ver[32] = "latest";
    int pinned = 0;
    if (js) {
        json_tok_t t[32];
        int nt = json_parse(js, len, t, 32);
        if (nt > 0) {
            json_get_str(js, t, nt, 0, "shell", id, sizeof id);
            int vt = json_obj_get(js, t, nt, 0, "version");
            int64_t vi;
            if (vt >= 0 && t[vt].type == JSON_NUM && !json_int(js, &t[vt], &vi)) snprintf(ver, sizeof ver, "%lld", (long long)vi);
            else json_get_str(js, t, nt, 0, "version", ver, sizeof ver);
            int pt = json_obj_get(js, t, nt, 0, "pinned");
            if (pt >= 0) json_bool(js, &t[pt], &pinned);
        } else { sysboot_log("shell.json unreadable"); free(js); rec_set(rc, SYSREC_NO_CONFIG, "system/shell.json is unreadable"); return rc->reason; }
        free(js);
    } else { sysboot_log("no system/shell.json"); rec_set(rc, SYSREC_NO_CONFIG, "system/shell.json is missing"); return rc->reason; }
    if (!id[0] || !strcmp(id, "builtin")) { sysboot_log("shell.json: no shell set"); rec_set(rc, SYSREC_NO_CONFIG, "no dashboard set in system/shell.json"); return rc->reason; }
    for (const char *c = id; *c; c++)
        if (*c == '/' || *c == '\\' || *c == ':' || (c == id && *c == '.')) { sysboot_log("shell.json: bad shell id"); rec_set(rc, SYSREC_NO_CONFIG, "bad dashboard id in system/shell.json"); return rc->reason; }
    snprintf(rc->shell_id, sizeof rc->shell_id, "%s", id);

    long vers[17];
    int nv = list_versions(id, vers, 16);
    long want = -1;
    if (strcmp(ver, "latest")) { char *e; want = strtol(ver, &e, 10); if (*e) want = -1; }
    nv = include_requested_version(vers, nv, 17, want);
    char why[96] = "";
    rc->failed_version = want;
    // the asked-for version first, then the others newest first
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < nv; i++) {
            long v = vers[i];
            if (pass == 0 ? (want >= 0 ? v != want : i != 0) : (want >= 0 ? v == want : i == 0)) continue;
            snprintf(out->dir, sizeof out->dir, SHELLS_DIR "/%s/%ld", id, v);
            if (verify_pkg(out->dir, id, out->entry, sizeof out->entry, &out->perms, why, sizeof why) == 0) {
                snprintf(out->id, sizeof out->id, "%s", id);
                out->version = v;
                if (pass == 1 || (want >= 0 && v != want))
                    sysboot_log("shell: %s version %s not usable, falling back to %ld", id, ver, v);
                sysboot_logq("shell: %s %ld verified (%s%s)", id, v, want >= 0 ? "version " : "latest", want >= 0 ? ver : "");
                return 0;
            }
            sysboot_log("shell: %s/%ld fails verification: %s", id, v, why);
        }
    }
    if (pinned && want >= 0) sysboot_log("shell: pinned version %s missing", ver);
    sysboot_log("shell: no installed %s verifies (%d found)", id, nv);
    if (!nv) { rec_set(rc, SYSREC_NOT_INSTALLED, "the dashboard is not installed"); return rc->reason; }
    rec_set(rc, SYSREC_VERIFY_FAILED, why);
    return rc->reason;
}

int sysboot_use_version(const char *id, long version)
{
    char js[200];
    int n = snprintf(js, sizeof js, "{\"shell\": \"%s\", \"version\": %ld, \"pinned\": true}\n", id, version);
    if (n <= 0 || n >= (int)sizeof js) return PIN_E_INVAL;
    int r = st_write_atomic(SHELL_JSON, js, (size_t)n);
    sysboot_log("recovery: shell.json -> %s %ld (pinned)%s", id, version, r ? " FAILED" : "");
    return r ? PIN_E_IO : 0;
}

// sysboot_install_latest(): sysupdate.c

__attribute__((weak)) int recovery_run(const sysboot_recovery_t *rc)
{
    (void)rc;
    return SYSREC_GIVE_UP;     // until agent D's recovery screen: kernel built-in dashboard
}

// --------------------------------------------------------------- boot ---
static int esc_seen;               // Esc held (or tapped) at any point of the boot wait
static void boot_keys_poll(void)
{
    unsigned int keys;
    kbd_poll(&keys); // consume pending HID reports before examining held state
    if (kbd_key_held(0x29)) esc_seen = 1;
}
static void tick(void)
{
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
    boot_keys_poll();
    boot_motion_poll();
}

static const char *boot_mode_name(void)
{
    switch (fdt_boot_mode) {
    case 1: return "SD"; case 2: return "network"; case 3: return "RPIBOOT"; case 4: return "USB-MSD";
    case 5: return "BCM-USB-MSD"; case 6: return "NVMe"; case 7: return "HTTP";
    }
    return "unknown";
}

#ifdef SYSBOOT_INSTALL_OS
// Dev installer (one-shot test kernels): an OS image embedded at build time
// (-DSYSBOOT_INSTALL_OS='"path"', -DSYSBOOT_INSTALL_SLOT='"current"|"next"',
// -DSYSBOOT_INSTALL_VERSION=N; optional -DSYSBOOT_ARM=1 renames
// start4.elf.off -> start4.elf, -DSYSBOOT_INSTALL_TRYBOOT=1 tryboots after
// writing os/next). Skipped when the slot already holds this image.
__asm__(".section .rodata\n.balign 16\n.global sysboot_os_start\nsysboot_os_start:\n.incbin \"" SYSBOOT_INSTALL_OS "\""
        "\n.global sysboot_os_end\nsysboot_os_end:\n.previous\n");
extern const uint8_t sysboot_os_start[], sysboot_os_end[];

static void dev_install(void)
{
    const char *slot = SYSBOOT_INSTALL_SLOT;
    size_t n = (size_t)(sysboot_os_end - sysboot_os_start);
    uint8_t d[32];
    char hex[65], have[72], p[64], tmp[64];
    sha256(sysboot_os_start, n, d);
    sha256_hex(d, hex);
    snprintf(p, sizeof p, SYS_DRV "/os/%s", slot);
    os_sha(p, have);
    int do_tryboot = 0;
    if (!strcmp(have, hex)) {
        sysboot_log("dev-install: os/%s already holds %.16s...", slot, hex);
    } else {
        st_mkdir_p(p);
        snprintf(tmp, sizeof tmp, "%s/kernel8.new", p);
        FIL f;
        UINT bw = 0;
        FRESULT r = f_open(&f, tmp, FA_CREATE_ALWAYS | FA_WRITE);
        if (r == FR_OK) { r = f_write(&f, sysboot_os_start, (UINT)n, &bw); FRESULT c = f_close(&f); if (r == FR_OK) r = c; }
        char got[65] = "";
        if (r == FR_OK && bw == n) {                         // read back
            uint8_t *b = malloc(n);
            UINT br = 0;
            if (b && f_open(&f, tmp, FA_READ) == FR_OK) { f_read(&f, b, (UINT)n, &br); f_close(&f); }
            if (b && br == n) { sha256(b, n, d); sha256_hex(d, got); }
            free(b);
        }
        if (strcmp(got, hex)) { sysboot_log("dev-install: writing os/%s FAILED (%d, %u bytes, sha %.16s)", slot, (int)r, (unsigned)bw, got); f_unlink(tmp); return; }
        char img[64];
        snprintf(img, sizeof img, "%s/kernel8.img", p);
        f_unlink(img);
        r = f_rename(tmp, img);
        char js[400];
        int jn = snprintf(js, sizeof js, "{\n  \"id\": \"org.pinstant.os\",\n  \"version\": %d,\n  \"version_name\": \"%d (dev %s)\",\n"
                          "  \"sha256\": \"%s\",\n  \"size\": %u,\n  \"installed\": %lld,\n  \"source\": \"sysboot dev-install\"\n}\n",
                          SYSBOOT_INSTALL_VERSION, SYSBOOT_INSTALL_VERSION, __DATE__ " " __TIME__, hex, (unsigned)n, (long long)st_wall_time());
        snprintf(img, sizeof img, "%s/os.json", p);
        st_write_atomic(img, js, (size_t)jn);
        sysboot_log("dev-install: wrote os/%s/kernel8.img v%d, %u bytes, sha256 %.16s... verified (rename %d)", slot,
                    SYSBOOT_INSTALL_VERSION, (unsigned)n, hex, (int)r);
        do_tryboot = !strcmp(slot, "next");
    }
#if SYSBOOT_ARM
    if (st_exists(SYS_DRV "/start4.elf.off") && !st_exists(SYS_DRV "/start4.elf")) {
        FRESULT r = f_rename(SYS_DRV "/start4.elf.off", SYS_DRV "/start4.elf");
        sysboot_log("dev-install: armed the key (start4.elf.off -> start4.elf: %d): it boots by itself now", (int)r);
    }
#endif
#if SYSBOOT_INSTALL_TRYBOOT
    if (do_tryboot && !sb.tryboot) { sysboot_log("dev-install: tryboot into the new os/next"); sysboot_tryboot(); }
#endif
    (void)do_tryboot;
}
#endif

// Dev builds: show the tail of system/update.log on the boot screen.
static void show_log_tail(int lines)
{
#ifdef DEBUG_HOLD_MS
    size_t n;
    char *t = st_read_file(UPDATE_LOG, 1 << 20, &n);
    if (!t) return;
    int cnt = 0;
    size_t i = n;
    while (i > 0 && cnt <= lines) { i--; if (t[i] == '\n' && i + 1 < n) cnt++; }
    char *s0 = t + (i ? i + 1 : 0);
    dbg_log("sys: --- update.log (tail) ---");
    for (char *q = s0; *q; ) {
        char *e = strchr(q, '\n');
        if (e) *e = 0;
        if (*q) dbg_log(q);
        if (!e) break;
        q = e + 1;
    }
    free(t);
    uint64_t h = deadline_ms(10000);
    while (!expired(h)) tick();
#else
    (void)lines;
#endif
}

int sysboot_prepare(sysboot_shell_t *out, sysboot_recovery_t *rc)
{
    memset(out, 0, sizeof *out);
    memset(rc, 0, sizeof *rc);
    rc->failed_version = -1;
    int tb = fdt_tryboot((const uint8_t *)(uintptr_t)boot_dtb_ptr);
    sb.dtb_ok = tb >= 0;
    sb.tryboot = tb > 0;
    sb.mb_flags = mb_reboot_flags(0, 0);
    // The tryboot flag is meant to be one-shot, but a plain reboot of an
    // unconfirmed tryboot came back on the tryboot kernel again (firmware
    // tryboot 1, 2026-12-12), with tryboot.confirm already used up, so it
    // neither waited for a confirm nor fell back. Clear it once read: only
    // sysboot_tryboot() sets it, for exactly the next boot.
    if (sb.mb_flags != 0xffffffffu && (sb.mb_flags & 1)) mb_reboot_flags(1, 0);
    {
        char b[96];
        snprintf(b, sizeof b, "sys: dtb %llx tryboot %d boot-mode %d (%s) partition %d, get_reboot_flags %x", (unsigned long long)boot_dtb_ptr, tb,
                 fdt_boot_mode, boot_mode_name(), fdt_boot_part, (unsigned)sb.mb_flags);
        dbg_log(b);
    }
    boot_keys_poll(); // an already-mounted SD drive may never call tick()
    int esc = kbd_key_held(0x29);
    sysdrive_set_boot_mode(fdt_boot_mode);     // single SD layout: "1:" may be the card's p1
    int got_drive = sysdrive_wait(8000, tick);
    // The firmware booted from a system card's p1 but the USB key mounted
    // first (its probe can beat the card's): "1:" must be the device the
    // firmware read config.txt / tryboot.txt from, or deploys and tryboot
    // would go to the key and never be loaded (hardware, 2026-12-06).
    if (got_drive && sdpart_sys_pref(fdt_boot_mode) == SDPART_SYS_SD_FIRST && !sysdrive_on_sd()) {
        int r = sysdrive_use_sd_once(tick);
        sysboot_log("boot: the firmware booted from the SD card: \"1:\" %s",
                    r == 0 ? "moved to its partition 1" : "stays on the USB key (no usable system card)");
        got_drive = sysdrive_mounted();
    }
    sysboot_mark("drive");
    if (!got_drive) {
        dbg_log("sys: no system drive (PINSTANTSYS)");
        rec_set(rc, SYSREC_NO_DRIVE, "no system drive (USB key labelled PINSTANTSYS)");
        return rc->reason;
    }
    sdtest_boot(tick);                         // one-shot single-SD test flags on the key (sdtest.c)
    repair_current();
    // An overclock trial (perfboot.c) is a firmware tryboot of tryboot.txt =
    // config.txt with new ceilings and os/current's kernel: not an OS update,
    // so none of the os/next promotion below may run. A normal boot from here.
    if (perfboot_early(sb.tryboot)) sb.tryboot = 0;
    char vc[64];
    os_version(SYSP("/os/current"), vc, sizeof vc);
#if USE_BOOTIMG
    img_try = sb.tryboot && fdt_from_img;
    if (fdt_from_img) sysboot_logq("boot: from %s (boot_ramdisk)", sb.tryboot ? "tryboot.img" : "boot.img");
    else if (st_exists(BOOTIMG_BOOT) || (sb.tryboot && st_exists(BOOTIMG_TRY)))
        sysboot_log("boot: from the plain files although %s is on the key (bootloader without boot_ramdisk?)",
                    sb.tryboot ? "tryboot.img" : "boot.img");
#endif
    int try_fell_back = 0;
    if (sb.tryboot) {
        char vn[64];
#if USE_BOOTIMG
        if (img_try) bootimg_version(BOOTIMG_TRY_JSON, vn, sizeof vn); else
#endif
        os_version(SYSP("/os/next"), vn, sizeof vn);
        sb.ts.tryboot = 1;
        sb.ts.need_confirm = st_exists(TRY_CONFIRM);
        if (sb.ts.need_confirm) f_unlink(TRY_CONFIRM);   // one boot only
        sysboot_log("boot: TRYBOOT of os/next %s from %s (current %s); promoting after %d s healthy%s", vn, boot_mode_name(), vc,
                    HEALTHY_MS / 1000, sb.ts.need_confirm ? " and confirmed by the deploying PC (else os/current again in 5 min)" : "");
    } else {
        sysboot_logq("boot: os/current %s from %s%s", vc, boot_mode_name(), sb.dtb_ok ? "" : " (no device tree: tryboot state unknown)");
        sysboot_logq("boot: bootloader build %u version %s capabilities %x", (unsigned)fdt_bl_build, fdt_bl_ver[0] ? fdt_bl_ver : "?",
                     (unsigned)fdt_bl_caps);
        if (st_exists(TRY_CONFIRM)) f_unlink(TRY_CONFIRM);
        try_fell_back = st_exists(TRY_MARKER);
        if (st_exists(TRY_MARKER)) {
            size_t n;
            char *v = st_read_file(TRY_MARKER, 256, &n);
            sysboot_log("boot: tryboot of os/next %s did not get healthy: kept os/current", v ? v : "?");
            free(v);
            f_unlink(TRY_MARKER);
        }
    }
    st_mkdir_p(SYS_CONFIG);
#ifdef SYSBOOT_INSTALL_OS
    dev_install();
#endif
    // a dashboard / OS update downloaded last time: install it now
    if (!sb.tryboot) {
        // the outcome of a store OS update's trial first (parked if it fell back)
        if (sysupdate_os_boot(try_fell_back)) sysboot_tryboot();
        else {
            int u = sysupdate_apply_pending(sb.trial_id, sizeof sb.trial_id, &sb.trial_v);
            if (u & 2) { sysboot_log("update: rebooting into the new OS (tryboot)"); sysboot_tryboot(); }
        }
    }
    sysupdate_dev_state(sb.tryboot);           // developer builds: the state file and the version tag
    int r;
    boot_keys_poll(); // include reports that arrived during storage/update checks
    if (esc || esc_seen || kbd_key_held(0x29)) {
        esc_seen = 0; // consumed; a released key must not trap Recovery Retry
        sysboot_log("shell: Esc held at boot: recovery");
        rec_set(rc, SYSREC_USER, "Esc held at boot");
        size_t n; char *js = st_read_file(SHELL_JSON, 16384, &n);
        if (js) {
            json_tok_t t[32]; int nt = json_parse(js, n, t, 32);
            if (nt > 0) json_get_str(js, t, nt, 0, "shell", rc->shell_id, sizeof rc->shell_id);
            free(js);
        }
        r = rc->reason;
    } else r = pick_shell(out, rc);
    if (r && rc->shell_id[0]) rec_prev(rc, rc->shell_id, rc->failed_version);
    show_log_tail(14);
    return r;
}

void sysboot_run(void)
{
    sysboot_shell_t sh;
    sysboot_recovery_t rc;
    int r = sysboot_prepare(&sh, &rc);
    int quick = 0;                 // clean exits within 2 s of start, in a row
    // Only recovery rounds are limited: a dashboard that exits cleanly
    // (restart, version switch) is picked and started again any number of
    // times, unless it does so within 2 s five times in a row (= crashed).
    for (int round = 0; round < 8; ) {
        if (r == 0) {
            char err[96] = "";
            sysboot_health_arm();
            sysboot_mark("shell-start");
            sysboot_logq("shell: starting %s %ld from %s", sh.id, sh.version, sh.dir);
            uint64_t t0 = ms_now();
            int x = loader_shell_session_dir(sh.id, sh.dir, SYS_CONFIG, sh.entry, sh.perms, err, sizeof err);
            sysboot_log("shell: %s %ld ended (%d%s%s)", sh.id, sh.version, x, err[0] ? ", " : "", err);
            if (x >= 0) {                                         // a dashboard that exits is started again
                quick = ms_now() - t0 < 2000 ? quick + 1 : 0;
                if (quick < 5) { r = pick_shell(&sh, &rc); continue; }
                snprintf(err, sizeof err, "the dashboard quit right after starting 5 times");
                quick = 0;
            }
            if (sb.trial_v >= 0 && sh.version == sb.trial_v && !strcmp(sh.id, sb.trial_id)) {
                sysupdate_mark_failed(sh.id, sh.version);        // the update didn't start: previous version
                sb.trial_v = -1;
                quick = 0;
                r = pick_shell(&sh, &rc);
                continue;
            }
            memset(&rc, 0, sizeof rc);
            snprintf(rc.shell_id, sizeof rc.shell_id, "%s", sh.id);
            rc.failed_version = sh.version;
            rec_set(&rc, SYSREC_CRASHED, err[0] ? err : "the dashboard crashed 3 times");
            rec_prev(&rc, sh.id, sh.version);
        }
        round++;
        sysboot_log("recovery: reason %d (%s), %d other version(s)", rc.reason, rc.detail, rc.n_prev);
        boot_motion_cancel(); // recovery is readable immediately, never painted over
        storage_set_busy_hook(0);
        if (recovery_run(&rc) != SYSREC_RETRY) break;
        memset(&rc, 0, sizeof rc);
        rc.failed_version = -1;
        r = pick_shell(&sh, &rc);
        if (r && rc.shell_id[0]) rec_prev(&rc, rc.shell_id, rc.failed_version);
    }
    sysboot_log("recovery: gave up: kernel built-in dashboard");
}


// bootimg.c - boot.img A/B on the system drive (see bootimg.h). Agent E.
// SPDX-License-Identifier: GPL-2.0-or-later
#if USE_BOOTIMG
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bootimg.h"
#include "sysboot.h"
#include "storage_int.h"
#include "../fatfs/ff.h"
#include "../lib/json.h"
#include "../lib/bootcfg.h"

static int exists(const char *p) { FILINFO fi; return f_stat(p, &fi) == FR_OK; }

void bootimg_version(const char *path, char *out, size_t n)
{
    size_t len;
    char *js = st_read_file(path, 8192, &len);
    snprintf(out, n, "?");
    if (!js) return;
    json_tok_t t[48];
    int nt = json_parse(js, len, t, 48);
    char vn[48] = "";
    int64_t v = 0;
    if (nt > 0) { json_get_str(js, t, nt, 0, "version_name", vn, sizeof vn); json_get_int(js, t, nt, 0, "version", &v); }
    snprintf(out, n, "%s (%lld)", vn[0] ? vn : "?", (long long)v);
    free(js);
}

int bootimg_cfg_ramdisk(const char *path)
{
    size_t n;
    char *in = st_read_file(path, 16384, &n);
    if (!in) return -1;
    char *out = malloc(n + 64);
    size_t m = out ? bootcfg_add_ramdisk(in, n, out, n + 64) : 0;
    int r = out ? 0 : -3;
    if (m) {
        r = st_write_atomic(path, out, m) == FR_OK ? 0 : -2;
        sysboot_log("boot.img: boot_ramdisk=1 added to %s (%d)", path, r);
    }
    free(out);
    free(in);
    return r;
}

// remote.c: a plain kernel is being deployed to os/next or os/current. A
// tryboot.img left on the key is what a boot_ramdisk bootloader would try
// instead, so it goes.
void sysboot_img_plain_deploy(void)
{
    if (!exists(BOOTIMG_TRY)) return;
    f_unlink(BOOTIMG_TRY);
    f_unlink(BOOTIMG_TRY_JSON);
    sysboot_log("deploy: removed a stale tryboot.img (a plain kernel is being deployed)");
}

int bootimg_tryboot_prepare(char *v, size_t n)
{
    if (!exists(BOOTIMG_TRY)) return 0;
    bootimg_version(BOOTIMG_TRY_JSON, v, n);
    // older keys: the bootloader looks for tryboot.img only with boot_ramdisk=1 in tryboot.txt
    if (bootimg_cfg_ramdisk("1:/tryboot.txt")) { sysboot_log("tryboot refused: tryboot.txt can't take boot_ramdisk=1"); return -1; }
    return 1;
}

static struct { int step; char vn[64], vc[64]; } P;

int bootimg_promote_begin(void)
{
    memset(&P, 0, sizeof P);
    bootimg_version(BOOTIMG_TRY_JSON, P.vn, sizeof P.vn);
    bootimg_version(BOOTIMG_BOOT_JSON, P.vc, sizeof P.vc);
    if (!exists(BOOTIMG_TRY)) { sysboot_log("tryboot: PROMOTION FAILED: tryboot.img is gone; boot.img stays %s", P.vc); return -1; }
    P.step = 1;
    sysboot_log("tryboot: promoting tryboot.img %s to boot.img (in the background)", P.vn);
    return 0;
}

// One directory operation per call, each a rename of a file already proven
// (the image booted). Power loss after step 2 leaves no boot.img: the
// bootloader then boots the plain files (os/current) and bootimg_repair()
// finishes the promotion at that boot (the marker says one was under way).
int bootimg_promote_step(void)
{
    int r;
    switch (P.step) {
    case 1:                                              // marker, drop the old previous
        st_write_atomic(BOOTIMG_MARK, P.vn, strlen(P.vn));
        f_unlink(BOOTIMG_PREV);
        f_unlink(BOOTIMG_PREV_JSON);
        P.step = 2;
        return 1;
    case 2:                                              // boot.img -> boot.prev.img
        if (exists(BOOTIMG_BOOT) && (r = f_rename(BOOTIMG_BOOT, BOOTIMG_PREV)) != FR_OK) {
            f_unlink(BOOTIMG_MARK);
            P.step = 0;
            sysboot_log("tryboot: PROMOTION FAILED keeping boot.img as boot.prev.img (%d); boot.img stays %s", r, P.vc);
            return -2;
        }
        if (exists(BOOTIMG_BOOT_JSON)) f_rename(BOOTIMG_BOOT_JSON, BOOTIMG_PREV_JSON);
        P.step = 3;
        return 1;
    case 3:                                              // the switch: tryboot.img -> boot.img
        if ((r = f_rename(BOOTIMG_TRY, BOOTIMG_BOOT)) != FR_OK) {
            if (exists(BOOTIMG_PREV)) f_rename(BOOTIMG_PREV, BOOTIMG_BOOT);
            if (exists(BOOTIMG_PREV_JSON)) f_rename(BOOTIMG_PREV_JSON, BOOTIMG_BOOT_JSON);
            f_unlink(BOOTIMG_MARK);
            P.step = 0;
            sysboot_log("tryboot: PROMOTION rename tryboot.img failed (%d); boot.img stays %s", r, P.vc);
            return -3;
        }
        P.step = 4;
        return 1;
    case 4:                                              // its json; normal boots use boot.img from now on
        if (exists(BOOTIMG_TRY_JSON)) { f_unlink(BOOTIMG_BOOT_JSON); f_rename(BOOTIMG_TRY_JSON, BOOTIMG_BOOT_JSON); }
        bootimg_cfg_ramdisk("1:/config.txt");
        f_unlink(BOOTIMG_MARK);
        P.step = 0;
        sysboot_log("tryboot: promoted tryboot.img %s to boot.img; previous = %s (boot.prev.img)", P.vn, P.vc);
        return 0;
    default:
        return 0;
    }
}

void bootimg_repair(void)
{
    if (!exists(BOOTIMG_MARK)) return;
    int a = 1, b = 1;
    if (!exists(BOOTIMG_BOOT) && exists(BOOTIMG_TRY)) a = f_rename(BOOTIMG_TRY, BOOTIMG_BOOT);
    if (!exists(BOOTIMG_BOOT_JSON) && exists(BOOTIMG_TRY_JSON)) b = f_rename(BOOTIMG_TRY_JSON, BOOTIMG_BOOT_JSON);
    if (!exists(BOOTIMG_BOOT) && exists(BOOTIMG_PREV)) {        // nothing left to promote: the old one goes back
        a = f_rename(BOOTIMG_PREV, BOOTIMG_BOOT);
        if (exists(BOOTIMG_PREV_JSON) && !exists(BOOTIMG_BOOT_JSON)) b = f_rename(BOOTIMG_PREV_JSON, BOOTIMG_BOOT_JSON);
    }
    if (exists(BOOTIMG_BOOT)) bootimg_cfg_ramdisk("1:/config.txt");
    f_unlink(BOOTIMG_MARK);
    sysboot_log("boot: finished an interrupted boot.img promotion (image %d, json %d; 1 = nothing to do)", a, b);
}
#endif

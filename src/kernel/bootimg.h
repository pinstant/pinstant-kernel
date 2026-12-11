// bootimg.h - boot.img A/B on the system drive (PLATFORM_PLAN 3a v1.9b,
// agent E, 2026-12-06). Built with USE_BOOTIMG=1 only.
//
// With boot_ramdisk=1 in config.txt / tryboot.txt the bootloader boots from
// boot.img, or from tryboot.img on a tryboot (mkbootdrive bootimg builds
// them; their cmdline.txt says pinstant.boot=img). A bootloader without
// boot_ramdisk, or a key without the image, boots the plain files
// (os/current, os/next) as before. Only FatFs + storage helpers: host-tested
// in test/bootimg_host.
#ifndef BOOTIMG_H
#define BOOTIMG_H

#include <stddef.h>

#if USE_BOOTIMG
#define BOOTIMG_BOOT      "1:/boot.img"
#define BOOTIMG_BOOT_JSON "1:/boot.json"
#define BOOTIMG_TRY       "1:/tryboot.img"
#define BOOTIMG_TRY_JSON  "1:/tryboot.json"
#define BOOTIMG_PREV      "1:/boot.prev.img"
#define BOOTIMG_PREV_JSON "1:/boot.prev.json"
#define BOOTIMG_MARK      "1:/system/bootimg.promote"   // a promotion is under way

// "<version_name> (<version>)" from a boot.json-style file, "?" if missing.
void bootimg_version(const char *json_path, char *out, size_t n);
// boot_ramdisk=1 into the key's config.txt / tryboot.txt. 0 ok (added or there), < 0 not written.
int  bootimg_cfg_ramdisk(const char *path);
// Before a tryboot: 1 = tryboot.img is there and tryboot.txt has boot_ramdisk
// (version in v), 0 = no tryboot.img (plain os/next tryboot), < 0 refused.
int  bootimg_tryboot_prepare(char *v, size_t n);
// tryboot.img -> boot.img, boot.img -> boot.prev.img, one directory step per
// call. begin: 0 ok, < 0 nothing to promote. step: 1 more, 0 done, < 0 failed
// (boot.img is then the one before).
int  bootimg_promote_begin(void);
int  bootimg_promote_step(void);
// At boot: finish a promotion that power loss interrupted.
void bootimg_repair(void);
#endif

#endif

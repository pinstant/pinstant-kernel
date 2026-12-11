// sdpart.c - the SD card's partition layout (see sdpart.h and
// docs/single-drive.md section 1), and FatFs's volume-to-partition table.
// GPL-2.0-or-later (this project).

#include <stdlib.h>
#include <string.h>
#include "sdpart.h"
#include "../fatfs/ff.h"

// Logical drive -> physical drive + partition (FF_MULTI_PARTITION). pt 0 =
// FatFs's own search (a whole-card volume, else the first FAT partition),
// which is how both drives worked before the single layout. storage.c sets
// "0:" to p2 on a system card; sysdrive.c points "1:" at the USB key or at
// the card's p1.
PARTITION VolToPart[FF_VOLUMES] = {
    { SDPART_PD_CARD, 0 },     // "0:" games
    { SDPART_PD_USB, 0 },      // "1:" system
    { SDPART_PD_SDSYS, 1 },    // "2:" the card's p1 while "1:" is the key (sdtest.c: making a system card)
};

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

// A FAT/exFAT boot sector (FatFs check_fs's test), so not a partition table.
static int is_vbr(const uint8_t *s)
{
    if (!memcmp(s + 3, "EXFAT   ", 8)) return 1;
    if (s[0] != 0xEB && s[0] != 0xE9 && s[0] != 0xE8) return 0;
    if (!memcmp(s + 82, "FAT32", 5) || !memcmp(s + 54, "FAT", 3)) return 1;
    // FatFs also takes a sane BPB without the type strings
    uint16_t bps = le16(s + 11);
    return bps == 512 && s[13] && !(s[13] & (s[13] - 1)) && le16(s + 14) && s[16] >= 1 && s[16] <= 2;
}

int sdpart_parse_mbr(const uint8_t s[512], uint64_t total, struct sdpart *out)
{
    memset(out, 0, sizeof *out);
    if (s[510] != 0x55 || s[511] != 0xAA || is_vbr(s)) return 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = s + 446 + 16 * i;
        if (e[0] & 0x7F) return 0;                 // boot flag must be 0x00 or 0x80
        out->type[i] = e[4];
        out->start[i] = le32(e + 8);
        out->count[i] = le32(e + 12);
        if (out->type[i] == 0xEE) return 0;        // GPT: not ours
        if (out->type[i] && (!out->start[i] || !out->count[i] || out->start[i] + out->count[i] > total)) return 0;
    }
    out->mbr = 1;
    return 1;
}

static int label_is_sys(const char *l)
{
    const char *k = SDPART_SYS_LABEL;
    for (; *l || *k; l++, k++) {
        char a = *l;
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (a != *k) return 0;
    }
    return 1;
}

static void copy_label(char out[12], const uint8_t *p)
{
    memcpy(out, p, 11);
    out[11] = 0;
    for (int i = 10; i >= 0 && (out[i] == ' ' || !out[i]); i--) out[i] = 0;
}

static int scan(sdpart_read_fn rd, uint64_t total, struct sdpart *out, uint8_t *s);

// (the sector buffer comes from the heap: the kernel image sits right under
// the Quake pak at 256 MB, so bss is dear)
int sdpart_scan(sdpart_read_fn rd, uint64_t total, struct sdpart *out)
{
    memset(out, 0, sizeof *out);
    uint8_t *s = malloc(512 * 8);
    if (!s) return -1;
    int r = scan(rd, total, out, s);
    free(s);
    return r;
}

static int scan(sdpart_read_fn rd, uint64_t total, struct sdpart *out, uint8_t *s)
{
    if (rd(0, 1, s)) return -1;
    if (!sdpart_parse_mbr(s, total, out)) return 0;
    // p1 FAT32 (CHS or LBA type), a p2 starting after it
    if (out->type[0] != 0x0B && out->type[0] != 0x0C) return 0;
    if (!out->type[1] || out->start[1] < out->start[0] + out->count[0]) return 0;
    uint64_t p1 = out->start[0];
    if (rd(p1, 1, s)) return -1;
    if (s[510] != 0x55 || s[511] != 0xAA || le16(s + 11) != 512 || le16(s + 22) != 0 || memcmp(s + 82, "FAT32", 5)) return 0;
    uint32_t spc = s[13], rsvd = le16(s + 14), nfat = s[16], fatsz = le32(s + 36), root = le32(s + 44);
    if (!spc || (spc & (spc - 1)) || !rsvd || !nfat || nfat > 2 || !fatsz || root < 2) return 0;
    char vbr_label[12];
    copy_label(vbr_label, s + 71);
    // The label that counts is the root directory's volume-label entry
    // (FatFs f_getlabel, Windows); it is the first entry on any card that
    // Windows or f_mkfs + f_setlabel made. Look through the root's first
    // cluster (up to 8 sectors); the boot sector's copy is the fallback.
    uint64_t lba = p1 + rsvd + (uint64_t)nfat * fatsz + (uint64_t)(root - 2) * spc;
    uint32_t n = spc < 8 ? spc : 8;
    if (lba + n > p1 + out->count[0]) return 0;
    if (rd(lba, n, s)) return -1;
    int found = 0, end = 0;
    for (uint32_t i = 0; i < n * 16 && !found && !end; i++) {
        const uint8_t *d = s + 32 * i;
        if (d[0] == 0) end = 1;
        else if (d[0] != 0xE5 && (d[11] & 0x3F) != 0x0F && (d[11] & 0x08)) { copy_label(out->p1_label, d); found = 1; }
    }
    if (!found && strcmp(vbr_label, "NO NAME")) memcpy(out->p1_label, vbr_label, sizeof vbr_label);
    out->system_card = label_is_sys(out->p1_label);
    return 0;
}

int sdpart_sys_pref(int boot_mode)
{
    if (boot_mode == 4) return SDPART_SYS_USB_ONLY;
    if (boot_mode == 1) return SDPART_SYS_SD_FIRST;
    return SDPART_SYS_USB_FIRST;
}

const char *sdpart_pref_name(int pref)
{
    return pref == SDPART_SYS_USB_ONLY ? "USB key only" : pref == SDPART_SYS_SD_FIRST ? "SD card first" : "USB key first";
}

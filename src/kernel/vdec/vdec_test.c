// vdec_test.c - boot-time self-test of the HEVC decoder. See vdec_test.h.
//
// The .rvj file holds the bitstream plus, per picture, the rpivid job the
// app-side builder made for it (MoonStream core/rpivid_cmd.c) against fake
// physical addresses: bitstream at FAKE_BITS, picture slot i at
// FAKE_FRAMES + i * frame_stride, collocated MVs at FAKE_COLMV + i *
// colmv_stride. Here those are moved to real buffers from the V3D pool,
// each picture is decoded, shown, and hashed (FNV-1a over the cropped Y
// rows then CbCr rows, as ffmpeg's nv12 output) against the hash ffmpeg's
// decode gave on the PC. Results go to the kernel log ("vdec:").
// SPDX-License-Identifier: GPL-2.0-or-later

#include "vdec_test.h"

#if USE_VDEC

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rpivid.h"
#include "hvs_yuv.h"
#include "../hvs.h"
#include "../v3d.h"
#include "../kernel.h"
#include "../io.h"
#include "../dbg.h"
#include "../fb.h"
#include "../sysdrive.h"
#include "../../fatfs/ff.h"

#define TEST_DIR SYS_DRV "/test"

struct rvj_hdr {
    char     magic[4];
    uint32_t version, n_pics, w, h, coded_w, coded_h, buf_h, col_height;
    uint32_t frame_stride, n_slots, colmv_stride, bits_size, crop_left, crop_top, have_hash;
    uint32_t fake_bits, fake_frames, fake_colmv, tmvp, matrix, full_range, _r[2];
};

struct rvj_pic {
    uint32_t n_cmds, n_reloc, n_p2, rows, slot;
    int32_t  poc;
    uint32_t hash, _r;
};

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
    char b[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    dbg_log(b);
}

// The PM watchdog guards the whole test, release builds too: if touching
// the HEVC block wedges the bus, the Pi resets after ~15 s and (after a
// pinctl tryboot) comes back on os/current.
static void tick(void) { pi_watchdog_arm(15 << 16); }

static void watchdog_off(void)
{
#ifndef BOOT_WATCHDOG                       // dev builds: the main loop keeps feeding it
    const unsigned long rstc = PERIPHERAL_BASE + 0x10001cUL;   // PM_RSTC
    mmio_write((long)rstc, 0x5a000000u | (mmio_read((long)rstc) & 0xffffffcfu));
#endif
}

static uint32_t us_now(void) { return (uint32_t)(read_cntpct() * 1000000ull / read_cntfrq()); }

static int read_all(const char *path, uint8_t **out, uint32_t *len)
{
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return -1;
    uint32_t n = (uint32_t)f_size(&f);
    uint8_t *b = malloc(n + 16);
    UINT br = 0;
    int rc = 0;
    if (!b) rc = -2;
    else if (f_read(&f, b, n, &br) != FR_OK || br != n) rc = -3;
    f_close(&f);
    if (rc) { free(b); return rc; }
    *out = b;
    *len = n;
    return 0;
}

// Picture in SAND128 layout -> FNV-1a of the cropped planes, row-major.
static uint32_t sand_hash(const uint8_t *y, const uint8_t *c, const struct rvj_hdr *h)
{
    uint32_t v = 2166136261u;
    const uint32_t colb = h->col_height * 128;
    for (int pl = 0; pl < 2; pl++) {
        const uint8_t *base = pl ? c : y;
        uint32_t rows = pl ? h->h / 2 : h->h, top = pl ? h->crop_top / 2 : h->crop_top;
        for (uint32_t r = 0; r < rows; r++) {
            uint32_t x = h->crop_left, end = h->crop_left + h->w;
            while (x < end) {
                uint32_t run = 128 - (x & 127);
                if (run > end - x) run = end - x;
                const uint8_t *p = base + (x >> 7) * colb + (r + top) * 128 + (x & 127);
                for (uint32_t i = 0; i < run; i++) { v ^= p[i]; v *= 16777619u; }
                x += run;
            }
        }
    }
    return v;
}

static struct rpivid_reg p2[96];
static uint32_t reloc_idx[64];
static uint64_t reloc_phys[64];

static void run_file(const char *name)
{
    char path[96];
    snprintf(path, sizeof path, TEST_DIR "/%s", name);
    uint8_t *file = 0;
    uint32_t flen = 0;
    if (read_all(path, &file, &flen)) { logf_("vdec: %s: read failed", name); return; }
    struct rvj_hdr h;
    if (flen < sizeof h) { free(file); return; }
    memcpy(&h, file, sizeof h);
    if (memcmp(h.magic, "RVJ1", 4) || h.version != 1 || !h.n_slots || h.n_slots > 16 ||
        sizeof h + h.bits_size > flen || h.coded_w > 4096 || h.coded_h > 4096) {
        logf_("vdec: %s: bad header", name);
        free(file);
        return;
    }
    logf_("vdec: %s: %u pictures %ux%u (coded %ux%u), %u slots, tmvp %u", name, h.n_pics, h.w, h.h,
          h.coded_w, h.coded_h, h.n_slots, h.tmvp);

    struct v3d_bo bits = {0}, frames = {0}, colmv = {0};
    if (v3d_bo_create(&bits, (h.bits_size + 4095) & ~4095u) ||
        v3d_bo_create(&frames, h.n_slots * h.frame_stride) ||
        v3d_bo_create(&colmv, h.tmvp ? h.n_slots * h.colmv_stride : 4096)) {
        logf_("vdec: %s: out of pool memory", name);
        goto out;
    }
    memcpy(bits.map, file + sizeof h, h.bits_size);          // non-cacheable: visible to the block
    if (rpivid_configure(h.coded_w, h.coded_h)) { logf_("vdec: configure failed"); goto out; }

    const uint8_t *p = file + sizeof h + ((h.bits_size + 63) & ~63u);
    const uint8_t *end = file + flen;
    uint32_t ok = 0, bad = 0, fail = 0, p1_sum = 0, p2_sum = 0, p1_max = 0, p2_max = 0;
    uint32_t t_all = us_now();
    for (uint32_t i = 0; i < h.n_pics; i++) {
        tick();
        struct rvj_pic r;
        if (p + sizeof r > end) { logf_("vdec: truncated at picture %u", i); break; }
        memcpy(&r, p, sizeof r);
        p += sizeof r;
        size_t need = (size_t)r.n_cmds * 8 + (size_t)r.n_reloc * 8 + (size_t)r.n_p2 * 16;
        if (p + need > end || r.n_reloc > 64 || r.n_p2 > 96 || r.slot >= h.n_slots) { logf_("vdec: bad picture %u", i); break; }
        const uint32_t *cmds = (const uint32_t *)p;                 // malloc'ed: 8-byte aligned records
        p += (size_t)r.n_cmds * 8;
        for (uint32_t k = 0; k < r.n_reloc; k++, p += 8) {
            uint32_t idx, off;
            memcpy(&idx, p, 4);
            memcpy(&off, p + 4, 4);
            reloc_idx[k] = idx;
            reloc_phys[k] = bits.offset + off;
        }
        int badaddr = 0;
        for (uint32_t k = 0; k < r.n_p2; k++, p += 16) {
            memcpy(&p2[k].offset, p, 4);
            memcpy(&p2[k].flags, p + 4, 4);
            memcpy(&p2[k].value, p + 8, 8);
            if (p2[k].flags & RPIVID_P2_ADDR) {
                uint64_t v = p2[k].value;
                if (!v) continue;
                if (v >= h.fake_colmv && v < h.fake_colmv + h.n_slots * h.colmv_stride && h.tmvp)
                    p2[k].value = colmv.offset + (v - h.fake_colmv);
                else if (v >= h.fake_frames && v < h.fake_frames + h.n_slots * h.frame_stride)
                    p2[k].value = frames.offset + (v - h.fake_frames);
                else
                    badaddr = 1;
            }
        }
        if (badaddr) { logf_("vdec: picture %u: address outside the test buffers", i); fail++; continue; }
        struct rpivid_job job = {
            .cmds = cmds, .n_cmds = r.n_cmds, .reloc_idx = reloc_idx, .reloc_phys = reloc_phys,
            .n_reloc = r.n_reloc, .pic_height_ctbs = r.rows, .p2 = p2, .n_p2 = r.n_p2,
        };
        uint32_t t1 = 0, t2 = 0;
        int rc = rpivid_decode(&job, 200000, &t1, &t2);
        const uint8_t *ym = (const uint8_t *)frames.map + (size_t)r.slot * h.frame_stride;
        const uint8_t *cm = ym + (size_t)h.buf_h * 128;
        uint32_t got = rc ? 0 : sand_hash(ym, cm, &h);
        const char *verdict = rc ? "FAILED" : !h.have_hash ? "no ref" : got == r.hash ? "match" : "MISMATCH";
        if (rc) fail++;
        else if (h.have_hash && got == r.hash) ok++;
        else bad++;
        p1_sum += t1; p2_sum += t2;
        if (t1 > p1_max) p1_max = t1;
        if (t2 > p2_max) p2_max = t2;
        logf_("vdec: pic %u poc %d slot %u: rc %d, phase1 %u us, phase2 %u us, hash %08x (ffmpeg %08x) %s",
              i, (int)r.poc, r.slot, rc, t1, t2, got, r.hash, verdict);
        if (!rc) {
            struct hvs_yuv y = {
                .y_phys = frames.offset + (uint64_t)r.slot * h.frame_stride,
                .c_phys = frames.offset + (uint64_t)r.slot * h.frame_stride + (uint64_t)h.buf_h * 128,
                .col_height = h.col_height, .src_x = h.crop_left, .src_y = h.crop_top, .src_w = h.w, .src_h = h.h,
                .matrix = h.matrix == 1 ? HVS_YUV_BT709 : HVS_YUV_BT601, .full_range = (int)h.full_range,
                .alpha12 = 0xFFF,
            };
            // fit the screen, keep the aspect ratio
            uint32_t dw = width, dh = (uint32_t)((uint64_t)width * h.h / h.w);
            if (dh > height) { dh = height; dw = (uint32_t)((uint64_t)height * h.w / h.h); }
            y.dst_w = dw; y.dst_h = dh; y.dst_x = (int)(width - dw) / 2; y.dst_y = (int)(height - dh) / 2;
            hvs_present_yuv(&y);
            uint64_t hold = deadline_ms(i + 1 == h.n_pics ? 3000 : 150);
            while (!expired(hold)) tick();
        }
        if (rc == RPIVID_E_TIMEOUT || rc == RPIVID_E_NODEV) break;   // block wedged or absent: stop this file
    }
    logf_("vdec: %s: %u match, %u mismatch, %u failed of %u; phase1 avg %u max %u us, phase2 avg %u max %u us, %u ms total",
          name, ok, bad, fail, h.n_pics, h.n_pics ? p1_sum / h.n_pics : 0, p1_max, h.n_pics ? p2_sum / h.n_pics : 0,
          p2_max, (us_now() - t_all) / 1000);
    hvs_present_yuv(0);
out:
    if (bits.map) v3d_bo_free(&bits);
    if (frames.map) v3d_bo_free(&frames);
    if (colmv.map) v3d_bo_free(&colmv);
    free(file);
}

void vdec_selftest(void)
{
    if (!sysdrive_wait(8000, 0)) return;
    DIR d;
    FILINFO fi;
    if (f_opendir(&d, TEST_DIR) != FR_OK) return;            // no test folder: nothing to do
    char names[8][64];
    int n = 0;
    while (n < 8 && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        size_t l = strlen(fi.fname);
        if (!(fi.fattrib & AM_DIR) && l > 4 && l < 64 && !strcmp(fi.fname + l - 4, ".rvj"))
            strcpy(names[n++], fi.fname);
    }
    f_closedir(&d);
    if (!n) return;
    if (!v3d_up()) { dbg_log("vdec: V3D pool not up, test skipped"); return; }
    tick();
    dbg_log("vdec: starting the HEVC block (watchdog armed)");
    int r = rpivid_init();
    if (r) { logf_("vdec: rpivid_init failed (%d), test skipped", r); watchdog_off(); return; }
    logf_("vdec: self-test, %d file(s), rpivid version %08x, clock %u MHz", n, (unsigned)rpivid_version(),
          (unsigned)(rpivid_clock_hz() / 1000000));
    for (int i = 0; i < n; i++) run_file(names[i]);
    rpivid_shutdown();
    watchdog_off();
    dbg_log("vdec: self-test done");
}

#endif /* USE_VDEC */

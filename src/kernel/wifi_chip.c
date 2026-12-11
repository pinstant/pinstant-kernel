// wifi_chip.c - FullMAC chip access over SDIO: backplane window, EROM core
// scan, core reset, RAM download, clocks (docs/wifi-design.md 8).
// GPL-2.0-or-later (this project). Agent G.
//
// The register map and bring-up sequence are ported from OpenBSD's bwfm(4)
// (sys/dev/ic/bwfm.c, sys/dev/sdmmc/if_bwfm_sdio.c), which carries:
//
//   Copyright (c) 2010-2016 Broadcom Corporation
//   Copyright (c) 2016,2017 Patrick Wildt <patrick@blueri.se>
//
//   Permission to use, copy, modify, and/or distribute this software for any
//   purpose with or without fee is hereby granted, provided that the above
//   copyright notice and this permission notice appear in all copies.
//
//   THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
//   WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
//   MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
//   ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
//   WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
//   ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
//   OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.


#include <string.h>
#include "wifi_chip.h"
#include "wifi_sdio.h"
#include "kernel.h"

#define CHIP_BASE               0x18000000u
#define CC_CHIPID               0x000
#define CC_CAPS                 0x004
#define  CC_CAPS_PMU                0x10000000u
#define CC_CAPS_EXT             0x0AC
#define  CC_CAPS_EXT_AOB            0x00000040u
#define CC_EROMPTR              0x0FC
#define PMU_CONTROL             0x600
#define  PMU_CONTROL_RES_SHIFT      13
#define  PMU_CONTROL_RES_RELOAD     0x2
#define PMU_CAPS                0x604
#define PMU_CHIPCTL_ADDR        0x650
#define PMU_CHIPCTL_DATA        0x654

#define AGENT_IOCTL             0x0408
#define  AGENT_IOCTL_CLK            0x0001
#define  AGENT_IOCTL_FGC            0x0002
#define  AGENT_IOCTL_CR4_CPUHALT    0x0020
#define AGENT_RESET_CTL         0x0800
#define  AGENT_RESET                0x0001
#define D11_IOCTL_PHYCLOCKEN    0x0004
#define D11_IOCTL_PHYRESET      0x0008

#define CR4_CAP                 0x0004
#define CR4_BANKIDX             0x0040
#define CR4_BANKINFO            0x0044

#define DMP_DESC_MASK           0x0F
#define DMP_DESC_COMPONENT      0x01
#define DMP_DESC_MASTER_PORT    0x03
#define DMP_DESC_ADDRESS        0x05
#define DMP_DESC_ADDRSIZE_GT32  0x08
#define DMP_DESC_EOT            0x0F
#define DMP_COMP_PARTNUM(v)     (((v) >> 8) & 0xFFF)
#define DMP_COMP_REV(v)         (((v) >> 24) & 0xFF)
#define DMP_COMP_NSWRAP(v)      (((v) >> 19) & 0x1F)
#define DMP_COMP_NMWRAP(v)      (((v) >> 14) & 0x1F)
#define DMP_SLAVE_ADDR_BASE     0xFFFFF000u
#define DMP_SLAVE_TYPE(v)       (((v) >> 6) & 3)
#define  DMP_SLAVE_SLAVE            0
#define  DMP_SLAVE_SWRAP            2
#define  DMP_SLAVE_MWRAP            3
#define DMP_SLAVE_SIZE(v)       (((v) >> 4) & 3)
#define  DMP_SIZE_4K                0
#define  DMP_SIZE_8K                1
#define  DMP_SIZE_DESC              3

struct wchip wchip;
static uint32_t bar0 = 0xFFFFFFFFu;
static char err_text[64];
static uint32_t bounce[64 * 1024 / 4];          // 64 KB, word aligned

const char *wchip_error(void) { return err_text; }
static void set_err(const char *s) { strncpy(err_text, s, sizeof err_text - 1); }

// ----------------------------------------------------------- access ---
static void backplane(uint32_t addr)
{
    uint32_t b = addr & ~(uint32_t)WSB_OFT_ADDR_MASK;
    if (b == bar0) return;
    wifi_sdio_wr1(1, WSD_SBADDRLOW, (uint8_t)((b >> 8) & 0x80));
    wifi_sdio_wr1(1, WSD_SBADDRMID, (uint8_t)(b >> 16));
    wifi_sdio_wr1(1, WSD_SBADDRHIGH, (uint8_t)(b >> 24));
    bar0 = b;
}

uint8_t wchip_rd1(uint32_t a)
{
    uint8_t v = 0;
    wifi_sdio_rd1((a & ~0x7FFu) == 0 ? 0 : 1, a, &v);
    return v;
}
void wchip_wr1(uint32_t a, uint8_t v) { wifi_sdio_wr1((a & ~0x7FFu) == 0 ? 0 : 1, a, v); }

uint32_t wchip_read4(uint32_t addr)
{
    uint32_t v = 0;
    backplane(addr);
    wifi_sdio_read(1, (addr & WSB_OFT_ADDR_MASK) | WSB_ACCESS_2_4B, &v, 4);
    return v;
}
void wchip_write4(uint32_t addr, uint32_t v)
{
    backplane(addr);
    wifi_sdio_write(1, (addr & WSB_OFT_ADDR_MASK) | WSB_ACCESS_2_4B, &v, 4);
}

int wchip_ram_rw(uint32_t addr, void *buf, size_t left, int write)
{
    uint8_t *p = buf;
    while (left) {
        backplane(addr);
        uint32_t sd = addr & WSB_OFT_ADDR_MASK;
        size_t n = WSB_OFT_ADDR_PAGE - sd;
        if (n > left) n = left;
        if (n > sizeof bounce) n = sizeof bounce;
        size_t n4 = (n + 3) & ~(size_t)3;
        int e;
        if (write) {
            memcpy(bounce, p, n);
            if (n4 != n) memset((uint8_t *)bounce + n, 0, n4 - n);
            e = wifi_sdio_write(1, sd | WSB_ACCESS_2_4B, bounce, n4);
        } else {
            e = wifi_sdio_read(1, sd | WSB_ACCESS_2_4B, bounce, n4);
            memcpy(p, bounce, n);
        }
        if (e) return e;
        addr += (uint32_t)n; p += n; left -= n;
    }
    return 0;
}

const struct wcore *wchip_core(uint16_t id)
{
    for (int i = 0; i < wchip.ncores; i++)
        if (wchip.cores[i].id == id) return &wchip.cores[i];
    return 0;
}

const struct wcore *wchip_pmu(void)
{
    const struct wcore *cc = wchip_core(WCORE_CHIPCOMMON), *pmu;
    if (cc && cc->rev >= 35 && (wchip.cc_caps_ext & CC_CAPS_EXT_AOB) &&
        (pmu = wchip_core(WCORE_PMU)))
        return pmu;
    return cc;
}

uint32_t wchip_dev_read(uint32_t reg)
{
    const struct wcore *c = wchip_core(WCORE_SDIO_DEV);
    return c ? wchip_read4(c->base + reg) : 0;
}
void wchip_dev_write(uint32_t reg, uint32_t v)
{
    const struct wcore *c = wchip_core(WCORE_SDIO_DEV);
    if (c) wchip_write4(c->base + reg, v);
}

// F2 frames go through the chipcommon window.
int wchip_frame_rw(void *buf, size_t len, int write)
{
    const struct wcore *cc = wchip_core(WCORE_CHIPCOMMON);
    uint32_t a = cc ? cc->base : CHIP_BASE;
    backplane(a);
    a = (a & WSB_OFT_ADDR_MASK) | WSB_ACCESS_2_4B;
    return write ? wifi_sdio_write(2, a, buf, len) : wifi_sdio_read(2, a, buf, len);
}

// ------------------------------------------------------- AI cores ---
static void ai_disable(const struct wcore *c, uint32_t prereset, uint32_t reset)
{
    uint32_t v = wchip_read4(c->wrap + AGENT_RESET_CTL);
    if ((v & AGENT_RESET) == 0) {
        wchip_write4(c->wrap + AGENT_IOCTL, prereset | AGENT_IOCTL_FGC | AGENT_IOCTL_CLK);
        wchip_read4(c->wrap + AGENT_IOCTL);
        wchip_write4(c->wrap + AGENT_RESET_CTL, AGENT_RESET);
        wifi_udelay(20);
        for (int i = 300; i > 0; i--)
            if (wchip_read4(c->wrap + AGENT_RESET_CTL) == AGENT_RESET) break;
    }
    wchip_write4(c->wrap + AGENT_IOCTL, reset | AGENT_IOCTL_FGC | AGENT_IOCTL_CLK);
    wchip_read4(c->wrap + AGENT_IOCTL);
}

static void ai_reset(const struct wcore *c, uint32_t prereset, uint32_t reset, uint32_t postreset)
{
    ai_disable(c, prereset, reset);
    for (int i = 50; i > 0; i--) {
        if ((wchip_read4(c->wrap + AGENT_RESET_CTL) & AGENT_RESET) == 0) break;
        wchip_write4(c->wrap + AGENT_RESET_CTL, 0);
        wifi_udelay(60);
    }
    wchip_write4(c->wrap + AGENT_IOCTL, postreset | AGENT_IOCTL_CLK);
    wchip_read4(c->wrap + AGENT_IOCTL);
}

static int dmp_get_regaddr(uint32_t *erom, uint32_t *base, uint32_t *wrap)
{
    uint32_t v = wchip_read4(*erom), type = v & DMP_DESC_MASK, wraptype;
    *base = 0; *wrap = 0;
    if (type == DMP_DESC_MASTER_PORT) { wraptype = DMP_SLAVE_MWRAP; *erom += 4; }
    else if ((type & ~DMP_DESC_ADDRSIZE_GT32) == DMP_DESC_ADDRESS) wraptype = DMP_SLAVE_SWRAP;
    else return 1;
    for (int guard = 0; guard < 64; guard++) {
        do {
            v = wchip_read4(*erom);
            type = v & DMP_DESC_MASK;
            if (type == DMP_DESC_COMPONENT) return 0;
            if (type == DMP_DESC_EOT) return 1;
            *erom += 4;
        } while ((type & ~DMP_DESC_ADDRSIZE_GT32) != DMP_DESC_ADDRESS);
        if (type & DMP_DESC_ADDRSIZE_GT32) *erom += 4;
        uint32_t sz = DMP_SLAVE_SIZE(v);
        if (sz == DMP_SIZE_DESC) {
            uint32_t v2 = wchip_read4(*erom);
            *erom += (v2 & DMP_DESC_ADDRSIZE_GT32) ? 8 : 4;
        }
        if (sz != DMP_SIZE_4K && sz != DMP_SIZE_8K) continue;
        uint32_t st = DMP_SLAVE_TYPE(v);
        if (*base == 0 && st == DMP_SLAVE_SLAVE) *base = v & DMP_SLAVE_ADDR_BASE;
        if (*wrap == 0 && st == wraptype) *wrap = v & DMP_SLAVE_ADDR_BASE;
        if (*base && *wrap) return 0;
    }
    return 1;
}

static void erom_scan(void)
{
    uint32_t erom = wchip_read4(CHIP_BASE + CC_EROMPTR), v, type = 0;
    wchip.ncores = 0;
    for (int guard = 0; guard < 512 && type != DMP_DESC_EOT; guard++) {
        v = wchip_read4(erom);
        type = v & DMP_DESC_MASK;
        erom += 4;
        if (type != DMP_DESC_COMPONENT) continue;
        uint16_t id = (uint16_t)DMP_COMP_PARTNUM(v);
        v = wchip_read4(erom);
        type = v & DMP_DESC_MASK;
        erom += 4;
        if (type != DMP_DESC_COMPONENT) return;
        uint32_t nmw = DMP_COMP_NMWRAP(v), nsw = DMP_COMP_NSWRAP(v);
        uint8_t rev = (uint8_t)DMP_COMP_REV(v);
        if (nmw + nsw == 0 && id != WCORE_PMU && id != WCORE_GCI) continue;
        uint32_t base, wrap;
        if (dmp_get_regaddr(&erom, &base, &wrap)) continue;
        if (wchip.ncores < WCHIP_MAX_CORES) {
            struct wcore *c = &wchip.cores[wchip.ncores++];
            c->id = id; c->rev = rev; c->base = base; c->wrap = wrap;
        }
    }
}

static void cr4_set_passive(void)
{
    const struct wcore *c = wchip_core(WCORE_ARM_CR4);
    if (!c) return;
    uint32_t v = wchip_read4(c->wrap + AGENT_IOCTL);
    ai_reset(c, v & AGENT_IOCTL_CR4_CPUHALT, AGENT_IOCTL_CR4_CPUHALT, AGENT_IOCTL_CR4_CPUHALT);
    for (int i = 0; i < wchip.ncores; i++)
        if (wchip.cores[i].id == WCORE_80211)
            ai_disable(&wchip.cores[i], D11_IOCTL_PHYRESET | D11_IOCTL_PHYCLOCKEN, D11_IOCTL_PHYCLOCKEN);
}

void wchip_set_active(uint32_t rstvec)
{
    // buscore activate: clear the SDIO core's interrupts, write the reset
    // vector at address 0, then release the CR4 from halt.
    wchip_dev_write(SDPCMD_INTSTATUS, 0xFFFFFFFFu);
    if (rstvec) wchip_ram_rw(0, &rstvec, 4, 1);
    const struct wcore *c = wchip_core(WCORE_ARM_CR4);
    if (c) ai_reset(c, AGENT_IOCTL_CR4_CPUHALT, 0, 0);
}

static void tcm_ramsize(const struct wcore *c)
{
    uint32_t cap = wchip_read4(c->base + CR4_CAP);
    uint32_t nab = cap & 0xF, nbb = (cap & 0xF0) >> 4, ram = 0;
    for (uint32_t i = 0; i < nab + nbb; i++) {
        wchip_write4(c->base + CR4_BANKIDX, i);
        uint32_t bx = wchip_read4(c->base + CR4_BANKINFO);
        uint32_t blk = (bx & 0x200) ? 1024 : 8192;
        ram += ((bx & 0x7F) + 1) * blk;
    }
    wchip.ramsize = ram;
}

int wchip_sr_capable(void)
{
    if (wchip.pmurev < 17) return 0;
    if (wchip.chip == WCHIP_4345) {
        const struct wcore *p = wchip_pmu();
        wchip_write4(p->base + PMU_CHIPCTL_ADDR, 3);
        return (wchip_read4(p->base + PMU_CHIPCTL_DATA) & (1u << 2)) != 0;
    }
    return 0;
}

// buscore prepare: request the ALP clock, wait for it, force it on.
static int buscore_prepare(void)
{
    uint8_t set = WSD_CLK_ALP_AVAIL_REQ | WSD_CLK_FORCE_HW_CLKREQ_OFF;
    uint8_t mask = WSD_CLK_ALP_AVAIL | WSD_CLK_HT_AVAIL;
    wchip_wr1(WSD_CHIPCLKCSR, set);
    uint8_t v = wchip_rd1(WSD_CHIPCLKCSR);
    if ((v & ~mask) != set) { set_err("ALP request not latched"); return -1; }
    uint64_t d = deadline_ms(100);
    while (!((v = wchip_rd1(WSD_CHIPCLKCSR)) & mask))
        if (expired(d)) { set_err("ALP clock timeout"); return -1; }
    wchip_wr1(WSD_CHIPCLKCSR, WSD_CLK_FORCE_HW_CLKREQ_OFF | WSD_CLK_FORCE_ALP);
    wifi_udelay(65);
    wchip_wr1(WSD_SDIOPULLUP, 0);
    return 0;
}

int wchip_attach(void)
{
    memset(&wchip, 0, sizeof wchip);
    bar0 = 0xFFFFFFFFu;
    err_text[0] = 0;
    // Force the PLL off and ask for ALP before touching the backplane.
    wchip_wr1(WSD_CHIPCLKCSR, WSD_CLK_FORCE_HW_CLKREQ_OFF | WSD_CLK_ALP_AVAIL_REQ);
    if (buscore_prepare()) return -1;

    uint32_t id = wchip_read4(CHIP_BASE + CC_CHIPID);
    wchip.chip = (uint16_t)(id & 0xFFFF);
    wchip.rev = (uint8_t)((id >> 16) & 0xF);
    if (((id >> 28) & 0xF) != 1) { set_err("not an AI interconnect chip"); return -1; }
    erom_scan();
    if (!wchip_core(WCORE_ARM_CR4)) { set_err("no ARM CR4 core (unsupported chip)"); return -1; }
    if (!wchip_core(WCORE_SDIO_DEV) || !wchip_core(WCORE_CHIPCOMMON)) { set_err("missing SDIO/chipcommon core"); return -1; }

    cr4_set_passive();
    tcm_ramsize(wchip_core(WCORE_ARM_CR4));
    if (wchip.chip == WCHIP_4345) wchip.rambase = 0x198000;
    else { set_err("unknown chip id"); return -1; }

    const struct wcore *cc = wchip_core(WCORE_CHIPCOMMON);
    wchip.cc_caps = wchip_read4(cc->base + CC_CAPS);
    wchip.cc_caps_ext = wchip_read4(cc->base + CC_CAPS_EXT);
    if (wchip.cc_caps & CC_CAPS_PMU) {
        wchip.pmucaps = wchip_read4(wchip_pmu()->base + PMU_CAPS);
        wchip.pmurev = wchip.pmucaps & 0xFF;
    }

    // Keep-sdio-on (core rev >= 12), WLAN reset on card reset, PMU resource reload.
    const struct wcore *sd = wchip_core(WCORE_SDIO_DEV);
    if (sd->rev >= 12) {
        uint8_t v = wchip_rd1(WSD_SLEEPCSR);
        if (!(v & WSD_SLEEP_KSO)) wchip_wr1(WSD_SLEEPCSR, v | WSD_SLEEP_KSO);
    }
    wchip_wr1(WSD_CCCR_CARDCTRL, wchip_rd1(WSD_CCCR_CARDCTRL) | WSD_CARDCTRL_WLANRESET);
    const struct wcore *p = wchip_pmu();
    wchip_write4(p->base + PMU_CONTROL, wchip_read4(p->base + PMU_CONTROL) |
                 (PMU_CONTROL_RES_RELOAD << PMU_CONTROL_RES_SHIFT));
    wifi_sdio_func_disable(2);
    wchip_wr1(WSD_CHIPCLKCSR, 0);
    return 0;
}

// HT (or ALP only) clock on/off. 0 ok.
void wchip_clock_request(int alp_only)
{
    wchip_wr1(WSD_CHIPCLKCSR, alp_only ? WSD_CLK_ALP_AVAIL_REQ : WSD_CLK_HT_AVAIL_REQ);
}

int wchip_clock_ready(int alp_only)
{
    uint8_t v = wchip_rd1(WSD_CHIPCLKCSR);
    return alp_only ? (v & (WSD_CLK_ALP_AVAIL | WSD_CLK_HT_AVAIL)) != 0
                    : (v & (WSD_CLK_ALP_AVAIL | WSD_CLK_HT_AVAIL)) == (WSD_CLK_ALP_AVAIL | WSD_CLK_HT_AVAIL);
}

int wchip_ht_clock(int on, int alp_only)
{
    if (!on) { wchip_wr1(WSD_CHIPCLKCSR, 0); return 0; }
    wchip_clock_request(alp_only);
    uint64_t d = deadline_ms(500);
    for (;;) {
        if (wchip_clock_ready(alp_only)) return 0;
        if (expired(d)) { set_err(alp_only ? "ALP avail timeout" : "HT avail timeout"); return -1; }
        wifi_udelay(1000);
    }
}


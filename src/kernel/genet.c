// genet.c - BCM2711 GENET v5 Ethernet MAC + BCM54213PE PHY (Pi 4 / Pi 400).
//
// SPDX-License-Identifier: GPL-2.0-only
//
// GPL-2.0-only, unlike the rest of the console (GPL-2.0-or-later): the two
// parts taken from Linux below (RGMII delay, MDF filter set-up) come from
// GPL-2.0-only code. Rewriting them from the datasheet or from U-Boot
// (GPL-2.0+) would let this file move to "or later" (docs/licence-audit.md 7).
//
// Register layout and the ring/reset sequences follow U-Boot's
// drivers/net/bcmgenet.c (GPL-2.0+, Copyright (C) 2019 Amit Singh Tomar),
// which is itself based on the Linux driver
// drivers/net/ethernet/broadcom/genet/ (GPL-2.0, Copyright (c) 2014-2017
// Broadcom). The RGMII delay handling (MAC side: bcmmii.c
// bcmgenet_mii_config; PHY side: drivers/net/phy/broadcom.c
// bcm54xx_config_clock_delay) and the MDF filter set-up are taken from Linux.
//
// Polled: net_poll() drains the RX ring once per frame (or more often while a
// download runs). Buffers are ordinary cached RAM; the GENET is not coherent
// with the ARM caches, so TX buffers are cleaned before the DMA reads them
// and RX buffers are invalidated before the CPU reads them.


#include "genet.h"
#include "io.h"
#include "mb.h"
#include "kernel.h"
#include "dbg.h"
void net_log(const char *s);       // src/net/net.c: overlay + replay history
#include <string.h>
#include <stdio.h>

#define GENET_BASE      (PERIPHERAL_BASE - 0xA80000UL)    // 0xFD580000 (bus 0x7D580000)

// --- registers (offsets from GENET_BASE) ---
#define SYS_REV_CTRL            0x0000
#define SYS_PORT_CTRL           0x0004
#define  PORT_MODE_EXT_GPHY     3
#define SYS_RBUF_FLUSH_CTRL     0x0008
#define EXT_RGMII_OOB_CTRL      0x008C
#define  RGMII_LINK             (1u << 4)
#define  OOB_DISABLE            (1u << 5)
#define  RGMII_MODE_EN          (1u << 6)
#define  ID_MODE_DIS            (1u << 16)
#define INTRL2_0_MASK_SET       (0x0200 + 0x10)
#define INTRL2_0_CLEAR          (0x0200 + 0x08)
#define INTRL2_1_MASK_SET       (0x0240 + 0x10)
#define INTRL2_1_CLEAR          (0x0240 + 0x08)
#define RBUF_CTRL               0x0300
#define  RBUF_ALIGN_2B          (1u << 1)
#define RBUF_TBUF_SIZE_CTRL     0x03B4
#define UMAC_CMD                0x0808
#define  CMD_TX_EN              (1u << 0)
#define  CMD_RX_EN              (1u << 1)
#define  CMD_SPEED_SHIFT        2
#define  CMD_SPEED_MASK         3
#define  CMD_PROMISC            (1u << 4)
#define  CMD_HD_EN              (1u << 10)
#define  CMD_SW_RESET           (1u << 13)
#define  CMD_LCL_LOOP_EN        (1u << 15)
#define UMAC_MAC0               0x080C
#define UMAC_MAC1               0x0810
#define UMAC_MAX_FRAME_LEN      0x0814
#define UMAC_TX_FLUSH           0x0B34
#define UMAC_MIB_CTRL           0x0D80
#define MDIO_CMD                0x0E14
#define  MDIO_START_BUSY        (1u << 29)
#define  MDIO_READ_FAIL         (1u << 28)
#define  MDIO_RD                (2u << 26)
#define  MDIO_WR                (1u << 26)
#define UMAC_MDF_CTRL           0x0E50
#define UMAC_MDF_ADDR           0x0E54
#define MAX_MDF_FILTER          17

// DMA: 256 descriptors each for RX/TX live in register space.
#define NDESC                   256
#define DESC_SIZE               12
#define DEFAULT_Q               16
#define RX_DESC_OFF             0x2000
#define TX_DESC_OFF             0x4000
#define RDMA_REG_OFF            (RX_DESC_OFF + NDESC * DESC_SIZE)   // 0x2C00
#define TDMA_REG_OFF            (TX_DESC_OFF + NDESC * DESC_SIZE)   // 0x4C00
#define DMA_RING_SIZE           0x40
#define RDMA_RING               (RDMA_REG_OFF + DEFAULT_Q * DMA_RING_SIZE)
#define TDMA_RING               (TDMA_REG_OFF + DEFAULT_Q * DMA_RING_SIZE)
#define RDMA_CTRL_BASE          (RDMA_REG_OFF + DMA_RING_SIZE * (DEFAULT_Q + 1))
#define TDMA_CTRL_BASE          (TDMA_REG_OFF + DMA_RING_SIZE * (DEFAULT_Q + 1))
// per-ring registers
#define RDMA_WRITE_PTR          (RDMA_RING + 0x00)
#define RDMA_PROD_INDEX         (RDMA_RING + 0x08)
#define RDMA_CONS_INDEX         (RDMA_RING + 0x0C)
#define RDMA_RING_BUF_SIZE      (RDMA_RING + 0x10)
#define RDMA_START_ADDR         (RDMA_RING + 0x14)
#define RDMA_END_ADDR           (RDMA_RING + 0x1C)
#define RDMA_XON_XOFF_THRESH    (RDMA_RING + 0x28)
#define RDMA_READ_PTR           (RDMA_RING + 0x2C)
#define TDMA_READ_PTR           (TDMA_RING + 0x00)
#define TDMA_CONS_INDEX         (TDMA_RING + 0x08)
#define TDMA_PROD_INDEX         (TDMA_RING + 0x0C)
#define TDMA_RING_BUF_SIZE      (TDMA_RING + 0x10)
#define TDMA_START_ADDR         (TDMA_RING + 0x14)
#define TDMA_END_ADDR           (TDMA_RING + 0x1C)
#define TDMA_MBUF_DONE_THRESH   (TDMA_RING + 0x24)
#define TDMA_FLOW_PERIOD        (TDMA_RING + 0x28)
#define TDMA_WRITE_PTR          (TDMA_RING + 0x2C)
// global DMA control
#define DMA_RING_CFG            0x00
#define DMA_CTRL                0x04
#define DMA_SCB_BURST_SIZE      0x0C
#define  DMA_EN                 (1u << 0)
#define  DMA_RING_BUF_EN_SHIFT  1
#define DMA_MAX_BURST_LENGTH    8           // BCM2711 limit
// descriptor fields
#define DESC_LEN_STAT           0x00
#define DESC_ADDR_LO            0x04
#define DESC_ADDR_HI            0x08
#define DMA_BUFLENGTH_SHIFT     16
#define DMA_BUFLENGTH_MASK      0x0FFF
#define DMA_OWN                 0x8000
#define DMA_EOP                 0x4000
#define DMA_SOP                 0x2000
#define DMA_TX_APPEND_CRC       0x0040
#define DMA_TX_QTAG_SHIFT       7
#define DMA_RX_ERRS             0x001F      // OV | CRC | RXER | NO | LG

#define BUF_LEN                 2048
#define MAX_FRAME               1536

// --- PHY (BCM54213PE at MDIO address 1; Linux matches it as BCM54210E) ---
#define PHY_ADDR                1
#define MII_BMCR                0x00
#define  BMCR_ANRESTART         0x0200
#define  BMCR_ANENABLE          0x1000
#define MII_BMSR                0x01
#define  BMSR_LSTATUS           0x0004
#define  BMSR_ANEGCOMPLETE      0x0020
#define MII_PHYSID1             0x02
#define MII_PHYSID2             0x03
#define MII_ADVERTISE           0x04
#define MII_LPA                 0x05
#define MII_CTRL1000            0x09
#define MII_STAT1000            0x0A
#define MII_AUX_CTL             0x18
#define  AUXCTL_SHDWSEL_MISC    0x07
#define  AUXCTL_MISC_RGMII_SKEW_EN 0x0100
#define  AUXCTL_MISC_WREN       0x8000
#define  AUXCTL_SHDWSEL_READ_SHIFT 12
#define MII_SHD                 0x1C
#define  SHD_WRITE              0x8000
#define  SHD_VAL(x)             (((x) & 0x1f) << 10)
#define  SHD_DATA(x)            ((x) & 0x3ff)
#define SHD_CLK_CTL             0x03
#define  SHD_CLK_GTXCLK_EN      (1u << 9)

static inline void wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(GENET_BASE + off) = v; }
static inline uint32_t rd(uint32_t off) { return *(volatile uint32_t *)(GENET_BASE + off); }

static void udelay(uint32_t us)
{
    uint64_t end = read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000;
    while (read_cntpct() < end) {}
}

// Buffers: cached RAM, 64-byte aligned (cache line) so maintenance never
// touches a neighbour.
static uint8_t rx_bufs[NDESC][BUF_LEN] __attribute__((aligned(64)));
static uint8_t tx_bufs[NDESC][BUF_LEN] __attribute__((aligned(64)));

static uint32_t rx_cons;        // 16-bit consumer index we own
static uint32_t rx_disc_last;   // last RDMA_PROD_INDEX discard count seen
static uint32_t tx_prod;        // 16-bit producer index we own
static int link_up, link_speed, link_full;
static int inited;
static struct genet_stats stats;

#define CACHE_LINE 64
static void dc_clean(const void *p, uint32_t n)
{
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)(CACHE_LINE - 1), e = (uintptr_t)p + n;
    for (; a < e; a += CACHE_LINE) __asm__ volatile("dc cvac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
}
static void dc_inval(const void *p, uint32_t n)
{
    // civac rather than ivac: harmless on clean lines, and safe if a line was
    // somehow dirtied.
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)(CACHE_LINE - 1), e = (uintptr_t)p + n;
    for (; a < e; a += CACHE_LINE) __asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb sy" : : : "memory");
}

// --- MDIO ---
static int mdio_wait(void)
{
    uint64_t d = deadline_ms(5);
    while (rd(MDIO_CMD) & MDIO_START_BUSY)
        if (expired(d)) return -1;
    return 0;
}
static int phy_read(int reg)
{
    wr(MDIO_CMD, MDIO_RD | (PHY_ADDR << 21) | ((uint32_t)reg << 16));
    wr(MDIO_CMD, rd(MDIO_CMD) | MDIO_START_BUSY);
    if (mdio_wait()) return -1;
    uint32_t v = rd(MDIO_CMD);
    if (v & MDIO_READ_FAIL) return -1;
    return (int)(v & 0xffff);
}
static int phy_write(int reg, uint16_t val)
{
    wr(MDIO_CMD, MDIO_WR | (PHY_ADDR << 21) | ((uint32_t)reg << 16) | val);
    wr(MDIO_CMD, rd(MDIO_CMD) | MDIO_START_BUSY);
    return mdio_wait();
}

// Board MAC from the firmware (property tag 0x00010003).
static int get_board_mac(uint8_t mac[6])
{
    mbox[0] = 8 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00010003; mbox[3] = 6; mbox[4] = 0; mbox[5] = 0; mbox[6] = 0;
    mbox[7] = MBOX_TAG_LAST;
    if (!mbox_call(MBOX_CH_PROP)) return -1;
    uint32_t a = mbox[5], b = mbox[6];
    mac[0] = (uint8_t)a; mac[1] = (uint8_t)(a >> 8); mac[2] = (uint8_t)(a >> 16);
    mac[3] = (uint8_t)(a >> 24); mac[4] = (uint8_t)b; mac[5] = (uint8_t)(b >> 8);
    return (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) ? 0 : -1;
}

static void set_mdf(int *i, const uint8_t *a)
{
    wr(UMAC_MDF_ADDR + (uint32_t)*i * 4, (uint32_t)a[0] << 8 | a[1]);
    wr(UMAC_MDF_ADDR + (uint32_t)(*i + 1) * 4,
       (uint32_t)a[2] << 24 | (uint32_t)a[3] << 16 | (uint32_t)a[4] << 8 | a[5]);
    *i += 2;
}

static void umac_reset(void)
{
    uint32_t r = rd(SYS_RBUF_FLUSH_CTRL);
    wr(SYS_RBUF_FLUSH_CTRL, r | 2); udelay(10);
    wr(SYS_RBUF_FLUSH_CTRL, r & ~2u); udelay(10);
    wr(SYS_RBUF_FLUSH_CTRL, 0); udelay(10);
    wr(UMAC_CMD, 0);
    wr(UMAC_CMD, CMD_SW_RESET | CMD_LCL_LOOP_EN); udelay(2);
    wr(UMAC_CMD, 0);
    wr(UMAC_MIB_CTRL, 7); wr(UMAC_MIB_CTRL, 0);       // clear RX/RUNT/TX counters
    wr(UMAC_MAX_FRAME_LEN, MAX_FRAME);
    wr(RBUF_CTRL, rd(RBUF_CTRL) | RBUF_ALIGN_2B);      // IP header 4-byte aligned
    wr(RBUF_TBUF_SIZE_CTRL, 1);
    // polled: mask and clear every GENET interrupt
    wr(INTRL2_0_MASK_SET, 0xFFFFFFFF); wr(INTRL2_0_CLEAR, 0xFFFFFFFF);
    wr(INTRL2_1_MASK_SET, 0xFFFFFFFF); wr(INTRL2_1_CLEAR, 0xFFFFFFFF);
}

static void dma_disable(void)
{
    wr(TDMA_CTRL_BASE + DMA_CTRL, rd(TDMA_CTRL_BASE + DMA_CTRL) & ~DMA_EN);
    wr(RDMA_CTRL_BASE + DMA_CTRL, rd(RDMA_CTRL_BASE + DMA_CTRL) & ~DMA_EN);
    wr(UMAC_TX_FLUSH, 1); udelay(10); wr(UMAC_TX_FLUSH, 0);
}

static void rings_init(void)
{
    // RX
    wr(RDMA_CTRL_BASE + DMA_SCB_BURST_SIZE, DMA_MAX_BURST_LENGTH);
    wr(RDMA_START_ADDR, 0);
    wr(RDMA_READ_PTR, 0);
    wr(RDMA_WRITE_PTR, 0);
    wr(RDMA_END_ADDR, NDESC * DESC_SIZE / 4 - 1);
    // PROD_INDEX can't be reset: line CONS up with it instead.
    rx_cons = rd(RDMA_PROD_INDEX) & 0xFFFF;
    rx_disc_last = rd(RDMA_PROD_INDEX) >> 16;
    wr(RDMA_CONS_INDEX, rx_cons);
    wr(RDMA_RING_BUF_SIZE, (NDESC << 16) | BUF_LEN);
    wr(RDMA_XON_XOFF_THRESH, (5 << 16) | (NDESC >> 4));
    wr(RDMA_CTRL_BASE + DMA_RING_CFG, 1u << DEFAULT_Q);
    for (int i = 0; i < NDESC; i++) {
        uint32_t d = RX_DESC_OFF + (uint32_t)i * DESC_SIZE;
        dc_inval(rx_bufs[i], BUF_LEN);
        wr(d + DESC_ADDR_LO, (uint32_t)(uintptr_t)rx_bufs[i]);
        wr(d + DESC_ADDR_HI, (uint32_t)((uint64_t)(uintptr_t)rx_bufs[i] >> 32));
        wr(d + DESC_LEN_STAT, (BUF_LEN << DMA_BUFLENGTH_SHIFT) | DMA_OWN);
    }
    // TX
    wr(TDMA_CTRL_BASE + DMA_SCB_BURST_SIZE, DMA_MAX_BURST_LENGTH);
    wr(TDMA_START_ADDR, 0);
    wr(TDMA_READ_PTR, 0);
    wr(TDMA_WRITE_PTR, 0);
    wr(TDMA_END_ADDR, NDESC * DESC_SIZE / 4 - 1);
    tx_prod = rd(TDMA_CONS_INDEX) & 0xFFFF;
    wr(TDMA_PROD_INDEX, tx_prod);
    wr(TDMA_MBUF_DONE_THRESH, 1);
    wr(TDMA_FLOW_PERIOD, 0);
    wr(TDMA_RING_BUF_SIZE, (NDESC << 16) | BUF_LEN);
    wr(TDMA_CTRL_BASE + DMA_RING_CFG, 1u << DEFAULT_Q);
    // enable
    uint32_t ctrl = (1u << (DEFAULT_Q + DMA_RING_BUF_EN_SHIFT)) | DMA_EN;
    wr(TDMA_CTRL_BASE + DMA_CTRL, ctrl);
    wr(RDMA_CTRL_BASE + DMA_CTRL, rd(RDMA_CTRL_BASE + DMA_CTRL) | ctrl);
}

// The Pi 4 device tree says phy-mode = "rgmii-rxid": the PHY delays RXC, the
// MAC delays TXC. Same as Linux (MAC: ID_MODE_DIS clear; PHY: RXC skew on,
// GTXCLK delay off).
static void phy_config(void)
{
    phy_write(MII_AUX_CTL, AUXCTL_SHDWSEL_MISC | (AUXCTL_SHDWSEL_MISC << AUXCTL_SHDWSEL_READ_SHIFT) | 0x0007);
    int v = phy_read(MII_AUX_CTL);
    if (v >= 0) {
        v |= AUXCTL_MISC_WREN | AUXCTL_MISC_RGMII_SKEW_EN;
        phy_write(MII_AUX_CTL, (uint16_t)(AUXCTL_SHDWSEL_MISC | v));
    }
    phy_write(MII_SHD, SHD_VAL(SHD_CLK_CTL));
    v = phy_read(MII_SHD);
    if (v >= 0) {
        v = SHD_DATA(v) & ~SHD_CLK_GTXCLK_EN;
        phy_write(MII_SHD, (uint16_t)(SHD_WRITE | SHD_VAL(SHD_CLK_CTL) | SHD_DATA(v)));
    }
    // Advertise 10/100 full+half and 1000 full; keep the link the boot
    // ROM's netboot already negotiated unless the advert changed.
    int adv = phy_read(MII_ADVERTISE), c1000 = phy_read(MII_CTRL1000);
    int want_adv = (adv & ~0x01E0) | 0x01E0 | 0x0001;          // 100F/100H/10F/10H, 802.3
    int want_c1000 = (c1000 & ~0x0300) | 0x0200;               // 1000F only
    int bmcr = phy_read(MII_BMCR);
    if (adv != want_adv || c1000 != want_c1000 || !(bmcr & BMCR_ANENABLE)) {
        phy_write(MII_ADVERTISE, (uint16_t)want_adv);
        phy_write(MII_CTRL1000, (uint16_t)want_c1000);
        phy_write(MII_BMCR, (uint16_t)((bmcr & ~0x0800) | BMCR_ANENABLE | BMCR_ANRESTART));
        net_log("genet: PHY autoneg restarted");
    }
}

int genet_init(uint8_t mac[6])
{
    uint32_t rev = rd(SYS_REV_CTRL);
    if (((rev >> 24) & 0x0f) != 6) {           // v5 reports major 6
        { char b[48]; snprintf(b, sizeof b, "genet: unexpected SYS_REV_CTRL %08x", (unsigned)rev); net_log(b); }
        return -1;
    }
    if (get_board_mac(mac)) { net_log("genet: no board MAC from firmware"); return -2; }

    stats.oob_ctrl_boot = rd(EXT_RGMII_OOB_CTRL);
    wr(SYS_PORT_CTRL, PORT_MODE_EXT_GPHY);
    wr(SYS_RBUF_FLUSH_CTRL, 0); udelay(10);
    wr(UMAC_CMD, 0);
    wr(UMAC_CMD, CMD_SW_RESET | CMD_LCL_LOOP_EN);   // stable RXC during reset

    int id1 = phy_read(MII_PHYSID1), id2 = phy_read(MII_PHYSID2);
    stats.phy_id = ((uint32_t)id1 << 16) | (uint32_t)(id2 & 0xffff);

    umac_reset();
    wr(UMAC_MAC0, (uint32_t)mac[0] << 24 | (uint32_t)mac[1] << 16 | (uint32_t)mac[2] << 8 | mac[3]);
    wr(UMAC_MAC1, (uint32_t)mac[4] << 8 | mac[5]);

    // Receive filter: broadcast, our MAC, and the mDNS group 01:00:5e:00:00:fb.
    static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    static const uint8_t mdns[6]  = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb };
    int i = 0;
    set_mdf(&i, bcast); set_mdf(&i, mac); set_mdf(&i, mdns);
    int nfilter = i / 2;
    wr(UMAC_MDF_CTRL, ((1u << MAX_MDF_FILTER) - 1) & ~((1u << (MAX_MDF_FILTER - nfilter)) - 1));

    dma_disable();
    rings_init();

    // MAC-side RGMII: mode on, OOB on, TX delay on (ID_MODE_DIS clear).
    uint32_t oob = rd(EXT_RGMII_OOB_CTRL);
    oob &= ~(OOB_DISABLE | ID_MODE_DIS | RGMII_LINK);
    oob |= RGMII_MODE_EN;
    wr(EXT_RGMII_OOB_CTRL, oob);

    phy_config();
    {
        char b[72];
        snprintf(b, sizeof b, "genet: rev %08x phy %08x oob %08x->%08x bmsr %04x",
                 (unsigned)rev, (unsigned)stats.phy_id, (unsigned)stats.oob_ctrl_boot,
                 (unsigned)rd(EXT_RGMII_OOB_CTRL), (unsigned)phy_read(MII_BMSR));
        net_log(b);
    }
    link_up = 0;
    inited = 1;
    return 0;
}

int genet_link_poll(int *speed_mbps, int *full_duplex)
{
    if (!inited) return 0;
    phy_read(MII_BMSR);                        // latched-low: read twice
    int bmsr = phy_read(MII_BMSR);
    int up = bmsr >= 0 && (bmsr & BMSR_LSTATUS) && (bmsr & BMSR_ANEGCOMPLETE);
    if (up && !link_up) {
        int lpa = phy_read(MII_LPA), adv = phy_read(MII_ADVERTISE);
        int s1000 = phy_read(MII_STAT1000), c1000 = phy_read(MII_CTRL1000);
        int common = lpa & adv;
        if ((c1000 & 0x0200) && (s1000 & 0x0800)) { link_speed = 1000; link_full = 1; }
        else if ((c1000 & 0x0100) && (s1000 & 0x0400)) { link_speed = 1000; link_full = 0; }
        else if (common & 0x0100) { link_speed = 100; link_full = 1; }
        else if (common & 0x0080) { link_speed = 100; link_full = 0; }
        else if (common & 0x0040) { link_speed = 10; link_full = 1; }
        else { link_speed = 10; link_full = 0; }
        uint32_t sp = link_speed == 1000 ? 2 : link_speed == 100 ? 1 : 0;
        uint32_t cmd = rd(UMAC_CMD);
        cmd &= ~((CMD_SPEED_MASK << CMD_SPEED_SHIFT) | CMD_HD_EN | CMD_PROMISC);
        cmd |= sp << CMD_SPEED_SHIFT | (link_full ? 0 : CMD_HD_EN);
        cmd |= CMD_TX_EN | CMD_RX_EN;
        wr(EXT_RGMII_OOB_CTRL, rd(EXT_RGMII_OOB_CTRL) | RGMII_LINK);
        wr(UMAC_CMD, cmd);
        link_up = 1;
    } else if (!up && link_up) {
        wr(EXT_RGMII_OOB_CTRL, rd(EXT_RGMII_OOB_CTRL) & ~RGMII_LINK);
        link_up = 0;
    }
    if (speed_mbps) *speed_mbps = link_up ? link_speed : 0;
    if (full_duplex) *full_duplex = link_up ? link_full : 0;
    return link_up;
}

const uint8_t *genet_rx_peek(int *len)
{
    if (!inited) return 0;
    for (;;) {
        uint32_t pi = rd(RDMA_PROD_INDEX), prod = pi & 0xFFFF;
        uint32_t disc = pi >> 16;                // DMA discard counter (ring full), wraps at 16 bits
        if (disc != rx_disc_last) { stats.rx_discards += (disc - rx_disc_last) & 0xFFFF; rx_disc_last = disc; }
        uint32_t avail = (prod - rx_cons) & 0xFFFF;
        if (!avail) return 0;
        if (avail >= NDESC) stats.rx_dropped_ring++;
        uint32_t i = rx_cons & (NDESC - 1);
        uint32_t ls = rd(RX_DESC_OFF + i * DESC_SIZE + DESC_LEN_STAT);
        int n = (int)((ls >> DMA_BUFLENGTH_SHIFT) & DMA_BUFLENGTH_MASK);
        if ((ls & DMA_RX_ERRS) || !(ls & DMA_SOP) || !(ls & DMA_EOP) || n <= GENET_RX_PAD + 14 || n > BUF_LEN) {
            stats.rx_errors++;
            genet_rx_release();
            continue;
        }
        dc_inval(rx_bufs[i], (uint32_t)n);       // drop lines speculatively fetched during DMA
        *len = n;
        return rx_bufs[i];
    }
}

void genet_rx_release(void)
{
    stats.rx_frames++;
    rx_cons = (rx_cons + 1) & 0xFFFF;
    wr(RDMA_CONS_INDEX, rx_cons);
}

uint8_t *genet_tx_buf(void)
{
    if (!inited) return 0;
    uint32_t cons = rd(TDMA_CONS_INDEX) & 0xFFFF;
    if (((tx_prod - cons) & 0xFFFF) >= NDESC - 1) { stats.tx_ring_full++; return 0; }
    return tx_bufs[tx_prod & (NDESC - 1)];
}

void genet_tx_commit(int len)
{
    uint32_t i = tx_prod & (NDESC - 1);
    uint8_t *b = tx_bufs[i];
    if (len < 60) { memset(b + len, 0, (size_t)(60 - len)); len = 60; }
    dc_clean(b, (uint32_t)len);
    uint32_t d = TX_DESC_OFF + i * DESC_SIZE;
    wr(d + DESC_ADDR_LO, (uint32_t)(uintptr_t)b);
    wr(d + DESC_ADDR_HI, (uint32_t)((uint64_t)(uintptr_t)b >> 32));
    wr(d + DESC_LEN_STAT, ((uint32_t)len << DMA_BUFLENGTH_SHIFT) | (0x3Fu << DMA_TX_QTAG_SHIFT) |
                          DMA_TX_APPEND_CRC | DMA_SOP | DMA_EOP);
    tx_prod = (tx_prod + 1) & 0xFFFF;
    __asm__ volatile("dsb sy" : : : "memory");
    wr(TDMA_PROD_INDEX, tx_prod);
    stats.tx_frames++;
}

void genet_get_stats(struct genet_stats *st) { *st = stats; }


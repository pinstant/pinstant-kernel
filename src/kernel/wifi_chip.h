// wifi_chip.h - Broadcom/Cypress/Synaptics FullMAC chip access over SDIO:
// silicon backplane window, core enumeration (EROM), core reset, RAM
// download, clock control. docs/wifi-design.md 8.
// GPL-2.0-or-later (this project); the register map and the bring-up sequence follow
// OpenBSD's bwfm(4) (ISC licence, notice in wifi_chip.c). Agent G.
#ifndef WIFI_CHIP_H
#define WIFI_CHIP_H

#include <stdint.h>
#include <stddef.h>

// SDIO function 1 registers (CMD52 addresses)
#define WSD_CCCR_CARDCAP        0xF0
#define  WSD_CARDCAP_CMD14_SUPPORT  (1u << 1)
#define  WSD_CARDCAP_CMD14_EXT      (1u << 2)
#define WSD_CCCR_CARDCTRL       0xF1
#define  WSD_CARDCTRL_WLANRESET     (1u << 1)
#define WSD_WATERMARK           0x10008
#define WSD_DEVICE_CTL          0x10009
#define  WSD_DEVCTL_CA_INT_ONLY     0x04
#define WSD_SBADDRLOW           0x1000A
#define WSD_SBADDRMID           0x1000B
#define WSD_SBADDRHIGH          0x1000C
#define WSD_CHIPCLKCSR          0x1000E
#define  WSD_CLK_FORCE_ALP          0x01
#define  WSD_CLK_FORCE_HT           0x02
#define  WSD_CLK_ALP_AVAIL_REQ      0x08
#define  WSD_CLK_HT_AVAIL_REQ       0x10
#define  WSD_CLK_FORCE_HW_CLKREQ_OFF 0x20
#define  WSD_CLK_ALP_AVAIL          0x40
#define  WSD_CLK_HT_AVAIL           0x80
#define WSD_SDIOPULLUP          0x1000F
#define WSD_WAKEUPCTRL          0x1001E
#define  WSD_WAKEUP_HTWAIT          (1u << 1)
#define WSD_SLEEPCSR            0x1001F
#define  WSD_SLEEP_KSO              (1u << 0)

#define WSB_OFT_ADDR_PAGE       0x08000
#define WSB_OFT_ADDR_MASK       0x07FFF
#define WSB_ACCESS_2_4B         0x08000

// SDIO device core registers (offsets from its backplane base)
#define SDPCMD_INTSTATUS        0x020
#define  SDPCMD_INT_HMB_FC_CHANGE   (1u << 5)
#define  SDPCMD_INT_HMB_FRAME_IND   (1u << 6)
#define  SDPCMD_INT_HMB_HOST_INT    (1u << 7)
#define  SDPCMD_INT_HMB_SW_MASK     0x000000F0u
#define  SDPCMD_INT_CHIPACTIVE      (1u << 29)
#define SDPCMD_HOSTINTMASK      0x024
#define SDPCMD_TOSBMAILBOX      0x040
#define  SDPCMD_TOSB_INT_ACK        (1u << 1)
#define SDPCMD_TOSBMAILBOXDATA  0x048
#define SDPCMD_TOHOSTMAILBOXDATA 0x04C
#define  SDPCMD_TOHOST_NAKHANDLED   (1u << 0)
#define  SDPCMD_TOHOST_DEVREADY     (1u << 1)
#define  SDPCMD_TOHOST_FWREADY      (1u << 3)
#define  SDPCMD_TOHOST_FWHALT       (1u << 4)
#define SDPCM_PROT_VERSION      4
#define SDPCM_PROT_VERSION_SHIFT 16

// Cores
#define WCORE_CHIPCOMMON        0x800
#define WCORE_INTERNAL_MEM      0x80E
#define WCORE_80211             0x812
#define WCORE_PMU               0x827
#define WCORE_SDIO_DEV          0x829
#define WCORE_ARM_CR4           0x83E
#define WCORE_GCI               0x840
#define WCORE_SYS_MEM           0x849

#define WCHIP_4345              0x4345

struct wcore {
    uint16_t id;
    uint8_t  rev;
    uint32_t base, wrap;
};

#define WCHIP_MAX_CORES 24
struct wchip {
    uint16_t chip;          // 0x4345
    uint8_t  rev;           // 6 = 43455, 9 = 43456
    uint32_t rambase, ramsize, srsize;
    uint32_t cc_caps, cc_caps_ext, pmucaps, pmurev;
    int      ncores;
    struct wcore cores[WCHIP_MAX_CORES];
};

extern struct wchip wchip;

// Backplane access (F1 window). 32-bit registers anywhere on the backplane.
uint32_t wchip_read4(uint32_t addr);
void     wchip_write4(uint32_t addr, uint32_t v);
uint8_t  wchip_rd1(uint32_t f1addr);                 // CMD52, F0 below 0x800, else F1
void     wchip_wr1(uint32_t f1addr, uint8_t v);
int      wchip_ram_rw(uint32_t addr, void *buf, size_t len, int write);
const struct wcore *wchip_core(uint16_t id);
const struct wcore *wchip_pmu(void);
uint32_t wchip_dev_read(uint32_t reg);               // SDIO device core register
void     wchip_dev_write(uint32_t reg, uint32_t v);
int      wchip_frame_rw(void *buf, size_t len, int write);   // F2 frame FIFO

// Bring-up. attach: id/rev, cores, passive CPU, RAM size. 0 ok.
int  wchip_attach(void);
int  wchip_sr_capable(void);
void wchip_set_active(uint32_t rstvec);              // start the firmware
int  wchip_ht_clock(int on, int alp_only);           // 0 ok (blocks up to 500 ms)
void wchip_clock_request(int alp_only);              // non-blocking halves
int  wchip_clock_ready(int alp_only);                // 1 available
const char *wchip_error(void);

#endif

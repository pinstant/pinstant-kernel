// v3d_regs.h - the V3D 4.2 registers we use (subset).
//
// Offsets and bit names from Linux drivers/gpu/drm/v3d/v3d_regs.h
// (SPDX GPL-2.0+, Copyright (C) 2017-2018 Broadcom), used under this
// project's GPL-2.0-or-later licence. Only the V3D 4.x values are kept.

#ifndef V3D_REGS_H
#define V3D_REGS_H

#define BIT(n) (1u << (n))

// --- Hub (shared) registers, ARM 0xFEC00000 (DT gpu@7ec00000 "hub") ---
#define V3D_HUB_AXICFG          0x00000
#define V3D_HUB_UIFCFG          0x00004
#define V3D_HUB_IDENT0          0x00008
#define V3D_HUB_IDENT1          0x0000c
#define   HUB_IDENT1_WITH_MSO   BIT(19)
#define   HUB_IDENT1_WITH_TSY   BIT(18)
#define   HUB_IDENT1_WITH_TFU   BIT(17)
#define   HUB_IDENT1_WITH_L3C   BIT(16)
#define   HUB_IDENT1_NHOSTS(v)  (((v) >> 12) & 0xf)
#define   HUB_IDENT1_NCORES(v)  (((v) >> 8) & 0xf)
#define   HUB_IDENT1_REV(v)     (((v) >> 4) & 0xf)
#define   HUB_IDENT1_TVER(v)    ((v) & 0xf)
#define V3D_HUB_IDENT2          0x00010
#define   HUB_IDENT2_WITH_MMU   BIT(8)
#define   HUB_IDENT2_L3C_NKB(v) ((v) & 0xff)
#define V3D_HUB_IDENT3          0x00014
#define   HUB_IDENT3_IPREV(v)   (((v) >> 8) & 0xff)
#define   HUB_IDENT3_IPIDX(v)   ((v) & 0xff)

#define V3D_HUB_INT_STS         0x00050
#define V3D_HUB_INT_SET         0x00054
#define V3D_HUB_INT_CLR         0x00058
#define V3D_HUB_INT_MSK_STS     0x0005c
#define V3D_HUB_INT_MSK_SET     0x00060
#define V3D_HUB_INT_MSK_CLR     0x00064
#define   HUB_INT_MMU_WRV       BIT(5)
#define   HUB_INT_MMU_PTI       BIT(4)
#define   HUB_INT_MMU_CAP       BIT(3)
#define   HUB_INT_MSO           BIT(2)
#define   HUB_INT_TFUC          BIT(1)
#define   HUB_INT_TFUF          BIT(0)

// TFU (texture formatting unit), V3D 4.x offsets
#define V3D_TFU_CS              0x00400
#define   TFU_CS_TFURST         BIT(31)
#define   TFU_CS_CVTCT(v)       (((v) >> 16) & 0xff)
#define   TFU_CS_BUSY           BIT(0)
#define V3D_TFU_CRC             0x00434

// MMU (hub)
#define V3D_MMUC_CONTROL        0x01000
#define   MMUC_CONTROL_CLEAR    BIT(3)
#define   MMUC_CONTROL_FLUSHING BIT(2)
#define   MMUC_CONTROL_FLUSH    BIT(1)
#define   MMUC_CONTROL_ENABLE   BIT(0)
#define V3D_MMU_CTL             0x01200
#define   MMU_CTL_CAP_EXCEEDED          BIT(27)
#define   MMU_CTL_CAP_EXCEEDED_ABORT    BIT(26)
#define   MMU_CTL_CAP_EXCEEDED_INT      BIT(25)
#define   MMU_CTL_PT_INVALID            BIT(20)
#define   MMU_CTL_PT_INVALID_ABORT      BIT(19)
#define   MMU_CTL_PT_INVALID_INT        BIT(18)
#define   MMU_CTL_PT_INVALID_ENABLE     BIT(16)
#define   MMU_CTL_WRITE_VIOLATION       BIT(12)
#define   MMU_CTL_WRITE_VIOLATION_ABORT BIT(11)
#define   MMU_CTL_WRITE_VIOLATION_INT   BIT(10)
#define   MMU_CTL_TLB_CLEARING          BIT(7)
#define   MMU_CTL_TLB_CLEAR             BIT(2)
#define   MMU_CTL_ENABLE                BIT(0)
#define V3D_MMU_PT_PA_BASE      0x01204
#define V3D_MMU_ADDR_CAP        0x01214
#define V3D_MMU_VIO_ID          0x0122c
#define V3D_MMU_ILLEGAL_ADDR    0x01230
#define   MMU_ILLEGAL_ADDR_ENABLE BIT(31)
#define V3D_MMU_VIO_ADDR        0x01234
#define V3D_MMU_DEBUG_INFO      0x01238
#define   MMU_PA_WIDTH(v)       (((v) >> 8) & 0xf)
#define   MMU_VA_WIDTH(v)       (((v) >> 4) & 0xf)
#define   MMU_VERSION(v)        ((v) & 0xf)

// PTE bits (v3d_mmu.c)
#define V3D_PTE_SUPERPAGE       BIT(31)
#define V3D_PTE_BIGPAGE         BIT(30)
#define V3D_PTE_WRITEABLE       BIT(29)
#define V3D_PTE_VALID           BIT(28)

// --- Per-core registers, ARM 0xFEC04000 (DT "core0") ---
#define V3D_CTL_IDENT0          0x00000
#define   IDENT0_VER(v)         (((v) >> 24) & 0xff)
#define V3D_CTL_IDENT1          0x00004
#define   IDENT1_VPM_SIZE(v)    (((v) >> 28) & 0xf)
#define   IDENT1_NSEM(v)        (((v) >> 16) & 0xff)
#define   IDENT1_NTMU(v)        (((v) >> 12) & 0xf)
#define   IDENT1_QUPS(v)        (((v) >> 8) & 0xf)
#define   IDENT1_NSLC(v)        (((v) >> 4) & 0xf)
#define   IDENT1_REV(v)         ((v) & 0xf)
#define V3D_CTL_IDENT2          0x00008
#define V3D_CTL_MISCCFG         0x00018
#define V3D_CTL_L2CACTL         0x00020
#define V3D_CTL_SLCACTL         0x00024
#define V3D_CTL_L2TCACTL        0x00030
#define   L2TCACTL_TMUWCF       BIT(8)
#define   L2TCACTL_FLM_FLUSH    (0u << 1)
#define   L2TCACTL_FLM_CLEAR    (1u << 1)
#define   L2TCACTL_FLM_CLEAN    (2u << 1)
#define   L2TCACTL_L2TFLS       BIT(0)
#define V3D_CTL_L2TFLSTA        0x00034
#define V3D_CTL_L2TFLEND        0x00038

#define V3D_CTL_INT_STS         0x00050
#define V3D_CTL_INT_SET         0x00054
#define V3D_CTL_INT_CLR         0x00058
#define V3D_CTL_INT_MSK_STS     0x0005c
#define V3D_CTL_INT_MSK_SET     0x00060
#define V3D_CTL_INT_MSK_CLR     0x00064
#define   INT_CSDDONE           BIT(7)
#define   INT_GMPV              BIT(5)
#define   INT_TRFB              BIT(4)
#define   INT_SPILLUSE          BIT(3)
#define   INT_OUTOMEM           BIT(2)
#define   INT_FLDONE            BIT(1)
#define   INT_FRDONE            BIT(0)

// Control list executors: thread 0 = binning, thread 1 = rendering
#define V3D_CLE_CT0CS           0x00100
#define V3D_CLE_CT1CS           0x00104
#define V3D_CLE_CT0EA           0x00108
#define V3D_CLE_CT1EA           0x0010c
#define V3D_CLE_CT0CA           0x00110
#define V3D_CLE_CT1CA           0x00114
#define V3D_CLE_CT0RA           0x00118
#define V3D_CLE_CT1RA           0x0011c
#define V3D_CLE_PCS             0x00130
#define V3D_CLE_BFC             0x00134   // binning mode flush count (7:0)
#define V3D_CLE_RFC             0x00138   // rendering mode frame count (7:0)
#define V3D_CLE_CT0QTS          0x0015c
#define   CLE_CT0QTS_ENABLE     BIT(1)
#define V3D_CLE_CT0QBA          0x00160
#define V3D_CLE_CT1QBA          0x00164
#define V3D_CLE_CT0QEA          0x00168
#define V3D_CLE_CT1QEA          0x0016c
#define V3D_CLE_CT0QMA          0x00170
#define V3D_CLE_CT0QMS          0x00174

// Primitive tile binner: overflow memory
#define V3D_PTB_BPCA            0x00300
#define V3D_PTB_BPCS            0x00304
#define V3D_PTB_BPOA            0x00308
#define V3D_PTB_BPOS            0x0030c

#define V3D_GMP_STATUS          0x00800
#define V3D_GMP_CFG             0x00804
#define V3D_GMP_VIO_ADDR        0x00808

#define V3D_CSD_STATUS          0x00900
#define   CSD_STATUS_COMPLETED(v) (((v) >> 4) & 255u)
#define V3D_CSD_QUEUED_CFG0     0x00904
#define V3D_ERR_FDBGO           0x00f04
#define V3D_ERR_FDBGB           0x00f08
#define V3D_ERR_FDBGR           0x00f0c
#define V3D_ERR_FDBGS           0x00f10
#define V3D_ERR_STAT            0x00f20
#define   ERR_VCDI              BIT(12) /* Vertex cache decoder idle, not a fault. */

#endif

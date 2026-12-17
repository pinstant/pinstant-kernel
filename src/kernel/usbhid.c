#include "subsystem_guard.h"
// usbhid.c - minimal USB keyboard stack for the Pi 400 (bare metal, polled).
//
//   BCM2711 PCIe root complex (0xFD500000)  ->  VIA VL805 xHCI (bus 1)
//   -> xHCI root ports -> USB2 hub(s) -> HID boot-protocol keyboards
//
// The Pi 400's built-in keyboard (low speed) and the KVM's virtual keyboard
// (high speed gadget) both sit behind the VIA USB2 hub on the VL805, so the
// driver handles one or more hub levels (with split-transaction TT info for
// LS/FS devices behind a HS hub).
//
// Everything is polled from the main loop; there are no interrupts. Every
// wait has a timeout so a USB failure can never block the boot logo.
// Ctrl+Alt+Del on any keyboard calls pi_reboot().
//
// Written from the xHCI 1.2 spec, the USB 2.0 spec (ch. 9/11) and the HID 1.11
// spec. The PCIe bring-up sequence (register offsets, order, inbound/outbound
// windows, VL805 firmware-load mailbox tag) follows Linux pcie-brcmstb.c and
// Circle's bcmpciehostbridge.cpp (both GPL); no code was copied.
//
// Memory: all xHCI structures come from dma_pool in the ".dma" section, which
// mmu.c maps Normal non-cacheable, so no cache maintenance is needed. The
// PCIe inbound window maps bus address == ARM physical address for the low
// 4 GB (identity-mapped by the MMU too), so DMA addresses are plain pointers.

#include "usbhid.h"
#include "inputdev.h"
#include "usb_name.h"
#include "xhci_command.h"
#include <stdio.h>
#include "io.h"
#include "mb.h"
#include "kernel.h"
#include "dbg.h"
#if USE_PADS
#include "gamepad.h"         // pad decoding + mapping (agent F)
#include "hidrep.h"          // mouse report descriptors (agent G)
#include "hometap.h"
#include "hidkeys.h"
#include "os_settings.h"
#include "vinput.h"          // vinput_hw_mouse
#include "storage_int.h"     // st_log
#endif

#ifdef HOST
void usbhid_bt_keyboard(int dev,const uint8_t report[8]){(void)dev;(void)report;}
uint8_t usbhid_bt_keyboard_mods(int dev){(void)dev;return 0;}
int usbhid_home_taps(void){return 0;}
int usbhid_init(void) {
    USB_GUARD; return -1; }
int usbhid_poll(unsigned char *report) {
    USB_GUARD; (void)report; return 0; }
void usbhid_inject(const unsigned char *report) {
    USB_GUARD; (void)report; }
int usbhid_unread(void) {
    USB_GUARD; return 0; }
#else

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef unsigned long  u64;

// ---------------------------------------------------------------- helpers --
static inline void dsb(void) { __asm__ volatile("dsb sy" ::: "memory"); }
static void udelay(u32 us)
{
    uint64_t end = read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000;
    while (read_cntpct() < end) {}
}
static void mdelay(u32 ms) { udelay(ms * 1000); }
static inline u32 rd32(u64 a)        { return *(volatile u32 *)a; }
static inline void wr32(u64 a, u32 v) { *(volatile u32 *)a = v; }
static void zero(void *p, u32 n) { u8 *b = p; while (n--) *b++ = 0; }

// Bump allocator over a static DMA pool (never freed).
static u8 __attribute__((aligned(4096), section(".dma"))) dma_pool[256 * 1024];
static u32 dma_used;
static void *dma_alloc(u32 size, u32 align)
{
    u32 off = (dma_used + align - 1) & ~(align - 1);
    if (off + size > sizeof dma_pool) return 0;
    dma_used = off + size;
    zero(dma_pool + off, size);
    return dma_pool + off;
}
static inline u64 dma_addr(const void *p) { return (u64)p; }

// ------------------------------------------------------------------- PCIe --
#define PCIE_BASE            0xFD500000UL
#define PCIE_RC_CAP          0x00ac
#define PCIE_VENDOR_REG1     0x0188
#define PCIE_PRIV1_ID_VAL3   0x043c
#define PCIE_MISC_CTRL       0x4008
#define PCIE_WIN0_LO         0x400c
#define PCIE_WIN0_HI         0x4010
#define PCIE_BAR1_LO         0x402c
#define PCIE_BAR2_LO         0x4034
#define PCIE_BAR2_HI         0x4038
#define PCIE_BAR3_LO         0x403c
#define PCIE_STATUS          0x4068
#define PCIE_REVISION        0x406c
#define PCIE_WIN0_BASE_LIMIT 0x4070
#define PCIE_WIN0_BASE_HI    0x4080
#define PCIE_WIN0_LIMIT_HI   0x4084
#define PCIE_HARD_DEBUG      0x4204
#define PCIE_INTR2_CPU       0x4300
#define PCIE_EXT_CFG_DATA    0x8000
#define PCIE_EXT_CFG_INDEX   0x9000
#define PCIE_RGR1_SW_INIT_1  0x9210

#define XHCI_CPU_ADDR        0x600000000UL   // outbound window (CPU side)
#define XHCI_PCI_ADDR        0xF8000000UL    // ... and its PCIe bus address
#define XHCI_WIN_SIZE        0x4000000UL

static inline u32  pr(u32 off)        { return rd32(PCIE_BASE + off); }
static inline void pw(u32 off, u32 v) { wr32(PCIE_BASE + off, v); }

// Config space of bus 1 device 0 function 0 (the VL805).
static u32 cfg1_rd(u32 reg)        { pw(PCIE_EXT_CFG_INDEX, 1u << 20); return pr(PCIE_EXT_CFG_DATA + reg); }
static void cfg1_wr(u32 reg, u32 v) { pw(PCIE_EXT_CFG_INDEX, 1u << 20); pw(PCIE_EXT_CFG_DATA + reg, v); }

static int pcie_link_up(void) { return (pr(PCIE_STATUS) & 0x30) == 0x30; }

static int pcie_init(void)
{
    // Reset the bridge and assert PERST#, then release the bridge.
    pw(PCIE_RGR1_SW_INIT_1, pr(PCIE_RGR1_SW_INIT_1) | 0x2);
    pw(PCIE_RGR1_SW_INIT_1, pr(PCIE_RGR1_SW_INIT_1) | 0x1);
    udelay(200);
    pw(PCIE_RGR1_SW_INIT_1, pr(PCIE_RGR1_SW_INIT_1) & ~0x2u);
    pw(PCIE_HARD_DEBUG, pr(PCIE_HARD_DEBUG) & ~(1u << 27));   // SerDes on
    udelay(200);
    dbg_loghex("pcie: hw rev ", pr(PCIE_REVISION) & 0xffff);

    // SCB access, UR mode for config reads, 128-byte bursts; inbound window
    // (RC_BAR2) = PCIe 0..4 GB -> ARM 0..4 GB (size code 17 = 4 GB).
    u32 m = pr(PCIE_MISC_CTRL);
    m |= (1u << 12) | (1u << 13);
    m &= ~0x300000u;
    m = (m & ~0xf8000000u) | (17u << 27);                     // SCB0 size 4 GB
    pw(PCIE_MISC_CTRL, m);
    pw(PCIE_BAR2_LO, 0x0 | 17);
    pw(PCIE_BAR2_HI, 0);
    pw(PCIE_BAR1_LO, pr(PCIE_BAR1_LO) & ~0x1fu);              // disable BAR1
    pw(PCIE_BAR3_LO, pr(PCIE_BAR3_LO) & ~0x1fu);              // disable BAR3
    pw(PCIE_INTR2_CPU + 0x08, 0xffffffff);                    // clear irqs
    pw(PCIE_INTR2_CPU + 0x10, 0xffffffff);                    // mask irqs

    // Limit to gen 2 (LNKCAP.SLS and LNKCTL2.TLS).
    pw(PCIE_RC_CAP + 0x0c, (pr(PCIE_RC_CAP + 0x0c) & ~0xfu) | 2);
    pw(PCIE_RC_CAP + 0x30, (pr(PCIE_RC_CAP + 0x30) & ~0xfu) | 2);

    // Release PERST# and wait for the link (100 ms + up to 1 s).
    pw(PCIE_RGR1_SW_INIT_1, pr(PCIE_RGR1_SW_INIT_1) & ~0x1u);
    mdelay(100);
    uint64_t d = deadline_ms(1000);
    while (!pcie_link_up() && !expired(d)) mdelay(5);
    if (!pcie_link_up()) { dbg_loghex("pcie: LINK DOWN, status ", pr(PCIE_STATUS)); return -1; }
    if (!(pr(PCIE_STATUS) & 0x80)) { dbg_log("pcie: not in RC mode"); return -1; }

    // Outbound window: CPU 0x6_0000_0000 -> PCIe 0xF8000000, 64 MB.
    u64 cpu_mb = XHCI_CPU_ADDR >> 20, lim_mb = (XHCI_CPU_ADDR + XHCI_WIN_SIZE - 1) >> 20;
    pw(PCIE_WIN0_LO, (u32)XHCI_PCI_ADDR);
    pw(PCIE_WIN0_HI, 0);
    pw(PCIE_WIN0_BASE_LIMIT, (u32)(((lim_mb & 0xfff) << 20) | ((cpu_mb & 0xfff) << 4)));
    pw(PCIE_WIN0_BASE_HI,  (u32)(cpu_mb >> 12));
    pw(PCIE_WIN0_LIMIT_HI, (u32)(lim_mb >> 12));

    // Present the RC as a PCI-PCI bridge, little-endian BAR2, CLKREQ debug.
    pw(PCIE_PRIV1_ID_VAL3, (pr(PCIE_PRIV1_ID_VAL3) & ~0xffffffu) | 0x060400);
    pw(PCIE_VENDOR_REG1, pr(PCIE_VENDOR_REG1) & ~0xcu);
    pw(PCIE_HARD_DEBUG, pr(PCIE_HARD_DEBUG) | 0x2);

    u32 lnksta = pr(PCIE_RC_CAP + 0x10) >> 16;
    dbg_logdec("pcie: link up, gen ", lnksta & 0xf);

    // Root bridge (bus 0) config: buses 0->1, memory window, enable.
    if ((pr(0x08) >> 8) != 0x060400) { dbg_loghex("pcie: bad RC class ", pr(0x08)); return -1; }
    pw(0x0c, (pr(0x0c) & ~0xffu) | 16);                       // cache line 64 B
    pw(0x18, (pr(0x18) & 0xff000000u) | 0x010100);            // pri 0, sec 1, sub 1
    pw(0x20, ((XHCI_PCI_ADDR >> 16) << 16) | (XHCI_PCI_ADDR >> 16));  // mem base/limit
    pw(0x3c, (pr(0x3c) & 0xffff) | (1u << 16));               // bridge ctl: parity
    pw(PCIE_RC_CAP + 0x1c, pr(PCIE_RC_CAP + 0x1c) | 0x10);    // RTCTL.CRSSVE
    pw(0x04, (pr(0x04) & 0xffff0000u) | 0x146);               // mem|master|parity|serr
    return 0;
}

// Ask the VideoCore to (re)load the VL805 firmware after the PCIe reset.
static int notify_xhci_reset(void)
{
    mbox[0] = 7 * 4;
    mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00030058;        // NOTIFY_XHCI_RESET
    mbox[3] = 4;
    mbox[4] = 0;
    mbox[5] = 1u << 20;          // bus 1, slot 0, func 0
    mbox[6] = MBOX_TAG_LAST;
    return mbox_call(MBOX_CH_PROP) ? 0 : -1;
}

static int pcie_enable_xhci(void)
{
    u32 id = cfg1_rd(0x00);
    dbg_loghex("pcie: dev id ", id);
    if (id == 0xffffffff || id == 0) return -1;
    u32 cls = cfg1_rd(0x08) >> 8;
    if (cls != 0x0c0330) { dbg_loghex("pcie: not xHCI, class ", cls); return -1; }
    cfg1_wr(0x0c, (cfg1_rd(0x0c) & ~0xffu) | 16);
    cfg1_wr(0x10, (u32)XHCI_PCI_ADDR | 0x4);                  // BAR0, 64-bit mem
    cfg1_wr(0x14, 0);
    cfg1_wr(0x04, (cfg1_rd(0x04) & 0xffff0000u) | 0x146);
    return 0;
}

// ------------------------------------------------------------------- xHCI --
#define XB XHCI_CPU_ADDR
static u64 op_base, rt_base, db_base;
static u32 ctx_sz;               // 32 or 64 bytes
static u32 max_ports, max_slots;

#define USBCMD   0x00
#define USBSTS   0x04
#define CRCR     0x18
#define DCBAAP   0x30
#define CONFIG   0x38
#define PORTSC(n) (0x400 + 0x10 * ((n) - 1))

static inline u32 op_rd(u32 r)        { return rd32(op_base + r); }
static inline void op_wr(u32 r, u32 v) { wr32(op_base + r, v); }
static void op_wr64(u32 r, u64 v)      { wr32(op_base + r, (u32)v); wr32(op_base + r + 4, (u32)(v >> 32)); }

typedef struct { volatile u32 d[4]; } trb_t;

// TRB types
#define TRB_NORMAL     1
#define TRB_SETUP      2
#define TRB_DATA       3
#define TRB_STATUS     4
#define TRB_LINK       6
#define TRB_ENABLE_SLOT 9
#define TRB_ADDRESS_DEV 11
#define TRB_CONFIG_EP  12
#define TRB_EVAL_CTX   13
#define TRB_DISABLE_SLOT 10
#define TRB_RESET_EP   14
#define TRB_SET_DEQ    16
#define TRB_EV_XFER    32
#define TRB_EV_CMD     33
#define TRB_TYPE(t)    (((t) >> 10) & 0x3f)

// A producer ring (command ring or transfer ring) with a link TRB at the end.
#define RING_N 32
typedef struct { trb_t *t; u32 enq; u32 pcs; } ring_t;

static int ring_init(ring_t *r)
{
    // Reuse the ring memory of a freed device entry (hot-plug), else allocate.
    if (r->t) zero((void *)r->t, RING_N * sizeof(trb_t));
    else r->t = dma_alloc(RING_N * sizeof(trb_t), 64);
    if (!r->t) return -1;
    r->enq = 0; r->pcs = 1;
    trb_t *l = &r->t[RING_N - 1];
    l->d[0] = (u32)dma_addr(r->t); l->d[1] = (u32)(dma_addr(r->t) >> 32);
    l->d[2] = 0;
    l->d[3] = (TRB_LINK << 10) | (1u << 1);                    // toggle cycle
    return 0;
}
// Queue one TRB (cycle bit is filled in); returns its address.
static trb_t *ring_push(ring_t *r, u32 d0, u32 d1, u32 d2, u32 d3)
{
    trb_t *t = &r->t[r->enq];
    t->d[0] = d0; t->d[1] = d1; t->d[2] = d2;
    dsb();
    t->d[3] = (d3 & ~1u) | r->pcs;
    if (++r->enq == RING_N - 1) {                              // hand over link
        trb_t *l = &r->t[RING_N - 1];
        l->d[3] = (l->d[3] & ~1u) | r->pcs;
        r->enq = 0;
        r->pcs ^= 1;
    }
    return t;
}

static ring_t cmd_ring;
static trb_t *ev_ring;           // single-segment event ring
#define EV_N 64
static u32 ev_deq, ev_ccs;
static u64 *dcbaa;

static void doorbell(u32 slot, u32 target) { dsb(); wr32(db_base + 4 * slot, target); }

// ---- devices ----
#define MAX_DEV 12
#define KBD_Q   8                // interrupt TRBs kept queued per keyboard
typedef struct {
    u32 slot, speed, port, route, depth;     // port = root-hub port number
    u32 tt_slot, tt_port;                     // split-transaction TT (LS/FS behind HS hub)
    u8 *in_ctx, *out_ctx;
    ring_t ep0;
    u32 mps0;
    // keyboard state (if kbd)
    int kbd, kbd_block, mouse_block;
    struct hometap tap;                       // the GUI key as Home, clean taps only (hometap.h)
    uint8_t raw[8];                           // the last report as the keyboard sent it
    uint16_t vid,pid;
    uint32_t input_kbd,input_mouse;
    char input_kbd_key[64],input_mouse_key[64];
    u32 kbd_dci;
    ring_t kring;
    u8 *kbuf;                                 // RING_N * 8 bytes
    u8 report[8];
    int fresh;
    u32 halted;                               // DCIs whose interrupt IN endpoint halted (recovered from usbhid_poll)
#if USE_PADS
    // gamepad interface (gamepad.c decodes)
    int pad, pad_slot;
    u32 pad_dci, pad_out_dci, pad_mps;
    ring_t pring, poring;
    u8 *pbuf;                                 // RING_N * 64 bytes
    u8 *obuf;                                 // 64 bytes
    int out_busy;
    uint64_t out_t;
    // mouse interface (hidrep.c layout -> vinput_hw_mouse), agent G
    int mouse;
    u32 mouse_dci, mouse_mps, mouse_btn;
    ring_t mring;
    u8 *mbuf;                                 // RING_N * 64 bytes
    struct hid_mouse ml;
    // consumer / system-control keys (hidkeys.h): the house key, volume,
    // transport, power. Never in the boot report: they come under their own
    // report ID on the mouse interface (mkeys), or on an interface of their
    // own (xkeys and its endpoint).
    struct hidkeys mkeys, xkeys;
    u32 mk_down, xk_down, keys_down;          // per layout, and what hidkeys_report last heard
    int xk;
    u32 x_dci, x_mps;
    ring_t xring;
    u8 *xbuf;                                 // RING_N * 64 bytes
    // hub status-change endpoint (hot-plug)
    int hub;
    u32 hub_ports, hub_dci, hub_change;
    ring_t hring;
    u8 *hbuf;                                 // RING_N * 8 bytes
#endif
} dev_t;
static dev_t devs[MAX_DEV],bt_keyboards[8];
static int ndev, nkbd;
static int usb_ok;

static uint32_t registry_usb(dev_t *dv,int kind,unsigned iface)
{
    char key[64],name[64];
    snprintf(key,sizeof key,"usb:%u:%05x:%04x:%04x:%u:%d",dv->port,dv->route,dv->vid,dv->pid,iface,kind);
    snprintf(name,sizeof name,"USB %s (%04x:%04x)",kind==IDEV_KEYBOARD?"keyboard":kind==IDEV_MOUSE?"mouse":"controller",dv->vid,dv->pid);
    snprintf(kind==IDEV_KEYBOARD?dv->input_kbd_key:dv->input_mouse_key,64,"%s",key);
    return inputdev_connect(key,kind,IDEV_USB,(int)(dv-devs),dv->vid,dv->pid,name,1);
}

// Results of the last command / control transfer completion.
static struct xhci_command_wait cmd_wait;
#define cmd_slot (cmd_wait.slot)
static volatile u32 xfer_done, xfer_cc, xfer_len_left;
static u32 xfer_wait_slot;

static void handle_kbd_report(dev_t *dv, const u8 *r);
#if USE_PADS
static int ep_other(dev_t *dv, u32 ep, u32 cc, trb_t *e);
#endif
static int msc_ev(u32 slot, u32 ep, trb_t *e);     // usbmsc_hc.inc (agent E)

// An interrupt IN endpoint that reports Babble (3), USB Transaction Error (4)
// or Stall (6) is Halted: the xHC ignores its doorbell until a Reset
// Endpoint + Set TR Dequeue Pointer. Before this, one bad transfer (a KVM
// re-plugging its gadget, a flaky cable) silently killed that keyboard / pad
// for good. Mark it here; ep_recover() runs from usbhid_poll (commands can't
// be issued from inside event processing).
static void put_hex(char *o, u32 v, int nd);
static u32 ep_halts;
static int ep_halt_cc(dev_t *dv, u32 dci, u32 cc)
{
    if (cc != 3 && cc != 4 && cc != 6) return 0;
    if (!(dv->halted & (1u << dci))) {
        dv->halted |= 1u << dci;
        if (ep_halts++ < 8) {
            char m[40] = "usb: slot xx ep xx halted cc xx";
            put_hex(m + 10, dv->slot, 2); put_hex(m + 16, dci, 2); put_hex(m + 29, cc, 2);
            dbg_log(m);
        }
    }
    return 1;
}

static void ev_process(trb_t *e)
{
    u32 type = TRB_TYPE(e->d[3]);
    if (type == TRB_EV_CMD) {
        u64 pointer=(u64)e->d[0]|((u64)e->d[1]<<32);
        xhci_command_complete(&cmd_wait,pointer,e->d[2]>>24,e->d[3]>>24);
    } else if (type == TRB_EV_XFER) {
        u32 slot = e->d[3] >> 24, ep = (e->d[3] >> 16) & 0x1f;
        u32 cc = e->d[2] >> 24;
        if (ep != 1 && msc_ev(slot, ep, e)) return;    // mass-storage bulk endpoints
        if (ep == 1) {
            if (slot == xfer_wait_slot) { xfer_cc = cc; xfer_len_left = e->d[2] & 0xffffff; xfer_done = 1; }
            return;
        }
        for (int i = 0; i < ndev; i++) {
            dev_t *dv = &devs[i];
#if USE_PADS
            if (dv->slot == slot && ep_other(dv, ep, cc, e)) continue;
#endif
            if (dv->slot != slot || !dv->kbd || ep != dv->kbd_dci) continue;
            if (ep_halt_cc(dv, ep, cc)) continue;              // recovered in usbhid_poll
            u64 p = (u64)e->d[0] | ((u64)e->d[1] << 32);
            u32 idx = (u32)((p - dma_addr(dv->kring.t)) / sizeof(trb_t));
            if (idx < RING_N && (cc == 1 || cc == 13)) handle_kbd_report(dv, dv->kbuf + idx * 8);
            // re-queue one TRB to replace the completed one
            u32 k = dv->kring.enq;
            u64 b = dma_addr(dv->kbuf + k * 8);
            ring_push(&dv->kring, (u32)b, (u32)(b >> 32), 8,
                      (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));   // IOC, ISP
            doorbell(dv->slot, dv->kbd_dci);
        }
    }
    // port-status-change and other events: ignored (we poll PORTSC)
}

// Drain all pending events.
static void ev_poll(void)
{
    int n = 0;
    while (n < EV_N) {
        trb_t *e = &ev_ring[ev_deq];
        if ((e->d[3] & 1) != ev_ccs) break;
        dsb(); // acquire DMA payload only after observing controller ownership
        // Consume the event before handling it: a handler may poll again
        // (Ctrl+Alt+Del -> pi_reboot -> flush of queued key writes).
        trb_t ev = *e;
        if (++ev_deq == EV_N) { ev_deq = 0; ev_ccs ^= 1; }
        ev_process(&ev);
        n++;
    }
    if (n) {
        u64 a = dma_addr(&ev_ring[ev_deq]) | (1u << 3);        // EHB clear
        wr32(rt_base + 0x20 + 0x18, (u32)a);
        wr32(rt_base + 0x20 + 0x1c, (u32)(a >> 32));
    }
}

static int cmd(u32 d0, u32 d1, u32 d2, u32 d3, u32 ms)
{
    u64 pointer=dma_addr(&cmd_ring.t[cmd_ring.enq]);
    int begin=xhci_command_begin(&cmd_wait,pointer);
    if(begin) return begin; // nested wait or a ring still owned after timeout
    ring_push(&cmd_ring, d0, d1, d2, d3);
    doorbell(0, 0);
    uint64_t d = deadline_ms(ms);
    while (!cmd_wait.done) {
        ev_poll();
        if(cmd_wait.done) break;
        if(expired(d)) {
            xhci_command_timeout(&cmd_wait);
            char context[76];
            snprintf(context,sizeof context,"xhci: timeout type %u trb %08x:%08x",TRB_TYPE(d3),(u32)(pointer>>32),(u32)pointer);
            dbg_log(context);
            dbg_loghex("xhci: USBSTS ",op_rd(USBSTS));
            dbg_loghex("xhci: CRCR low ",op_rd(CRCR));
            dbg_loghex("xhci: event head ",ev_ring[ev_deq].d[3]);
            dbg_logdec("xhci: unmatched command events ",cmd_wait.unmatched);
            return -1;
        }
    }
    return xhci_command_result(&cmd_wait);
}

// ---- contexts ----
static inline volatile u32 *ictl(dev_t *dv)          { return (volatile u32 *)dv->in_ctx; }
static inline volatile u32 *islot(dev_t *dv)         { return (volatile u32 *)(dv->in_ctx + ctx_sz); }
static inline volatile u32 *iep(dev_t *dv, u32 dci)  { return (volatile u32 *)(dv->in_ctx + ctx_sz * (dci + 1)); }
static inline volatile u32 *oslot(dev_t *dv)         { return (volatile u32 *)dv->out_ctx; }

static void clear_in(dev_t *dv) { zero(dv->in_ctx, ctx_sz * 33); }

// ---- control transfers on EP0 ----
static int control_timed(dev_t *dv, u8 rt, u8 req, u16 val, u16 idx, u16 len, void *buf, u32 ms)
{
    u64 b = dma_addr(buf);
    u32 trt = len == 0 ? 0 : (rt & 0x80) ? 3 : 2;
    ring_push(&dv->ep0, rt | (req << 8) | ((u32)val << 16), idx | ((u32)len << 16), 8,
              (TRB_SETUP << 10) | (1u << 6) | (trt << 16));          // IDT
    if (len)
        ring_push(&dv->ep0, (u32)b, (u32)(b >> 32), len,
                  (TRB_DATA << 10) | ((rt & 0x80) ? (1u << 16) : 0));
    u32 sdir = (len == 0 || !(rt & 0x80)) ? (1u << 16) : 0;          // status: opposite
    ring_push(&dv->ep0, 0, 0, 0, (TRB_STATUS << 10) | sdir | (1u << 5));   // IOC
    xfer_done = 0; xfer_wait_slot = dv->slot;
    doorbell(dv->slot, 1);
    uint64_t d = deadline_ms(ms);
    while (!xfer_done) { ev_poll(); if (expired(d)) return -1; }
    return (xfer_cc == 1 || xfer_cc == 13) ? 0 : -(int)xfer_cc - 100;
}

static int control(dev_t *dv, u8 rt, u8 req, u16 val, u16 idx, u16 len, void *buf)
{
    return control_timed(dv, rt, req, val, idx, len, buf, 500);
}

static u8 *ctl_buf;              // 512-byte DMA buffer for descriptors

// A slow optional read must not own the shared descriptor buffer after
// timeout. The slot has its own DMA storage until it is disabled.
static u8 __attribute__((aligned(64), section(".dma"))) string_buf[MAX_DEV][256];

// Some receivers stall an earlier HID request (seen on 046d:c52b).
// The next SETUP clears the device-side stall on EP0, but the host
// controller needs a reset and a dequeue pointer past the failed TD.
static int prepare_strings(dev_t *dv)
{
    volatile u32 *ep0 = (volatile u32 *)(dv->out_ctx + ctx_sz);
    if ((ep0[0] & 7u) != 2) return 0; // xHCI endpoint state 2 = Halted
    u32 target = (1u << 16) | (dv->slot << 24);
    if (cmd(0, 0, 0, (TRB_RESET_EP << 10) | target, 200)) return -1;
    u64 next = dma_addr(&dv->ep0.t[dv->ep0.enq]) | dv->ep0.pcs;
    return cmd((u32)next, (u32)(next >> 32), 0, (TRB_SET_DEQ << 10) | target, 200);
}

static const u8 *read_string(void *ctx, u8 index, u16 lang)
{
    dev_t *dv = ctx;
    u8 *buf = string_buf[dv - devs];
    if (!index && prepare_strings(dv)) return 0;
    zero(buf, 256);
    if (control_timed(dv, 0x80, 6, 0x0300 | index, lang, 255, buf, 50)) return 0;
    return buf;
}

// ---- device enumeration ----
static const char *spd_name(u32 s)
{
    switch (s) { case 1: return "FS"; case 2: return "LS"; case 3: return "HS"; case 4: return "SS"; }
    return "??";
}

static void put_hex(char *o, u32 v, int nd) { for (int i = nd - 1; i >= 0; i--) { u32 x = v & 0xf; o[i] = (char)(x < 10 ? '0' + x : 'a' + x - 10); v >>= 4; } }
#include "usbmsc_hc.inc"     // USB mass storage, xHCI side (agent E): msc_probe/msc_ev/msc_detach

static int enumerate(u32 port, u32 route, u32 depth, u32 speed, u32 tt_slot, u32 tt_port);
#if USE_PADS
static void try_pad(dev_t *dv, u32 vid, u32 pid, u32 ifn, u32 cls, u32 sub, u32 pro, u32 rlen, const u8 *ein, const u8 *eout);
static void setup_mouse(dev_t *dv, u32 ifn, u32 sub, u32 rlen, const u8 *ein);
static void setup_keys(dev_t *dv, u32 ifn, u32 rlen, const u8 *ein);
static u32 ep_interval(dev_t *dv, u32 bint);
#endif

static int setup_keyboard(dev_t *dv, u32 iface, u32 sub, const u8 *epd)
{
    u32 epaddr = epd[2], mps = epd[4] | (epd[5] << 8), bint = epd[6];
    u32 dci = (epaddr & 0xf) * 2 + 1;
    u32 interval;
    if (dv->speed >= 3) interval = bint ? bint - 1 : 0;                  // 2^(n-1) uframes
    else { interval = 3; while ((1u << (interval + 1)) <= bint * 8 && interval < 10) interval++; }
    if (ring_init(&dv->kring)) return -1;
    if (!dv->kbuf) dv->kbuf = dma_alloc(RING_N * 8, 64);
    if (!dv->kbuf) return -1;

    clear_in(dv);
    ictl(dv)[1] = 1u | (1u << dci);                                      // A0 + ep
    for (int i = 0; i < 4; i++) islot(dv)[i] = oslot(dv)[i];
    {   // context entries: the highest DCI in use (another interface may already have a higher one)
        u32 ent = (oslot(dv)[0] >> 27) & 0x1f;
        if (dci > ent) ent = dci;
        islot(dv)[0] = (islot(dv)[0] & ~(0x1fu << 27)) | (ent << 27);
    }
    islot(dv)[3] = 0;
    volatile u32 *e = iep(dv, dci);
    e[0] = interval << 16;
    e[1] = (3u << 1) | (7u << 3) | ((mps & 0x7ff) << 16) | (((mps >> 11) & 3) << 8);
    u64 tr = dma_addr(dv->kring.t) | 1;
    e[2] = (u32)tr; e[3] = (u32)(tr >> 32);
    e[4] = (mps & 0x7ff) | ((mps & 0x7ff) << 16);
    int r = cmd((u32)dma_addr(dv->in_ctx), (u32)(dma_addr(dv->in_ctx) >> 32), 0,
                (TRB_CONFIG_EP << 10) | (dv->slot << 24), 500);
    if (r) { dbg_logdec("kbd: configure ep failed ", r); return -1; }

    if (sub == 1) control(dv, 0x21, 0x0B, 0, (u16)iface, 0, 0);      // SET_PROTOCOL boot
    control(dv, 0x21, 0x0A, 0, (u16)iface, 0, 0);                     // SET_IDLE 0 (may stall)

    dv->kbd = 1; dv->kbd_dci = dci;
    dv->input_kbd=registry_usb(dv,IDEV_KEYBOARD,iface);
    for (int i = 0; i < KBD_Q; i++) {
        u32 k = dv->kring.enq;
        u64 b = dma_addr(dv->kbuf + k * 8);
        ring_push(&dv->kring, (u32)b, (u32)(b >> 32), 8, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    }
    doorbell(dv->slot, dci);
    nkbd++;
    char m[40] = "kbd: slot xx ep xx ready";
    put_hex(m + 10, dv->slot, 2); put_hex(m + 16, epaddr, 2);
    dbg_log(m);
    return 0;
}

static int hub_port_status(dev_t *h, u32 p, u32 *st)
{
    if (control(h, 0xA3, 0, 0, (u16)p, 4, ctl_buf)) return -1;
    *st = ctl_buf[0] | (ctl_buf[1] << 8) | (ctl_buf[2] << 16) | (ctl_buf[3] << 24);
    return 0;
}

static void hub_port_attach(dev_t *h, u32 p);

#if USE_PADS
static int setup_hub(dev_t *h, const u8 *hep)
#else
static int setup_hub(dev_t *h)
#endif
{
    if (control(h, 0xA0, 6, 0x2900, 0, 9, ctl_buf)) { dbg_log("hub: no descriptor"); return -1; }
    u32 nports = ctl_buf[2], chars = ctl_buf[3] | (ctl_buf[4] << 8), pgood = ctl_buf[5] * 2;
    dbg_logdec("hub: ports ", nports);

    // Tell the xHC this slot is a hub (needed for split transactions).
    clear_in(h);
    ictl(h)[1] = 1;                                                     // A0
    for (int i = 0; i < 4; i++) islot(h)[i] = oslot(h)[i];
    islot(h)[0] |= 1u << 26;                                           // Hub
    islot(h)[1] = (islot(h)[1] & 0x00ffffff) | (nports << 24);
    if (h->speed == 3) islot(h)[2] = (islot(h)[2] & ~(3u << 16)) | (((chars >> 5) & 3) << 16);   // TTT
    islot(h)[3] = 0;
#if USE_PADS
    // Status-change interrupt endpoint: one bit per port that changed
    // (hot-plug). Configured in the same command as the hub flag.
    if (hep && !ring_init(&h->hring) && (h->hbuf || (h->hbuf = dma_alloc(RING_N * 8, 64)))) {
        u32 dci = (hep[2] & 0xf) * 2 + 1, mps = hep[4] | (hep[5] << 8);
        ictl(h)[1] |= 1u << dci;
        islot(h)[0] = (islot(h)[0] & ~(0x1fu << 27)) | (dci << 27);
        volatile u32 *e = iep(h, dci);
        e[0] = ep_interval(h, hep[6]) << 16;
        e[1] = (3u << 1) | (7u << 3) | ((mps & 0x7ff) << 16);
        u64 tr = dma_addr(h->hring.t) | 1;
        e[2] = (u32)tr; e[3] = (u32)(tr >> 32);
        e[4] = 8 | (8u << 16);
        h->hub_dci = dci;
    }
    h->hub_ports = nports;
#endif
    int r = cmd((u32)dma_addr(h->in_ctx), (u32)(dma_addr(h->in_ctx) >> 32), 0,
                (TRB_CONFIG_EP << 10) | (h->slot << 24), 500);
    if (r) dbg_logdec("hub: config slot failed ", r);
#if USE_PADS
    if (!r && h->hub_dci) {
        h->hub = 1;
        for (int i = 0; i < 4; i++) {
            u64 b = dma_addr(h->hbuf + h->hring.enq * 8);
            ring_push(&h->hring, (u32)b, (u32)(b >> 32), 8, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
        }
        doorbell(h->slot, h->hub_dci);
    }
#endif

    for (u32 p = 1; p <= nports; p++) control(h, 0x23, 3, 8, (u16)p, 0, 0);   // PORT_POWER
    mdelay(pgood < 100 ? 100 : pgood);
    mdelay(400);                                                        // let devices attach

    for (u32 p = 1; p <= nports && p <= 15; p++) hub_port_attach(h, p);
    return 0;
}

// Reset and enumerate whatever is connected to port p of hub h.
static void hub_port_attach(dev_t *h, u32 p)
{
    u32 st;
    if (hub_port_status(h, p, &st) || !(st & 1)) return;                // not connected
    control(h, 0x23, 3, 4, (u16)p, 0, 0);                               // PORT_RESET
    uint64_t d = deadline_ms(500);
    do { mdelay(10); if (hub_port_status(h, p, &st)) break; } while (!(st & (1u << 20)) && !expired(d));
    control(h, 0x23, 1, 20, (u16)p, 0, 0);                              // clear C_PORT_RESET
    control(h, 0x23, 1, 16, (u16)p, 0, 0);                              // clear C_PORT_CONNECTION
    if (!(st & 2)) { dbg_logdec("hub: port not enabled ", p); return; }
    mdelay(20);
    u32 spd = (st & (1u << 9)) ? 2 : (st & (1u << 10)) ? 3 : 1;
    u32 tts = h->tt_slot, ttp = h->tt_port;
    if (h->speed == 3 && spd < 3) { tts = h->slot; ttp = p; }
    u32 route = h->route | (p << (4 * h->depth));
    enumerate(h->port, route, h->depth + 1, spd, tts, ttp);
}

static int enumerate(u32 port, u32 route, u32 depth, u32 speed, u32 tt_slot, u32 tt_port)
{
    if (depth > 4) return -1;
    int di = ndev;
#if USE_PADS
    for (int k = 0; k < ndev; k++) if (!devs[k].slot) { di = k; break; }   // freed by unplug
#endif
    if (di >= MAX_DEV) return -1;
    int enable_result=cmd(0,0,0,TRB_ENABLE_SLOT<<10,500);
    if(enable_result){
        // Keep timeout(-1) distinct from the controller completion(-CC-100).
        // Do not retry a timed-out command here: its ring remains poisoned.
        dbg_logdec("usb: enable slot failed ",enable_result);
        char context[72];snprintf(context,sizeof context,"usb: port %u route %05x speed %u depth %u",port,route,speed,depth);dbg_log(context);
        return -1;
    }
    dev_t *dv = &devs[di];
#if USE_PADS
    dev_t keep = *dv;                                                   // DMA buffers to reuse
    zero(dv, sizeof *dv);
    dv->in_ctx = keep.in_ctx; dv->out_ctx = keep.out_ctx; dv->ep0.t = keep.ep0.t;
    dv->kring.t = keep.kring.t; dv->kbuf = keep.kbuf;
    dv->pring.t = keep.pring.t; dv->poring.t = keep.poring.t; dv->pbuf = keep.pbuf; dv->obuf = keep.obuf;
    dv->hring.t = keep.hring.t; dv->hbuf = keep.hbuf;
    dv->xring.t = keep.xring.t; dv->xbuf = keep.xbuf;
#else
    zero(dv, sizeof *dv);
#endif
    dv->slot = cmd_slot; dv->speed = speed; dv->port = port; dv->route = route; dv->depth = depth;
    dv->tt_slot = tt_slot; dv->tt_port = tt_port;
    if (!dv->in_ctx) dv->in_ctx = dma_alloc(ctx_sz * 33, 64);
    if (!dv->out_ctx) dv->out_ctx = dma_alloc(ctx_sz * 32, 64);
    else zero(dv->out_ctx, ctx_sz * 32);
    if (!dv->in_ctx || !dv->out_ctx || ring_init(&dv->ep0)) return -1;
    if (dv->slot >= max_slots + 1) return -1;
    dcbaa[dv->slot] = dma_addr(dv->out_ctx);
    if (di == ndev) ndev++;

    dv->mps0 = speed == 4 ? 512 : speed == 3 ? 64 : 8;
    clear_in(dv);
    ictl(dv)[1] = 0x3;                                                  // A0 | A1
    islot(dv)[0] = (route & 0xfffff) | (speed << 20) | (1u << 27);
    islot(dv)[1] = port << 16;
    islot(dv)[2] = tt_slot | (tt_port << 8);
    volatile u32 *e = iep(dv, 1);
    e[1] = (3u << 1) | (4u << 3) | (dv->mps0 << 16);
    u64 tr = dma_addr(dv->ep0.t) | 1;
    e[2] = (u32)tr; e[3] = (u32)(tr >> 32);
    e[4] = 8;
    int r = cmd((u32)dma_addr(dv->in_ctx), (u32)(dma_addr(dv->in_ctx) >> 32), 0,
                (TRB_ADDRESS_DEV << 10) | (dv->slot << 24), 1000);
    if (r) { dbg_logdec("usb: address device failed ", r); return -1; }
    mdelay(5);

    if (control(dv, 0x80, 6, 0x0100, 0, 8, ctl_buf)) { dbg_log("usb: no device descriptor"); return -1; }
    u32 mps = ctl_buf[7];
    if (speed <= 2 && mps && mps != dv->mps0) {                        // fix EP0 MPS (FS)
        dv->mps0 = mps;
        clear_in(dv);
        ictl(dv)[1] = 0x2;                                              // A1
        e = iep(dv, 1);
        e[1] = (3u << 1) | (4u << 3) | (mps << 16);
        e[2] = (u32)tr; e[3] = (u32)(tr >> 32); e[4] = 8;
        cmd((u32)dma_addr(dv->in_ctx), (u32)(dma_addr(dv->in_ctx) >> 32), 0,
            (TRB_EVAL_CTX << 10) | (dv->slot << 24), 500);
    }
    if (control(dv, 0x80, 6, 0x0100, 0, 18, ctl_buf)) return -1;
    u32 dclass = ctl_buf[4];
    u8 manufacturer = ctl_buf[14], product = ctl_buf[15];
    dv->vid=ctl_buf[8]|(ctl_buf[9]<<8);dv->pid=ctl_buf[10]|(ctl_buf[11]<<8);
    u32 vid = ctl_buf[8] | (ctl_buf[9] << 8), pid = ctl_buf[10] | (ctl_buf[11] << 8);
    {
        char m[48] = "usb: slot xx XX vvvv:pppp cls xx rt xxxxx";
        put_hex(m + 10, dv->slot, 2);
        const char *s = spd_name(speed); m[13] = s[0]; m[14] = s[1];
        put_hex(m + 16, vid, 4); put_hex(m + 21, pid, 4);
        put_hex(m + 30, dclass, 2); put_hex(m + 36, route, 5);
        dbg_log(m);
    }

    // Configuration descriptor (whole thing, up to 512 bytes).
    if (control(dv, 0x80, 6, 0x0200, 0, 9, ctl_buf)) return -1;
    u32 total = ctl_buf[2] | (ctl_buf[3] << 8);
    if (total > 512) total = 512;
    if (control(dv, 0x80, 6, 0x0200, 0, (u16)total, ctl_buf)) return -1;
    u32 cfgval = ctl_buf[5];
    u8 cfg[512];
    for (u32 i = 0; i < total; i++) cfg[i] = ctl_buf[i];
    if (control(dv, 0x00, 9, (u16)cfgval, 0, 0, 0)) { dbg_log("usb: set config failed"); return -1; }
    if (dclass != 9) msc_probe(dv, cfg, total, vid, pid);             // USB mass storage (agent E)

#if USE_PADS
    if (dclass == 9) {                                                  // hub + its status-change ep
        const u8 *hep = 0;
        for (u32 j = 0; j + 2 <= total && cfg[j] >= 2; j += cfg[j])
            if (cfg[j + 1] == 5 && cfg[j] >= 7 && (cfg[j + 2] & 0x80) && (cfg[j + 3] & 3) == 3) { hep = &cfg[j]; break; }
        return setup_hub(dv, hep);
    }
    // Interfaces (alternate setting 0): a HID boot keyboard (class 3,
    // protocol 1) and/or a gamepad (gamepad.c decides), each with its
    // interrupt IN (and for pads the optional interrupt OUT) endpoint.
    int kbd_done = 0;
    for (u32 i = 0; i + 2 <= total && cfg[i] >= 2; i += cfg[i]) {
        if (cfg[i + 1] != 4 || cfg[i] < 9 || cfg[i + 3] != 0) continue;
        u32 ifn = cfg[i + 2], cls = cfg[i + 5], sub = cfg[i + 6], pro = cfg[i + 7];
        const u8 *ein = 0, *eout = 0;
        u32 rlen = 0;
        for (u32 j = i + cfg[i]; j + 2 <= total && cfg[j] >= 2 && cfg[j + 1] != 4; j += cfg[j]) {
            if (cfg[j + 1] == 0x21 && cfg[j] >= 9) rlen = cfg[j + 7] | (cfg[j + 8] << 8);   // HID: report desc length
            if (cfg[j + 1] == 5 && cfg[j] >= 7 && (cfg[j + 3] & 3) == 3) {
                if (cfg[j + 2] & 0x80) { if (!ein) ein = &cfg[j]; }
                else if (!eout) eout = &cfg[j];
            }
        }
        if (!ein) continue;
        if (cls == 3 && pro == 1 && !kbd_done) { setup_keyboard(dv, ifn, sub, ein); kbd_done = 1; }
        else if (cls == 3 && pro == 2 && !dv->mouse) setup_mouse(dv, ifn, sub, rlen, ein);
        else {
            int had_pad = dv->pad, had_mouse = dv->mouse;
            if (!dv->pad) try_pad(dv, vid, pid, ifn, cls, sub, pro, rlen, ein, eout);
            if (cls == 3 && !dv->pad && !dv->mouse) setup_mouse(dv, ifn, sub, rlen, ein);   // a report-protocol-only mouse
            // Still nobody's: a keyboard's or receiver's second interface, if it has the
            // consumer / system-control keys (the house key lives here).
            if (cls == 3 && dv->pad == had_pad && dv->mouse == had_mouse) setup_keys(dv, ifn, rlen, ein);
        }
    }
#else
    if (dclass == 9) return setup_hub(dv);

    // Find a HID keyboard interface (class 3, protocol 1) + its interrupt IN ep.
    u32 i = 0, cur_if = 0xff, cur_sub = 0, want = 0;
    while (i + 2 <= total && cfg[i] >= 2) {
        u8 len = cfg[i], typ = cfg[i + 1];
        if (typ == 4 && len >= 9) {                                   // interface
            cur_if = cfg[i + 2]; cur_sub = cfg[i + 6];
            want = (cfg[i + 5] == 3 && cfg[i + 7] == 1);
        } else if (typ == 5 && len >= 7 && want && (cfg[i + 2] & 0x80) && (cfg[i + 3] & 3) == 3) {
            setup_keyboard(dv, cur_if, cur_sub, &cfg[i]);
            break;                                                     // one kbd per device
        }
        i += len;
    }
#endif
    // All required setup and interrupt queues are live before asking for
    // optional strings. Composite devices share one probe, not an identity.
    uint32_t pad_id = 0;
#if USE_PADS
    if (dv->pad) pad_id = inputdev_pad_id(dv->pad_slot);
#endif
    if (dv->input_kbd || dv->input_mouse || pad_id) {
        char label[64];
        usb_input_label(label, manufacturer, product, read_string, dv);
        if (label[0]) {
            if (dv->input_kbd) inputdev_set_name(dv->input_kbd, label);
            if (dv->input_mouse) inputdev_set_name(dv->input_mouse, label);
            if (pad_id) inputdev_set_name(pad_id, label);
        }
    }
    return 0;
}

// ----------------------------------------------------------- keyboards --
static u8 merged[8];
static int merged_fresh;
static u8 inj[8];            // keys held by remote input injection (usbhid_inject)
// Keys (and modifiers) pressed at any point since the last usbhid_poll().
// A tap whose press and release both land between two polls would otherwise
// vanish; this makes it show up as held for exactly one poll.
static u8 tapped_mod;
static u8 tapped[6];
static int ntapped;

static void note_taps(const u8 *r)
{
    tapped_mod |= r[0];
    for (int i = 2; i < 8; i++) {
        u8 c = r[i];
        if (c < 4) continue;                     // 0 = none, 1-3 = error codes
        int seen = 0;
        for (int j = 0; j < ntapped; j++) if (tapped[j] == c) seen = 1;
        if (!seen && ntapped < 6) tapped[ntapped++] = c;
    }
}

static void remerge(void);

static uint32_t kbd_reports;                   // a count only (never what was typed)
static int last_dev, last_kind;                // input_last_device()
extern void inputhint_note(int device, int pad_kind, int swapped) __attribute__((weak));   // HNT1 (inputhint.c)
// xHCI events can be consumed by a core-0 disk transfer. UI/reboot hotkeys
// are handed back to the foreground, never executed under L_USB/L_FS.
static volatile uint32_t hotkey_actions;
// Ctrl+Alt+Del: the save-first restart (safestop.h); pressed again while that
// is under way, the reset happens at once.
extern void safestop_request_stop(int how, int flags) __attribute__((weak));
static void stop_hotkey(void)
{
    if (safestop_request_stop) safestop_request_stop(1 /* SAFESTOP_RESTART */, 2 /* SAFESTOP_F_FORCE */);
    else pi_reboot();
}
static void hotkey(unsigned action)
{
    if (spin_live) { __atomic_fetch_or(&hotkey_actions,action,__ATOMIC_RELEASE); return; }
    if (action&1) dbg_toggle();
    if (action&2) stop_hotkey();
}
static void hotkeys_foreground(void)
{
    if (!spin_live || !smp_on_fg_core() || spin_held_by_me(L_NET) ||
        spin_held_by_me(L_FS) || spin_held_by_me(L_USB)) return;
    uint32_t actions=__atomic_exchange_n(&hotkey_actions,0,__ATOMIC_ACQ_REL);
    if (actions&1) dbg_toggle();
    if (actions&2) stop_hotkey();
}
static uint64_t last_phys_tick;               // (agent E) last physical press/move (cntpct; 0 = none yet)
void input_note_physical(void) {
    USB_GUARD; last_phys_tick = read_cntpct(); if (!last_phys_tick) last_phys_tick = 1; }
#define note_phys input_note_physical
// ms since a USB keyboard, pad or mouse was last used; -1 = not since boot
int64_t input_physical_idle_ms(void)
{
    USB_GUARD;
    if (!last_phys_tick) return -1;
    return (int64_t)((read_cntpct() - last_phys_tick) * 1000 / read_cntfrq());
}

int input_last_device(int *pad_kind)
{
    USB_GUARD;
    if (pad_kind) *pad_kind = last_dev ? last_kind : 0;
    return last_dev;
}

// A real pad, USB or Bluetooth, was used (gamepad_report: a new press, or a
// stick crossing the deadzone).
void input_note_pad(int pad_kind) {
    USB_GUARD; last_dev = 1; last_kind = pad_kind; }

// Virtual devices (vinput.c, agent F hook): a key / pad press there counts too.
void input_note_used(int dev, int pad_kind) {
    USB_GUARD; last_dev = dev ? 1 : 0; if (dev) last_kind = pad_kind;
    if (inputhint_note) inputhint_note(dev ? 2 : 0, pad_kind, 0); }   // PIN_HINT_DEV_PAD / _KEYBOARD

static uint32_t home_taps;                     // clean GUI-key taps not yet taken (usbhid_home_taps)
static void handle_kbd_report(dev_t *dv, const u8 *r)
{
    if(dv->kbd_block)return;
    // The Windows key as Home: a clean tap is taken here and never seen by
    // anything below; chords and long holds pass through (hometap.h).
    u8 seen[8];
    for (int i = 0; i < 8; i++) dv->raw[i] = r[i];
    if (hometap_report(&dv->tap, os_settings_home_key(OS_HOME_WINDOWS), dv->raw, seen,
                       (uint32_t)(read_cntpct() * 1000 / read_cntfrq())))
        home_taps++;
    r = seen;
    dv->input_kbd=inputdev_lookup(dv->input_kbd_key);
    inputdev_keyboard(dv->input_kbd,r);
    int changed = 0;
    u8 old[8];
    for (int i = 0; i < 8; i++) { old[i] = dv->report[i]; if (dv->report[i] != r[i]) changed = 1; dv->report[i] = r[i]; }
    if (!changed) return;
    note_taps(r);

    // Debug overlay toggle: F3 (0x3C) or Ctrl+Alt+D (0x07), on the press.
    // Here, in the report path, so it works on the dashboard and in games.
    for (int i = 2; i < 8; i++) {
        u8 u = r[i];
        if (u != 0x3C && !(u == 0x07 && (r[0] & 0x11) && (r[0] & 0x44))) continue;
        int was = 0;
        for (int j = 2; j < 8; j++) if (old[j] == u) was = 1;
        if (!was) hotkey(1);
    }

    // Ctrl+Alt+Del on this keyboard -> reboot.
    int ctrl = r[0] & 0x11, alt = r[0] & 0x44, del = 0;
    for (int i = 2; i < 8; i++) if (r[i] == 0x4C) del = 1;
    static int cad_was;                            // once per press: a second press forces the reset
    if (ctrl && alt && del && !cad_was) { dbg_log("usb: Ctrl+Alt+Del"); hotkey(2); }
    cad_was = ctrl && alt && del;

    // Never log key reports or key codes: the log is readable remotely and
    // kept across reboots (sys:/system/logs), so typed passwords would be in it.
    kbd_reports++;
    for (int i = 2; i < 8; i++) {                  // a key went down: the keyboard is in use
        if (!r[i]) continue;
        int was = 0;
        for (int j = 2; j < 8; j++) if (old[j] == r[i]) was = 1;
        if (!was) { last_dev = 0; note_phys(); if (inputhint_note) inputhint_note(0 /* PIN_HINT_DEV_KEYBOARD */, 0, 0); break; }
    }

    remerge();
}

void usbhid_bt_keyboard(int dev,const uint8_t report[8])
{
    USB_GUARD;if(dev<0||dev>=8||!report)return;
    bt_keyboards[dev].kbd=1;handle_kbd_report(bt_keyboards+dev,report);
}
// The modifiers of that keyboard as the system sees them (a GUI tap in
// progress withheld), for the per-device route bt_chip.c feeds itself.
uint8_t usbhid_bt_keyboard_mods(int dev)
{
    USB_GUARD;return dev<0||dev>=8?0:bt_keyboards[dev].report[0];
}
// Once per frame from the foreground (homekey_frame): a GUI key held too
// long for a tap is shown to the system now, and the clean taps since the
// last call are returned.
int usbhid_home_taps(void)
{
    USB_GUARD;
    uint32_t now = (uint32_t)(read_cntpct() * 1000 / read_cntfrq());
    for (int d = 0; d < ndev; d++) if (devs[d].kbd && hometap_tick(&devs[d].tap, now)) { u8 raw[8]; for (int i = 0; i < 8; i++) raw[i] = devs[d].raw[i]; handle_kbd_report(&devs[d], raw); }
    for (int d = 0; d < 8; d++) if (bt_keyboards[d].kbd && hometap_tick(&bt_keyboards[d].tap, now)) { u8 raw[8]; for (int i = 0; i < 8; i++) raw[i] = bt_keyboards[d].raw[i]; handle_kbd_report(&bt_keyboards[d], raw); }
    int n = (int)home_taps;
    home_taps = 0;
    return n;
}

// Merge every keyboard's state into one report for kbd.c.
static void remerge(void)
{
    zero(merged, 8);
    int k = 2;
    for (int d = 0; d < ndev; d++) {
        if (!devs[d].kbd) continue;
        merged[0] |= devs[d].report[0];
        for (int j = 2; j < 8 && k < 8; j++) if (devs[d].report[j]) merged[k++] = devs[d].report[j];
    }
    for(int d=0;d<8;d++)if(bt_keyboards[d].kbd){
        merged[0]|=bt_keyboards[d].report[0];
        for(int j=2;j<8&&k<8;j++)if(bt_keyboards[d].report[j])merged[k++]=bt_keyboards[d].report[j];
    }
    merged[0] |= inj[0];
    for (int j = 2; j < 8 && k < 8; j++) if (inj[j]) merged[k++] = inj[j];
    merged_fresh = 1;
}


// ---------------------------------------------------------------- xHCI init --
static u32 xhci_dma_checkpoint;
static int xhci_init(int reclaim)
{
    // Reclaim is boot-only, and must not invalidate any device/DMA context.
    if(reclaim){
        if(ndev) return -1;
        for(int i=0;i<MAX_DEV;i++) if(devs[i].slot) return -1;
    }
    u32 cap0 = rd32(XB);
    u32 caplen = cap0 & 0xff, ver = cap0 >> 16;
    u32 hcs1 = rd32(XB + 4), hcs2 = rd32(XB + 8), hcc1 = rd32(XB + 0x10);
    dbg_loghex("xhci: version ", ver);
    if (cap0 == 0xffffffff || caplen == 0) return -1;
    max_slots = hcs1 & 0xff; max_ports = hcs1 >> 24;
    ctx_sz = (hcc1 & 4) ? 64 : 32;
    op_base = XB + caplen;
    rt_base = XB + (rd32(XB + 0x18) & ~0x1fu);
    db_base = XB + (rd32(XB + 0x14) & ~0x3u);
    {
        char m[48] = "xhci: slots xx ports xx ctx xx";
        put_hex(m + 12, max_slots, 2); put_hex(m + 21, max_ports, 2); put_hex(m + 28, ctx_sz, 2);
        dbg_log(m);
    }
    if (max_slots > 32) max_slots = 32;

    // Firmware/PCIe bring-up may leave the controller not ready. Operational
    // writes (including Stop) are forbidden until CNR and any HCRST clear.
    uint64_t d = deadline_ms(1000);
    while((op_rd(USBCMD)&2)||(op_rd(USBSTS)&(1u<<11)))
        if(expired(d)){dbg_log("xhci: initial not-ready timeout (DMA retained)");return -1;}
    // Stop + reset.
    op_wr(USBCMD, op_rd(USBCMD) & ~1u);
    d = deadline_ms(100);
    while (!(op_rd(USBSTS) & 1) && !expired(d)) {}
    if(!(op_rd(USBSTS)&1)){dbg_log("xhci: halt timeout (DMA retained)");return -1;}
    op_wr(USBCMD, op_rd(USBCMD) | 2);
    d = deadline_ms(1000);
    while ((op_rd(USBCMD) & 2) || (op_rd(USBSTS) & (1u << 11))) if (expired(d)) { dbg_log("xhci: reset timeout"); return -1; }

    // Only a completed HCHalted -> HCRST -> !CNR handshake retires old DMA.
    // Reusing the boot pool before that could let late device writes corrupt
    // new command/event rings. No live device/context may reach this path.
    if(reclaim){
        dma_used=xhci_dma_checkpoint;
        cmd_ring=(ring_t){0};ev_ring=0;dcbaa=0;
    }
    xhci_command_reset(&cmd_wait);

    op_wr(CONFIG, (op_rd(CONFIG) & ~0xffu) | max_slots);

    dcbaa = dma_alloc(8 * 256, 64);
    if(!dcbaa) return -1;
    u32 nsp = (((hcs2 >> 21) & 0x1f) << 5) | ((hcs2 >> 27) & 0x1f);
    if (nsp) {
        u64 *spa = dma_alloc(8 * nsp, 64);
        if (!spa) return -1;
        for (u32 i = 0; i < nsp; i++) {
            void *pg = dma_alloc(4096, 4096);
            if (!pg) { dbg_log("xhci: scratchpad OOM"); return -1; }
            spa[i] = dma_addr(pg);
        }
        dcbaa[0] = dma_addr(spa);
    }
    dbg_logdec("xhci: scratchpads ", nsp);
    op_wr64(DCBAAP, dma_addr(dcbaa));

    if (ring_init(&cmd_ring)) return -1;
    op_wr64(CRCR, dma_addr(cmd_ring.t) | 1);

    ev_ring = dma_alloc(EV_N * sizeof(trb_t), 64);
    u32 *erst = dma_alloc(16, 64);
    if (!ev_ring || !erst) return -1;
    erst[0] = (u32)dma_addr(ev_ring); erst[1] = (u32)(dma_addr(ev_ring) >> 32);
    erst[2] = EV_N; erst[3] = 0;
    ev_deq = 0; ev_ccs = 1;
    u64 ir = rt_base + 0x20;
    wr32(ir + 0x08, 1);                                                // ERSTSZ
    wr32(ir + 0x18, (u32)dma_addr(ev_ring)); wr32(ir + 0x1c, (u32)(dma_addr(ev_ring) >> 32));
    wr32(ir + 0x10, (u32)dma_addr(erst)); wr32(ir + 0x14, (u32)(dma_addr(erst) >> 32));

    dsb(); // publish initialized DMA tables/rings before the controller runs
    op_wr(USBCMD, op_rd(USBCMD) | 1);                                   // run
    d = deadline_ms(100);
    while (op_rd(USBSTS) & 1) if (expired(d)) { dbg_log("xhci: won't start"); return -1; }
    dbg_log("xhci: running");
    return 0;
}

// PORTSC bits that keep their value when written back (RO + RWS).
// (CCS, OCA, speed, DR | PLS, PP, PIC, WCE/WDE/WOE). PED and the RW1C change
// bits are excluded so a read-modify-write never disables the port or acks
// a change by accident.
#define PORTSC_KEEP 0x4E00FFE9u

static void root_port_attach(u32 p);

static void scan_root_ports(void)
{
    // Power every port, then give devices time to connect.
    for (u32 p = 1; p <= max_ports; p++) {
        u32 v = op_rd(PORTSC(p));
        if (!(v & (1u << 9))) op_wr(PORTSC(p), (v & PORTSC_KEEP) | (1u << 9));
    }
    uint64_t d = deadline_ms(1500);
    int any = 0;
    while (!expired(d)) {
        any = 0;
        for (u32 p = 1; p <= max_ports; p++) if (op_rd(PORTSC(p)) & 1) any = 1;
        if (any) { mdelay(300); break; }
        mdelay(20);
    }
    for (u32 p = 1; p <= max_ports; p++) root_port_attach(p);
#if USE_PADS
    // Boot-time connects are handled: ack every port's change bits so the
    // hot-plug poll only sees later plug/unplug.
    for (u32 p = 1; p <= max_ports; p++) {
        u32 v = op_rd(PORTSC(p));
        op_wr(PORTSC(p), (v & PORTSC_KEEP) | (v & 0x00FE0000u));
    }
#endif
}

static void root_port_attach(u32 p)
{
    {
        u32 v = op_rd(PORTSC(p));
        if (!(v & 1)) return;
        if (!(v & 2)) {                                                // USB2: reset to enable
            op_wr(PORTSC(p), (v & PORTSC_KEEP) | (1u << 4));
            uint64_t dd = deadline_ms(500);
            while (!(op_rd(PORTSC(p)) & (1u << 21)) && !expired(dd)) {}
            v = op_rd(PORTSC(p));
            op_wr(PORTSC(p), (v & PORTSC_KEEP) | (1u << 21) | (1u << 17));   // clear PRC/CSC
            mdelay(20);
            v = op_rd(PORTSC(p));
        }
        u32 spd = (v >> 10) & 0xf;
        char m[40] = "usb: root port xx speed xx en x";
        put_hex(m + 15, p, 2); put_hex(m + 24, spd, 2); m[30] = (v & 2) ? '1' : '0';
        dbg_log(m);
        if (v & 2) enumerate(p, 0, 0, spd, 0, 0);
    }
}

#if USE_PADS
// ------------------------------------------------- gamepads + hot-plug --
// Pads: an interface that gamepad.c recognises (Xbox 360 / One vendor class,
// PlayStation / Switch HID by VID:PID, or any HID whose report descriptor is a
// joystick / gamepad) gets its interrupt IN endpoint (64-byte reports) and,
// if it has one, its interrupt OUT endpoint (init packets, acks, LEDs).
// Hot-plug: root ports are polled (PORTSC change bits) and every hub's
// status-change endpoint is kept armed; a change re-enumerates that port
// (connect) or frees everything below it (disconnect). Freed device entries
// keep their DMA buffers for the next device.
#define PAD_Q 8

static u32 ep_interval(dev_t *dv, u32 bint)
{
    u32 interval;
    if (dv->speed >= 3) interval = bint ? bint - 1 : 0;                  // 2^(n-1) uframes
    else { interval = 3; while ((1u << (interval + 1)) <= bint * 8 && interval < 10) interval++; }
    return interval;
}

static void ep_fill(dev_t *dv, const u8 *epd, ring_t *r, int in)
{
    u32 dci = (epd[2] & 0xf) * 2 + (in ? 1 : 0), mps = epd[4] | (epd[5] << 8);
    volatile u32 *e = iep(dv, dci);
    e[0] = ep_interval(dv, epd[6]) << 16;
    e[1] = (3u << 1) | ((in ? 7u : 3u) << 3) | ((mps & 0x7ff) << 16) | (((mps >> 11) & 3) << 8);
    u64 tr = dma_addr(r->t) | 1;
    e[2] = (u32)tr; e[3] = (u32)(tr >> 32);
    e[4] = (mps & 0x7ff) | ((mps & 0x7ff) << 16);
}

static void pad_queue_in(dev_t *dv)
{
    u64 b = dma_addr(dv->pbuf + dv->pring.enq * 64);
    ring_push(&dv->pring, (u32)b, (u32)(b >> 32), dv->pad_mps, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
}

static void try_pad(dev_t *dv, u32 vid, u32 pid, u32 ifn, u32 cls, u32 sub, u32 pro, u32 rlen,
                    const u8 *ein, const u8 *eout)
{
    int kind = gamepad_kind((uint16_t)vid, (uint16_t)pid, (uint8_t)cls, (uint8_t)sub, (uint8_t)pro);
    if (!kind && cls != 3) return;
    if (rlen > 512) rlen = 512;
    if (cls == 3) {
        if (!rlen || control(dv, 0x81, 6, 0x2200, (u16)ifn, (u16)rlen, ctl_buf)) rlen = 0;
        if (!kind && rlen && gamepad_hid_is_pad(ctl_buf, rlen)) kind = PAD_KIND_GENERIC;
        if (!kind) return;
    }
    u32 mps = ein[4] | (ein[5] << 8);
    if (mps > 64 || !mps) mps = 64;
    if (ring_init(&dv->pring)) return;
    if (!dv->pbuf) dv->pbuf = dma_alloc(RING_N * 64, 64);
    if (!dv->obuf) dv->obuf = dma_alloc(64, 64);
    if (!dv->pbuf || !dv->obuf) return;
    if (eout && ring_init(&dv->poring)) eout = 0;

    u32 dci = (ein[2] & 0xf) * 2 + 1, odci = eout ? (eout[2] & 0xf) * 2 : 0;
    clear_in(dv);
    ictl(dv)[1] = 1u | (1u << dci) | (odci ? 1u << odci : 0);
    for (int i = 0; i < 4; i++) islot(dv)[i] = oslot(dv)[i];
    u32 ent = (oslot(dv)[0] >> 27) & 0x1f;
    if (dci > ent) ent = dci;
    if (odci > ent) ent = odci;
    islot(dv)[0] = (islot(dv)[0] & ~(0x1fu << 27)) | (ent << 27);
    islot(dv)[3] = 0;
    ep_fill(dv, ein, &dv->pring, 1);
    if (eout) ep_fill(dv, eout, &dv->poring, 0);
    int r = cmd((u32)dma_addr(dv->in_ctx), (u32)(dma_addr(dv->in_ctx) >> 32), 0,
                (TRB_CONFIG_EP << 10) | (dv->slot << 24), 500);
    if (r) { dbg_logdec("pad: configure ep failed ", r); return; }
    if (cls == 3) control(dv, 0x21, 0x0A, 0, (u16)ifn, 0, 0);          // SET_IDLE 0 (may stall)

    // gamepad_attach after the report descriptor is no longer needed in ctl_buf
    // is not an issue: it parses it right away.
    int slot = gamepad_attach(kind, (uint16_t)vid, (uint16_t)pid, ctl_buf, rlen);
    if (slot < 0) { dbg_log("pad: no free slot (8 pads max)"); return; }
    { char key[64],name[64];snprintf(key,sizeof key,"usb:%u:%05x:%04x:%04x:%u:3",dv->port,dv->route,vid,pid,ifn);snprintf(name,sizeof name,"USB controller (%04x:%04x)",vid,pid);inputdev_pad_bind(slot,key,IDEV_USB,vid,pid,name); }
    dv->pad = 1; dv->pad_slot = slot; dv->pad_dci = dci; dv->pad_out_dci = odci; dv->pad_mps = mps;
    dv->out_busy = 0;
    for (int i = 0; i < PAD_Q; i++) pad_queue_in(dv);
    doorbell(dv->slot, dci);
    static const char *kn[] = { "?", "HID", "Xbox360", "XboxOne", "DS4", "DualSense", "SwitchPro" };
    char m[48] = "pad: slot x vvvv:pppp ";
    m[10] = (char)('1' + slot);
    put_hex(m + 12, vid, 4); put_hex(m + 17, pid, 4);
    int n = 22;
    for (const char *t = kn[kind < 7 ? kind : 0]; *t && n < 46; t++) m[n++] = *t;
    m[n] = 0;
    dbg_log(m);
}

// ------------------------------------------------------------- mice --
// Agent G. Boot-protocol mice and report-protocol mice (the Logitech
// Unifying receiver's mouse interface: 16 buttons, 12- or 16-bit X/Y,
// wheel, AC pan) via hidrep.c. Moves, buttons and the wheel go to
// vinput_hw_mouse, the same path as virtual mice (PIN_EV_MOUSE_*).
#define MOUSE_Q 8
static u32 mouse_reports, mouse_btn_seen, mouse_wheel_n, mouse_pan_n, mouse_travel;   // counts / totals only

static void mouse_queue_in(dev_t *dv)
{
    u64 b = dma_addr(dv->mbuf + dv->mring.enq * 64);
    ring_push(&dv->mring, (u32)b, (u32)(b >> 32), dv->mouse_mps, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
}

static void mouse_report(dev_t *dv, const u8 *r, u32 len)
{
    if(dv->mouse_block)return;
    struct hid_mouse_state s;
    if (hid_mouse_decode(&dv->ml, r, len, &s)) return;
    dv->input_mouse=inputdev_lookup(dv->input_mouse_key);
    inputdev_mouse_scale(dv->input_mouse,&s.dx,&s.dy);   // the device's pointer speed (Devices tab)
    inputdev_mouse(dv->input_mouse,s.dx,s.dy,s.wheel,s.buttons);
    mouse_reports++;
    mouse_btn_seen |= s.buttons;
    mouse_wheel_n += (u32)(s.wheel < 0 ? -s.wheel : s.wheel);
    mouse_pan_n += (u32)(s.pan < 0 ? -s.pan : s.pan);
    mouse_travel += (u32)(s.dx < 0 ? -s.dx : s.dx) + (u32)(s.dy < 0 ? -s.dy : s.dy);
    if (s.buttons != dv->mouse_btn || s.dx || s.dy || s.wheel || s.pan) note_phys();
    u32 ch = s.buttons ^ dv->mouse_btn;
    for (int b = 0; b < 8; b++)
        if (ch & (1u << b)) vinput_hw_mouse(VEV_MOUSE_BUTTON, b, (s.buttons >> b) & 1, 0);
    dv->mouse_btn = s.buttons;
    if (s.dx || s.dy) vinput_hw_mouse(VEV_MOUSE_MOVE, 0, s.dx, s.dy);
    if (s.wheel || s.pan) vinput_hw_mouse(VEV_MOUSE_WHEEL, 0, s.wheel, s.pan);
}

static void setup_mouse(dev_t *dv, u32 ifn, u32 sub, u32 rlen, const u8 *ein)
{
    int boot = 1;
    if (rlen > 512) rlen = 512;
    if (rlen && control(dv, 0x81, 6, 0x2200, (u16)ifn, (u16)rlen, ctl_buf) == 0) {
        // The descriptor is public data: log it (helps the host tests).
        for (u32 o = 0; o < rlen && o < 7 * 24; o += 24) {
            char m[72] = "mouse: desc ";
            int k = 12;
            for (u32 j = o; j < rlen && j < o + 24; j++) { put_hex(m + k, ctl_buf[j], 2); k += 2; }
            m[k] = 0;
            dbg_log(m);
        }
        if (hid_find_mouse(ctl_buf, rlen, &dv->ml) == 0) boot = 0;
        // The same reports may carry the consumer keys under another ID (wireless
        // receivers do this). Only in report protocol: boot reports have no IDs.
        if (boot || hidkeys_parse(ctl_buf, rlen, &dv->mkeys) <= 0) zero(&dv->mkeys, sizeof dv->mkeys);
    }
    if (boot) {
        if (sub != 1) return;                                           // no boot protocol to fall back to
        hid_boot_mouse(&dv->ml);
    }
    u32 mps = ein[4] | (ein[5] << 8);
    if (mps > 64 || !mps) mps = 64;
    if (ring_init(&dv->mring)) return;
    if (!dv->mbuf) dv->mbuf = dma_alloc(RING_N * 64, 64);
    if (!dv->mbuf) return;
    u32 dci = (ein[2] & 0xf) * 2 + 1;
    clear_in(dv);
    ictl(dv)[1] = 1u | (1u << dci);
    for (int i = 0; i < 4; i++) islot(dv)[i] = oslot(dv)[i];
    u32 ent = (oslot(dv)[0] >> 27) & 0x1f;
    if (dci > ent) ent = dci;
    islot(dv)[0] = (islot(dv)[0] & ~(0x1fu << 27)) | (ent << 27);
    islot(dv)[3] = 0;
    ep_fill(dv, ein, &dv->mring, 1);
    int r = cmd((u32)dma_addr(dv->in_ctx), (u32)(dma_addr(dv->in_ctx) >> 32), 0,
                (TRB_CONFIG_EP << 10) | (dv->slot << 24), 500);
    if (r) { dbg_logdec("mouse: configure ep failed ", r); return; }
    if (sub == 1) control(dv, 0x21, 0x0B, boot ? 0 : 1, (u16)ifn, 0, 0);   // SET_PROTOCOL boot / report
    control(dv, 0x21, 0x0A, 0, (u16)ifn, 0, 0);                            // SET_IDLE 0 (may stall)
    dv->input_mouse=registry_usb(dv,IDEV_MOUSE,ifn);
    dv->mouse = 1; dv->mouse_dci = dci; dv->mouse_mps = mps; dv->mouse_btn = 0;
    for (int i = 0; i < MOUSE_Q; i++) mouse_queue_in(dv);
    doorbell(dv->slot, dci);
    st_log("mouse: slot %u %s, id %u, %u buttons, x %u/%u, y %u/%u, wheel %u, pan %u",
           (unsigned)dv->slot, boot ? "boot" : "report", dv->ml.id, dv->ml.nbtn, dv->ml.x.bit, dv->ml.x.size,
           dv->ml.y.bit, dv->ml.y.size, dv->ml.wheel.size, dv->ml.pan.size);
    if (dv->mkeys.nf) st_log("keys: slot %u interface %u also carries %u consumer / system key fields", (unsigned)dv->slot, (unsigned)ifn, dv->mkeys.nf);
}

// ---- consumer / system-control keys (hidkeys.h) ----
static u32 keys_reports;
// One input report from an interface that carries them.
static void keys_in(dev_t *dv, const struct hidkeys *k, u32 *part, const u8 *r, u32 len)
{
    if (dv->kbd_block) return;                                          // the device's input is switched off
    if (!hidkeys_decode(k, r, len, part)) return;
    keys_reports++;
    u32 before = dv->keys_down;
    hidkeys_report(&dv->keys_down, dv->mk_down | dv->xk_down);
    if (dv->keys_down & ~before) note_phys();
}
static void keys_queue_in(dev_t *dv)
{
    u64 b = dma_addr(dv->xbuf + dv->xring.enq * 64);
    ring_push(&dv->xring, (u32)b, (u32)(b >> 32), dv->x_mps, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
}
// A HID interface that is not the boot keyboard, a mouse or a pad: listen to
// it if its report descriptor has any of those keys. A descriptor that
// cannot be read or parsed leaves the device as it was (boot keyboard only).
static void setup_keys(dev_t *dv, u32 ifn, u32 rlen, const u8 *ein)
{
    if (dv->xk || !rlen || rlen > 512) return;                          // one such interface per device; a cut-off descriptor is not parsed
    if (control(dv, 0x81, 6, 0x2200, (u16)ifn, (u16)rlen, ctl_buf)) return;
    if (hidkeys_parse(ctl_buf, rlen, &dv->xkeys) <= 0) { zero(&dv->xkeys, sizeof dv->xkeys); return; }
    u32 mps = ein[4] | (ein[5] << 8);
    if (mps > 64 || !mps) mps = 64;
    if (ring_init(&dv->xring)) return;
    if (!dv->xbuf) dv->xbuf = dma_alloc(RING_N * 64, 64);
    if (!dv->xbuf) return;
    u32 dci = (ein[2] & 0xf) * 2 + 1;
    clear_in(dv);
    ictl(dv)[1] = 1u | (1u << dci);
    for (int i = 0; i < 4; i++) islot(dv)[i] = oslot(dv)[i];
    u32 ent = (oslot(dv)[0] >> 27) & 0x1f;
    if (dci > ent) ent = dci;
    islot(dv)[0] = (islot(dv)[0] & ~(0x1fu << 27)) | (ent << 27);
    islot(dv)[3] = 0;
    ep_fill(dv, ein, &dv->xring, 1);
    int r = cmd((u32)dma_addr(dv->in_ctx), (u32)(dma_addr(dv->in_ctx) >> 32), 0,
                (TRB_CONFIG_EP << 10) | (dv->slot << 24), 500);
    if (r) { dbg_logdec("keys: configure ep failed ", r); return; }
    control(dv, 0x21, 0x0A, 0, (u16)ifn, 0, 0);                         // SET_IDLE 0 (may stall); report protocol is the default
    dv->xk = 1; dv->x_dci = dci; dv->x_mps = mps;
    for (int i = 0; i < MOUSE_Q; i++) keys_queue_in(dv);
    doorbell(dv->slot, dci);
    st_log("keys: slot %u interface %u: %u consumer / system key fields%s", (unsigned)dv->slot, (unsigned)ifn, dv->xkeys.nf,
           dv->xkeys.uses_ids ? ", by report ID" : "");
}

static u32 pad_in_n, pad_in_err, pad_out_ok, pad_out_log, pad_out_to;
// Transfer events for pad / hub endpoints. Returns 1 if handled.
static int ep_other(dev_t *dv, u32 ep, u32 cc, trb_t *e)
{
    u64 p = (u64)e->d[0] | ((u64)e->d[1] << 32);
    if (dv->mouse && ep == dv->mouse_dci) {
        if (ep_halt_cc(dv, ep, cc)) return 1;
        u32 idx = (u32)((p - dma_addr(dv->mring.t)) / sizeof(trb_t));
        if (idx < RING_N && (cc == 1 || cc == 13)) {
            u32 left = e->d[2] & 0xffffff;
            u32 len = left < dv->mouse_mps ? dv->mouse_mps - left : 0;
            mouse_report(dv, dv->mbuf + idx * 64, len);
            if (dv->mkeys.nf) keys_in(dv, &dv->mkeys, &dv->mk_down, dv->mbuf + idx * 64, len);   // another report ID of the same interface
        }
        mouse_queue_in(dv);
        doorbell(dv->slot, dv->mouse_dci);
        return 1;
    }
    if (dv->xk && ep == dv->x_dci) {
        if (ep_halt_cc(dv, ep, cc)) return 1;
        u32 idx = (u32)((p - dma_addr(dv->xring.t)) / sizeof(trb_t));
        if (idx < RING_N && (cc == 1 || cc == 13)) {
            u32 left = e->d[2] & 0xffffff;
            u32 len = left < dv->x_mps ? dv->x_mps - left : 0;
            keys_in(dv, &dv->xkeys, &dv->xk_down, dv->xbuf + idx * 64, len);
        }
        keys_queue_in(dv);
        doorbell(dv->slot, dv->x_dci);
        return 1;
    }
    if (dv->pad && ep == dv->pad_dci) {
        if (ep_halt_cc(dv, ep, cc)) return 1;
        pad_in_n++;
        if (cc != 1 && cc != 13 && pad_in_err++ < 4) dbg_logdec("pad: IN transfer cc ", (long)cc);
        u32 idx = (u32)((p - dma_addr(dv->pring.t)) / sizeof(trb_t));
        if (idx < RING_N && (cc == 1 || cc == 13)) {
            u32 left = e->d[2] & 0xffffff;
            u32 len = left < dv->pad_mps ? dv->pad_mps - left : 0;
            // No per-press log: pad presses drive the on-screen keyboard, so a
            // press-by-press log would spell out what was typed with it.
            gamepad_report(dv->pad_slot, dv->pbuf + idx * 64, len);   // input_last_device: gamepad.c calls input_note_pad
        }
        if (dv->pad) { pad_queue_in(dv); doorbell(dv->slot, dv->pad_dci); }
        return 1;
    }
    if (dv->pad && ep == dv->pad_out_dci) {
        dv->out_busy = 0;
        pad_out_ok += cc == 1;
        if (pad_out_log++ < 6) {                   // F3 proof: LED / init packets went out
            char m[40] = "pad x: OUT done cc xx";
            m[4] = (char)('1' + dv->pad_slot);
            put_hex(m + 19, cc, 2);
            dbg_log(m);
        }
        return 1;
    }
    if (dv->hub && ep == dv->hub_dci) {
        if (ep_halt_cc(dv, ep, cc)) return 1;
        u32 idx = (u32)((p - dma_addr(dv->hring.t)) / sizeof(trb_t));
        if (idx < RING_N && (cc == 1 || cc == 13)) {
            const u8 *b = dv->hbuf + idx * 8;
            dv->hub_change |= b[0] | (b[1] << 8);
        }
        u64 b = dma_addr(dv->hbuf + dv->hring.enq * 8);
        ring_push(&dv->hring, (u32)b, (u32)(b >> 32), 8, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
        doorbell(dv->slot, dv->hub_dci);
        return 1;
    }
    return 0;
}

// Send the next OUT packet gamepad.c wants (init / ack / LED), one at a time.
static void pad_out_service(dev_t *dv)
{
    if (!dv->pad || !dv->pad_out_dci) return;
    uint64_t now = read_cntpct(), f = read_cntfrq();
    if (dv->out_busy && now - dv->out_t < f / 10) return;              // 100 ms: give up waiting
    if (dv->out_busy && pad_out_to++ < 4) dbg_log("pad: OUT transfer timed out");
    if (now - dv->out_t < f / 100) return;                              // >= 10 ms apart (Switch Pro)
    unsigned n = gamepad_out_packet(dv->pad_slot, dv->obuf, 64);
    if (!n) { dv->out_busy = 0; return; }
    u64 b = dma_addr(dv->obuf);
    ring_push(&dv->poring, (u32)b, (u32)(b >> 32), n, (TRB_NORMAL << 10) | (1u << 5));   // IOC
    doorbell(dv->slot, dv->pad_out_dci);
    dv->out_busy = 1;
    dv->out_t = now;
}

static void dev_remove(dev_t *dv)
{
    if (!dv->slot) return;
    char m[32] = "usb: unplug slot xx";
    put_hex(m + 17, dv->slot, 2);
    dbg_log(m);
    inputdev_disconnect(inputdev_lookup(dv->input_kbd_key));inputdev_disconnect(inputdev_lookup(dv->input_mouse_key));
    if (dv->pad) gamepad_detach(dv->pad_slot);
#if USE_PADS
    hidkeys_report(&dv->keys_down, 0);                                  // its consumer keys are released
    dv->xk = 0; dv->mk_down = dv->xk_down = 0; dv->mkeys.nf = 0;
#endif
    if (dv->kbd) { zero(dv->report, 8); dv->kbd = 0; nkbd--; remerge(); merged_fresh = 1; }
    msc_detach(dv->slot);
    u32 slot = dv->slot;
    dv->pad = 0; dv->hub = 0; dv->slot = 0;
    cmd(0, 0, 0, (TRB_DISABLE_SLOT << 10) | (slot << 24), 200);
    dcbaa[slot] = 0;
}

// Free every device below root port `port` (hub == 0) or below port p of hub h.
static void remove_below(u32 port, dev_t *h, u32 p)
{
    u32 mask = 0, pre = 0, depth = 0;
    if (h) {
        depth = h->depth + 1;
        mask = (1u << (4 * depth)) - 1;
        pre = h->route | (p << (4 * h->depth));
    }
    for (int i = 0; i < ndev; i++) {
        dev_t *dv = &devs[i];
        if (!dv->slot || dv->port != port || dv->depth < depth) continue;
        if (h && (dv->route & mask) != pre) continue;
        dev_remove(dv);
    }
}

static void hub_service(dev_t *h)
{
    u32 ch = h->hub_change;
    h->hub_change = 0;
    for (u32 p = 1; p <= h->hub_ports && p <= 15; p++) {
        if (!(ch & (1u << p))) continue;
        u32 st;
        if (hub_port_status(h, p, &st)) continue;
        for (u32 f = 17; f <= 20; f++) if (st & (1u << f)) control(h, 0x23, 1, (u16)f, (u16)p, 0, 0);
        if (st & (1u << 16)) {                                          // C_PORT_CONNECTION
            control(h, 0x23, 1, 16, (u16)p, 0, 0);
            remove_below(h->port, h, p);
            if (st & 1) { mdelay(100); hub_port_attach(h, p); }        // debounce, then enumerate
        }
    }
}

static uint64_t hp_next;

static void usb_pads_service(void)
{
    for (int i = 0; i < ndev; i++) if (devs[i].slot) pad_out_service(&devs[i]);
    uint64_t now = read_cntpct();
    if (now < hp_next) return;
    hp_next = now + read_cntfrq() / 20;                                 // 50 ms
    {   // debug log: a pad summary every 20 s (screenshots of the F3 log)
        static uint64_t sum_next;
        if (!sum_next) sum_next = now + 9ULL * read_cntfrq();
        if (now >= sum_next) {
            sum_next = now + 20ULL * read_cntfrq();
            char m[64] = "pads: x ";
            int n = 8;
            m[6] = (char)('0' + gamepad_count());
            for (int sl = 0; sl < PAD_MAX; sl++) {
                struct pad_state ps;
                if (gamepad_state(sl, &ps)) continue;
                m[n++] = '['; m[n++] = (char)('1' + sl); m[n++] = ' ';
                put_hex(m + n, ps.vid, 4); n += 4; m[n++] = ':';
                put_hex(m + n, ps.pid, 4); n += 4; m[n++] = ' ';
                m[n++] = (char)('0' + ps.kind); m[n++] = ']'; m[n++] = ' ';
            }
            m[n] = 0;
            dbg_log(m);
            for (int sl = 0; sl < PAD_MAX; sl++) {      // resting sticks (drift = a held arrow)
                struct pad_state ps;
                if (gamepad_state(sl, &ps)) continue;
                char a[56] = "pad x: btn xxxxx L xxxx xxxx R xxxx xxxx keys xxx";
                a[4] = (char)('1' + sl);
                put_hex(a + 11, ps.buttons, 5);
                put_hex(a + 19, (u16)ps.axis[0], 4); put_hex(a + 24, (u16)ps.axis[1], 4);
                put_hex(a + 31, (u16)ps.axis[2], 4); put_hex(a + 36, (u16)ps.axis[3], 4);
                put_hex(a + 46, gamepad_keys(), 3);
                dbg_log(a);
            }
            if (gamepad_count()) {
                dbg_logdec("pads: IN reports ", (long)pad_in_n);
                dbg_logdec("pads: OUT ok ", (long)pad_out_ok);
                dbg_logdec("kbd: reports ", (long)kbd_reports);
            }
            if (keys_reports)
                st_log("keys: reports %u; presses: home %u, volume up %u down %u mute %u, play %u next %u previous %u stop %u, power %u sleep %u wake %u",
                       (unsigned)keys_reports, (unsigned)hidkeys_presses(HK_HOME), (unsigned)hidkeys_presses(HK_VOL_UP), (unsigned)hidkeys_presses(HK_VOL_DOWN),
                       (unsigned)hidkeys_presses(HK_MUTE), (unsigned)hidkeys_presses(HK_PLAY_PAUSE), (unsigned)hidkeys_presses(HK_NEXT),
                       (unsigned)hidkeys_presses(HK_PREV), (unsigned)hidkeys_presses(HK_STOP), (unsigned)hidkeys_presses(HK_POWER),
                       (unsigned)hidkeys_presses(HK_SLEEP), (unsigned)hidkeys_presses(HK_WAKE));
            if (mouse_reports)
                st_log("mouse: reports %u, buttons seen %x, wheel %u, pan %u, travel %u",
                       (unsigned)mouse_reports, (unsigned)mouse_btn_seen, (unsigned)mouse_wheel_n,
                       (unsigned)mouse_pan_n, (unsigned)mouse_travel);
        }
    }
    for (u32 p = 1; p <= max_ports; p++) {
        u32 v = op_rd(PORTSC(p));
        if (!(v & (1u << 17))) continue;                                // CSC
        op_wr(PORTSC(p), (v & PORTSC_KEEP) | (v & 0x00FE0000u));        // ack all changes
        remove_below(p, 0, 0);
        if (v & 1) { mdelay(100); root_port_attach(p); }
    }
    for (int i = 0; i < ndev; i++) if (devs[i].slot && devs[i].hub && devs[i].hub_change) hub_service(&devs[i]);
}
#endif

int usbhid_init(void)
{
    USB_GUARD;
    ctl_buf = dma_alloc(512, 64);
    dbg_log("usb: pcie init...");
    if (pcie_init()) return -1;
    if (notify_xhci_reset()) dbg_log("usb: VL805 fw notify failed (continuing)");
    if (pcie_enable_xhci()) return -1;
    xhci_dma_checkpoint=dma_used;
    if (xhci_init(0)) return -1;
    usb_ok = 1;
    scan_root_ports();
    u32 live_slots=0,attempted=0;
    for(int i=0;i<MAX_DEV;i++) if(devs[i].slot) live_slots++;
    if(xhci_boot_recovery_claim(&attempted,cmd_wait.poisoned,(u32)ndev,live_slots)){
        dbg_log("xhci: boot command timeout; one empty-controller reset");
        usb_ok=0;
        if(xhci_init(1)){dbg_log("xhci: boot recovery failed; no further retry");return -1;}
        usb_ok=1;
        scan_root_ports();
        if(cmd_wait.poisoned) dbg_log("xhci: boot recovery command timeout; no further retry");
    }
    dbg_logdec("usb: keyboards: ", nkbd);
    return nkbd ? 0 : -1;
}

// Remote input (src/net/remote.c): `report` (boot-keyboard layout) is held
// on top of the real keyboards until the next call; all zero = released.
void usbhid_inject(const unsigned char *report)
{
    USB_GUARD;
    for (int i = 2; i < 8; i++) {            // F3 toggles the debug log, as on a keyboard
        if (report[i] != 0x3C) continue;
        int was = 0;
        for (int j = 2; j < 8; j++) if (inj[j] == 0x3C) was = 1;
        if (!was) hotkey(1);
    }
    for (int i = 0; i < 8; i++) inj[i] = report[i];
    note_taps(inj);
    remerge();
}

// Bring halted interrupt IN endpoints back: Reset Endpoint, fresh ring,
// Set TR Dequeue Pointer to its start (DCS 1), queue transfers, doorbell.
static void ep_recover(void)
{
    for (int i = 0; i < ndev; i++) {
        dev_t *dv = &devs[i];
        if (!dv->halted || !dv->slot) continue;
        u32 h = dv->halted;
        dv->halted = 0;
        for (u32 dci = 1; dci < 32; dci++) {
            if (!(h & (1u << dci))) continue;
            ring_t *r = 0;
            u8 *buf = 0;
            u32 len = 8, q = KBD_Q, tl = 8;
            if (dv->kbd && dci == dv->kbd_dci) { r = &dv->kring; buf = dv->kbuf; }
#if USE_PADS
            else if (dv->pad && dci == dv->pad_dci) { r = &dv->pring; buf = dv->pbuf; len = 64; q = PAD_Q; tl = dv->pad_mps; }
            else if (dv->mouse && dci == dv->mouse_dci) { r = &dv->mring; buf = dv->mbuf; len = 64; q = MOUSE_Q; tl = dv->mouse_mps; }
            else if (dv->hub && dci == dv->hub_dci) { r = &dv->hring; buf = dv->hbuf; q = 4; }
            else if (dv->xk && dci == dv->x_dci) { r = &dv->xring; buf = dv->xbuf; len = 64; q = MOUSE_Q; tl = dv->x_mps; }
#endif
            if (!r) continue;
            int a = cmd(0, 0, 0, (TRB_RESET_EP << 10) | (dci << 16) | (dv->slot << 24), 200);
            control(dv, 0x02, 1, 0, (u16)(0x80 | (dci / 2)), 0, 0);      // CLEAR_FEATURE(ENDPOINT_HALT): device toggle
            if (ring_init(r)) continue;
            u64 d = dma_addr(r->t) | 1;                                  // DCS = 1
            int b = cmd((u32)d, (u32)(d >> 32), 0, (TRB_SET_DEQ << 10) | (dci << 16) | (dv->slot << 24), 200);
            for (u32 k = 0; k < q; k++) {
                u32 n = r->enq;
                u64 ba = dma_addr(buf + n * len);
                ring_push(r, (u32)ba, (u32)(ba >> 32), tl, (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
            }
            doorbell(dv->slot, dci);
            char m[48] = "usb: slot xx ep xx recovered rs xx sd xx";
            put_hex(m + 10, dv->slot, 2); put_hex(m + 16, dci, 2);
            put_hex(m + 32, (u32)a & 0xff, 2); put_hex(m + 38, (u32)b & 0xff, 2);
            dbg_log(m);
        }
    }
}

int usbhid_unread(void) {
    USB_GUARD; return merged_fresh; }   // agent F hook: remote.c's key queue

static int usbhid_poll_locked(unsigned char *report)
{
    USB_GUARD;
    if (usb_ok) {
        ev_poll();
        ep_recover();
#if USE_PADS
        usb_pads_service();
#endif
    }
    if (!merged_fresh) return 0;
    merged_fresh = 0;
    for (int i = 0; i < 8; i++) report[i] = merged[i];

    // Add any key tapped since the last poll that is no longer held.
    int extra = 0;
    report[0] |= tapped_mod;
    for (int t = 0; t < ntapped; t++) {
        int held = 0, slot = -1;
        for (int i = 2; i < 8; i++) {
            if (report[i] == tapped[t]) held = 1;
            if (!report[i] && slot < 0) slot = i;
        }
        if (!held && slot >= 0) { report[slot] = tapped[t]; extra = 1; }
    }
    if (tapped_mod & ~merged[0]) extra = 1;
    tapped_mod = 0;
    ntapped = 0;
    // A tap was reported as held: deliver the real (released) state next poll.
    if (extra) merged_fresh = 1;
    return 1;
}
extern void osk_ov_kbd(unsigned char report[8]) __attribute__((weak));   // osk_ov.c: the OS keyboard types
int usbhid_poll(unsigned char *report)
{
    int result=usbhid_poll_locked(report);
    if (result && osk_ov_kbd) osk_ov_kbd(report);  // while it is up, keys go to it (and stay out of here)
    hotkeys_foreground();
    return result;
}

int usbhid_device_active(uint32_t id,int on)
{
    USB_GUARD;struct input_device d;if(inputdev_get(id,&d)||d.source!=IDEV_USB)return -1;
    if(d.kind==IDEV_PAD)return gamepad_set_active(d.backend,on);
    if(d.backend<0||d.backend>=ndev)return -1;dev_t *dv=devs+d.backend;if(!dv->slot)return -1;
    if(d.kind==IDEV_KEYBOARD){dv->kbd_block=!on;zero(dv->report,8);remerge();merged_fresh=1;}
    else if(d.kind==IDEV_MOUSE){dv->mouse_block=!on;for(int b=0;b<8;b++)if(dv->mouse_btn&(1u<<b))vinput_hw_mouse(VEV_MOUSE_BUTTON,b,0,0);dv->mouse_btn=0;}
    else return -1;
    if(on)inputdev_connect(d.key,d.kind,d.source,d.backend,d.vid,d.pid,d.name,d.player);else inputdev_enable(id,0);
    return 0;
}
#endif

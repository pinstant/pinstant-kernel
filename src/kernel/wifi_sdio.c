// wifi_sdio.c - SDIO host for the onboard Wi-Fi chip on the BCM2711 legacy
// EMMC controller (Arasan SDHCI, PERIPHERAL_BASE + 0x300000; Linux DT
// "mmcnr"), routed to the chip through GPIO 34-39 ALT3.
//
// Written for this project from the SD Host Controller and SDIO Simplified
// Specifications, our EMMC2 driver (emmc2.c: 32-bit register access only,
// bounded waits), and the Pi 400 device tree (sdio_pins, expgpio WL_ON).
// Polled PIO, no IRQ line, no DMA. docs/wifi-design.md 0/8.
// GPL-2.0-or-later (this project). Agent G.


#include "wifi_sdio.h"
#include "kernel.h"
#include "io.h"
#include "mb.h"
#include "dbg.h"

#define EMMC_BASE   (PERIPHERAL_BASE + 0x300000)
#define GPIO_BASE   (PERIPHERAL_BASE + 0x200000)
#define GPFSEL3     0x0C
#define GPPUPPDN2   0xEC      // BCM2711 pull control, GPIO 32-47 (2 bits each)

#define R_BLKSIZECNT 0x04
#define R_ARG1       0x08
#define R_CMDTM      0x0C
#define R_RESP0      0x10
#define R_DATA       0x20
#define R_STATUS     0x24
#define R_CONTROL0   0x28
#define R_CONTROL1   0x2C
#define R_INTERRUPT  0x30
#define R_IRPT_MASK  0x34
#define R_IRPT_EN    0x38
#define R_CONTROL2   0x3C

#define ST_CMD_INHIBIT  (1u << 0)
#define ST_DAT_INHIBIT  (1u << 1)

#define C1_CLK_INTLEN   (1u << 0)
#define C1_CLK_STABLE   (1u << 1)
#define C1_CLK_EN       (1u << 2)
#define C1_SRST_HC      (1u << 24)
#define C1_SRST_CMD     (1u << 25)
#define C1_SRST_DATA    (1u << 26)

#define C0_HCTL_DWIDTH  (1u << 1)
#define C0_HCTL_HS_EN   (1u << 2)

#define INT_CMD_DONE    (1u << 0)
#define INT_DATA_DONE   (1u << 1)
#define INT_WRITE_RDY   (1u << 4)
#define INT_READ_RDY    (1u << 5)
#define INT_CARD        (1u << 8)
#define INT_ERR         (1u << 15)
#define INT_CTO         (1u << 16)

#define TM_BLKCNT_EN    (1u << 1)
#define TM_DAT_READ     (1u << 4)
#define TM_MULTI        (1u << 5)
#define CMD_RSP_NONE    (0u << 16)
#define CMD_RSP_48      (2u << 16)
#define CMD_RSP_48B     (3u << 16)
#define CMD_CRCCHK      (1u << 19)
#define CMD_IXCHK       (1u << 20)
#define CMD_ISDATA      (1u << 21)
#define CMD_INDEX(i)    ((uint32_t)(i) << 24)

#define RSP_R1    (CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK)
#define RSP_R1B   (CMD_RSP_48B | CMD_CRCCHK | CMD_IXCHK)
#define RSP_R4    CMD_RSP_48                       // no CRC, no index
#define RSP_R5    (CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK)
#define RSP_R6    RSP_R1

// CCCR (function 0)
#define CCCR_IOEN       0x02
#define CCCR_IORDY      0x03
#define CCCR_IEN        0x04
#define CCCR_BUSCTL     0x07
#define CCCR_SPEED      0x13
#define FBR_BLKSIZE(f)  ((uint32_t)(f) * 0x100 + 0x10)

#define E_TIMEOUT  -2
#define E_IO       -1

static struct {
    uint32_t base_hz, clk_hz;
    uint32_t rca;
    uint16_t blksz[3];
    int ready;
} h;
static char err_text[64];

static inline uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(EMMC_BASE + r); }
static inline void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(EMMC_BASE + r) = v; }

void wifi_udelay(uint32_t us)
{
    uint64_t d = read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000;
    while (read_cntpct() < d) { }
}
static inline uint64_t deadline_us(uint32_t us)
{
    return read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000;
}

static void set_err(const char *s, uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    int i = 0;
    while (*s && i < 48) err_text[i++] = *s++;
    err_text[i++] = ' '; err_text[i++] = '0'; err_text[i++] = 'x';
    for (int k = 28; k >= 0; k -= 4) err_text[i++] = hx[(v >> k) & 15];
    err_text[i] = 0;
}
const char *wifi_sdio_error(void) { return err_text; }
uint32_t wifi_sdio_clock(void) { return h.clk_hz; }

// ---------------------------------------------------------- mailbox ---
static int prop(uint32_t tag, uint32_t a, uint32_t b)
{
    mbox[0] = 8 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = tag; mbox[3] = 8; mbox[4] = 0;
    mbox[5] = a; mbox[6] = b;
    mbox[7] = MBOX_TAG_LAST;
    return mbox_call(MBOX_CH_PROP) ? 0 : -1;
}
#define TAG_SET_CLOCK_STATE 0x00038001
#define TAG_SET_GPIO_STATE  0x00038041
#define CLK_EMMC            1           // legacy EMMC (not EMMC2 = 12)
#define EXPGPIO_WL_ON       (128 + 1)   // bcm2711-rpi-400.dts: expgpio line 1 "WL_ON"

// ----------------------------------------------------------- host ---
static int reset_lines(uint32_t bits)
{
    wr(R_CONTROL1, rd(R_CONTROL1) | bits);
    uint64_t d = deadline_us(100000);
    while (rd(R_CONTROL1) & bits)
        if (read_cntpct() > d) return E_IO;
    return 0;
}

static int wait_inhibit(uint32_t mask, uint32_t us)
{
    uint64_t d = deadline_us(us);
    while (rd(R_STATUS) & mask)
        if (read_cntpct() > d) return E_IO;
    return 0;
}

static int set_clock(uint32_t hz)
{
    if (wait_inhibit(ST_CMD_INHIBIT | ST_DAT_INHIBIT, 100000)) { set_err("clk: bus busy", rd(R_STATUS)); return E_IO; }
    uint32_t c1 = rd(R_CONTROL1);
    c1 &= ~C1_CLK_EN;
    wr(R_CONTROL1, c1);
    wifi_udelay(10);
    uint32_t n = 0;                                   // f = base / (2n), n = 0 -> base
    if (hz < h.base_hz) {
        n = (h.base_hz + 2 * hz - 1) / (2 * hz);
        if (n > 0x3FF) n = 0x3FF;
    }
    c1 &= ~(0xFFFFu | (0xFu << 16));
    c1 |= (n & 0xFF) << 8 | ((n >> 8) & 3) << 6 | C1_CLK_INTLEN | (0xEu << 16);
    wr(R_CONTROL1, c1);
    uint64_t d = deadline_us(100000);
    while (!(rd(R_CONTROL1) & C1_CLK_STABLE))
        if (read_cntpct() > d) { set_err("clk: not stable", rd(R_CONTROL1)); return E_IO; }
    wr(R_CONTROL1, c1 | C1_CLK_EN);
    wifi_udelay(100);
    h.clk_hz = n ? h.base_hz / (2 * n) : h.base_hz;
    return 0;
}

static int cmd(uint32_t idx, uint32_t arg, uint32_t flags, uint32_t tm, uint32_t *resp)
{
    uint32_t inh = ST_CMD_INHIBIT;
    if ((flags & CMD_ISDATA) || (flags & CMD_RSP_48B) == CMD_RSP_48B) inh |= ST_DAT_INHIBIT;
    if (wait_inhibit(inh, 500000)) {
        set_err("cmd: inhibit", rd(R_STATUS));
        reset_lines(C1_SRST_CMD | C1_SRST_DATA);
        return E_IO;
    }
    wr(R_INTERRUPT, ~INT_CARD);                       // keep the card IRQ latch
    wr(R_ARG1, arg);
    wr(R_CMDTM, CMD_INDEX(idx) | flags | tm);
    uint64_t d = deadline_us(100000);
    uint32_t irq;
    for (;;) {
        irq = rd(R_INTERRUPT);
        if (irq & (INT_CMD_DONE | INT_ERR)) break;
        if (read_cntpct() > d) { irq = INT_ERR | INT_CTO; break; }
    }
    if (irq & INT_ERR) {
        wr(R_INTERRUPT, ~INT_CARD);
        reset_lines(C1_SRST_CMD);
        if (flags & CMD_ISDATA) reset_lines(C1_SRST_DATA);
        if (irq & INT_CTO) { set_err("cmd timeout, idx", idx); return E_TIMEOUT; }
        set_err("cmd error irq", irq);
        return E_IO;
    }
    wr(R_INTERRUPT, INT_CMD_DONE);
    if (resp) *resp = rd(R_RESP0);
    if ((flags & CMD_RSP_48B) == CMD_RSP_48B && !(flags & CMD_ISDATA)) {
        d = deadline_us(500000);
        for (;;) {
            irq = rd(R_INTERRUPT);
            if (irq & (INT_DATA_DONE | INT_ERR)) break;
            if (read_cntpct() > d) break;
        }
        wr(R_INTERRUPT, INT_DATA_DONE);
        if (wait_inhibit(ST_DAT_INHIBIT, 500000)) { set_err("busy timeout", idx); return E_IO; }
    }
    return 0;
}

static int data_phase(uint8_t *buf, uint32_t blocks, uint32_t bsz, int write)
{
    uint32_t rdy = write ? INT_WRITE_RDY : INT_READ_RDY;
    volatile uint32_t *dr = (volatile uint32_t *)(EMMC_BASE + R_DATA);
    for (uint32_t b = 0; b < blocks; b++) {
        uint64_t d = deadline_us(200000);
        uint32_t irq;
        for (;;) {
            irq = rd(R_INTERRUPT);
            if (irq & (rdy | INT_ERR)) break;
            if (read_cntpct() > d) { set_err(write ? "wr: timeout blk" : "rd: timeout blk", b); return E_TIMEOUT; }
        }
        if (irq & INT_ERR) { set_err(write ? "wr: data error" : "rd: data error", irq); return E_IO; }
        wr(R_INTERRUPT, rdy);
        uint32_t words = (bsz + 3) / 4;
        uint32_t *w = (uint32_t *)buf;               // callers pass 4-byte aligned buffers
        if (write) for (uint32_t i = 0; i < words; i++) *dr = w[i];
        else       for (uint32_t i = 0; i < words; i++) w[i] = *dr;
        buf += bsz;
    }
    uint64_t d = deadline_us(500000);
    for (;;) {
        uint32_t irq = rd(R_INTERRUPT);
        if (irq & INT_ERR) { set_err("xfer error irq", irq); return E_IO; }
        if (irq & INT_DATA_DONE) break;
        if (read_cntpct() > d) { set_err("xfer: no complete", irq); return E_TIMEOUT; }
    }
    wr(R_INTERRUPT, ~INT_CARD);
    return 0;
}

static void recover(void)
{
    wr(R_INTERRUPT, ~INT_CARD);
    reset_lines(C1_SRST_CMD | C1_SRST_DATA);
}

// ----------------------------------------------------------- SDIO ---
// CMD52: R/W(31) func(30:28) RAW(27) addr(25:9) data(7:0). R5: flags(15:8) data(7:0)
static int cmd52(int write, int func, uint32_t addr, uint8_t in, uint8_t *out)
{
    uint32_t arg = (write ? 1u << 31 : 0) | ((uint32_t)func & 7) << 28 |
                   (addr & 0x1FFFF) << 9 | (write ? in : 0);
    uint32_t r;
    int e = cmd(52, arg, RSP_R5, 0, &r);
    if (e) return e;
    if (r & 0xCB00) { set_err("cmd52 r5 flags", r); return E_IO; }   // COM_CRC|ILLEGAL|ERROR|FUNC|OOR
    if (out) *out = (uint8_t)r;
    return 0;
}

int wifi_sdio_rd1(int func, uint32_t addr, uint8_t *out) { return cmd52(0, func, addr, 0, out); }
int wifi_sdio_wr1(int func, uint32_t addr, uint8_t val)  { return cmd52(1, func, addr, val, 0); }

// CMD53: R/W(31) func(30:28) block(27) OPcode=incr(26) addr(25:9) count(8:0)
static int cmd53(int write, int func, uint32_t addr, uint8_t *buf, uint32_t count, int block)
{
    uint32_t bsz = block ? h.blksz[func] : count;
    uint32_t nblk = block ? count : 1;
    uint32_t arg = (write ? 1u << 31 : 0) | ((uint32_t)func & 7) << 28 |
                   (block ? 1u << 27 : 0) | (1u << 26) | (addr & 0x1FFFF) << 9 |
                   (count & 0x1FF);
    wr(R_BLKSIZECNT, bsz | nblk << 16);
    uint32_t tm = (write ? 0 : TM_DAT_READ) | (block ? TM_BLKCNT_EN | TM_MULTI : 0);
    uint32_t r;
    int e = cmd(53, arg, RSP_R5 | CMD_ISDATA, tm, &r);
    if (!e && (r & 0xCB00)) { set_err("cmd53 r5 flags", r); e = E_IO; }
    if (!e) e = data_phase(buf, nblk, bsz, write);
    if (e) recover();
    return e;
}

static int xfer(int write, int func, uint32_t addr, uint8_t *buf, size_t len)
{
    uint32_t bs = h.blksz[func] ? h.blksz[func] : 64;
    while (len) {
        int e;
        size_t n;
        if (len >= bs) {
            uint32_t blocks = (uint32_t)(len / bs);
            if (blocks > 511) blocks = 511;
            n = (size_t)blocks * bs;
            e = cmd53(write, func, addr, buf, blocks, 1);
        } else {
            n = len;
            e = cmd53(write, func, addr, buf, (uint32_t)n, 0);
        }
        if (e) return e;
        buf += n; len -= n;
        if (func == 1) addr += (uint32_t)n;           // F2 is a FIFO: same address
    }
    return 0;
}

int wifi_sdio_read(int func, uint32_t addr, void *buf, size_t len)
{
    return xfer(0, func, addr, (uint8_t *)buf, len);
}
int wifi_sdio_write(int func, uint32_t addr, const void *buf, size_t len)
{
    return xfer(1, func, addr, (uint8_t *)(uintptr_t)buf, len);
}

int wifi_sdio_func_request(int func)
{
    uint8_t v;
    if (wifi_sdio_rd1(0, CCCR_IOEN, &v)) return E_IO;
    if (wifi_sdio_wr1(0, CCCR_IOEN, v | (1u << func))) return E_IO;
    return 0;
}

int wifi_sdio_func_ready(int func)
{
    uint8_t v;
    if (wifi_sdio_rd1(0, CCCR_IORDY, &v)) return E_IO;
    return (v >> func) & 1;
}

int wifi_sdio_func_enable(int func, uint32_t timeout_ms)
{
    if (wifi_sdio_func_request(func)) return E_IO;
    uint64_t d = deadline_ms(timeout_ms);
    for (;;) {
        int r = wifi_sdio_func_ready(func);
        if (r < 0) return r;
        if (r) return 0;
        if (expired(d)) { set_err("func not ready", (uint32_t)func); return E_TIMEOUT; }
        wifi_udelay(1000);
    }
}

int wifi_sdio_func_disable(int func)
{
    uint8_t v;
    if (wifi_sdio_rd1(0, CCCR_IOEN, &v)) return E_IO;
    return wifi_sdio_wr1(0, CCCR_IOEN, v & ~(1u << func));
}

int wifi_sdio_card_irq(void) { return (rd(R_INTERRUPT) & INT_CARD) != 0; }

int wifi_sdio_card_irq_enable(void)
{
    if (wifi_sdio_wr1(0, CCCR_IEN, 0x07)) return E_IO;          // master + F1 + F2
    wr(R_IRPT_MASK, rd(R_IRPT_MASK) | INT_CARD);                // latch status, no IRQ line
    return 0;
}

static int set_blksz(int func, uint16_t n)
{
    if (wifi_sdio_wr1(0, FBR_BLKSIZE(func), (uint8_t)n)) return E_IO;
    if (wifi_sdio_wr1(0, FBR_BLKSIZE(func) + 1, (uint8_t)(n >> 8))) return E_IO;
    h.blksz[func] = n;
    return 0;
}

static void pins_to_sdio(void)
{
    volatile uint32_t *fsel3 = (volatile uint32_t *)(GPIO_BASE + GPFSEL3);
    volatile uint32_t *pull2 = (volatile uint32_t *)(GPIO_BASE + GPPUPPDN2);
    uint32_t v = *fsel3;
    v &= 0x00000FFFu;                 // keep GPIO 30-33
    v |= 0x3FFFF000u;                 // GPIO 34-39 = ALT3 (111): SD1 -> legacy EMMC
    *fsel3 = v;
    v = *pull2;
    v &= ~0x0000FFF0u;                // GPIO 34-39 pulls
    v |= 0x00005540u;                 // 34 none (CLK), 35-39 pull-up (CMD, DAT0-3)
    *pull2 = v;
}

void wifi_sdio_power_off(void)
{
    wr(R_CONTROL1, rd(R_CONTROL1) & ~C1_CLK_EN);
    prop(TAG_SET_GPIO_STATE, EXPGPIO_WL_ON, 0);
    h.ready = 0;
}

// Chip power, in two calls so the caller can wait between them without
// blocking: WL_ON low (hold >= 20 ms), then pins + clock + WL_ON high (the
// chip needs ~150 ms before it answers CMD5).
void wifi_sdio_power_reset(void)
{
    err_text[0] = 0;
    h.ready = 0;
    prop(TAG_SET_GPIO_STATE, EXPGPIO_WL_ON, 0);
}

void wifi_sdio_power_on(void)
{
    pins_to_sdio();
    prop(TAG_SET_CLOCK_STATE, CLK_EMMC, 1);
    h.base_hz = mbox_get_clock(CLK_EMMC);
    if (!h.base_hz) h.base_hz = 200000000u;
    prop(TAG_SET_GPIO_STATE, EXPGPIO_WL_ON, 1);
}

int wifi_sdio_init(uint32_t max_hz)
{
    uint32_t r = 0;
    int e;
    err_text[0] = 0;
    h.ready = 0;

    wr(R_CONTROL2, 0);
    if (reset_lines(C1_SRST_HC)) { set_err("host reset stuck", rd(R_CONTROL1)); return E_IO; }
    wr(R_CONTROL0, 0x0F00);                            // SDHCI bus power 3.3 V (ignored by Arasan), 1-bit
    wifi_udelay(2000);
    wr(R_IRPT_EN, 0);                                  // polled
    wr(R_IRPT_MASK, 0xFFFFFFFFu & ~INT_CARD);
    wr(R_INTERRUPT, 0xFFFFFFFFu);
    if (set_clock(400000)) return E_IO;
    wifi_udelay(1000);                                 // >= 74 clocks

    cmd(0, 0, CMD_RSP_NONE, 0, 0);                     // GO_IDLE (SDIO ignores it; harmless)
    wifi_udelay(1000);

    // CMD5 (IO_SEND_OP_COND): first with 0 to read the OCR, then with 3.2-3.4 V
    if ((e = cmd(5, 0, RSP_R4, 0, &r))) { set_err("CMD5 no answer", (uint32_t)e); return e; }
    uint64_t d = deadline_ms(1000);
    for (;;) {
        if ((e = cmd(5, 0x00300000u, RSP_R4, 0, &r))) { set_err("CMD5 failed", (uint32_t)e); return e; }
        if (r & 0x80000000u) break;                    // C: card ready
        if (expired(d)) { set_err("CMD5 never ready", r); return E_TIMEOUT; }
        wifi_udelay(10000);
    }
    if (((r >> 28) & 7) < 2) { set_err("too few functions", r); return E_IO; }

    if ((e = cmd(3, 0, RSP_R6, 0, &r))) { set_err("CMD3 failed", (uint32_t)e); return e; }
    h.rca = r >> 16;
    if ((e = cmd(7, h.rca << 16, RSP_R1B, 0, &r))) { set_err("CMD7 failed", (uint32_t)e); return e; }

    // 4-bit bus (CCCR bus interface control: width 10b, card-detect pull-up off)
    uint8_t v;
    if (wifi_sdio_rd1(0, CCCR_BUSCTL, &v)) return E_IO;
    if (wifi_sdio_wr1(0, CCCR_BUSCTL, (uint8_t)((v & ~3u) | 0x82))) return E_IO;
    wr(R_CONTROL0, rd(R_CONTROL0) | C0_HCTL_DWIDTH);

    // High speed if the card supports it (CCCR 0x13: SHS bit 0 -> EHS bit 1)
    uint32_t target = 25000000u;
    if (max_hz > 25000000u && wifi_sdio_rd1(0, CCCR_SPEED, &v) == 0 && (v & 1)) {
        if (wifi_sdio_wr1(0, CCCR_SPEED, (uint8_t)(v | 2)) == 0) {
            wr(R_CONTROL0, rd(R_CONTROL0) | C0_HCTL_HS_EN);
            target = 50000000u;
        }
    }
    if (target > max_hz) target = max_hz;
    if (set_clock(target)) return E_IO;

    // Block sizes: F0 64 (unused), F1 backplane 64, F2 WLAN frames 512
    h.blksz[0] = 64;
    if (set_blksz(0, 64) || set_blksz(1, 64) || set_blksz(2, 512)) { set_err("blksz", 0); return E_IO; }
    h.ready = 1;
    return 0;
}


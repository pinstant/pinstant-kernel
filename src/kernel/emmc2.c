// emmc2.c - BCM2711 EMMC2 SD card driver (SDHCI 3.0 register set, PIO).
//
// Written for this project from the SD Physical Layer Simplified Spec and
// the SD Host Controller Simplified Spec 3.00; Linux sdhci.c/sdhci-iproc.c
// consulted for the BCM2711 quirks (32-bit register access only; auto-CMD12
// for multi-block transfers; broken card detect -> polling). GPL-2.0-or-later.
//
// Every register access is a 32-bit word (the iproc/BCM wrapper drops
// narrower writes), and every wait is bounded.


#include "emmc2.h"
#include "boot_motion.h"
#include <stddef.h>
#include "kernel.h"
#include "io.h"
#include "mb.h"
#include "dbg.h"

#define EMMC2_BASE (PERIPHERAL_BASE + 0x340000)

#define R_ARG2       0x00
#define R_BLKSIZECNT 0x04
#define R_ARG1       0x08
#define R_CMDTM      0x0C
#define R_RESP0      0x10
#define R_RESP1      0x14
#define R_RESP2      0x18
#define R_RESP3      0x1C
#define R_DATA       0x20
#define R_STATUS     0x24     // present state
#define R_CONTROL0   0x28     // host ctrl 1 | power << 8 | block gap | wakeup
#define R_CONTROL1   0x2C     // clock ctrl | timeout << 16 | sw reset << 24
#define R_INTERRUPT  0x30
#define R_IRPT_MASK  0x34     // status enable
#define R_IRPT_EN    0x38     // signal enable
#define R_CONTROL2   0x3C
#define R_CAPS0      0x40
#define R_VERSION    0xFC

// PRESENT_STATE
#define ST_CMD_INHIBIT  (1u << 0)
#define ST_DAT_INHIBIT  (1u << 1)

// CONTROL1
#define C1_CLK_INTLEN   (1u << 0)
#define C1_CLK_STABLE   (1u << 1)
#define C1_CLK_EN       (1u << 2)
#define C1_SRST_HC      (1u << 24)
#define C1_SRST_CMD     (1u << 25)
#define C1_SRST_DATA    (1u << 26)

// CONTROL0 (host control 1)
#define C0_HCTL_DWIDTH  (1u << 1)
#define C0_HCTL_HS_EN   (1u << 2)
#define C0_POWER_33V_ON (0x0Fu << 8)   // 3.3 V (111b) | bus power on

// INTERRUPT
#define INT_CMD_DONE    (1u << 0)
#define INT_DATA_DONE   (1u << 1)
#define INT_WRITE_RDY   (1u << 4)
#define INT_READ_RDY    (1u << 5)
#define INT_ERR         (1u << 15)
#define INT_CTO         (1u << 16)
#define INT_ERR_MASK    0xFFFF0000u

// CMDTM: transfer mode (low half) and command (high half)
#define TM_BLKCNT_EN    (1u << 1)
#define TM_AUTO_CMD12   (1u << 2)
#define TM_DAT_READ     (1u << 4)
#define TM_MULTI        (1u << 5)
#define CMD_RSP_NONE    (0u << 16)
#define CMD_RSP_136     (1u << 16)
#define CMD_RSP_48      (2u << 16)
#define CMD_RSP_48B     (3u << 16)
#define CMD_CRCCHK      (1u << 19)
#define CMD_IXCHK       (1u << 20)
#define CMD_ISDATA      (1u << 21)
#define CMD_ABORT       (3u << 22)
#define CMD_INDEX(i)    ((uint32_t)(i) << 24)

#define RSP_NONE  CMD_RSP_NONE
#define RSP_R1    (CMD_RSP_48 | CMD_CRCCHK | CMD_IXCHK)
#define RSP_R1B   (CMD_RSP_48B | CMD_CRCCHK | CMD_IXCHK)
#define RSP_R2    (CMD_RSP_136 | CMD_CRCCHK)
#define RSP_R3    CMD_RSP_48
#define RSP_R6    RSP_R1
#define RSP_R7    RSP_R1

#define E_TIMEOUT  -2     // no response (command timeout)
#define E_IO       -1

#ifdef EMMC2_HOST
uint32_t emmc2_host_rd(uint32_t r);
void emmc2_host_wr(uint32_t r, uint32_t value);
static inline uint32_t rd(uint32_t r) { return emmc2_host_rd(r); }
static inline void wr(uint32_t r, uint32_t v) { emmc2_host_wr(r, v); }
#else
static inline uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(EMMC2_BASE + r); }
static inline void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(EMMC2_BASE + r) = v; }
#endif

static void udelay(uint32_t us)
{
    uint64_t end = read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000;
    while (read_cntpct() < end) ;
}
static uint64_t deadline_us(uint32_t us) { return read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000; }

static struct {
    uint32_t base_hz;
    uint32_t rca;
    int      sdhc;           // block addressing
    int      ready;
    uint64_t sectors;
    uint32_t clk_hz;
    int      bus4;
    char     name[8];
    uint32_t cid[4];
    // probe state machine
    int      pstate;
    uint64_t pdeadline, pnext;
    uint32_t ocr_arg;
} c;

static char err_text[64];
static char desc_text[48];
static struct { int state; uint32_t count, block; const uint8_t *data; uint64_t deadline; } async_write;

static void set_err(const char *s, uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    int n = 0;
    while (*s && n < 48) err_text[n++] = *s++;
    if (v != 0xFFFFFFFFu) {
        err_text[n++] = ' '; err_text[n++] = '0'; err_text[n++] = 'x';
        for (int i = 28; i >= 0; i -= 4) err_text[n++] = hx[(v >> i) & 15];
    }
    err_text[n] = 0;
}

const char *emmc2_error(void) { return err_text; }
const char *emmc2_desc(void) { return desc_text; }
uint64_t emmc2_sectors(void) { return c.ready ? c.sectors : 0; }
uint32_t emmc2_present_state(void) { return rd(R_STATUS); }
int emmc2_identity(uint8_t out[16])
{
    if (!c.ready || !out) return -1;
    for (unsigned i = 0; i < 4; i++) for (unsigned j = 0; j < 4; j++)
        out[i * 4 + j] = (uint8_t)(c.cid[i] >> (j * 8));
    return 0;
}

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
    c1 &= ~(C1_CLK_EN);
    wr(R_CONTROL1, c1);
    udelay(10);
    uint32_t n = 0;                                   // f = base / (2n), n = 0 -> base
    if (hz < c.base_hz) {
        n = (c.base_hz + 2 * hz - 1) / (2 * hz);
        if (n > 0x3FF) n = 0x3FF;
    }
    c1 &= ~(0xFFFFu | (0xFu << 16));
    c1 |= (n & 0xFF) << 8 | ((n >> 8) & 3) << 6 | C1_CLK_INTLEN | (0xEu << 16);
    wr(R_CONTROL1, c1);
    uint64_t d = deadline_us(100000);
    while (!(rd(R_CONTROL1) & C1_CLK_STABLE))
        if (read_cntpct() > d) { set_err("clk: not stable", rd(R_CONTROL1)); return E_IO; }
    wr(R_CONTROL1, c1 | C1_CLK_EN);
    udelay(100);
    c.clk_hz = n ? c.base_hz / (2 * n) : c.base_hz;
    return 0;
}

// Issue a command; for data commands the caller runs the data phase after.
static int cmd(uint32_t idx, uint32_t arg, uint32_t flags, uint32_t tm, uint32_t resp[4])
{
    uint32_t inh = ST_CMD_INHIBIT;
    if ((flags & CMD_ISDATA) || (flags & CMD_RSP_48B) == CMD_RSP_48B) inh |= ST_DAT_INHIBIT;
    if (idx == 12) inh = ST_CMD_INHIBIT;              // abort may go while DAT is busy
    if (wait_inhibit(inh, 500000)) {
        set_err("cmd: inhibit", rd(R_STATUS));
        reset_lines(C1_SRST_CMD | C1_SRST_DATA);
        return E_IO;
    }
    wr(R_INTERRUPT, 0xFFFFFFFFu);
    wr(R_ARG1, arg);
    wr(R_CMDTM, CMD_INDEX(idx) | flags | tm);
    uint64_t d = deadline_us(idx == 41 ? 200000 : 100000);
    uint32_t irq;
    for (;;) {
        irq = rd(R_INTERRUPT);
        if (irq & (INT_CMD_DONE | INT_ERR)) break;
        if (read_cntpct() > d) { irq = INT_ERR | INT_CTO; break; }
    }
    if (irq & INT_ERR) {
        wr(R_INTERRUPT, 0xFFFFFFFFu);
        reset_lines(C1_SRST_CMD);
        if (flags & CMD_ISDATA) reset_lines(C1_SRST_DATA);
        if (irq & INT_CTO) { set_err("cmd timeout, idx", idx); return E_TIMEOUT; }
        set_err("cmd error irq", irq);
        return E_IO;
    }
    wr(R_INTERRUPT, INT_CMD_DONE);
    if (resp) {
        resp[0] = rd(R_RESP0);
        if ((flags & CMD_RSP_136) && !(flags & CMD_RSP_48)) {
            resp[1] = rd(R_RESP1); resp[2] = rd(R_RESP2); resp[3] = rd(R_RESP3);
        }
    }
    // R1b without data: wait for the busy signal to end (transfer complete)
    if ((flags & CMD_RSP_48B) == CMD_RSP_48B && !(flags & CMD_ISDATA)) {
        d = deadline_us(500000);
        for (;;) {
            irq = rd(R_INTERRUPT);
            if (irq & (INT_DATA_DONE | INT_ERR)) break;
            if (read_cntpct() > d) break;     // some cores don't flag it: DAT inhibit check below
        }
        wr(R_INTERRUPT, INT_DATA_DONE);
        if (wait_inhibit(ST_DAT_INHIBIT, 500000)) { set_err("busy timeout", idx); return E_IO; }
    }
    return 0;
}

static int acmd(uint32_t idx, uint32_t arg, uint32_t flags, uint32_t tm, uint32_t resp[4])
{
    uint32_t r[4];
    int e = cmd(55, c.rca << 16, RSP_R1, 0, r);
    if (e) return e;
    return cmd(idx, arg, flags, tm, resp);
}

// PIO data phase: n blocks of bsz bytes (bsz multiple of 4)
static int data_phase(uint8_t *buf, uint32_t blocks, uint32_t bsz, int write)
{
    uint32_t rdy = write ? INT_WRITE_RDY : INT_READ_RDY;
    volatile uint32_t *dr = (volatile uint32_t *)(EMMC2_BASE + R_DATA);
    for (uint32_t b = 0; b < blocks; b++) {
        uint64_t d = deadline_us(500000);
        uint32_t irq;
        for (;;) {
            irq = rd(R_INTERRUPT);
            if (irq & (rdy | INT_ERR)) break;
            if (read_cntpct() > d) { set_err(write ? "write: timeout blk" : "read: timeout blk", b); return E_TIMEOUT; }
        }
        if (irq & INT_ERR) { set_err(write ? "write: data error" : "read: data error", irq); return E_IO; }
        wr(R_INTERRUPT, rdy);
        uint32_t words = bsz / 4;
        if (((uintptr_t)buf & 3) == 0) {
            uint32_t *w = (uint32_t *)buf;
            if (write) for (uint32_t i = 0; i < words; i++) *dr = w[i];
            else       for (uint32_t i = 0; i < words; i++) w[i] = *dr;
        } else {
            for (uint32_t i = 0; i < words; i++) {
                uint8_t *p = buf + 4 * i;
                if (write) *dr = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
                else { uint32_t v = *dr; p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
            }
        }
        buf += bsz;
    }
    uint64_t d = deadline_us(write ? 1000000 : 500000);
    for (;;) {
        uint32_t irq = rd(R_INTERRUPT);
        if (irq & INT_ERR) { set_err("xfer error irq", irq); return E_IO; }
        if (irq & INT_DATA_DONE) break;
        if (read_cntpct() > d) { set_err("xfer: no complete", irq); return E_TIMEOUT; }
    }
    wr(R_INTERRUPT, 0xFFFFFFFFu);
    return 0;
}

static void recover(void)
{
    wr(R_INTERRUPT, 0xFFFFFFFFu);
    cmd(12, 0, RSP_R1B | CMD_ABORT, 0, 0);
    reset_lines(C1_SRST_CMD | C1_SRST_DATA);
}

// ---------------------------------------------------------------- probe ---

enum { P_IDLE, P_START, P_ACMD41, P_DONE };

void emmc2_probe_start(void)
{
    async_write.state = 0;
    c.ready = 0;
    c.sectors = 0;
    c.pstate = P_START;
    err_text[0] = 0;
}

void emmc2_stop(void)
{
    async_write.state = 0;
    c.ready = 0;
    c.sectors = 0;
    c.pstate = P_IDLE;
    // leave the controller clocked at 400 kHz idle; next probe resets it
}

// SD slot power and I/O voltage are on the firmware's GPIO expander
// (Linux bcm2711-rpi-4-b/400 DT: sd_vcc_reg = expgpio 6 "SD_PWR_ON",
// sd_io_1v8_reg = expgpio 4 "VDD_SD_IO_SEL"; expander lines are 128 + n
// in the firmware's SET_GPIO_STATE tag 0x00038041). A netbooted kernel can't
// assume the bootloader left the card powered, so power-cycle it once.
static int sd_gpio(unsigned pin, unsigned val)
{
    mbox[0] = 8 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00038041; mbox[3] = 8; mbox[4] = 0;
    mbox[5] = 128 + pin; mbox[6] = val;
    mbox[7] = MBOX_TAG_LAST;
    return mbox_call(MBOX_CH_PROP) ? 0 : -1;
}
static void sd_power(void)
{
    static int cycled;
    if (cycled) { sd_gpio(6, 1); return; }        // keep it on (cheap)
    cycled = 1;
    wr(R_CONTROL0, 0);                            // bus power off at the controller too
    sd_gpio(4, 0);                                // I/O at 3.3 V
    sd_gpio(6, 0);                                // card power off...
    udelay(50000);
    sd_gpio(6, 1);                                // ...and on again (fresh card state)
    udelay(50000);
    // EMMC2 clock: make sure the firmware has it running
    if (!mbox_get_clock(12)) mbox_set_clock(12, 100000000u);
}

static int probe_reset(void)
{
    sd_power();
    if (!c.base_hz) {
        // EMMC2 base clock from the firmware (clock id 12); caps as fallback
        uint32_t hz = mbox_get_clock(12);
        if (!hz) hz = ((rd(R_CAPS0) >> 8) & 0xFF) * 1000000u;
        if (!hz) hz = 100000000u;
        c.base_hz = hz;
    }
    wr(R_CONTROL2, 0);
    if (reset_lines(C1_SRST_HC)) { set_err("reset: stuck", rd(R_CONTROL1)); return E_IO; }
    wr(R_CONTROL0, C0_POWER_33V_ON);              // 3.3 V, bus power on, 1-bit
    udelay(2000);
    wr(R_IRPT_EN, 0);                             // polled, no IRQ lines
    wr(R_IRPT_MASK, 0xFFFFFFFFu);
    wr(R_INTERRUPT, 0xFFFFFFFFu);
    if (set_clock(400000)) return E_IO;
    udelay(1000);                                 // >= 74 clocks before CMD0
    return 0;
}

static int finish_init(void)
{
    uint32_t r[4];
    int e;
    if ((e = cmd(2, 0, RSP_R2, 0, r))) { set_err("CMD2 failed", (uint32_t)e); return e; }
    for (unsigned i = 0; i < 4; i++) c.cid[i] = r[i];
    // product name CID[103:64] (response is CID >> 8)
    c.name[0] = (char)(r[2] >> 24); c.name[1] = (char)(r[2] >> 16); c.name[2] = (char)(r[2] >> 8);
    c.name[3] = (char)r[2]; c.name[4] = (char)(r[1] >> 24); c.name[5] = 0;
    for (int i = 0; i < 5; i++) if (c.name[i] < 32 || c.name[i] > 126) c.name[i] = '?';
    if ((e = cmd(3, 0, RSP_R6, 0, r))) { set_err("CMD3 failed", (uint32_t)e); return e; }
    c.rca = r[0] >> 16;
    if ((e = cmd(9, c.rca << 16, RSP_R2, 0, r))) { set_err("CMD9 failed", (uint32_t)e); return e; }
    uint32_t csd_ver = (r[3] >> 22) & 3;
    if (csd_ver == 1) {
        uint32_t csize = (r[1] >> 8) & 0x3FFFFF;
        c.sectors = ((uint64_t)csize + 1) * 1024;
    } else if (csd_ver == 0) {
        uint32_t rbl = (r[2] >> 8) & 0xF;
        uint32_t csize = ((r[2] & 3) << 10) | (r[1] >> 22);
        uint32_t mult = (r[1] >> 7) & 7;
        c.sectors = (((uint64_t)csize + 1) << (mult + 2) << rbl) / 512;
    } else { set_err("unknown CSD", csd_ver); return E_IO; }
    if ((e = cmd(7, c.rca << 16, RSP_R1B, 0, r))) { set_err("CMD7 failed", (uint32_t)e); return e; }
    if (!c.sdhc && (e = cmd(16, 512, RSP_R1, 0, r))) { set_err("CMD16 failed", (uint32_t)e); return e; }

    // SCR: bus widths + spec version
    uint8_t scr[8] = { 0 };
    wr(R_BLKSIZECNT, 8 | (1u << 16));
    if ((e = acmd(51, 0, RSP_R1 | CMD_ISDATA, TM_DAT_READ, r)) == 0) e = data_phase(scr, 1, 8, 0);
    if (e) { recover(); set_err("ACMD51 failed", (uint32_t)e); return e; }
    int spec = scr[0] & 0xF;
    int widths = scr[1] & 0xF;

    if (widths & 4) {
        if ((e = acmd(6, 2, RSP_R1, 0, r))) { set_err("ACMD6 failed", (uint32_t)e); return e; }
        wr(R_CONTROL0, rd(R_CONTROL0) | C0_HCTL_DWIDTH);
        c.bus4 = 1;
    } else c.bus4 = 0;

    uint32_t target = 25000000;
    if (spec >= 1) {                              // CMD6 supported: try high speed
        uint8_t st[64];
        wr(R_BLKSIZECNT, 64 | (1u << 16));
        if ((e = cmd(6, 0x80FFFFF1u, RSP_R1 | CMD_ISDATA, TM_DAT_READ, r)) == 0) e = data_phase(st, 1, 64, 0);
        if (e) recover();
        else if ((st[16] & 0xF) == 1) {
            udelay(100);
            wr(R_CONTROL0, rd(R_CONTROL0) | C0_HCTL_HS_EN);
            target = 50000000;
        }
    }
    if (set_clock(target)) return E_IO;
    // sanity: the card must answer at the new speed
    if ((e = cmd(13, c.rca << 16, RSP_R1, 0, r))) { set_err("CMD13 at speed failed", (uint32_t)e); return e; }

    // description
    {
        char *d = desc_text;
        const char *t = c.sdhc ? (c.sectors > (64ULL << 21) ? "SDXC " : "SDHC ") : "SDSC ";
        while (*t) *d++ = *t++;
        for (int i = 0; c.name[i]; i++) *d++ = c.name[i];
        *d++ = ' ';
        uint32_t mhz = c.clk_hz / 1000000;
        if (mhz >= 10) *d++ = (char)('0' + mhz / 10);
        *d++ = (char)('0' + mhz % 10);
        t = c.bus4 ? "MHz 4bit" : "MHz 1bit";
        while (*t) *d++ = *t++;
        *d = 0;
    }
    c.ready = 1;
    return 0;
}

int emmc2_probe_step(void)
{
    uint32_t r[4];
    int e;
    switch (c.pstate) {
    case P_START:
        c.rca = 0;
        c.sdhc = 0;
        if (probe_reset()) { c.pstate = P_IDLE; return EMMC2_FAIL; }
        cmd(0, 0, RSP_NONE, 0, 0);
        udelay(1000);
        e = cmd(8, 0x1AA, RSP_R7, 0, r);
        if (e == 0 && (r[0] & 0xFFF) != 0x1AA) { set_err("CMD8 echo bad", r[0]); c.pstate = P_IDLE; return EMMC2_FAIL; }
        c.ocr_arg = 0x00FF8000u | (e == 0 ? (1u << 30) : 0);   // 2.7-3.6 V, HCS if v2
        if (e == E_TIMEOUT) {
            // v1 card or no card: CMD55 decides
            if (cmd(55, 0, RSP_R1, 0, r) == E_TIMEOUT) { c.pstate = P_IDLE; set_err("no card: CMD8+CMD55 no response", 0xFFFFFFFFu); return EMMC2_NOCARD; }
        } else if (e) { c.pstate = P_IDLE; return EMMC2_FAIL; }
        c.pdeadline = deadline_us(1500000);
        c.pnext = 0;
        c.pstate = P_ACMD41;
        return EMMC2_BUSY;
    case P_ACMD41:
        if (read_cntpct() < c.pnext) return EMMC2_BUSY;
        e = acmd(41, c.ocr_arg, RSP_R3, 0, r);
        if (e == E_TIMEOUT && !c.ocr_arg) { c.pstate = P_IDLE; return EMMC2_NOCARD; }
        if (e) {
            if (read_cntpct() > c.pdeadline) { c.pstate = P_IDLE; return EMMC2_FAIL; }
            c.pnext = deadline_us(10000);
            return EMMC2_BUSY;
        }
        if (!(r[0] & 0x80000000u)) {
            if (read_cntpct() > c.pdeadline) { set_err("ACMD41: card stays busy", r[0]); c.pstate = P_IDLE; return EMMC2_FAIL; }
            c.pnext = deadline_us(10000);
            return EMMC2_BUSY;
        }
        c.sdhc = (r[0] >> 30) & 1;
        e = finish_init();
        c.pstate = P_DONE;
        if (e) { c.ready = 0; return e == E_TIMEOUT ? EMMC2_NOCARD : EMMC2_FAIL; }
        return EMMC2_READY;
    case P_DONE:
        return c.ready ? EMMC2_READY : EMMC2_FAIL;
    default:
        return EMMC2_NOCARD;
    }
}

int emmc2_alive(void)
{
    if (!c.ready) return 0;
    if (async_write.state) return 1; /* CMD13 would collide with the live CMD25 */
    uint32_t r[4];
    if (cmd(13, c.rca << 16, RSP_R1, 0, r) == 0) return 1;
    // one retry (a CRC glitch shouldn't count as removal)
    if (cmd(13, c.rca << 16, RSP_R1, 0, r) == 0) return 1;
    c.ready = 0;
    return 0;
}

// ------------------------------------------------------------------- I/O ---

#define MAX_BLOCKS 0xFFFF

static int xfer(uint64_t lba, uint32_t count, uint8_t *buf, int write)
{
    if (!c.ready) { set_err("no card", 0xFFFFFFFFu); return E_IO; }
    /* A synchronous caller must serialize with an async command already on
     * the card. Its unavoidable card-busy wait remains bounded by poll's
     * timeout; the block queue prevents starting more writes before reads. */
    while (async_write.state) if (emmc2_write_poll() < 0) return E_IO;
    while (count) {
        /* During boot only, give the pure foreground painter a safe point
         * between complete commands (never pause a live PIO FIFO transfer).
         * No NET/input/storage callback under the caller's FS lock. */
        uint32_t limit = boot_motion_io_active() ? 128u : MAX_BLOCKS;
        uint32_t n = count > limit ? limit : count;
        uint64_t addr = c.sdhc ? lba : lba * 512;
        if (addr > 0xFFFFFFFFull) { set_err("lba out of range", (uint32_t)(lba >> 32)); return E_IO; }
        int e = 0;
        for (int attempt = 0; attempt < 2; attempt++) {
            wr(R_BLKSIZECNT, 512 | (n << 16));
            uint32_t tm = (write ? 0 : TM_DAT_READ) | (n > 1 ? (TM_MULTI | TM_BLKCNT_EN | TM_AUTO_CMD12) : 0);
            uint32_t idx = write ? (n > 1 ? 25 : 24) : (n > 1 ? 18 : 17);
            e = cmd(idx, (uint32_t)addr, RSP_R1 | CMD_ISDATA, tm, 0);
            if (!e) e = data_phase(buf, n, 512, write);
            if (!e) break;
            if (e == E_TIMEOUT && !emmc2_alive()) return e;   // card gone
            recover();
        }
        if (e) return e;
        lba += n; buf += (uint64_t)n * 512; count -= n;
        if (boot_motion_io_active()) boot_motion_poll();
    }
    return 0;
}

int emmc2_read(uint64_t lba, uint32_t count, void *buf) { return xfer(lba, count, buf, 0); }
int emmc2_write(uint64_t lba, uint32_t count, const void *buf) { return xfer(lba, count, (uint8_t *)buf, 1); }
int emmc2_write_busy(void) { return async_write.state != 0; }
int emmc2_write_start(uint64_t lba, uint32_t count, const void *buf)
{
    if (!c.ready || !buf || !count || count > 128 || lba >= c.sectors || count > c.sectors - lba) return E_IO;
    if (async_write.state || (rd(R_STATUS) & (ST_CMD_INHIBIT | ST_DAT_INHIBIT))) return 1;
    uint64_t address = c.sdhc ? lba : lba * 512;
    if (address > UINT32_MAX) return E_IO;
    wr(R_INTERRUPT, 0xffffffffu);
    wr(R_BLKSIZECNT, 512 | (count << 16)); wr(R_ARG1, (uint32_t)address);
    uint32_t tm = count > 1 ? TM_MULTI | TM_BLKCNT_EN | TM_AUTO_CMD12 : 0;
    async_write.count = count; async_write.block = 0; async_write.data = buf;
    async_write.deadline = deadline_us(1000000); async_write.state = 1;
    wr(R_CMDTM, CMD_INDEX(count > 1 ? 25 : 24) | RSP_R1 | CMD_ISDATA | tm);
    return 0;
}
int emmc2_write_poll(void)
{
    if (!async_write.state) return 1;
    uint32_t irq = rd(R_INTERRUPT);
    if (!c.ready || (irq & (INT_ERR | INT_ERR_MASK)) || read_cntpct() >= async_write.deadline) {
        set_err("async write stopped", irq);
        /* Do not spin in CMD12/reset recovery from a frame slice. Reprobe the
         * controller before further I/O; the queue retains its failed data. */
        c.ready = 0; async_write.state = 0; return E_IO;
    }
    if (async_write.state == 1) {
        if (!(irq & INT_CMD_DONE)) return 0;
        wr(R_INTERRUPT, INT_CMD_DONE); async_write.state = 2;
        return 2;
    }
    if (async_write.state == 2) {
        if (!(irq & INT_WRITE_RDY)) return 0;
        wr(R_INTERRUPT, INT_WRITE_RDY);
        const uint8_t *p = async_write.data + (size_t)async_write.block * 512;
        for (unsigned k = 0; k < 128; k++, p += 4)
            wr(R_DATA, (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
        if (++async_write.block == async_write.count) async_write.state = 3;
        async_write.deadline = deadline_us(1000000);
        return 2;
    }
    if (!(irq & INT_DATA_DONE) || (rd(R_STATUS) & ST_DAT_INHIBIT)) return 0;
    wr(R_INTERRUPT, INT_DATA_DONE); async_write.state = 0;
    return 1;
}


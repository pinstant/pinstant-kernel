// bt_uart.c - Bluetooth HCI UART (see bt_uart.h). Register use from the
// BCM2711 peripherals document (PL011, GPIO function select) and the
// Pi 400 device tree (expander line 0 = BT_ON). GPL-2.0-or-later. Agent G.
#include "bt_uart.h"
#include "kernel.h"
#include "io.h"
#include "mb.h"

#define BTU_BASE   (PERIPHERAL_BASE + 0x201000)     // UART0 (PL011)
#define BTU_DR     0x00
#define BTU_RSR    0x04
#define BTU_FR     0x18
#define BTU_IBRD   0x24
#define BTU_FBRD   0x28
#define BTU_LCRH   0x2C
#define BTU_CR     0x30
#define BTU_IFLS   0x34
#define BTU_IMSC   0x38
#define BTU_ICR    0x44
#define FR_RXFE    (1u << 4)
#define FR_TXFF    (1u << 5)
#define FR_BUSY    (1u << 3)
#define CR_EN      (1u << 0)
#define CR_TXE     (1u << 8)
#define CR_RXE     (1u << 9)
#define CR_RTSEN   (1u << 14)
#define CR_CTSEN   (1u << 15)
#define UART_CLK   48000000u                        // firmware default (init_uart_clock)

#define GPIO_BASE  (PERIPHERAL_BASE + 0x200000)
#define GPFSEL3    0x0C
#define GPPUPPDN1  0xE8                             // GPIO 16-31, 2 bits each
#define GPPUPPDN2  0xEC                             // GPIO 32-47
#define EXPGPIO_BT_ON (128 + 0)                      // bcm2711-rpi-400.dts: expgpio line 0 "BT_ON"

static inline uint32_t rd(uint32_t o) { return *(volatile uint32_t *)(BTU_BASE + o); }
static inline void wr(uint32_t o, uint32_t v) { *(volatile uint32_t *)(BTU_BASE + o) = v; }
static uint32_t errs;

void bt_power(int on)
{
    mbox[0] = 8 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00038041; mbox[3] = 8; mbox[4] = 0;     // SET_GPIO_STATE
    mbox[5] = EXPGPIO_BT_ON; mbox[6] = on ? 1 : 0;
    mbox[7] = MBOX_TAG_LAST;
    mbox_call(MBOX_CH_PROP);
}

static void pins(void)
{
    volatile uint32_t *fsel3 = (volatile uint32_t *)(GPIO_BASE + GPFSEL3);
    uint32_t v = *fsel3;
    v &= ~0x00000FFFu;                   // GPIO 30-33
    v |= 0x00000FFFu;                    // ALT3 (111): CTS0, RTS0, TXD0, RXD0
    *fsel3 = v;
    volatile uint32_t *p1 = (volatile uint32_t *)(GPIO_BASE + GPPUPPDN1);
    volatile uint32_t *p2 = (volatile uint32_t *)(GPIO_BASE + GPPUPPDN2);
    *p1 = (*p1 & ~(0xFu << 28)) | (0x5u << 28);         // 30, 31 pull-up (CTS, RTS idle high)
    *p2 = (*p2 & ~0xFu) | 0x4u;                          // 32 TX none, 33 RX pull-up
}

static void divisors(uint32_t baud)
{
    // divisor = clk / (16 baud), fraction in 64ths, rounded
    uint32_t d64 = (uint32_t)(((uint64_t)UART_CLK * 4 + baud / 2) / baud);
    wr(BTU_IBRD, d64 >> 6);
    wr(BTU_FBRD, d64 & 63);
}

int bt_uart_init(uint32_t baud)
{
    wr(BTU_CR, 0);
    uint64_t d = read_cntpct() + read_cntfrq() / 100;
    while ((rd(BTU_FR) & FR_BUSY) && read_cntpct() < d) { }
    pins();
    wr(BTU_IMSC, 0);
    wr(BTU_ICR, 0x7FF);
    divisors(baud);
    wr(BTU_LCRH, (3u << 5) | (1u << 4));                 // 8 bits, FIFOs on
    wr(BTU_IFLS, 0x12);                                   // RX 1/2, TX 1/2 (RTS drops near full)
    wr(BTU_CR, CR_EN | CR_TXE | CR_RXE | CR_RTSEN | CR_CTSEN);
    while (!(rd(BTU_FR) & FR_RXFE)) (void)rd(BTU_DR);    // stale bytes
    return 0;
}

int bt_uart_set_baud(uint32_t baud)
{
    uint64_t d = read_cntpct() + read_cntfrq() / 100;
    while ((rd(BTU_FR) & FR_BUSY) && read_cntpct() < d) { }   // the last byte out at the old rate
    uint32_t cr = rd(BTU_CR);
    wr(BTU_CR, 0);
    divisors(baud);
    wr(BTU_LCRH, (3u << 5) | (1u << 4));                 // a LCRH write latches the divisors
    wr(BTU_CR, cr);
    return 0;
}

size_t bt_uart_write(const uint8_t *p, size_t n, uint32_t timeout_us)
{
    uint64_t d = read_cntpct() + (uint64_t)read_cntfrq() * timeout_us / 1000000;
    size_t k = 0;
    while (k < n) {
        if (rd(BTU_FR) & FR_TXFF) { if (read_cntpct() >= d) break; continue; }
        wr(BTU_DR, p[k++]);
    }
    return k;
}

size_t bt_uart_read(uint8_t *p, size_t cap)
{
    size_t k = 0;
    while (k < cap && !(rd(BTU_FR) & FR_RXFE)) {
        uint32_t v = rd(BTU_DR);
        if (v & 0xF00) { errs++; wr(BTU_RSR, 0); }       // OE / BE / PE / FE
        p[k++] = (uint8_t)v;
    }
    return k;
}

uint32_t bt_uart_errors(void) { return errs; }
uint32_t bt_uart_flags(void) { return rd(BTU_FR); }

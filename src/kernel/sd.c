#include "sd.h"
#include "io.h"
#include "kernel.h"

// --- SD-over-SPI for the Pi 400's onboard microSD slot ---------------------
//
// We drive SPI0 by hand (no DMA, no interrupts) and talk to the card in SPI
// mode (CMD0 -> CMD8 -> CMD55/ACMD41 -> CMD17). The four signals for the 400's
// built-in SD slot are wired to these BCM2711 pins (confirmed against the Pi 4
// / rpi4-osdev pin map):
//
//   SCLK = GPIO18   MOSI = GPIO19   MISO = GPIO16   CS = GPIO17
//
// SCLK/MOSI/MISO use SPI0 alternate function (alt0 = func 4); CS is a plain
// GPIO output we toggle to select the card.

// GPIO (0x7e200000 in 32-bit) and SPI0 (0x7e204000) off the peripheral base.
#define GPIO_BASE   (PERIPHERAL_BASE + 0x00200000)
#define SPI0_BASE   (PERIPHERAL_BASE + 0x00204000)

// GPIO register offsets
#define GPFSEL1     (GPIO_BASE + 0x04)   // pin function select, pins 15-19
#define GPSET0      (GPIO_BASE + 0x1C)   // drive pins 0-31 high (write 1s)
#define GPCLR0      (GPIO_BASE + 0x28)   // drive pins 0-31 low  (write 1s)
#define GPPUD       (GPIO_BASE + 0x94)   // pull-up/down control
#define GPPUDCLK0   (GPIO_BASE + 0x98)   // pull-up/down clock, pins 0-31

// SPI0 register offsets
#define SPI0_CS     (SPI0_BASE + 0x00)   // control + status
#define SPI0_FIFO   (SPI0_BASE + 0x04)   // data FIFO
#define SPI0_CLK    (SPI0_BASE + 0x08)   // clock divider

// SPI0_CS bits (BCM2711 ARM Peripherals doc, SPI "CS" register)
#define SPI0_CLEAR  (3u << 4)            // clear TX+RX FIFOs
#define SPI0_TA     (1u << 7)            // transfer active
#define SPI0_TXD    (1u << 18)           // TX FIFO can accept data
#define SPI0_RXD    (1u << 17)           // RX FIFO contains data
// Mode 0 (CPOL=0, CPHA=0) + MSB-first is what SD cards want, so no extra bits.
#define SPI0_CTRL   SPI0_TA

// Every wait is bounded. Once one byte times out the bus is dead, so the
// rest of the bring-up fails fast instead of timing out byte by byte.
#define SPI_BYTE_TIMEOUT_MS 5
static int spi_dead;

// Clock divider: core clock (~250 MHz) / divider. Slow for the init commands,
// fast once we're in the data state.
#define SD_CLK_SLOW 255
#define SD_CLK_FAST 8

// SD command bytes: 0x40 | (cmd << 1)
#define SD_CMD0  0x40                    // GO_IDLE_STATE
#define SD_CMD8  0x48                    // SEND_IF_COND
#define SD_CMD55 0xAE                    // APP_CMD
#define SD_CMD41 0x92                    // (ACMD) SEND_OP_COND
#define SD_CMD17 0x62                    // READ_SINGLE_BLOCK

// One full-duplex byte: clock it out, return what came back.
// Returns 0xFF (idle bus) on timeout and latches spi_dead.
static unsigned char spi_xfer(unsigned char out)
{
    if (spi_dead) return 0xFF;
    uint64_t d = deadline_ms(SPI_BYTE_TIMEOUT_MS);
    mmio_write(SPI0_CS, SPI0_CTRL);
    while (!(mmio_read(SPI0_CS) & SPI0_TXD))
        if (expired(d)) { spi_dead = 1; return 0xFF; }
    mmio_write(SPI0_FIFO, out);
    while (!(mmio_read(SPI0_CS) & SPI0_RXD))
        if (expired(d)) { spi_dead = 1; return 0xFF; }
    return (unsigned char)mmio_read(SPI0_FIFO);
}

static void gpio_cs(int selected)
{
    // CS is active-low: selected -> GPIO17 = 0.
    if (selected) mmio_write(GPCLR0, 1u << 17); else mmio_write(GPSET0, 1u << 17);
}

static void spi_setup(void)
{
    // Pin 16 (MISO), 18 (SCLK), 19 (MOSI) -> alt0 (0b100); pin 17 (CS) -> output.
    // GPFSEL1 holds pins 10-19, 3 bits each at (pin-10)*3: 16=[20:18],
    // 17=[23:21], 18=[26:24], 19=[29:27]. Read-modify-write so the UART on
    // pins 14/15 is left alone. (The old 0x4420 constant assumed pin 15 at
    // bit 0 and actually switched pins 11/13/14 - clobbering the UART.)
    // NOTE: on the Pi 400 the microSD slot is wired to the EMMC2 controller,
    // not to these GPIOs, so this SPI path finds no card; it now just fails
    // quickly instead of hanging. A real EMMC2 driver is needed for games/.
    unsigned int f1 = mmio_read(GPFSEL1);
    f1 &= ~(0xFFFu << 18);
    f1 |= (4u << 18) | (1u << 21) | (4u << 24) | (4u << 27);
    mmio_write(GPFSEL1, f1);

    // Pull MISO + CS up so the line idles high when the card is deselected.
    mmio_write(GPPUD, 2);
    for (volatile int i = 0; i < 100; i++);
    mmio_write(GPPUDCLK0, (1u << 16) | (1u << 17));
    for (volatile int i = 0; i < 100; i++);
    mmio_write(GPPUDCLK0, 0);

    gpio_cs(0);                          // start deselected (CS high)

    mmio_write(SPI0_CLK, SD_CLK_SLOW);   // slow clock for the init phase
    mmio_write(SPI0_CS, SPI0_CLEAR);     // mode 0, FIFOs cleared, idle
    spi_dead = 0;
}

// Send a 48-bit SD command, return the first (status) response byte.
static unsigned int sd_send_cmd(unsigned char cmd, unsigned int arg)
{
    spi_xfer(0xFF);                      // leading padding
    spi_xfer(cmd);
    spi_xfer((arg >> 24) & 0xFF);
    spi_xfer((arg >> 16) & 0xFF);
    spi_xfer((arg >> 8) & 0xFF);
    spi_xfer(arg & 0xFF);
    spi_xfer(0xFF);                      // command CRC (not checked)

    unsigned int status = 0xFF;
    for (int i = 0; i < 100; i++) {
        status = spi_xfer(0xFF);
        if (status != 0xFF) break;
    }
    return status;
}

int sd_init(void)
{
    spi_setup();

    // 74+ clocks with CS low to bring the card out of power-up.
    gpio_cs(1);
    for (int i = 0; i < 10; i++) spi_xfer(0xFF);

    // CMD0: GO_IDLE_STATE -> R1 = 0x01 (in idle)
    if (sd_send_cmd(SD_CMD0, 0) != 0x01) return -1;

    // CMD8: SEND_IF_COND (2.7-3.6 V, pattern 0xAA) -> R7 status (0x01 = idle)
    if (sd_send_cmd(SD_CMD8, 0x01AA) != 0x01) return -1;
    unsigned int echo = 0;
    for (int i = 0; i < 4; i++) echo = (echo << 8) | spi_xfer(0xFF);
    if ((echo & 0xFF) != 0xAA) return -1;

    // CMD55 + ACMD41 (HCS) until the card leaves the idle state (R1 bit0 = 0).
    int ready = 0;
    uint64_t d = deadline_ms(1000);      // spec: ACMD41 completes within 1 s
    for (int i = 0; i < 1000 && !expired(d) && !spi_dead; i++) {
        sd_send_cmd(SD_CMD55, 0);
        unsigned int r = sd_send_cmd(SD_CMD41, 0x40000000);
        if (r == 0x00) { ready = 1; break; }
        if (r != 0x01) return -1;        // 0x01 = still initializing
    }
    if (!ready) return -1;

    if (spi_dead) return -1;
    mmio_write(SPI0_CLK, SD_CLK_FAST);   // speed up for block reads
    return 0;
}

int sd_read_block(unsigned long lba, unsigned char *buf)
{
    // CMD17: READ_SINGLE_BLOCK, arg = 512-byte block number.
    if (sd_send_cmd(SD_CMD17, (unsigned int)lba) != 0x00) return -1;

    // Wait for the start-of-data token 0xFE (padded with 0xFF).
    unsigned char tok;
    int timeout = 1000;
    do { tok = spi_xfer(0xFF); } while (tok == 0xFF && --timeout);
    if (tok != 0xFE || spi_dead) return -1;

    for (unsigned int i = 0; i < 512; i++) buf[i] = spi_xfer(0xFF);
    spi_xfer(0xFF);                      // data CRC (2 bytes, not checked)
    spi_xfer(0xFF);
    return 0;
}

// bt_uart.h - the Bluetooth controller's HCI UART (docs/bt-design.md): the
// PL011 (UART0) on GPIO 30-33 (ALT3: TX, RX, CTS, RTS) with hardware flow
// control, and BT_ON on the expander. Polled for the bring-up: with RTS/CTS
// the controller stops sending when our FIFO fills, so nothing is lost; a
// DMA receive ring comes with HID streaming. GPL-2.0-or-later (this project). Agent G.
#ifndef BT_UART_H
#define BT_UART_H
#include <stdint.h>
#include <stddef.h>

void bt_power(int on);                         // BT_ON (expander line 0)
int  bt_uart_init(uint32_t baud);              // pins, 8N1, FIFOs, RTS/CTS. 0 ok
int  bt_uart_set_baud(uint32_t baud);          // after the controller switched (0xFC18)
// Write n bytes, waiting at most timeout_us for FIFO room: bytes written.
size_t bt_uart_write(const uint8_t *p, size_t n, uint32_t timeout_us);
// Read what has arrived (never waits): bytes read.
size_t bt_uart_read(uint8_t *p, size_t cap);
uint32_t bt_uart_flags(void);                  // PL011 FR (bit 0 CTS, 5 TX full, 4 RX empty)
uint32_t bt_uart_errors(void);                 // overrun / framing / break count
#endif

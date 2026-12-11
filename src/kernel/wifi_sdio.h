// wifi_sdio.h - SDIO host on the BCM2711 legacy EMMC controller (Arasan
// SDHCI at PERIPHERAL_BASE + 0x300000), wired to the onboard CYW43455/43456
// Wi-Fi chip through GPIO 34-39 (ALT3). Polled PIO, no IRQ line, no DMA.
// docs/wifi-design.md 0/8. GPL-2.0-or-later (this project). Agent G.
#ifndef WIFI_SDIO_H
#define WIFI_SDIO_H

#include <stdint.h>
#include <stddef.h>

// Chip power via WL_ON (firmware GPIO expander), non-blocking: reset (WL_ON
// low), wait >= 20 ms, power_on (pins, EMMC clock, WL_ON high), wait ~150 ms.
void wifi_sdio_power_reset(void);
void wifi_sdio_power_on(void);
// Then: reset the controller, enumerate the SDIO card (CMD0/5/3/7), switch to
// a 4-bit bus at up to `max_hz`, set the F1/F2 block sizes (64/512).
// 0 ok, < 0 error (wifi_sdio_error() says why).
int  wifi_sdio_init(uint32_t max_hz);
void wifi_sdio_power_off(void);              // WL_ON low, controller clock off
const char *wifi_sdio_error(void);
uint32_t wifi_sdio_clock(void);              // current SD clock (Hz)

// CMD52 (one byte). func 0..2, addr 17 bits. 0 ok.
int  wifi_sdio_rd1(int func, uint32_t addr, uint8_t *out);
int  wifi_sdio_wr1(int func, uint32_t addr, uint8_t val);
// CMD53, incrementing address. len multiple of 4; split into block mode
// (function block size) + byte mode for the remainder. buf 4-byte aligned.
int  wifi_sdio_read(int func, uint32_t addr, void *buf, size_t len);
int  wifi_sdio_write(int func, uint32_t addr, const void *buf, size_t len);

// Enable / disable an I/O function (CCCR IOEx), waiting for IORx.
int  wifi_sdio_func_enable(int func, uint32_t timeout_ms);
// Non-blocking halves: request (IOEx) and poll (1 ready, 0 not yet, < 0 error).
int  wifi_sdio_func_request(int func);
int  wifi_sdio_func_ready(int func);
int  wifi_sdio_func_disable(int func);

// SDIO card interrupt pending (DAT1 low, latched by the host as status bit
// 8). One MMIO read: this is the per-frame "anything to do?" check.
int  wifi_sdio_card_irq(void);
// Enable card-interrupt latching (CCCR IEN master + F1/F2) and the host bit.
int  wifi_sdio_card_irq_enable(void);

void wifi_udelay(uint32_t us);

#endif

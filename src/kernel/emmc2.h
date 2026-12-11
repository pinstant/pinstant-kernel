// emmc2.h - BCM2711 EMMC2 (SDHCI 3.0) SD card driver, PIO. GPL-2.0-or-later.
//
// The Pi 4/400 SD slot sits on EMMC2 at 0xFE340000 (low-peripheral mode;
// 0x7E340000 bus). No usable card-detect line (Linux DT: broken-cd), so
// presence is found by probing: emmc2_probe_* runs the init sequence in
// short non-blocking steps, and emmc2_alive() asks a ready card for its
// status (CMD13, ~50 us).
//
// 3.3 V signalling only; 25 MHz default speed, 50 MHz high speed when the
// card supports CMD6 switching; 4-bit bus. Data by PIO (no DMA, so no cache
// maintenance). Every wait has a timeout.
#ifndef EMMC2_H
#define EMMC2_H

#include <stdint.h>

enum {
    EMMC2_BUSY   = 0,     // probe still running: call emmc2_probe_step() again
    EMMC2_READY  = 1,     // card initialised, ready for I/O
    EMMC2_NOCARD = 2,     // nothing answered
    EMMC2_FAIL   = 3      // a card answered but init failed (see emmc2_error())
};

void emmc2_probe_start(void);   // reset the controller, power, 400 kHz, CMD0/8
int  emmc2_probe_step(void);    // advance (at most one short command per call)
int  emmc2_alive(void);         // 1 if the ready card still answers CMD13
void emmc2_stop(void);          // forget the card (after a removal)

// 512-byte sectors. 0 = ok, < 0 = error (card gone, CRC, timeout).
int  emmc2_read(uint64_t lba, uint32_t count, void *buf);
int  emmc2_write(uint64_t lba, uint32_t count, const void *buf);
/* Cooperative CMD24/CMD25. start: 0 accepted, 1 controller busy, <0 error.
 * poll moves at most one PIO block: 0 waiting, 1 finished, 2 progress, <0 error. Caller
 * retains the buffer until completion. No polling loop waits on DAT0. */
int emmc2_write_start(uint64_t lba, uint32_t count, const void *buf);
int emmc2_write_poll(void);
int emmc2_write_busy(void);

uint64_t    emmc2_sectors(void);     // capacity in 512-byte sectors (0 = none)
const char *emmc2_error(void);       // last error, "" if none
const char *emmc2_desc(void);        // e.g. "SDHC SD32G 50MHz 4bit"
uint32_t    emmc2_present_state(void);   // raw SDHCI PRESENT_STATE (debug)
/* Stable card identity from CMD2 (CID response, without its CRC byte). Not
 * a user-input identifier; used only to bind destructive storage plans. */
int emmc2_identity(uint8_t out[16]);

#endif

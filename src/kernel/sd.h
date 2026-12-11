#ifndef SD_H
#define SD_H

// Bare-metal SD-card driver for the Pi 400's onboard microSD slot, driven over
// SPI0 (the simplest reliable path — avoids the SDIO / VideoCore-mailbox SD
// route). Block-level reads of 512-byte sectors.
//
//   sd_init()          -> 0 on success, -1 if no card / bring-up failed
//   sd_read_block()    -> read one 512-byte block at LBA into buf; 0 on success

int  sd_init(void);
int  sd_read_block(unsigned long lba, unsigned char *buf);

#endif

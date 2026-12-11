// genet.h - BCM2711 GENET v5 Ethernet MAC + BCM54213PE PHY (Pi 4 / Pi 400).
//
// Polled driver, no interrupts. All 256 RX and 256 TX hardware descriptors
// sit on the default queue (16); each descriptor owns a fixed 2 KB buffer in
// cached RAM (explicit cache maintenance, see genet.c).
//
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef GENET_H
#define GENET_H

#include <stdint.h>

#define GENET_RX_PAD 2          // RBUF_ALIGN_2B: 2 bytes before each frame

// Bring up the MAC (does not wait for link). mac: out, the board MAC from the
// firmware (mailbox tag 0x00010003). 0 on success, <0 if the MAC is missing.
int genet_init(uint8_t mac[6]);

// Poll the PHY (MDIO; call every few hundred ms, not every frame). When the
// link state changes the MAC speed is reprogrammed. Returns 1 = link up.
// speed_mbps/full_duplex are optional outputs.
int genet_link_poll(int *speed_mbps, int *full_duplex);

// RX: next received frame, or 0. *len counts the 2 pad bytes (GENET_RX_PAD)
// at the start. The buffer stays valid until genet_rx_release().
const uint8_t *genet_rx_peek(int *len);
void genet_rx_release(void);

// TX: a free 2 KB buffer for the next frame (0 when the ring is full), then
// commit it with the frame length (no FCS; the MAC appends it; frames under
// 60 bytes are padded by the MAC).
uint8_t *genet_tx_buf(void);
void genet_tx_commit(int len);

// Counters for the overlay.
struct genet_stats {
    uint32_t rx_frames, rx_errors, rx_dropped_ring, tx_frames, tx_ring_full;
    uint32_t phy_id, oob_ctrl_boot;
    uint32_t rx_discards;     // frames the DMA dropped because the RX ring was full (appended)
};
void genet_get_stats(struct genet_stats *st);

#endif

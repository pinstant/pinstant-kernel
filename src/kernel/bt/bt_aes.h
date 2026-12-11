// bt_aes.h - AES-128, one block, encrypt only (LE legacy pairing). GPL-2.0-or-later.
#ifndef BT_AES_H
#define BT_AES_H
#include <stdint.h>
// Bytes in the FIPS-197 order (most significant first).
void bt_aes128(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
#endif

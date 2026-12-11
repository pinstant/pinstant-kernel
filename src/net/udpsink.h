// udpsink.h - UDP burst-loss measurement for the remote tools.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef NET_UDPSINK_H
#define NET_UDPSINK_H
#include <stdint.h>
#include <stddef.h>
int  udpsink_start(uint16_t port, uint32_t depth, int spin_ms);   // spin_ms > 0 blocks (max 5 s)
void udpsink_poll(void);
int  udpsink_report(char *out, size_t cap);
void udpsink_stop(void);
#endif

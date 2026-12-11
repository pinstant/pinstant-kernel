// arch/cc.h - lwIP compiler/platform port for the bare-metal Pi 400 kernel.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef NET_ARCH_CC_H
#define NET_ARCH_CC_H

#include <stdint.h>
#include <stddef.h>

#define LWIP_NO_INTTYPES_H 1
#define X8_F  "02x"
#define U16_F "u"
#define S16_F "d"
#define X16_F "x"
#define U32_F "u"
#define S32_F "d"
#define X32_F "x"
#define SZT_F "lu"

#define LWIP_NO_CTYPE_H 0
#define BYTE_ORDER LITTLE_ENDIAN

// No errno in this environment for lwIP's purposes (no sockets).
#define LWIP_PROVIDE_ERRNO 1

void net_platform_diag(const char *msg);
void net_platform_assert(const char *msg, const char *file, int line);
#define LWIP_PLATFORM_DIAG(x)   do { } while (0)
#define LWIP_PLATFORM_ASSERT(x) net_platform_assert((x), __FILE__, __LINE__)

uint32_t net_rand(void);
#define LWIP_RAND() (net_rand())

#endif

// PC firmware networking uses the same polled raw API as the Pi.
#include "../src/net/lwipopts.h"
#undef ETH_PAD_SIZE
#define ETH_PAD_SIZE 0
#undef TCP_WND
#define TCP_WND (48*1024)
#undef LWIP_IGMP
#define LWIP_IGMP 0
#undef LWIP_MULTICAST_TX_OPTIONS
#define LWIP_MULTICAST_TX_OPTIONS 0
#undef IP_REASSEMBLY
#define IP_REASSEMBLY 0

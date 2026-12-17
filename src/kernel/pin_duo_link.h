/* Experimental DU1L. One ordered, private, non-blocking link per Duo pair.
 * No network access. get_abi returns NULL outside Duo. MIT license. */
#ifndef PIN_DUO_LINK_H
#define PIN_DUO_LINK_H
#include <stdint.h>
#define PIN_DUO_LINK_ABI 0x4455314cu
#define PIN_DUO_MAX 8192u
enum pin_duo_op {
    PIN_DUO_INDEX,   /* 0 host, 1 guest */
    PIN_DUO_MODE,    /* launch mode, 0 default, 1 alternate */
    PIN_DUO_JOIN,    /* guest requests connection */
    PIN_DUO_ACCEPT,  /* host polls for connection */
    PIN_DUO_SPACE,   /* number of free outgoing slots */
    PIN_DUO_SEND,    /* ordered, 1 sent, 0 would block */
    PIN_DUO_FAST,    /* discardable, same return values */
    PIN_DUO_RECV,    /* byte count + PIN_DUO_FAST_FLAG if discardable, 0 empty */
    PIN_DUO_CLOSE
};
#define PIN_DUO_FAST_FLAG 0x10000
struct pin_duo_link {
    uint32_t major, minor, size, reserved;
    /* Negative on error or peer disconnect. Only send/fast/recv use buf. */
    int (*call)(unsigned op, void *buf, unsigned size);
};
#endif

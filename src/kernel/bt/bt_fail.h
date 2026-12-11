// Where a Bluetooth connection attempt failed. Shared by the host stack
// (bt_host.h: the first four) and the Devices list (bt_manage.h).
#ifndef BT_FAIL_H
#define BT_FAIL_H
enum {
    BT_FAIL_CONNECT = 1,   // the link never came up (Connection Complete with a status)
    BT_FAIL_AUTH,          // Authentication Complete with a status
    BT_FAIL_PAIR,          // Simple Pairing Complete with a status
    BT_FAIL_DROPPED,       // the link went away during set-up (the disconnect reason)
    BT_FAIL_TIMEOUT,       // the manager gave up waiting (bt_chip.c)
    BT_FAIL_START          // the attempt could not start: no free device slot
};
#endif

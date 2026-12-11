/* Optional private dashboard debug-navigation extension. No change to ABI1. */
#ifndef PIN_DEBUG_NAV_H
#define PIN_DEBUG_NAV_H
#include <stdint.h>
#define PIN_DEBUG_NAV_ABI 0x50444e31u /* PDN1 */
struct pin_debug_nav_cmd {
    uint32_t size, serial;
    char target[40];
    char id[65];
};
struct pin_debug_nav_api {
    uint32_t abi_major, abi_minor, size, reserved;
    int (*take)(struct pin_debug_nav_cmd *out); /* shell only; 1 command, 0 none */
    int (*report)(uint32_t serial, int result); /* optional completion/failure if shell returns */
};
#endif

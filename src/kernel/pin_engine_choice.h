// SPDX-License-Identifier: MIT
// Common selection order for the kernel loader and the SDK registry.
// Pass only installed, compatible providers of the requested format.
#ifndef PIN_ENGINE_CHOICE_H
#define PIN_ENGINE_CHOICE_H
#include <string.h>

static inline int pin_engine_prefer(const char *candidate, const char *current,
                                    const char *cart, const char *format)
{
    if (!current) return 1;
    int a = !strcmp(candidate, cart) ? 2 : !strcmp(candidate, format);
    int b = !strcmp(current, cart) ? 2 : !strcmp(current, format);
    return a != b ? a > b : strcmp(candidate, current) < 0;
}
#endif

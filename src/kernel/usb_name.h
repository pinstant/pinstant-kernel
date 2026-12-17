// Optional USB input labels. GPL-2.0-or-later.
#ifndef USB_NAME_H
#define USB_NAME_H
#include <stdint.h>

// One zero-padded string descriptor per request. NULL ends probing.
// Returns an empty string when the caller should keep the numeric label.
typedef const uint8_t *(*usb_read_string)(void *dev, uint8_t index, uint16_t lang);
void usb_input_label(char out[64], uint8_t manufacturer, uint8_t product,
                     usb_read_string read_string, void *dev);
#endif

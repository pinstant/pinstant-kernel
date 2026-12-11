// hdmi_vic.h - the CEA-861 VIC for the AVI infoframe of a forced HDMI mode.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// boot/config.txt asks for CEA 1080p60 (hdmi_group=1, hdmi_mode=16): 1920x1080
// active, 2200x1125 total, 148.5 MHz (or 148.35 MHz at 59.94 Hz, the same
// VIC). That timing, measured from the HDMI registers, is VIC 16. Anything
// else (a CVT/DMT mode on an older key, another mode) is VIC 0, "no CEA
// format": the TV takes the timing as it is. Pure: test/audio/test_hdmi_vic.c.
#ifndef HDMI_VIC_H
#define HDMI_VIC_H

#include <stdint.h>

static inline unsigned hdmi_avi_vic(uint32_t hact, uint32_t vact, uint32_t htot, uint32_t vtot, uint32_t pixel_hz)
{
    if (hact != 1920 || vact != 1080 || htot != 2200 || vtot != 1125) return 0;
    // 148.5 MHz +- 0.5 % (59.94 Hz is 148.35 MHz, -0.1 %; the frame-counter
    // measurement is good to ~0.1 %).
    if (pixel_hz < 147757500u || pixel_hz > 149242500u) return 0;
    return 16;
}

#endif

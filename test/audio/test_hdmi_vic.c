// Host test of hdmi_avi_vic() (src/kernel/hdmi_vic.h).
#include <stdio.h>
#include "hdmi_vic.h"

static int fails;
static void check(const char *what, unsigned got, unsigned want)
{
    printf("%s %s (got %u, want %u)\n", got == want ? "ok  " : "FAIL", what, got, want);
    if (got != want) fails++;
}

int main(void)
{
    check("CEA 1080p60, 148.5 MHz", hdmi_avi_vic(1920, 1080, 2200, 1125, 148500000), 16);
    check("CEA 1080p60 as measured on the Pi (148497525)", hdmi_avi_vic(1920, 1080, 2200, 1125, 148497525), 16);
    check("CEA 1080p59.94, 148.35 MHz", hdmi_avi_vic(1920, 1080, 2200, 1125, 148351648), 16);
    check("CVT 1080p60 (173 MHz, 2576x1120 total)", hdmi_avi_vic(1920, 1080, 2576, 1120, 172997565), 0);
    check("1080p50 (VIC 31: 2640 total)", hdmi_avi_vic(1920, 1080, 2640, 1125, 148500000), 0);
    check("1080p30 timing at 74.25 MHz", hdmi_avi_vic(1920, 1080, 2200, 1125, 74250000), 0);
    check("2560x1080", hdmi_avi_vic(2560, 1080, 2720, 1111, 181250000), 0);
    check("720p60", hdmi_avi_vic(1280, 720, 1650, 750, 74250000), 0);
    check("clock 1 % high", hdmi_avi_vic(1920, 1080, 2200, 1125, 149985000), 0);
    check("clock 1 % low", hdmi_avi_vic(1920, 1080, 2200, 1125, 147015000), 0);
    check("nonsense registers", hdmi_avi_vic(0, 0, 0, 0, 148500000), 0);
    printf(fails ? "hdmi_vic: %d FAILED\n" : "hdmi_vic: all PASS\n", fails);
    return fails != 0;
}

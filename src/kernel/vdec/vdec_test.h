// vdec_test.h - boot-time self-test of the HEVC decoder (USE_VDEC builds).
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef VDEC_TEST_H
#define VDEC_TEST_H

// For every sys:/test/*.rvj (written by MoonStream's moonstream-hevctest
// --jobs): decode each picture with rpivid, show it through the HVS YUV
// plane, log timings and compare an output hash with ffmpeg's. Returns at
// once when the folder is missing. Bounded: a few seconds per file.
void vdec_selftest(void);

#endif

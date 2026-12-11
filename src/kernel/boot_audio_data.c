// Embed the compact raw asset, not a multi-megabyte C literal. Build/test
// scripts already run from the repository root. No runtime file dependency.
// SPDX-License-Identifier: GPL-2.0-or-later
#if defined(_WIN32)
#define BOOT_AUDIO_SECTION ".section .rdata,\"dr\"\n"
#define BOOT_AUDIO_SECTION_END ".text\n"
#else
#define BOOT_AUDIO_SECTION ".pushsection .rodata.boot_audio,\"a\"\n"
#define BOOT_AUDIO_SECTION_END ".popsection\n"
#endif
__asm__(BOOT_AUDIO_SECTION
        ".balign 16\n"
        ".global audio_boot_pcm\n"
        "audio_boot_pcm:\n"
        ".incbin \"assets/boot_audio/boot-cue.s16\"\n"
        ".global audio_boot_pcm_end\n"
        "audio_boot_pcm_end:\n"
        BOOT_AUDIO_SECTION_END);

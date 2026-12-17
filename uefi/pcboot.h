// SPDX-License-Identifier: GPL-2.0-or-later
// Private SysV x86-64 ABI between the resident boot manager and one child.
#pragma once
#include <efi.h>
#include <stdint.h>

#define PC_BOOT_MAGIC 0x31544f4f42435050ULL
#define PC_MAX_IMAGE (64u<<20)
#define PC_IMAGE_TAG "PINSTANT-PC64-APPLICATION-v1"
#define PC_LAN_KEY L"\\EFI\\PINSTANT\\LAN.KEY"
struct pc_boot {
    uint64_t magic;
    EFI_HANDLE device;
    unsigned char hash[32];
    uint32_t generation;
    int trial, ready;
    int (*confirm)(void);
    // Allocated by the running app with AllocatePool, freed by the manager.
    void *next;
    uint32_t next_size;
    unsigned char next_hash[32];
    int revert;
};

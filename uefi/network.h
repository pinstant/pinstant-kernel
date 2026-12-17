// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "pcboot.h"
const char *pc_input_text(int active);
void pc_store_setup(EFI_SYSTEM_TABLE *table);
unsigned pc_store_flags(void);
void lan_init(EFI_HANDLE image,EFI_SYSTEM_TABLE *table,struct pc_boot *boot);
void lan_stop(void);
int lan_poll(int dashboard);
const char *lan_status(void);
const char *lan_build(void);
int deploy_start(struct pc_boot *boot, EFI_BOOT_SERVICES *bs,const uint8_t key[32]);
int deploy_poll(int dashboard);
void deploy_stop(void);
int lan_busy(void);
const char *lan_progress(void);

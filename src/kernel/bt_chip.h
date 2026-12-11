// bt_chip.h - Bluetooth controller bring-up (docs/bt-design.md, stage 1):
// BT_ON, HCI reset, the .hcd patch download at 3 Mbaud, BD_ADDR (Ethernet
// MAC + 2), version read. Time-sliced: one short step per frame.
// GPL-2.0-or-later (this project). Agent G.
#ifndef BT_CHIP_H
#define BT_CHIP_H
void bt_kernel_frame(void);      // every frame (shell pump); nothing when off
int  bt_ready(void);             // 1 once the controller runs our firmware
#endif

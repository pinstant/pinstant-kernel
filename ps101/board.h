#pragma once
#include <stdint.h>
#define REG(a) (*(volatile uint32_t *)(a))
#define QEMU_ID 0x51454d55u
#define DEST 0x84000000u
void display(int virt, const char *title);
void line(int row, const char *s);
void value(int row, const char *label, uint32_t n);
void feed(void);
void delay(unsigned n);
_Noreturn void heartbeat(void);
const char *sd_init(void);
const char *slot_setup(void);
int sd_read(uint32_t sector, unsigned char *data);
const char *fast_init(void);
int fast_read(unsigned sector,unsigned char *dst);
void fast_stop(void);

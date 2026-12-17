#pragma once
#include <stdint.h>
#include <stddef.h>
#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define BE(n) REG(0x01e60000u+(n))
#define PE(n) REG(0x01c20890u+(n))
#define WIDTH 640
#define HEIGHT 480
enum { FN=2, START=16, SELECT=32, RIGHT=64, LEFT=128, DOWN=256, UP=512,
       Y=1024,X=2048,KEY_A=4096,KEY_B=8192,L2=16384,L1=32768,R2=65536,R1=131072 };
unsigned ticks(void);
#ifdef PIN_PROFILE_UEFI
#define EXIT_TO_EFI (1u << 18)
extern volatile unsigned REPORT[128];
unsigned buttons(void);
void delay_ms(unsigned ms);
#else
static inline void syncmem(void){__asm__ volatile("dsb sy":::"memory");}
unsigned buttons(void);
static inline void delay_ms(unsigned ms){unsigned t=ticks();while(ticks()-t<ms*24000u);}
#ifdef STANDALONE
#define REPORT ((volatile unsigned*)0x43008000)
#else
#define REPORT ((volatile unsigned*)(0x40008000u+0x5f8708u+76u))
#endif
#endif
void flip(void);
void run(unsigned keys);
void center(const char *s,int y,unsigned c,int z);

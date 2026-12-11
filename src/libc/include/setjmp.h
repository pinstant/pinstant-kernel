#ifndef _SETJMP_H
#define _SETJMP_H
// AArch64: x19-x30, sp, d8-d15 (22 x 8 bytes), see setjmp.S
typedef unsigned long jmp_buf[22];
int  setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int val) __attribute__((noreturn));
#endif

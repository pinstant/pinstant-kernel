#!/bin/bash
# run in WSL: bash run.sh   (x86-64 host check of src/libc; setjmp.S is aarch64-only, so a C stub is used)
set -e
cd "$(dirname "$0")"
L=../../src/libc
cat > /tmp/sj.S <<'S'
.global setjmp
setjmp: mov %rbx,(%rdi); mov %rbp,8(%rdi); mov %r12,16(%rdi); mov %r13,24(%rdi); mov %r14,32(%rdi); mov %r15,40(%rdi); lea 8(%rsp),%rdx; mov %rdx,48(%rdi); mov (%rsp),%rdx; mov %rdx,56(%rdi); xor %eax,%eax; ret
.global longjmp
longjmp: mov %esi,%eax; test %eax,%eax; jnz 1f; inc %eax
1: mov (%rdi),%rbx; mov 8(%rdi),%rbp; mov 16(%rdi),%r12; mov 24(%rdi),%r13; mov 32(%rdi),%r14; mov 40(%rdi),%r15; mov 48(%rdi),%rsp; jmp *56(%rdi)
S
gcc -O2 -msse4.1 -fno-math-errno -static -ffreestanding -fno-builtin -nostdlib -nostdinc -fno-stack-protector -isystem $(gcc -print-file-name=include) -I$L/include \
    libc_test.c $L/string.c $L/stdlib.c $L/stdio.c $L/math.c /tmp/sj.S -o /tmp/libc_test -lgcc
/tmp/libc_test

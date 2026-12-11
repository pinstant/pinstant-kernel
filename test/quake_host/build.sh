#!/bin/bash
# build.sh - host (WSL x86-64) build of the Quake port + pgl soft back-end.
#   bash build.sh && /tmp/hq/host_quake pak0.pak /tmp/hq/out 300 50
set -e
cd "$(dirname "$0")"
R=../..
O=/tmp/hq; mkdir -p $O/obj $O/out
CF="-O2 -g -msse4.1 -fno-math-errno -ffreestanding -fno-builtin -nostdinc -fno-stack-protector -fno-pie -isystem $(gcc -print-file-name=include) -I$R/src/libc/include -I$R/src/pgl/include -w"
QF="$CF -DGLQUAKE -DPI400 -fno-strict-aliasing -fwrapv -fcommon"
cat > $O/sj.S <<'S'
.global setjmp
setjmp: mov %rbx,(%rdi); mov %rbp,8(%rdi); mov %r12,16(%rdi); mov %r13,24(%rdi); mov %r14,32(%rdi); mov %r15,40(%rdi); lea 8(%rsp),%rdx; mov %rdx,48(%rdi); mov (%rsp),%rdx; mov %rdx,56(%rdi); xor %eax,%eax; ret
.global longjmp
longjmp: mov %esi,%eax; test %eax,%eax; jnz 1f; inc %eax
1: mov (%rdi),%rbx; mov 8(%rdi),%rbp; mov 16(%rdi),%r12; mov 24(%rdi),%r13; mov 32(%rdi),%r14; mov 40(%rdi),%r15; mov 48(%rdi),%rsp; jmp *56(%rdi)
S
OBJS="$O/sj.S"
for f in $R/src/libc/*.c $R/src/pgl/pgl.c $R/src/pgl/pgl_soft.c host_plat.c; do
  o=$O/obj/$(basename $f .c).o; gcc $CF -c $f -o $o; OBJS="$OBJS $o"; done
for f in $(cat $R/src/quake/QUAKE_SOURCES); do
  o=$O/obj/q_$f.o; gcc $QF -c $R/src/quake/$f.c -o $o; OBJS="$OBJS $o"; done
gcc -static -nostdlib -no-pie $OBJS -o $O/host_quake -lgcc
echo "built $O/host_quake"

# qemu.gdb - loaded by `./qemu.sh --gdb` (gdb-multiarch).
# QEMU is paused at _start (-S) with the stub on tcp:1234 (-s).
#
#   c    -> run to the first breakpoint (the render loop)
#   s    -> step (into)      n -> step over
#   b main / b logo_render   -> add more
#   layout src                -> side-by-side source view
#   info reg x0 x1 x2         -> peek at args/regs

set architecture aarch64
target remote :1234

# The render loop lives in main(); the two renderers are the interesting bits.
b main
b logo_render
b dash_render
b drawPixel

# main() is where the while(1) phase machine is; stop there first.
# (logo_render/dash_render fire every frame, so main is the calmer entry.)

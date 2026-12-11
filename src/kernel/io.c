#include "io.h"

void mmio_write(long reg, unsigned int val) { *(volatile unsigned int *)reg = val; }
unsigned int mmio_read(long reg) { return *(volatile unsigned int *)reg; }

// memcpy/memset (which the compiler emits for struct copies) now come from
// the freestanding libc (src/libc/string.c).

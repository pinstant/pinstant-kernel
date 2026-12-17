SECTIONS
{
    . = 0x80000;     /* Kernel load address for AArch64 */
    .text : { KEEP(*(.text.boot)) *(.text .text.* .gnu.linkonce.t*) }
    .rodata : { *(.rodata .rodata.* .gnu.linkonce.r*) }
    PROVIDE(_data = .);
    .data : { *(.data .data.* .gnu.linkonce.d*) }
    .bss (NOLOAD) : {
        . = ALIGN(16);
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);    /* boot.S clears whole 8-byte words */
        __bss_end = .;
    }
    .stack (NOLOAD) : {
        . = ALIGN(16);
        __stack_bottom = .;
        . = . + 0x100000;    /* 1 MB stack */
        __stack_top = .;
    }
    /* DMA-shared memory (mailbox buffer, xHCI rings/contexts): its own 2 MB
       block, mapped Normal non-cacheable by mmu.c so the VideoCore and the
       VL805 always see what the CPU wrote. Not cleared at boot. */
    .dma (NOLOAD) : {
        . = ALIGN(0x200000);
        __dma_start = .;
        *(.dma .dma.*)
        . = ALIGN(0x200000);
        __dma_end = .;
    }
    /* Cached back buffers (fb.c): normal write-back RAM the CPU draws into.
       Not cleared at boot (16 MB of zeroing with the MMU off is slow). */
    .fbmem (NOLOAD) : {
        . = ALIGN(0x200000);
        *(.fbmem .fbmem.*)
    }
    /* GPU memory (v3d.c): V3D MMU page table + the first buffer-object arena
       (the second is the fixed range in v3d_pool.h, outside the image). Mapped
       Normal non-cacheable by mmu.c, like .dma: the V3D is not coherent with
       the ARM caches. Whole 2 MB blocks. Not cleared at boot. */
    .gpumem (NOLOAD) : {
        . = ALIGN(0x200000);
        __gpumem_start = .;
        *(.gpumem .gpumem.*)
        . = ALIGN(0x200000);
        __gpumem_end = .;
    }
    _end = .;

    /DISCARD/ : { *(.comment) *(.gnu*) *(.note*) *(.eh_frame*) }
}
__bss_size = (__bss_end - __bss_start)>>3;
/* Everything up to 0x1200_0000 is the kernel's (PLATFORM_PLAN.md 1a): the
   system drive write queue starts there. The firmware loads id1/pak0.pak at
   0x1800_0000 (config.txt initramfs; at 0x1000_0000 until 2026-12-06); the
   built-in Quake that read it is retired (OS 7.2), see bgsched.h FW_PAK_ADDR. */
ASSERT(_end <= 0x12000000, "kernel image + NOLOAD sections overlap the system drive write queue at 288 MB")

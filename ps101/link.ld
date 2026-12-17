ENTRY(_start)
SECTIONS {
    . = base;
    .text : { KEEP(*(.entry)) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    image_length = . - base;
    .bss (NOLOAD) : ALIGN(8) {
        bss_start = .;
        *(.bss*) *(COMMON)
        . = ALIGN(8);
        bss_end = .;
    }
    stack_top = base + 0x900000;
    ASSERT(bss_end < stack_top - 0x10000, "stack overlap")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) }
}

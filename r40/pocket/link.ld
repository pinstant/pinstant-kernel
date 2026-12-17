ENTRY(_start)
SECTIONS {
 . = base;
 .text : { KEEP(*(.entry)) *(.text*) }
 .rodata : { *(.rodata*) }
 .data : { *(.data*) }
 .bss (NOLOAD) : { . = ALIGN(16); __bss_start = .; *(.bss*) *(COMMON) . = ALIGN(16); __bss_end = .; }
 __stack = 0x42f00000;
 ASSERT(__bss_end < 0x42000000, "Image exceeds reserved memory")
 /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.eh_frame*) }
}

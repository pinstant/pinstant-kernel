ENTRY(pin_main)
pin_input_event_hook = 0x42001000;
SECTIONS {
 . = 0x42100000;
 .text : { *(.text*) }
 .rodata : { *(.rodata*) }
 .data : { *(.data*) }
 .bss (NOLOAD) : { *(.bss*) *(COMMON) }
 ASSERT(. <= 0x42800000, "Game exceeds 7 MiB")
 /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.eh_frame*) }
}

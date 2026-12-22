ENTRY(entry)
SECTIONS{ . = 0x4d000000; .t : { KEEP(*(.text.go)) *(.text .text.*) *(.rodata .rodata.*) *(.data .data.*) } .bss : { *(.bss .bss.*) *(COMMON) } /DISCARD/ : { *(.eh_frame*) *(.note*) *(.comment) } }

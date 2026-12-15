ENTRY(reset)
MEMORY { RAM (rwx) : ORIGIN = 0, LENGTH = 0x7000 }
SECTIONS {
 .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > RAM
 .data : { *(.data*) } > RAM
 .bss (NOLOAD) : { . = ALIGN(4); _bss_start = .; *(.bss*) *(COMMON) . = ALIGN(4); _bss_end = .; } > RAM
 _stack = 0x7000;
 /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.note*) }
}

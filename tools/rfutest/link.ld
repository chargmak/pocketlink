ENTRY(_start)
MEMORY { rom : ORIGIN = 0x08000000, LENGTH = 32M
         ewram : ORIGIN = 0x02000100, LENGTH = 0x3FF00 }
SECTIONS {
  .text : { KEEP(*(.crt0)) *(.text*) *(.rodata*) *(.glue_7*) } > rom
  .data : { __data_start = .; *(.data*) . = ALIGN(4); __data_end = .; } > ewram AT > rom
  __data_load = LOADADDR(.data);
  .bss (NOLOAD) : { __bss_start = .; *(.bss*) *(COMMON) *(common_data) *(ewram_data) *(iwram_data) . = ALIGN(4); __bss_end = .; } > ewram
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }
}

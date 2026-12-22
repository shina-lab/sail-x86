/* The harness is linked at 1 MiB and loaded as a flat image; .bss is zeroed RAM. */
ENTRY(_start)
input_mem = 0x7000;  /* fuzz input, written by fuzz-vmx-necofuzz.cpp */
SECTIONS {
  . = 0x100000;
  .text   : { *(.text.start) *(.text .text.*) }
  .rodata : { *(.rodata .rodata.*) }
  .data   : { *(.data .data.*) }
  .bss    : { *(.bss .bss.*) *(COMMON) }
  ASSERT(. <= 0x1000000, "harness does not fit in the 16 MiB of RAM")
  /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame*) }
}

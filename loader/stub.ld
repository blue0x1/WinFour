/* Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1> */
/* stub.bin: stub.asm first (entry at 0), then hv.c; one flat, position independent image */
OUTPUT_FORMAT("elf64-x86-64")
ENTRY(start)
SECTIONS
{
  . = 0;
  .all : {
    stub.o(.text)
    *(.text .text.*)
    stub_end = .;
    *(.rodata .rodata.*)
    *(.data .data.*)
    . = ALIGN(4096);
    *(.bss .bss.* COMMON)
    . = ALIGN(4096);
  }
  /DISCARD/ : { *(.note.*) *(.comment) *(.eh_frame) }
}

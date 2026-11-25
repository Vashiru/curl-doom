/* Guest layout. RAM starts at 0x80000000 (see curlm.h).
 * The loader writes .text/.rodata/.data from the ELF and zeroes everything
 * else up to __ram_end, so there is no startup copy or clear loop.
 * HEAP_SIZE and STACK_SIZE come from the Makefile via --defsym. */
OUTPUT_ARCH(riscv)
ENTRY(_start)

SECTIONS
{
  . = 0x80000000;
  .text : {
    KEEP(*(.text.start))
    *(.text .text.*)
  }
  . = ALIGN(16);
  .rodata : {
    *(.rodata .rodata.*)
    *(.srodata .srodata.*)
  }
  . = ALIGN(16);
  .data : {
    *(.data .data.*)
  }
  .sdata : {
    __global_pointer$ = . + 0x800;
    *(.sdata .sdata.*)
  }
  /* TLS (picolibc's errno). One thread: tp points at this block. */
  . = ALIGN(16);
  .tdata : {
    __tls_base = .;
    *(.tdata .tdata.*)
  }
  .tbss (NOLOAD) : {
    *(.tbss .tbss.*)
  }
  . = . + SIZEOF(.tbss);
  . = ALIGN(16);
  .bss (NOLOAD) : {
    __bss_start = .;
    *(.sbss .sbss.*)
    *(.bss .bss.*)
    *(COMMON)
    __bss_end = .;
  }
  . = ALIGN(16);
  __heap_start = .;
  . = . + HEAP_SIZE;
  __heap_end = .;
  . = . + STACK_SIZE;
  . = ALIGN(16);
  __stack_top = .;
  __ram_end = .;

  /DISCARD/ : { *(.comment) *(.note*) *(.riscv.attributes) *(.eh_frame*) }
}

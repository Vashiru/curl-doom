/* Minimal start: set sp and gp, run main, halt with its return value.
 * Memory is already initialised by the loader (data copied, bss zero). */
    .section .text.start, "ax"
    .globl _start
_start:
    la   sp, __stack_top
    .option push
    .option norelax
    la   gp, __global_pointer$
    .option pop
    la   tp, __tls_base
    call main
    /* IO_STATUS = a0; ebreak */
    li   t0, 0x10000000
    sw   a0, 0x1c(t0)
    ebreak
1:  j 1b

/* riscv_test.h for the curl machine: no CSRs, no traps, no tohost polling.
 * A test ends with ebreak; it passed iff gp (TESTNUM) == 1.
 * Code and data are linked at 0x80000000 with guest/link.ld. */
#ifndef CURLM_RISCV_TEST_H
#define CURLM_RISCV_TEST_H

#define RVTEST_RV32U .macro init; .endm
#define RVTEST_RV64U RVTEST_RV32U
#define TESTNUM gp

#define RVTEST_CODE_BEGIN \
    .section .text.start, "ax"; \
    .globl _start; \
_start: \
    init; \
    li TESTNUM, 0;

#define RVTEST_CODE_END unimp

#define RVTEST_PASS \
    fence; \
    li TESTNUM, 1; \
    ebreak;

#define RVTEST_FAIL \
    fence; \
    sll TESTNUM, TESTNUM, 1; \
    or TESTNUM, TESTNUM, 1; \
    ebreak;

#define EXTRA_DATA
#define RVTEST_DATA_BEGIN \
    EXTRA_DATA \
    .pushsection .data.tohost, "aw", @progbits; \
    .align 6; .global tohost; tohost: .word 0, 0; \
    .align 6; .global fromhost; fromhost: .word 0, 0; \
    .popsection; \
    .align 4; .global begin_signature; begin_signature:
#define RVTEST_DATA_END .align 4; .global end_signature; end_signature:

#endif

/* mtest.c: every M-extension instruction on many operand pairs.
 *
 * Runs in curlsim --lockstep, where every step is compared with the
 * reference core (emu/rv32.h, written straight from the RISC-V spec), so a
 * wrong multiply or divide anywhere in the microcode stops the run. The
 * operands are the edge values (0, 1, -1, INT32_MIN, ...) against each other
 * and random words from an xorshift generator, including small divisors.
 * The halt status is a checksum of all results. */
#include <stdint.h>

#include "curlm.h"

#define OP(name, a, b) ({ uint32_t r_; __asm__ volatile(#name " %0, %1, %2" : "=r"(r_) : "r"(a), "r"(b)); r_; })

static const uint32_t edge[] = {
    0, 1, 2, 3, 7, 0xff, 0x100, 0xffff, 0x10000, 0x7fffffff, 0x80000000, 0x80000001,
    0xfffffffe, 0xffffffff, 0x55555555, 0xaaaaaaaa, 0x12345678, 0xdeadbeef,
};
#define NEDGE (sizeof edge / sizeof edge[0])

static uint32_t sum;

static void all(uint32_t a, uint32_t b)
{
    uint32_t r[8] = {OP(mul, a, b),  OP(mulh, a, b), OP(mulhsu, a, b), OP(mulhu, a, b),
                     OP(div, a, b),  OP(divu, a, b), OP(rem, a, b),    OP(remu, a, b)};
    for (int i = 0; i < 8; i++)
        sum = (sum << 5 | sum >> 27) ^ r[i];
}

int main(void)
{
    for (unsigned i = 0; i < NEDGE; i++)
        for (unsigned j = 0; j < NEDGE; j++)
            all(edge[i], edge[j]);
    uint32_t x = 2463534242u;
    for (int n = 0; n < 400; n++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        uint32_t a = x;
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        uint32_t b = (n & 3) == 0 ? x >> (x & 31) : x;   /* small divisors too */
        all(a, b);
    }
    return (int)(sum & 0x7fffffff) % 1000;
}

/* rv32.h: plain RV32IM reference core (little-endian), header-only.
 *
 * Deliberately boring: a switch over the base instruction set plus the M
 * extension (multiply/divide, written straight from the spec), three
 * memory regions from curlm.h, and hard errors for anything a correct
 * guest never does (unmapped or misaligned access, writes to the WAD,
 * illegal instructions). ecall and ebreak stop the core and report why. */
#ifndef RV32_H
#define RV32_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../guest/curlm.h"

enum rv_stop { RV_OK = 0, RV_ECALL, RV_EBREAK, RV_FAULT };

struct rv_region {
    uint32_t base, size; /* bytes, multiple of 4 */
    uint8_t *mem;
    int writable;
};

struct rv32 {
    uint32_t x[32];
    uint32_t pc;
    struct rv_region reg[4];
    int nreg;
    uint64_t icount;
    uint64_t mcount; /* M-extension instructions executed */
    uint64_t dcount; /* of which div, divu, rem, remu */
    char fault[160];
    /* the last store, for lockstep: word address and count (0 or 1) */
    uint32_t st_addr;
    int st_n;
};

static inline struct rv_region *rv_find(struct rv32 *c, uint32_t a, uint32_t n)
{
    for (int i = 0; i < c->nreg; i++) {
        struct rv_region *r = &c->reg[i];
        if (a - r->base < r->size && n <= r->size - (a - r->base))
            return r;
    }
    return NULL;
}

static inline void rv_add_region(struct rv32 *c, uint32_t base, uint32_t size, int writable)
{
    struct rv_region *r = &c->reg[c->nreg++];
    r->base = base;
    r->size = (size + 3) & ~3u;
    r->mem = calloc(1, r->size);
    r->writable = writable;
    if (!r->mem) {
        perror("calloc");
        exit(1);
    }
}

static inline uint8_t *rv_ptr(struct rv32 *c, uint32_t a, uint32_t n)
{
    struct rv_region *r = rv_find(c, a, n);
    return r ? r->mem + (a - r->base) : NULL;
}

#define RV_FAULT_(...)                                                   \
    do {                                                                 \
        snprintf(c->fault, sizeof c->fault, __VA_ARGS__);                \
        return RV_FAULT;                                                 \
    } while (0)

static inline int32_t sx(uint32_t v, int bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }

/* Execute one instruction. On RV_ECALL/RV_EBREAK the pc has already moved
 * past the instruction, so calling rv_step again continues the program. */
static inline int rv_step(struct rv32 *c)
{
    uint32_t pc = c->pc;
    c->st_n = 0;
    if (pc & 3)
        RV_FAULT_("misaligned pc %08x", pc);
    uint8_t *ip = rv_ptr(c, pc, 4);
    if (!ip)
        RV_FAULT_("fetch from unmapped %08x", pc);
    uint32_t in = (uint32_t)ip[0] | (uint32_t)ip[1] << 8 | (uint32_t)ip[2] << 16 | (uint32_t)ip[3] << 24;
    uint32_t op = in & 0x7f, rd = (in >> 7) & 31, f3 = (in >> 12) & 7, rs1 = (in >> 15) & 31,
             rs2 = (in >> 20) & 31, f7 = in >> 25;
    uint32_t a = c->x[rs1], b = c->x[rs2];
    int32_t imm_i = (int32_t)in >> 20;
    int32_t imm_s = ((int32_t)in >> 25 << 5) | (int32_t)((in >> 7) & 31);
    int32_t imm_b = sx(((in >> 31) << 12) | (((in >> 7) & 1) << 11) | (((in >> 25) & 63) << 5) |
                           (((in >> 8) & 15) << 1),
                       13);
    int32_t imm_j = sx(((in >> 31) << 20) | (((in >> 12) & 255) << 12) | (((in >> 20) & 1) << 11) |
                           (((in >> 21) & 1023) << 1),
                       21);
    uint32_t npc = pc + 4, v = 0;
    int wb = 1;
    c->icount++;

    switch (op) {
    case 0x37: v = in & 0xfffff000u; break;                        /* lui */
    case 0x17: v = pc + (in & 0xfffff000u); break;                 /* auipc */
    case 0x6f: v = pc + 4; npc = pc + (uint32_t)imm_j; break;      /* jal */
    case 0x67:                                                     /* jalr */
        if (f3)
            goto illegal;
        v = pc + 4;
        npc = (a + (uint32_t)imm_i) & ~1u;
        break;
    case 0x63: { /* branches */
        int t;
        wb = 0;
        switch (f3) {
        case 0: t = a == b; break;
        case 1: t = a != b; break;
        case 4: t = (int32_t)a < (int32_t)b; break;
        case 5: t = (int32_t)a >= (int32_t)b; break;
        case 6: t = a < b; break;
        case 7: t = a >= b; break;
        default: goto illegal;
        }
        if (t)
            npc = pc + (uint32_t)imm_b;
        break;
    }
    case 0x03: { /* loads */
        uint32_t ea = a + (uint32_t)imm_i, n = (f3 & 3) == 0 ? 1 : (f3 & 3) == 1 ? 2 : 4;
        if (f3 == 3 || f3 > 5)
            goto illegal;
        if (ea & (n - 1))
            RV_FAULT_("misaligned load %08x at pc %08x", ea, pc);
        uint8_t *p = rv_ptr(c, ea, n);
        if (!p)
            RV_FAULT_("load from unmapped %08x at pc %08x", ea, pc);
        switch (f3) {
        case 0: v = (uint32_t)(int8_t)p[0]; break;
        case 1: v = (uint32_t)(int16_t)(p[0] | p[1] << 8); break;
        case 2: v = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; break;
        case 4: v = p[0]; break;
        case 5: v = (uint32_t)p[0] | (uint32_t)p[1] << 8; break;
        }
        break;
    }
    case 0x23: { /* stores */
        uint32_t ea = a + (uint32_t)imm_s, n = f3 == 0 ? 1 : f3 == 1 ? 2 : 4;
        wb = 0;
        if (f3 > 2)
            goto illegal;
        if (ea & (n - 1))
            RV_FAULT_("misaligned store %08x at pc %08x", ea, pc);
        struct rv_region *r = rv_find(c, ea, n);
        if (!r)
            RV_FAULT_("store to unmapped %08x at pc %08x", ea, pc);
        if (!r->writable)
            RV_FAULT_("store to read-only %08x at pc %08x", ea, pc);
        uint8_t *p = r->mem + (ea - r->base);
        for (uint32_t i = 0; i < n; i++)
            p[i] = (uint8_t)(b >> (8 * i));
        c->st_addr = ea & ~3u;
        c->st_n = 1;
        break;
    }
    case 0x13: { /* op-imm */
        uint32_t sh = (uint32_t)imm_i & 31;
        switch (f3) {
        case 0: v = a + (uint32_t)imm_i; break;
        case 1: if (f7) goto illegal; v = a << sh; break;
        case 2: v = (int32_t)a < imm_i; break;
        case 3: v = a < (uint32_t)imm_i; break;
        case 4: v = a ^ (uint32_t)imm_i; break;
        case 5:
            if (f7 == 0) v = a >> sh;
            else if (f7 == 0x20) v = (uint32_t)((int32_t)a >> sh);
            else goto illegal;
            break;
        case 6: v = a | (uint32_t)imm_i; break;
        case 7: v = a & (uint32_t)imm_i; break;
        }
        break;
    }
    case 0x33: /* op */
        if (f7 == 1) { /* M extension */
            int32_t sa = (int32_t)a, sb = (int32_t)b;
            c->mcount++;
            c->dcount += f3 >= 4;
            switch (f3) {
            case 0: v = a * b; break;
            case 1: v = (uint32_t)((uint64_t)((int64_t)sa * sb) >> 32); break;
            case 2: v = (uint32_t)((uint64_t)((int64_t)sa * (int64_t)(uint64_t)b) >> 32); break;
            case 3: v = (uint32_t)(((uint64_t)a * b) >> 32); break;
            case 4: v = b == 0 ? 0xffffffffu : (sa == INT32_MIN && sb == -1) ? a : (uint32_t)(sa / sb); break;
            case 5: v = b == 0 ? 0xffffffffu : a / b; break;
            case 6: v = b == 0 ? a : (sa == INT32_MIN && sb == -1) ? 0 : (uint32_t)(sa % sb); break;
            case 7: v = b == 0 ? a : a % b; break;
            }
            break;
        }
        if (f7 != 0 && !(f7 == 0x20 && (f3 == 0 || f3 == 5)))
            goto illegal;
        switch (f3) {
        case 0: v = f7 ? a - b : a + b; break;
        case 1: v = a << (b & 31); break;
        case 2: v = (int32_t)a < (int32_t)b; break;
        case 3: v = a < b; break;
        case 4: v = a ^ b; break;
        case 5: v = f7 ? (uint32_t)((int32_t)a >> (b & 31)) : a >> (b & 31); break;
        case 6: v = a | b; break;
        case 7: v = a & b; break;
        }
        break;
    case 0x0f: wb = 0; break; /* fence: no-op on a single in-order hart */
    case 0x73:
        if (in == 0x00000073) { c->pc = npc; return RV_ECALL; }
        if (in == 0x00100073) { c->pc = npc; return RV_EBREAK; }
        goto illegal;
    default:
    illegal:
        RV_FAULT_("illegal instruction %08x at pc %08x", in, pc);
    }
    if (wb && rd)
        c->x[rd] = v;
    c->pc = npc;
    return RV_OK;
}

static inline uint32_t rv_load32(struct rv32 *c, uint32_t a)
{
    uint8_t *p = rv_ptr(c, a, 4);
    return p ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0;
}

static inline void rv_store32(struct rv32 *c, uint32_t a, uint32_t v)
{
    uint8_t *p = rv_ptr(c, a, 4);
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

#endif

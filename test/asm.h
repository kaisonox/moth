/* SPDX-License-Identifier: GPL-2.0-only */
/* Instructions written by hand, for the tests. */
#ifndef MOTH_TEST_ASM_H
#define MOTH_TEST_ASM_H

#include "moth_vm.h"
#include "../src/isa.h"

#define I(op_, d, s, o, k) \
    ((moth_insn){ .op = (uint8_t)(op_), .regs = (uint8_t)(((s) << 4) | (d)), .off = (int16_t)(o), .imm = (int32_t)(k) })

#define MOV64_K(d, k)       I(ISA_ALU64 | ISA_K | ISA_MOV, d, 0, 0, k)
#define MOV64_X(d, s)       I(ISA_ALU64 | ISA_X | ISA_MOV, d, s, 0, 0)
#define MOV32_K(d, k)       I(ISA_ALU | ISA_K | ISA_MOV, d, 0, 0, k)
#define MOVSX64(d, s, w)    I(ISA_ALU64 | ISA_X | ISA_MOV, d, s, w, 0)
#define MOVSX32(d, s, w)    I(ISA_ALU | ISA_X | ISA_MOV, d, s, w, 0)
#define ALU64_K(c, d, k)    I(ISA_ALU64 | ISA_K | (c), d, 0, 0, k)
#define ALU64_X(c, d, s)    I(ISA_ALU64 | ISA_X | (c), d, s, 0, 0)
#define ALU32_K(c, d, k)    I(ISA_ALU | ISA_K | (c), d, 0, 0, k)
#define ALU32_X(c, d, s)    I(ISA_ALU | ISA_X | (c), d, s, 0, 0)
#define SALU64_X(c, d, s)   I(ISA_ALU64 | ISA_X | (c), d, s, 1, 0)
#define SALU32_X(c, d, s)   I(ISA_ALU | ISA_X | (c), d, s, 1, 0)
#define END_LE(d, w)        I(ISA_ALU | ISA_K | ISA_END, d, 0, 0, w)
#define END_BE(d, w)        I(ISA_ALU | ISA_X | ISA_END, d, 0, 0, w)
#define BSWAP(d, w)         I(ISA_ALU64 | ISA_K | ISA_END, d, 0, 0, w)

#define JMP_K(c, d, k, o)   I(ISA_JMP | ISA_K | (c), d, 0, o, k)
#define JMP_X(c, d, s, o)   I(ISA_JMP | ISA_X | (c), d, s, o, 0)
#define JMP32_K(c, d, k, o) I(ISA_JMP32 | ISA_K | (c), d, 0, o, k)
#define JMP32_X(c, d, s, o) I(ISA_JMP32 | ISA_X | (c), d, s, o, 0)
#define JA(o)               I(ISA_JMP | ISA_JA, 0, 0, o, 0)
#define JA32(k)             I(ISA_JMP32 | ISA_JA, 0, 0, 0, k)
#define CALL(id)            I(ISA_JMP | ISA_CALL, 0, 0, 0, id)
#define EXIT()              I(ISA_JMP | ISA_EXIT, 0, 0, 0, 0)
#define LOOP(d, max, o)     I(ISA_JMP | ISA_K | ISA_MOTH_LOOP, d, 0, o, max)
#define NEXT(d)             I(ISA_JMP | ISA_K | ISA_MOTH_NEXT, d, 0, 0, 0)

#define LDX(sz, d, s, o)    I(ISA_LDX | ISA_MEM | (sz), d, s, o, 0)
#define LDXSX(sz, d, s, o)  I(ISA_LDX | ISA_MEMSX | (sz), d, s, o, 0)
#define STX(sz, d, s, o)    I(ISA_STX | ISA_MEM | (sz), d, s, o, 0)
#define ST(sz, d, o, k)     I(ISA_ST | ISA_MEM | (sz), d, 0, o, k)
#define ATOM(sz, d, s, o, a) I(ISA_STX | ISA_ATOMIC | (sz), d, s, o, a)

#define LD64(d, v) \
    I(ISA_LD_IMM64, d, 0, 0, (uint32_t)(uint64_t)(v)), \
    I(0, 0, 0, 0, (uint32_t)((uint64_t)(v) >> 32))
#define LDMAP(d, idx, o) \
    I(ISA_LD_IMM64, d, ISA_PSEUDO_MAP_VALUE, 0, idx), I(0, 0, 0, 0, o)

#endif

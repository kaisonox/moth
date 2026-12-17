/* SPDX-License-Identifier: GPL-2.0-only */
/* Opcode fields, RFC 9669 §3 to §5. */
#ifndef MOTH_ISA_H
#define MOTH_ISA_H

#define ISA_CLASS(op)   ((op) & 0x07)
#define ISA_LD          0x00
#define ISA_LDX         0x01
#define ISA_ST          0x02
#define ISA_STX         0x03
#define ISA_ALU         0x04
#define ISA_JMP         0x05
#define ISA_JMP32       0x06
#define ISA_ALU64       0x07

/* arithmetic and jump */
#define ISA_CODE(op)    ((op) & 0xf0)
#define ISA_SRC(op)     ((op) & 0x08)
#define ISA_K           0x00
#define ISA_X           0x08

#define ISA_ADD         0x00
#define ISA_SUB         0x10
#define ISA_MUL         0x20
#define ISA_DIV         0x30
#define ISA_OR          0x40
#define ISA_AND         0x50
#define ISA_LSH         0x60
#define ISA_RSH         0x70
#define ISA_NEG         0x80
#define ISA_MOD         0x90
#define ISA_XOR         0xa0
#define ISA_MOV         0xb0
#define ISA_ARSH        0xc0
#define ISA_END         0xd0

#define ISA_JA          0x00
#define ISA_JEQ         0x10
#define ISA_JGT         0x20
#define ISA_JGE         0x30
#define ISA_JSET        0x40
#define ISA_JNE         0x50
#define ISA_JSGT        0x60
#define ISA_JSGE        0x70
#define ISA_CALL        0x80
#define ISA_EXIT        0x90
#define ISA_JLT         0xa0
#define ISA_JLE         0xb0
#define ISA_JSLT        0xc0
#define ISA_JSLE        0xd0

/* load and store */
#define ISA_MODE(op)    ((op) & 0xe0)
#define ISA_SIZE(op)    ((op) & 0x18)
#define ISA_IMM         0x00
#define ISA_MEM         0x60
#define ISA_MEMSX       0x80
#define ISA_ATOMIC      0xc0
#define ISA_W           0x00
#define ISA_H           0x08
#define ISA_B           0x10
#define ISA_DW          0x18

/* Modes RFC 9669 leaves unused, which only the load writes, in its own copy
   of a program, and refuses in one it is given: an access it proved lands
   inside the stack or a map, so a run does not look for its region. */
#define ISA_PROVEN      0xa0    /* MEM, proved */
#define ISA_PROVEN_X    0xe0    /* MEMSX for LDX, ATOMIC for STX, proved */

#define ISA_LD_IMM64    (ISA_LD | ISA_IMM | ISA_DW)     /* 0x18 */
#define ISA_PSEUDO_MAP_VALUE 6                          /* src_reg: map_val(map_by_idx(imm)) + next_imm */
#define ISA_PSEUDO_CALL 1                               /* CALL src_reg: pc + 1 + imm, a function of the
                                                           program's own. In the load's copy, imm is that
                                                           pc, off the caller's frame, and dst the loops
                                                           open at the call */

/* Jump codes RFC 9669 leaves unused, moth's own: a loop the VM runs, with no
   jump back in the program as written (DESIGN.md §4b). In the load's copy,
   src of each is the loop's level, its depth among the loops open in its
   function, from 1. */
#define ISA_MOTH_LOOP   0xe0    /* {LOOP, K, JMP}: dst passes, imm at most (1 to 32767), of the
                                   instructions up to its NEXT at pc + 1 + off */
#define ISA_MOTH_NEXT   0xf0    /* {NEXT, K, JMP}: the loop's end, dst its LOOP's. In the
                                   load's copy, imm is the pc of the loop's first instruction */

/* atomic imm */
#define ISA_FETCH       0x01
#define ISA_XCHG        (0xe0 | ISA_FETCH)
#define ISA_CMPXCHG     (0xf0 | ISA_FETCH)

#define ISA_DST(in)     ((in)->regs & 0x0f)
#define ISA_SRCREG(in)  ((in)->regs >> 4)

#endif

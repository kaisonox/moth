/* SPDX-License-Identifier: GPL-2.0-only */
/* The load: every check a run relies on, so that a run checks only addresses.
   No jump goes backward, and a loop is a LOOP and its NEXT, which the VM
   runs at most the LOOP's imm times, so every program ends and its longest
   path, each loop's pass taken as often as it may be, is its worst case. */
#include "moth_vm.h"
#include "isa.h"

#define LOAD_FAIL(c, w)  return load_fail(e, (c), pc, (w))
#define LOAD_NONE        (-(1LL << 62))   /* no taken edge */

static moth_load_err load_fail(moth_error *e, moth_load_err c, uint32_t pc, const char *what)
{
    if (e != 0) {
        e->code = c;
        e->pc = pc;
        e->what = what;
    }
    return c;
}

static moth_load_err load_alu(const moth_insn *in, uint32_t pc, moth_error *e)
{
    int alu64 = ISA_CLASS(in->op) == ISA_ALU64;
    int x = ISA_SRC(in->op) == ISA_X;
    uint32_t src = ISA_SRCREG(in);

    if (ISA_DST(in) > 9)
        LOAD_FAIL(MOTH_E_REG, "dst is r0 to r9");

    switch (ISA_CODE(in->op)) {
    case ISA_ADD: case ISA_SUB: case ISA_MUL: case ISA_OR: case ISA_AND:
    case ISA_LSH: case ISA_RSH: case ISA_XOR: case ISA_ARSH:
        if (in->off != 0)
            LOAD_FAIL(MOTH_E_FIELD, "offset is 0");
        break;
    case ISA_DIV: case ISA_MOD:
        if (in->off != 0 && in->off != 1)
            LOAD_FAIL(MOTH_E_FIELD, "offset is 0, or 1 for signed");
        break;
    case ISA_MOV:
        if (in->off != 0) {
            if (!x)
                LOAD_FAIL(MOTH_E_FIELD, "MOVSX takes a register");
            if (in->off != 8 && in->off != 16 && !(alu64 && in->off == 32))
                LOAD_FAIL(MOTH_E_FIELD, "MOVSX offset is 8, 16, or 32 in ALU64");
        }
        break;
    case ISA_NEG:
        if (x || src != 0 || in->imm != 0 || in->off != 0)
            LOAD_FAIL(MOTH_E_FIELD, "NEG has no operand");
        return MOTH_OK;
    case ISA_END:
        if (alu64 && x)
            LOAD_FAIL(MOTH_E_FIELD, "ALU64 END has source 0");
        if (src != 0 || in->off != 0)
            LOAD_FAIL(MOTH_E_FIELD, "END has no operand");
        if (in->imm != 16 && in->imm != 32 && in->imm != 64)
            LOAD_FAIL(MOTH_E_FIELD, "END width is 16, 32 or 64");
        return MOTH_OK;
    default:
        LOAD_FAIL(MOTH_E_OPCODE, "no such arithmetic code");
    }

    if (x) {
        if (src > 10)
            LOAD_FAIL(MOTH_E_REG, "src is r0 to r10");
        if (in->imm != 0)
            LOAD_FAIL(MOTH_E_FIELD, "imm is 0 with a register source");
    } else if (src != 0) {
        LOAD_FAIL(MOTH_E_FIELD, "src is 0 with an immediate source");
    }
    return MOTH_OK;
}

static int load_helper(const moth_env *env, int32_t id)
{
    uint32_t i;

    for (i = 0; i < env->nhelpers; i++)
        if (env->helpers[i].id == id)
            return (int)i;
    return -1;
}

/* *target is where a taken jump lands, or LOAD_NONE; *call, the function a
   call of the program's own enters, or LOAD_NONE. */
static moth_load_err load_jmp(moth_insn *in, uint32_t pc, uint32_t n, const moth_env *env,
                              int64_t *target, int64_t *call, moth_error *e)
{
    int jmp64 = ISA_CLASS(in->op) == ISA_JMP;
    int x = ISA_SRC(in->op) == ISA_X;
    uint32_t code = ISA_CODE(in->op);
    int h;

    *target = LOAD_NONE;
    *call = LOAD_NONE;
    switch (code) {
    case ISA_JA:
        if (x || in->regs != 0)
            LOAD_FAIL(MOTH_E_FIELD, "JA has no operand");
        if (jmp64) {
            if (in->imm != 0)
                LOAD_FAIL(MOTH_E_FIELD, "JA in JMP takes offset, imm is 0");
            *target = (int64_t)pc + 1 + in->off;
        } else {
            if (in->off != 0)
                LOAD_FAIL(MOTH_E_FIELD, "JA in JMP32 takes imm, offset is 0");
            *target = (int64_t)pc + 1 + in->imm;
        }
        return MOTH_OK;
    case ISA_CALL:
        if (!jmp64 || x || in->off != 0 || ISA_DST(in) != 0)
            LOAD_FAIL(MOTH_E_FIELD, "CALL is {CALL, K, JMP} with dst and offset 0");
        if (ISA_SRCREG(in) == ISA_PSEUDO_CALL) {
            int64_t t = (int64_t)pc + 1 + in->imm;

            if (t <= (int64_t)pc)
                LOAD_FAIL(MOTH_E_BACKWARD, "a call goes forward, as a jump does");
            if (t >= (int64_t)n)
                LOAD_FAIL(MOTH_E_JUMP, "a call lands on an instruction");
            in->imm = (int32_t)t;
            *call = t;
            return MOTH_OK;
        }
        if (ISA_SRCREG(in) != 0)
            LOAD_FAIL(MOTH_E_OPCODE, "a helper by static id is called, or a function of the program's own");
        if ((h = load_helper(env, in->imm)) < 0)
            LOAD_FAIL(MOTH_E_HELPER, "no helper with this id");
        in->imm = h;
        return MOTH_OK;
    case ISA_EXIT:
        if (!jmp64 || x || in->regs != 0 || in->off != 0 || in->imm != 0)
            LOAD_FAIL(MOTH_E_FIELD, "EXIT is {EXIT, K, JMP} with every field 0");
        return MOTH_OK;
    case ISA_MOTH_LOOP:
        if (!jmp64)
            LOAD_FAIL(MOTH_E_OPCODE, "no such jump code");
        if (x || ISA_SRCREG(in) != 0 || ISA_DST(in) > 9 || in->off < 0 || in->imm < 1 || in->imm > 32767)
            LOAD_FAIL(MOTH_E_FIELD, "LOOP is {LOOP, K, JMP} with dst r0 to r9, offset 0 or more "
                                    "and imm 1 to 32767");
        *target = (int64_t)pc + 2 + in->off;   /* no pass: past its NEXT */
        return MOTH_OK;
    case ISA_MOTH_NEXT:
        if (!jmp64)
            LOAD_FAIL(MOTH_E_OPCODE, "no such jump code");
        if (x || ISA_SRCREG(in) != 0 || ISA_DST(in) > 9 || in->off != 0 || in->imm != 0)
            LOAD_FAIL(MOTH_E_FIELD, "NEXT is {NEXT, K, JMP} with dst r0 to r9 and every other field 0");
        return MOTH_OK;
    case ISA_JEQ: case ISA_JGT: case ISA_JGE: case ISA_JSET: case ISA_JNE:
    case ISA_JSGT: case ISA_JSGE: case ISA_JLT: case ISA_JLE: case ISA_JSLT:
    case ISA_JSLE:
        break;
    default:
        LOAD_FAIL(MOTH_E_OPCODE, "no such jump code");
    }

    if (ISA_DST(in) > 10)
        LOAD_FAIL(MOTH_E_REG, "dst is r0 to r10");
    if (x) {
        if (ISA_SRCREG(in) > 10)
            LOAD_FAIL(MOTH_E_REG, "src is r0 to r10");
        if (in->imm != 0)
            LOAD_FAIL(MOTH_E_FIELD, "imm is 0 with a register source");
    } else if (ISA_SRCREG(in) != 0) {
        LOAD_FAIL(MOTH_E_FIELD, "src is 0 with an immediate source");
    }
    *target = (int64_t)pc + 1 + in->off;
    return MOTH_OK;
}

static moth_load_err load_mem(const moth_insn *in, uint32_t pc, moth_error *e)
{
    uint32_t cls = ISA_CLASS(in->op), mode = ISA_MODE(in->op), size = ISA_SIZE(in->op);
    uint32_t dst = ISA_DST(in), src = ISA_SRCREG(in);
    int32_t a;

    switch (cls) {
    case ISA_LDX:
        if (mode != ISA_MEM && !(mode == ISA_MEMSX && size != ISA_DW))
            LOAD_FAIL(MOTH_E_OPCODE, "LDX is MEM, or MEMSX of B, H or W");
        if (dst > 9)
            LOAD_FAIL(MOTH_E_REG, "dst is r0 to r9");
        if (src > 10)
            LOAD_FAIL(MOTH_E_REG, "src is r0 to r10");
        if (in->imm != 0)
            LOAD_FAIL(MOTH_E_FIELD, "imm is 0");
        return MOTH_OK;
    case ISA_ST:
        if (mode != ISA_MEM)
            LOAD_FAIL(MOTH_E_OPCODE, "ST is MEM");
        if (dst > 10)
            LOAD_FAIL(MOTH_E_REG, "dst is r0 to r10");
        if (src != 0)
            LOAD_FAIL(MOTH_E_FIELD, "src is 0");
        return MOTH_OK;
    case ISA_STX:
        if (dst > 10 || src > 10)
            LOAD_FAIL(MOTH_E_REG, "a register is r0 to r10");
        if (mode == ISA_MEM) {
            if (in->imm != 0)
                LOAD_FAIL(MOTH_E_FIELD, "imm is 0");
            return MOTH_OK;
        }
        if (mode != ISA_ATOMIC || (size != ISA_W && size != ISA_DW))
            LOAD_FAIL(MOTH_E_OPCODE, "STX is MEM, or ATOMIC of W or DW");
        a = in->imm;
        switch (a & ~ISA_FETCH) {
        case ISA_ADD: case ISA_OR: case ISA_AND: case ISA_XOR:
            break;
        case ISA_XCHG & ~ISA_FETCH: case ISA_CMPXCHG & ~ISA_FETCH:
            if (!(a & ISA_FETCH))
                LOAD_FAIL(MOTH_E_FIELD, "XCHG and CMPXCHG carry FETCH");
            break;
        default:
            LOAD_FAIL(MOTH_E_OPCODE, "no such atomic operation");
        }
        if ((a & ISA_FETCH) && a != ISA_CMPXCHG && src > 9)
            LOAD_FAIL(MOTH_E_REG, "a fetch writes src, so src is r0 to r9");
        return MOTH_OK;
    }
    LOAD_FAIL(MOTH_E_OPCODE, "no such class");
}

static moth_load_err load_wide(const moth_insn *in, uint32_t pc, uint32_t n,
                               const moth_env *env, moth_error *e)
{
    const moth_insn *next = in + 1;

    if (in->op != ISA_LD_IMM64)
        LOAD_FAIL(MOTH_E_OPCODE, "LD is only the 64-bit immediate");
    if (pc + 1 >= n)
        LOAD_FAIL(MOTH_E_WIDE, "a 64-bit immediate has no second slot");
    if (next->op != 0 || next->regs != 0 || next->off != 0)
        LOAD_FAIL(MOTH_E_WIDE, "the second slot is 0 but for its imm");
    if (ISA_DST(in) > 9)
        LOAD_FAIL(MOTH_E_REG, "dst is r0 to r9");
    if (in->off != 0)
        LOAD_FAIL(MOTH_E_FIELD, "offset is 0");
    switch (ISA_SRCREG(in)) {
    case 0:
        return MOTH_OK;
    case ISA_PSEUDO_MAP_VALUE:
        if (in->imm < 0 || (uint32_t)in->imm >= env->nmaps)
            LOAD_FAIL(MOTH_E_MAP, "no map with this index");
        return MOTH_OK;
    }
    LOAD_FAIL(MOTH_E_OPCODE, "a 64-bit immediate is an integer or a map value");
}

/* ---- proving where an access lands ----------------------------------------

   What a register holds, where the load can tell: the stack's top plus a
   constant, a map's value plus a constant, the context plus a constant,
   which is r1 on entry and is read only, or the block plus a constant, which
   is r2 on entry and is read only too. Anything else is ANY, which claims
   nothing. A claim is exact: a register said to be STACK(o) holds
   r10 + o on every path that reaches that point, so an access through it at
   a constant offset is in bounds or out of them for every run, and one in
   bounds needs no look at run time.

   No jump goes backward, so every way into an instruction comes from one
   before it, but for a NEXT's into its loop's first, where the walk claims
   only what no pass can change (below): one walk from the first instruction
   to the last sees each instruction after everything that reaches it. A
   state is kept only where jumps land, and paths that meet there keep what
   they agree on. */

#define LOAD_ANY        0
#define LOAD_STACK      1
#define LOAD_MAP        2
#define LOAD_CTX        3
#define LOAD_CAP        4
#define LOAD_NREGS      10      /* r0 to r9; r10 is the stack's top, always */
#define LOAD_NOSLOT     UINT32_MAX

typedef struct load_reg {
    uint8_t kind;
    uint8_t map;
    int32_t off;
} load_reg;

typedef struct load_state {
    load_reg r[LOAD_NREGS];
} load_state;

static const load_state load_any;

static load_reg load_reg_of(const load_state *s, uint32_t reg)
{
    load_reg top = { LOAD_STACK, 0, 0 };

    return reg == 10 ? top : s->r[reg];
}

static void load_meet(load_state *into, const load_state *from)
{
    uint32_t i;

    for (i = 0; i < LOAD_NREGS; i++) {
        load_reg *a = &into->r[i];
        const load_reg *b = &from->r[i];

        if (a->kind != b->kind || a->map != b->map || a->off != b->off)
            *a = load_any.r[0];
    }
}

/* `r` moved by a constant, or ANY if it leaves what an offset holds. */
static load_reg load_moved(load_reg r, int64_t by)
{
    int64_t off = (int64_t)r.off + by;

    if (r.kind == LOAD_ANY || off < INT32_MIN || off > INT32_MAX)
        return load_any.r[0];
    r.off = (int32_t)off;
    return r;
}

/* Whether `size` bytes at `base` plus `off` lie inside the region it names,
   and the region takes the access: the context is only read. `room` is how
   much of the stack lies below this function's r10. */
static int load_inside(const moth_env *env, load_reg base, int16_t off, uint32_t size, int write,
                       uint32_t room)
{
    int64_t at = (int64_t)base.off + off;

    switch (base.kind) {
    case LOAD_STACK:
        return at >= -(int64_t)room && at + (int64_t)size <= 0;
    case LOAD_MAP:
        return at >= 0 && (uint64_t)at + size <= env->maps[base.map]->len;
    case LOAD_CTX:
        return !write && at >= 0 && (uint64_t)at + size <= env->ctx_size;
    case LOAD_CAP:
        return !write && at >= 0 && (uint64_t)at + size <= env->cap_size;
    default:
        return 0;
    }
}

static uint32_t load_size(uint8_t op)
{
    switch (ISA_SIZE(op)) {
    case ISA_B: return 1;
    case ISA_H: return 2;
    case ISA_W: return 4;
    default: return 8;
    }
}

/* The register an access goes through. */
static uint32_t load_base_reg(const moth_insn *in)
{
    return ISA_CLASS(in->op) == ISA_LDX ? ISA_SRCREG(in) : ISA_DST(in);
}

/* Marks in `in` an access that lands inside its region, given `s` before it:
   the region's kind, or LOAD_ANY for one it does not mark. */
static int load_mark(moth_insn *in, const load_state *s, const moth_env *env, uint32_t room)
{
    uint32_t cls = ISA_CLASS(in->op), mode = ISA_MODE(in->op);
    load_reg b = load_reg_of(s, load_base_reg(in));

    if (!load_inside(env, b, in->off, load_size(in->op), cls != ISA_LDX, room))
        return LOAD_ANY;
    if (mode == ISA_MEM)
        in->op = (uint8_t)((in->op & ~0xe0) | ISA_PROVEN);
    else
        in->op = (uint8_t)((in->op & ~0xe0) | ISA_PROVEN_X);
    return b.kind;
}

static int load_is_call(const moth_insn *in)
{
    return in->op == (ISA_JMP | ISA_K | ISA_CALL) && ISA_SRCREG(in) == ISA_PSEUDO_CALL;
}

static int load_is_loop(const moth_insn *in)
{
    return in->op == (ISA_JMP | ISA_K | ISA_MOTH_LOOP);
}

static int load_is_next(const moth_insn *in)
{
    return in->op == (ISA_JMP | ISA_K | ISA_MOTH_NEXT);
}

/* The registers `in` may leave other than it found them, a bit for each. */
static uint32_t load_writes(const moth_insn *in)
{
    uint32_t mode = ISA_MODE(in->op), code = ISA_CODE(in->op);

    switch (ISA_CLASS(in->op)) {
    case ISA_ALU: case ISA_ALU64: case ISA_LDX: case ISA_LD:
        return 1u << ISA_DST(in);
    case ISA_STX:
        if (mode != ISA_ATOMIC && mode != ISA_PROVEN_X)
            return 0;
        if (in->imm == ISA_CMPXCHG)
            return 1u;
        return (in->imm & ISA_FETCH) ? 1u << ISA_SRCREG(in) : 0;
    case ISA_JMP:
        if (code == ISA_CALL)
            return 0x3fu;
        if (code == ISA_MOTH_LOOP || code == ISA_MOTH_NEXT)
            return 1u << ISA_DST(in);
        return 0;
    default:
        return 0;
    }
}

/* What `in` leaves in the registers. A call, to a helper or to a function
   of the program's own, takes r0 to r5 and leaves r6 to r9. A LOOP and a
   NEXT leave a count in their register. */
static void load_step(load_state *s, const moth_insn *in)
{
    uint32_t cls = ISA_CLASS(in->op), code = ISA_CODE(in->op);
    uint32_t dst = ISA_DST(in), src = ISA_SRCREG(in), i;

    switch (cls) {
    case ISA_ALU64:
        if (code == ISA_MOV && ISA_SRC(in->op) == ISA_X && in->off == 0)
            s->r[dst] = load_reg_of(s, src);
        else if (code == ISA_ADD && ISA_SRC(in->op) == ISA_K)
            s->r[dst] = load_moved(s->r[dst], in->imm);
        else if (code == ISA_SUB && ISA_SRC(in->op) == ISA_K)
            s->r[dst] = load_moved(s->r[dst], -(int64_t)in->imm);
        else
            s->r[dst] = load_any.r[0];
        break;
    case ISA_ALU:
    case ISA_LDX:
        s->r[dst] = load_any.r[0];
        break;
    case ISA_LD:
        if (ISA_SRCREG(in) == ISA_PSEUDO_MAP_VALUE) {
            s->r[dst].kind = LOAD_MAP;
            s->r[dst].map = (uint8_t)in->imm;
            s->r[dst].off = in[1].imm;
        } else {
            s->r[dst] = load_any.r[0];
        }
        break;
    case ISA_STX:
        if (ISA_MODE(in->op) == ISA_ATOMIC || ISA_MODE(in->op) == ISA_PROVEN_X) {
            if (in->imm == ISA_CMPXCHG)
                s->r[0] = load_any.r[0];
            else if (in->imm & ISA_FETCH)
                s->r[src] = load_any.r[0];
        }
        break;
    case ISA_JMP:
        if (code == ISA_CALL)
            for (i = 0; i <= 5; i++)
                s->r[i] = load_any.r[0];
        else if (code == ISA_MOTH_LOOP || code == ISA_MOTH_NEXT)
            s->r[dst] = load_any.r[0];
        break;
    default:
        break;
    }
}

/* ---- loops ------------------------------------------------------------------

   A LOOP's NEXT is at pc + 1 + off, in its function, and loops nest: one
   inside another ends before it does. Control enters a loop only at its
   LOOP, so a jump lands inside the loop it is in or inside one around it,
   and leaves only forward: past the NEXT, or by EXIT. That keeps the walks
   below to one each. Walked from the end back, a pass of a loop costs the
   longest way from its first instruction to its NEXT or out of it, and the
   LOOP costs its imm passes and then the longest of the ways out. Walked
   forward, a register the loop's instructions may write claims nothing at
   its first, so what holds there holds when its NEXT goes back. */

/* The loop `pc` is in, its level, the loops open there, from 0. */
static uint32_t load_level(const int32_t *rgn, uint32_t pc)
{
    uint32_t l = 0;
    int32_t r;

    for (r = rgn[pc]; r >= 0; r = rgn[r])
        l++;
    return l;
}

/* Whether `t` lies in the loop `pc` lies in, or in one around it. */
static int load_within(const int32_t *rgn, uint32_t pc, uint32_t t)
{
    int32_t r;

    for (r = rgn[pc];; r = rgn[r]) {
        if (r == rgn[t])
            return 1;
        if (r < 0)
            return 0;
    }
}

/* Finds the loops: rgn[pc] is the LOOP of the innermost loop pc is in, or -1
   (a LOOP is in the loops around it, not its own). Each LOOP and NEXT is
   told its level in src, a NEXT where its loop starts in imm, and a call of
   the program's own the loops open at it in dst. */
static moth_load_err load_loops(moth_insn *code, uint32_t n, const uint8_t *wide, const uint8_t *starts,
                                int32_t *rgn, moth_error *e)
{
    uint32_t open[MOTH_MAX_CALLS], sp = 0, pc, end = 0;

    for (pc = 0; pc < n; pc++) {
        moth_insn *in = &code[pc];

        if (sp != 0 && starts[pc])
            return load_fail(e, MOTH_E_JUMP, open[sp - 1], "a loop ends inside its function");
        rgn[pc] = sp != 0 ? (int32_t)open[sp - 1] : -1;
        if (sp != 0 && pc == end && (wide[pc] || !load_is_next(in)))
            return load_fail(e, MOTH_E_JUMP, open[sp - 1], "a LOOP's offset lands on a NEXT");
        if (wide[pc])
            continue;
        if (load_is_loop(in)) {
            uint32_t nx = pc + 1 + (uint32_t)in->off;

            if (nx >= n)
                return load_fail(e, MOTH_E_JUMP, pc, "a LOOP's offset lands on a NEXT");
            if (sp != 0 && nx >= end)
                return load_fail(e, MOTH_E_JUMP, pc, "a loop inside another ends before it does");
            if (sp == MOTH_MAX_CALLS)
                return load_fail(e, MOTH_E_CALLS, pc, "calls and loops open at once are MOTH_MAX_CALLS at most");
            open[sp++] = pc;
            end = nx;
            in->regs = (uint8_t)(ISA_DST(in) | (sp << 4));
        } else if (load_is_next(in)) {
            if (sp == 0 || pc != end)
                return load_fail(e, MOTH_E_JUMP, pc, "a NEXT ends the loop whose LOOP's offset lands on it");
            if (ISA_DST(in) != ISA_DST(&code[open[sp - 1]]))
                return load_fail(e, MOTH_E_FIELD, pc, "a NEXT has its LOOP's dst");
            in->regs = (uint8_t)(ISA_DST(in) | (sp << 4));
            in->imm = (int32_t)open[sp - 1] + 1;
            if (--sp != 0)
                end = open[sp - 1] + 1 + (uint32_t)code[open[sp - 1]].off;
        } else if (load_is_call(in)) {
            in->regs = (uint8_t)((in->regs & 0xf0) | sp);
        }
    }
    return MOTH_OK;
}

/* ---- the program's own functions -------------------------------------------

   The first instruction starts a function, and so does each one a call of
   the program's own enters; a function runs to where the next starts. A
   call goes forward, as a jump does, so a function calls only ones after it,
   and nothing calls itself, however far round. A jump stays inside its
   function, and no function runs off its end into the next.

   Each function has a frame below its r10: the deepest constant offset from
   r10 it makes, rounded up to 8 bytes. A call gives the callee an r10 that
   is the caller's less the caller's frame, so frames on one way in do not
   overlap, and the load refuses a called function whose frame would pass the
   stack's bottom on the deepest way into it. An address not made from r10 by
   constants is checked at run time against the whole stack, not a frame.

   A call and a loop each hold one of MOTH_MAX_CALLS entries while they are
   open: a function's depth is the entries held on the deepest way into it,
   a loop of level l in it holds one more than l - 1 loops around it, and a
   call inside l loops gives the callee its depth plus l plus 1. */

typedef struct load_fn {
    uint32_t start, end;        /* its instructions */
    int32_t low;                /* the deepest offset below its r10 it makes */
    uint32_t frame;             /* bytes below its r10 it takes */
    uint32_t base;              /* bytes its callers' frames take, on the deepest way in */
    uint32_t depth;             /* calls and loops open while it runs, on the deepest way in */
} load_fn;

/* The function `pc` is in. */
static uint32_t load_fn_of(const load_fn *fn, uint32_t nfn, uint32_t pc)
{
    uint32_t lo = 0, hi = nfn;

    while (hi - lo > 1) {
        uint32_t mid = lo + (hi - lo) / 2;

        if (fn[mid].start <= pc)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

static uint64_t load_add(uint64_t a, uint64_t b)
{
    return a + b < a ? UINT64_MAX : a + b;
}

static uint64_t load_mul(uint64_t a, uint64_t b)
{
    return b != 0 && a > UINT64_MAX / b ? UINT64_MAX : a * b;
}

/* One walk over every function. With `mark` 0 it finds each function's low;
   with 1 it marks every access it can prove lands inside its region, and
   says in *ctx and *cap whether one reads the context, and the block.
   `taken` is where each jump lands, or LOAD_NONE; `wide`, the second halves. */
static moth_load_err load_walk(moth_insn *code, uint32_t n, const uint8_t *wide,
                               const int64_t *taken, const moth_env *env, const moth_alloc *a,
                               load_fn *fn, uint32_t nfn, int mark, int *ctx, int *cap)
{
    uint32_t *slot, nslot = 0, pc, fi = 0, i;
    load_state *at = 0, cur = load_any;
    uint8_t *seen = 0;
    int live = 1;
    moth_load_err r = MOTH_OK;

    if ((slot = a->alloc(a->ud, sizeof(*slot) * n)) == 0)
        return MOTH_E_NOMEM;
    for (pc = 0; pc < n; pc++)
        slot[pc] = LOAD_NOSLOT;
    for (pc = 0; pc < n; pc++)
        if (taken[pc] != LOAD_NONE && slot[taken[pc]] == LOAD_NOSLOT)
            slot[taken[pc]] = nslot++;
    if (nslot != 0 && ((at = a->alloc(a->ud, sizeof(*at) * nslot)) == 0 ||
                       (seen = a->alloc(a->ud, nslot)) == 0)) {
        r = MOTH_E_NOMEM;
        goto out;
    }
    if (seen != 0)
        __builtin_memset(seen, 0, nslot);
    cur.r[1].kind = LOAD_CTX;   /* the first function is entered with the context */
    cur.r[2].kind = LOAD_CAP;   /* and the block */
    *ctx = 0;
    *cap = 0;

    for (pc = 0; pc < n; pc++) {
        moth_insn *in = &code[pc];
        uint32_t cls = ISA_CLASS(in->op), op = ISA_CODE(in->op);
        uint32_t k = slot[pc];

        if (fi + 1 < nfn && pc == fn[fi + 1].start) {
            fi++;
            cur = load_any;     /* entered by a call: r1 to r5 are its arguments */
            live = 1;
        }
        if (wide[pc])
            continue;
        if (k != LOAD_NOSLOT && seen[k]) {
            if (live)
                load_meet(&cur, &at[k]);
            else
                cur = at[k];
            live = 1;
        } else if (!live) {
            continue;           /* nothing reaches it: it proves nothing, and brings nothing */
        }

        if (cls == ISA_LDX || cls == ISA_ST || cls == ISA_STX) {
            if (mark) {
                int k = load_mark(in, &cur, env, MOTH_STACK - fn[fi].base);

                if (k == LOAD_CTX)
                    *ctx = 1;
                else if (k == LOAD_CAP)
                    *cap = 1;
            } else {
                load_reg b = load_reg_of(&cur, load_base_reg(in));
                int64_t low = (int64_t)b.off + in->off;

                if (b.kind == LOAD_STACK && low < fn[fi].low)
                    fn[fi].low = low < -(int64_t)MOTH_STACK ? -(int32_t)MOTH_STACK : (int32_t)low;
            }
        }
        load_step(&cur, in);
        if (!mark)
            for (i = 0; i < LOAD_NREGS; i++)
                if (cur.r[i].kind == LOAD_STACK && cur.r[i].off < fn[fi].low)
                    fn[fi].low = cur.r[i].off < -(int32_t)MOTH_STACK ? -(int32_t)MOTH_STACK
                                                                   : cur.r[i].off;

        if (taken[pc] != LOAD_NONE) {
            uint32_t t = slot[taken[pc]];

            if (seen[t]) {
                load_meet(&at[t], &cur);
            } else {
                at[t] = cur;
                seen[t] = 1;
            }
        }
        /* into a loop's first pass, claiming nothing of what a pass may write,
           which then holds at every pass */
        if (load_is_loop(in)) {
            uint32_t q, nx = pc + 1 + (uint32_t)in->off, w = 0;

            for (q = pc + 1; q <= nx; q++)
                if (!wide[q])
                    w |= load_writes(&code[q]);
            for (i = 0; i < LOAD_NREGS; i++)
                if (w & (1u << i))
                    cur.r[i] = load_any.r[0];
        }
        if ((cls == ISA_JMP || cls == ISA_JMP32) && (op == ISA_JA || op == ISA_EXIT))
            live = 0;
    }
out:
    a->free(a->ud, slot);
    if (at != 0)
        a->free(a->ud, at);
    if (seen != 0)
        a->free(a->ud, seen);
    return r;
}

/* Each function's frame, and on the deepest way into it, its callers'
   frames and the calls and loops open; each call's own copy told its
   caller's frame. */
static moth_load_err load_frames(moth_insn *code, const uint8_t *wide, load_fn *fn, uint32_t nfn,
                                 moth_error *e)
{
    uint32_t i, j, pc;

    for (i = 0; i < nfn; i++)
        fn[i].frame = ((uint32_t)-fn[i].low + 7u) & ~7u;
    /* a caller starts before its callee, so is settled before it */
    for (i = 0; i < nfn; i++) {
        if (i != 0 && fn[i].base + fn[i].frame > MOTH_STACK)
            return load_fail(e, MOTH_E_STACK, fn[i].start,
                             "a called function's frame fits the stack below its callers'");
        for (pc = fn[i].start; pc < fn[i].end; pc++) {
            uint32_t d;

            if (wide[pc])
                continue;
            if (load_is_loop(&code[pc]) && fn[i].depth + ISA_SRCREG(&code[pc]) > MOTH_MAX_CALLS)
                return load_fail(e, MOTH_E_CALLS, pc, "calls and loops open at once are MOTH_MAX_CALLS at most");
            if (!load_is_call(&code[pc]))
                continue;
            j = load_fn_of(fn, nfn, (uint32_t)code[pc].imm);
            d = fn[i].depth + ISA_DST(&code[pc]) + 1;
            if (d > MOTH_MAX_CALLS)
                return load_fail(e, MOTH_E_CALLS, pc, "calls and loops open at once are MOTH_MAX_CALLS at most");
            if (d > fn[j].depth)
                fn[j].depth = d;
            code[pc].off = (int16_t)fn[i].frame;
            if (fn[i].base + fn[i].frame > fn[j].base)
                fn[j].base = fn[i].base + fn[i].frame;
        }
    }
    return MOTH_OK;
}

/* Where control goes, and what each instruction costs, into cost[]: from
   the end back, so each successor is costed before what reaches it; a
   function a call enters, too, since it comes after the call. Inside a
   loop, what an instruction costs is the longest way from it to the end of
   its loop's pass: to the NEXT, or out of the loop, where what comes after
   is counted by the loop it lands in, in ex[] by the level of the outermost
   loop it leaves. cost[0], the program's, is within the env's max_cost. */
static moth_load_err load_cost(const moth_insn *code, uint32_t n, const uint8_t *wide, const int64_t *taken,
                               const int32_t *rgn, const load_fn *fn, uint32_t nfn, const moth_env *env,
                               uint64_t *cost, moth_error *e)
{
    uint64_t ex[MOTH_MAX_CALLS + 1];
    uint32_t pc, fi;

    __builtin_memset(ex, 0, sizeof(ex));
    fi = nfn - 1;
    for (pc = n; pc-- > 0;) {
        const moth_insn *in = &code[pc];
        uint32_t cls = ISA_CLASS(in->op), op = ISA_CODE(in->op);
        uint64_t w = 1, best = 0;
        int jmp = cls == ISA_JMP || cls == ISA_JMP32;
        int64_t next;

        while (pc < fn[fi].start)
            fi--;
        if (wide[pc])
            continue;
        if (load_is_call(in))
            w = load_add(w, cost[in->imm]);
        else if (jmp && cls == ISA_JMP && op == ISA_CALL)
            w += env->helpers[in->imm].cost;

        if (load_is_next(in)) {     /* the pass ends here; the LOOP counts what follows */
            if (pc + 1 >= fn[fi].end)
                LOAD_FAIL(MOTH_E_END, "control does not run off the end of its function");
            ex[ISA_SRCREG(in)] = 0;
            cost[pc] = 1;
            continue;
        }

        if (taken[pc] != LOAD_NONE) {
            int64_t t = taken[pc];
            if (t <= (int64_t)pc)
                LOAD_FAIL(MOTH_E_BACKWARD, "a jump goes forward");
            if (t >= (int64_t)n || wide[t])
                LOAD_FAIL(MOTH_E_JUMP, "a jump lands on an instruction");
            if (t >= (int64_t)fn[fi].end)
                LOAD_FAIL(MOTH_E_JUMP, "a jump stays inside its function");
            if (!load_within(rgn, pc, (uint32_t)t))
                LOAD_FAIL(MOTH_E_JUMP, "a jump enters a loop only at its LOOP");
            if (rgn[t] == rgn[pc] || load_is_loop(in)) {
                best = cost[t];
            } else {                /* out of its loop: the end of this pass */
                uint32_t l = load_level(rgn, (uint32_t)t) + 1;

                if (cost[t] > ex[l])
                    ex[l] = cost[t];
            }
        }

        if (load_is_loop(in)) {     /* imm passes, then the longest way on */
            uint64_t on = ex[ISA_SRCREG(in)];

            if (best > on)
                on = best;
            cost[pc] = load_add(load_add(w, load_mul((uint64_t)in->imm, cost[pc + 1])), on);
            continue;
        }

        if (jmp && cls == ISA_JMP && op == ISA_EXIT) {
            cost[pc] = w;
            continue;
        }
        if (jmp && op == ISA_JA) {
            cost[pc] = load_add(w, best);
            continue;
        }
        next = (int64_t)pc + (in->op == ISA_LD_IMM64 ? 2 : 1);
        if (next >= (int64_t)fn[fi].end)
            LOAD_FAIL(MOTH_E_END, "control does not run off the end of its function");
        cost[pc] = load_add(w, cost[next] > best ? cost[next] : best);
    }
    if (cost[0] > (env->max_cost ? env->max_cost : MOTH_MAX_COST))
        return load_fail(e, MOTH_E_COST, 0, "a longest run within the env's max_cost");
    return MOTH_OK;
}

moth_load_err moth_load(moth_prog *p, const moth_insn *insns, uint32_t n,
                        const moth_env *env, const moth_alloc *a, moth_error *e)
{
    moth_insn *code = 0;
    uint64_t *cost = 0;
    int64_t *taken = 0, call;
    int32_t *rgn = 0;
    uint8_t *wide = 0, *starts = 0;
    load_fn *fn = 0;
    moth_load_err r = MOTH_OK;
    uint32_t pc, nfn = 0, fi;

    __builtin_memset(p, 0, sizeof(*p));
    if (env->max_insns > MOTH_INSNS_LIMIT)
        return load_fail(e, MOTH_E_SIZE, 0, "an env allows at most MOTH_INSNS_LIMIT instructions");
    if (n == 0 || n > (env->max_insns ? env->max_insns : MOTH_MAX_INSNS))
        return load_fail(e, MOTH_E_SIZE, 0, "1 to the env's max_insns instructions");
    if (env->nmaps > MOTH_MAX_MAPS)
        return load_fail(e, MOTH_E_MAP, 0, "more maps than MOTH_MAX_MAPS");

    code = a->alloc(a->ud, sizeof(*code) * n);
    cost = a->alloc(a->ud, sizeof(*cost) * n);
    taken = a->alloc(a->ud, sizeof(*taken) * n);
    wide = a->alloc(a->ud, n);
    starts = a->alloc(a->ud, n);
    rgn = a->alloc(a->ud, sizeof(*rgn) * n);
    if (code == 0 || cost == 0 || taken == 0 || wide == 0 || starts == 0 || rgn == 0) {
        r = load_fail(e, MOTH_E_NOMEM, 0, "the allocator refused");
        goto out;
    }
    __builtin_memcpy(code, insns, sizeof(*code) * n);
    __builtin_memset(wide, 0, n);
    __builtin_memset(starts, 0, n);
    starts[0] = 1;

    /* Each instruction on its own, which slots are second halves, and which
       instructions a call enters. */
    for (pc = 0; pc < n; pc++) {
        moth_insn *in = &code[pc];

        taken[pc] = LOAD_NONE;
        if (wide[pc])
            continue;
        if (ISA_DST(in) == 10 || ISA_SRCREG(in) == 10)
            p->uses_stack = 1;
        switch (ISA_CLASS(in->op)) {
        case ISA_ALU: case ISA_ALU64:
            r = load_alu(in, pc, e);
            break;
        case ISA_JMP: case ISA_JMP32:
            r = load_jmp(in, pc, n, env, &taken[pc], &call, e);
            if (r == MOTH_OK && call != LOAD_NONE)
                starts[call] = 1;
            break;
        case ISA_LD:
            r = load_wide(in, pc, n, env, e);
            if (r == MOTH_OK)
                wide[pc + 1] = 1;
            break;
        default:
            r = load_mem(in, pc, e);
            break;
        }
        if (r != MOTH_OK)
            goto out;
    }

    /* The functions, in order. */
    for (pc = 0; pc < n; pc++) {
        if (!starts[pc])
            continue;
        if (wide[pc]) {
            r = load_fail(e, MOTH_E_JUMP, pc, "a call lands on an instruction");
            goto out;
        }
        nfn++;
    }
    if ((fn = a->alloc(a->ud, sizeof(*fn) * nfn)) == 0) {
        r = load_fail(e, MOTH_E_NOMEM, 0, "the allocator refused");
        goto out;
    }
    __builtin_memset(fn, 0, sizeof(*fn) * nfn);
    for (pc = 0, fi = 0; pc < n; pc++)
        if (starts[pc]) {
            if (fi != 0)
                fn[fi - 1].end = pc;
            fn[fi++].start = pc;
        }
    fn[nfn - 1].end = n;
    if ((r = load_loops(code, n, wide, starts, rgn, e)) != MOTH_OK)
        goto out;

    if ((r = load_cost(code, n, wide, taken, rgn, fn, nfn, env, cost, e)) != MOTH_OK)
        goto out;
    for (fi = 0; fi < nfn; fi++)
        fn[fi].low = 0;
    if (load_walk(code, n, wide, taken, env, a, fn, nfn, 0, &p->needs_ctx, &p->needs_cap) != MOTH_OK) {
        r = load_fail(e, MOTH_E_NOMEM, 0, "the allocator refused");
        goto out;
    }
    if ((r = load_frames(code, wide, fn, nfn, e)) != MOTH_OK)
        goto out;
    if (load_walk(code, n, wide, taken, env, a, fn, nfn, 1, &p->needs_ctx, &p->needs_cap) != MOTH_OK) {
        r = load_fail(e, MOTH_E_NOMEM, 0, "the allocator refused");
        goto out;
    }

    p->insns = code;
    p->n = n;
    p->env = env;
    p->cost = cost[0];
    code = 0;
out:
    if (code != 0)
        a->free(a->ud, code);
    if (cost != 0)
        a->free(a->ud, cost);
    if (taken != 0)
        a->free(a->ud, taken);
    if (wide != 0)
        a->free(a->ud, wide);
    if (starts != 0)
        a->free(a->ud, starts);
    if (rgn != 0)
        a->free(a->ud, rgn);
    if (fn != 0)
        a->free(a->ud, fn);
    if (r != MOTH_OK)
        __builtin_memset(p, 0, sizeof(*p));
    return r;
}

/* What each step above writes into the program's own copy, taken back: every
   field it writes was refused unless it was 0, or says on its own what it
   was. A second slot of a 64-bit immediate, its op 0, is as it was. */
moth_insn moth_prog_insn(const moth_prog *p, uint32_t pc)
{
    moth_insn in = p->insns[pc];
    uint32_t cls = ISA_CLASS(in.op), mode = ISA_MODE(in.op);

    if (cls == ISA_LDX || cls == ISA_ST || cls == ISA_STX) {
        if (mode == ISA_PROVEN)
            mode = ISA_MEM;
        else if (mode == ISA_PROVEN_X)
            mode = cls == ISA_LDX ? ISA_MEMSX : ISA_ATOMIC;
        in.op = (uint8_t)((in.op & ~0xe0) | mode);
    } else if (load_is_call(&in)) {
        in.regs = (uint8_t)(in.regs & 0xf0);
        in.off = 0;
        in.imm -= (int32_t)pc + 1;
    } else if (in.op == (ISA_JMP | ISA_K | ISA_CALL)) {
        in.imm = p->env->helpers[in.imm].id;
    } else if (load_is_loop(&in)) {
        in.regs = (uint8_t)ISA_DST(&in);
    } else if (load_is_next(&in)) {
        in.regs = (uint8_t)ISA_DST(&in);
        in.imm = 0;
    }
    return in;
}

void moth_unload(moth_prog *p, const moth_alloc *a)
{
    if (p->insns != 0)
        a->free(a->ud, p->insns);
    __builtin_memset(p, 0, sizeof(*p));
}

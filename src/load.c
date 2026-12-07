/* The load: every check a run relies on, so that a run checks only addresses.
   No jump goes backward, so every program ends and its longest path is its
   worst case. */
#include "moth.h"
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

/* *target is where a taken jump lands, or LOAD_NONE. */
static moth_load_err load_jmp(moth_insn *in, uint32_t pc, const moth_env *env,
                              int64_t *target, moth_error *e)
{
    int jmp64 = ISA_CLASS(in->op) == ISA_JMP;
    int x = ISA_SRC(in->op) == ISA_X;
    uint32_t code = ISA_CODE(in->op);
    int h;

    *target = LOAD_NONE;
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
        if (ISA_SRCREG(in) != 0)
            LOAD_FAIL(MOTH_E_OPCODE, "only a helper by static id is called");
        if ((h = load_helper(env, in->imm)) < 0)
            LOAD_FAIL(MOTH_E_HELPER, "no helper with this id");
        in->imm = h;
        return MOTH_OK;
    case ISA_EXIT:
        if (!jmp64 || x || in->regs != 0 || in->off != 0 || in->imm != 0)
            LOAD_FAIL(MOTH_E_FIELD, "EXIT is {EXIT, K, JMP} with every field 0");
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

moth_load_err moth_load(moth_prog *p, const moth_insn *insns, uint32_t n,
                        const moth_env *env, const moth_alloc *a, moth_error *e)
{
    moth_insn *code = 0;
    uint64_t *cost = 0;
    int64_t *taken = 0;
    uint8_t *wide = 0;
    moth_load_err r = MOTH_OK;
    uint32_t pc;

    __builtin_memset(p, 0, sizeof(*p));
    if (n == 0 || n > MOTH_MAX_INSNS)
        return load_fail(e, MOTH_E_SIZE, 0, "1 to MOTH_MAX_INSNS instructions");
    if (env->nmaps > MOTH_MAX_MAPS)
        return load_fail(e, MOTH_E_MAP, 0, "more maps than MOTH_MAX_MAPS");

    code = a->alloc(a->ud, sizeof(*code) * n);
    cost = a->alloc(a->ud, sizeof(*cost) * n);
    taken = a->alloc(a->ud, sizeof(*taken) * n);
    wide = a->alloc(a->ud, n);
    if (code == 0 || cost == 0 || taken == 0 || wide == 0) {
        r = load_fail(e, MOTH_E_NOMEM, 0, "the allocator refused");
        goto out;
    }
    __builtin_memcpy(code, insns, sizeof(*code) * n);
    __builtin_memset(wide, 0, n);

    /* Each instruction on its own, and which slots are second halves. */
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
            r = load_jmp(in, pc, env, &taken[pc], e);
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

    /* Where control goes, from the end back, so each successor is costed
       before what reaches it. */
    for (pc = n; pc-- > 0;) {
        const moth_insn *in = &code[pc];
        uint32_t cls = ISA_CLASS(in->op), op = ISA_CODE(in->op);
        uint64_t w = 1, best = 0;
        int jmp = cls == ISA_JMP || cls == ISA_JMP32;
        int64_t next;

        if (wide[pc])
            continue;
        if (jmp && cls == ISA_JMP && op == ISA_CALL)
            w += env->helpers[in->imm].cost;

        if (taken[pc] != LOAD_NONE) {
            int64_t t = taken[pc];
            if (t <= (int64_t)pc) {
                r = load_fail(e, MOTH_E_BACKWARD, pc, "a jump goes forward");
                goto out;
            }
            if (t >= (int64_t)n || wide[t]) {
                r = load_fail(e, MOTH_E_JUMP, pc, "a jump lands on an instruction");
                goto out;
            }
            best = cost[t];
        }

        if (jmp && cls == ISA_JMP && op == ISA_EXIT) {
            cost[pc] = w;
            continue;
        }
        if (jmp && op == ISA_JA) {
            cost[pc] = w + best;
            continue;
        }
        next = (int64_t)pc + (in->op == ISA_LD_IMM64 ? 2 : 1);
        if (next >= (int64_t)n) {
            r = load_fail(e, MOTH_E_END, pc, "control does not run off the end");
            goto out;
        }
        cost[pc] = w + (cost[next] > best ? cost[next] : best);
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
    if (r != MOTH_OK)
        __builtin_memset(p, 0, sizeof(*p));
    return r;
}

void moth_unload(moth_prog *p, const moth_alloc *a)
{
    if (p->insns != 0)
        a->free(a->ud, p->insns);
    __builtin_memset(p, 0, sizeof(*p));
}

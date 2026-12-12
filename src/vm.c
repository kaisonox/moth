/* The interpreter. A program reaches it only through moth_load, so every
   opcode, register and jump here is one the load accepted. What a run checks
   is where a load or a store lands. */
#include "moth.h"
#include "isa.h"

#define VM_S64_MIN  (-0x7fffffffffffffffLL - 1)
#define VM_S32_MIN  (-0x7fffffff - 1)

#define VM_FAULT(f, addr) do {          \
        x->fault = (f);                 \
        x->fault_pc = pc;               \
        x->fault_addr = (addr);         \
        x->steps = steps;               \
        return -(int)(f);               \
    } while (0)

static inline uint8_t *vm_map_base(const moth_map *m, uint32_t cpu)
{
    return m->type == MOTH_MAP_PERCPU_ARRAY ? m->data + (uint64_t)cpu * m->stride : m->data;
}

/* `sz` bytes at `a`, inside the stack, the context (read only) or this CPU's
   view of a map; or 0. */
static inline void *vm_at(const moth_exec *x, const uint8_t *stack, uint64_t a,
                          uint32_t sz, int write)
{
    const moth_env *env = x->prog->env;
    uint64_t o;
    uint32_t i;

    o = a - (uint64_t)(uintptr_t)stack;
    if (o < MOTH_STACK && sz <= MOTH_STACK - o)
        return (void *)(uintptr_t)a;
    if (!write && x->ctx != 0) {
        o = a - (uint64_t)(uintptr_t)x->ctx;
        if (o < env->ctx_size && sz <= env->ctx_size - o)
            return (void *)(uintptr_t)a;
    }
    for (i = 0; i < env->nmaps; i++) {
        const moth_map *m = env->maps[i];

        o = a - (uint64_t)(uintptr_t)vm_map_base(m, x->cpu);
        if (o < m->len && sz <= m->len - o)
            return (void *)(uintptr_t)a;
    }
    return 0;
}

static inline uint64_t vm_sdiv64(int64_t a, int64_t b)
{
    if (b == 0)
        return 0;
    if (a == VM_S64_MIN && b == -1)
        return (uint64_t)a;
    return (uint64_t)(a / b);
}

static inline uint64_t vm_smod64(int64_t a, int64_t b)
{
    if (b == 0)
        return (uint64_t)a;
    if (b == -1)
        return 0;
    return (uint64_t)(a % b);
}

static inline uint32_t vm_sdiv32(int32_t a, int32_t b)
{
    if (b == 0)
        return 0;
    if (a == VM_S32_MIN && b == -1)
        return (uint32_t)a;
    return (uint32_t)(a / b);
}

static inline uint32_t vm_smod32(int32_t a, int32_t b)
{
    if (b == 0)
        return (uint32_t)a;
    if (b == -1)
        return 0;
    return (uint32_t)(a % b);
}

int moth_run(moth_exec *x, uint64_t *ret)
{
    const moth_prog *p = x->prog;
    const moth_env *env = p->env;
    const moth_insn *in;
    uint64_t r[11];
    uint8_t stack[MOTH_STACK] __attribute__((aligned(16)));
    /* What a call to the program's own function keeps for the caller, or a
       loop the VM runs counts. A function's loops and calls take entries from
       `lb` up: a loop of level l the entry lb + l - 1, and a call made inside
       l loops the entry lb + l, which the callee's own then start above. So
       a loop left by a jump forward holds nothing anyone must give back. */
    struct {
        uint64_t saved[4];      /* r6 to r9 */
        uint16_t ret;           /* a pc: MOTH_INSNS_LIMIT fits */
        uint16_t frame;         /* the caller's, which the callee's r10 is below */
        union {
            uint16_t lb;        /* a call: the caller's lb */
            struct {
                uint16_t i, n;  /* a loop: the pass running, of n */
            } loop;
        } u;
    } calls[MOTH_MAX_CALLS];
    uint32_t lb = 0;
    uint64_t steps = 0;
    uint32_t pc = 0, i;
    void *m;

    x->fault = MOTH_FAULT_NONE;
    x->fault_pc = 0;
    x->fault_addr = 0;
    for (i = 0; i < env->nmaps; i++)
        if (env->maps[i]->type == MOTH_MAP_PERCPU_ARRAY && x->cpu >= env->maps[i]->ncpu)
            VM_FAULT(MOTH_FAULT_CPU, x->cpu);
    if (p->needs_ctx && x->ctx == 0)    /* a proved read would find nothing there */
        VM_FAULT(MOTH_FAULT_ADDR, 0);
    if (p->uses_stack)
        __builtin_memset(stack, 0, sizeof(stack));
    __builtin_memset(r, 0, sizeof(r));
    r[1] = (uint64_t)(uintptr_t)x->ctx;
    r[10] = (uint64_t)(uintptr_t)stack + MOTH_STACK;

#define DST     r[in->regs & 0x0f]
#define SRC     r[in->regs >> 4]
#define IMM64   ((uint64_t)(int64_t)in->imm)
#define OFF     ((uint64_t)(int64_t)in->off)

/* D is dst, S the operand; for ALU both are 32 bits and dst is zero-extended. */
#define ALU64(code, expr)                                                       \
    case ISA_ALU64 | ISA_K | code: { uint64_t D = DST, S = IMM64; expr; DST = D; } break; \
    case ISA_ALU64 | ISA_X | code: { uint64_t D = DST, S = SRC;   expr; DST = D; } break;
#define ALU32(code, expr)                                                       \
    case ISA_ALU | ISA_K | code: { uint32_t D = (uint32_t)DST, S = (uint32_t)in->imm; expr; DST = D; } break; \
    case ISA_ALU | ISA_X | code: { uint32_t D = (uint32_t)DST, S = (uint32_t)SRC;     expr; DST = D; } break;
#define JMP64(code, cond)                                                       \
    case ISA_JMP | ISA_K | code: { uint64_t D = DST, S = IMM64; if (cond) pc += in->off; } break; \
    case ISA_JMP | ISA_X | code: { uint64_t D = DST, S = SRC;   if (cond) pc += in->off; } break;
#define JMP32(code, cond)                                                       \
    case ISA_JMP32 | ISA_K | code: { uint32_t D = (uint32_t)DST, S = (uint32_t)in->imm; if (cond) pc += in->off; } break; \
    case ISA_JMP32 | ISA_X | code: { uint32_t D = (uint32_t)DST, S = (uint32_t)SRC;     if (cond) pc += in->off; } break;
#define LOAD(size, T, CAST)                                                     \
    case ISA_LDX | ISA_MEM | size: {                                            \
        uint64_t a = SRC + OFF; T v;                                            \
        if ((m = vm_at(x, stack, a, sizeof(T), 0)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a); \
        __builtin_memcpy(&v, m, sizeof(v)); DST = CAST v; } break;
#define STORE(cls, size, T, VAL)                                                \
    case cls | ISA_MEM | size: {                                                \
        uint64_t a = DST + OFF; T v = (T)(VAL);                                 \
        if ((m = vm_at(x, stack, a, sizeof(T), 1)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a); \
        __builtin_memcpy(m, &v, sizeof(v)); } break;
/* An atomic at `a`, which `m` points at and is in bounds. */
#define ATOMIC_AT(T)                                                            \
        T *q, old = 0, s = (T)SRC;                                              \
        if (a & (sizeof(T) - 1)) VM_FAULT(MOTH_FAULT_ALIGN, a);                 \
        q = (T *)m;                                                             \
        switch (in->imm & ~ISA_FETCH) {                                         \
        case ISA_ADD: old = __atomic_fetch_add(q, s, __ATOMIC_SEQ_CST); break;  \
        case ISA_OR:  old = __atomic_fetch_or(q, s, __ATOMIC_SEQ_CST); break;   \
        case ISA_AND: old = __atomic_fetch_and(q, s, __ATOMIC_SEQ_CST); break;  \
        case ISA_XOR: old = __atomic_fetch_xor(q, s, __ATOMIC_SEQ_CST); break;  \
        case ISA_XCHG & ~ISA_FETCH: old = __atomic_exchange_n(q, s, __ATOMIC_SEQ_CST); break; \
        case ISA_CMPXCHG & ~ISA_FETCH:                                          \
            old = (T)r[0];                                                      \
            __atomic_compare_exchange_n(q, &old, s, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
            r[0] = old;                                                         \
            break;                                                              \
        }                                                                       \
        if ((in->imm & ISA_FETCH) && in->imm != ISA_CMPXCHG)                    \
            SRC = old;
#define ATOMIC(size, T)                                                         \
    case ISA_STX | ISA_ATOMIC | size: {                                         \
        uint64_t a = DST + OFF;                                                 \
        if ((m = vm_at(x, stack, a, sizeof(T), 1)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a); \
        { ATOMIC_AT(T) }                                                        \
    } break;

/* The same, where the load proved the access lands inside the stack or a
   map: no region is looked for. */
#define PLOAD(mode, size, T, CAST)                                              \
    case ISA_LDX | mode | size: {                                               \
        T v; __builtin_memcpy(&v, (const void *)(uintptr_t)(SRC + OFF), sizeof(v)); \
        DST = CAST v; } break;
#define PSTORE(cls, size, T, VAL)                                               \
    case cls | ISA_PROVEN | size: {                                             \
        T v = (T)(VAL); __builtin_memcpy((void *)(uintptr_t)(DST + OFF), &v, sizeof(v)); } break;
#define PATOMIC(size, T)                                                        \
    case ISA_STX | ISA_PROVEN_X | size: {                                       \
        uint64_t a = DST + OFF;                                                 \
        m = (void *)(uintptr_t)a;                                               \
        { ATOMIC_AT(T) }                                                        \
    } break;

    for (;;) {
        in = &p->insns[pc];
        steps++;
        switch (in->op) {
        ALU64(ISA_ADD, D += S)
        ALU64(ISA_SUB, D -= S)
        ALU64(ISA_MUL, D *= S)
        ALU64(ISA_DIV, D = in->off ? vm_sdiv64((int64_t)D, (int64_t)S) : (S ? D / S : 0))
        ALU64(ISA_OR,  D |= S)
        ALU64(ISA_AND, D &= S)
        ALU64(ISA_LSH, D <<= (S & 63))
        ALU64(ISA_RSH, D >>= (S & 63))
        ALU64(ISA_MOD, D = in->off ? vm_smod64((int64_t)D, (int64_t)S) : (S ? D % S : D))
        ALU64(ISA_XOR, D ^= S)
        ALU64(ISA_ARSH, D = (uint64_t)((int64_t)D >> (S & 63)))
        case ISA_ALU64 | ISA_K | ISA_MOV:
            DST = IMM64;
            break;
        case ISA_ALU64 | ISA_X | ISA_MOV:
            switch (in->off) {
            case 0:  DST = SRC; break;
            case 8:  DST = (uint64_t)(int64_t)(int8_t)SRC; break;
            case 16: DST = (uint64_t)(int64_t)(int16_t)SRC; break;
            default: DST = (uint64_t)(int64_t)(int32_t)SRC; break;
            }
            break;
        case ISA_ALU64 | ISA_K | ISA_NEG:
            DST = -DST;
            break;
        case ISA_ALU64 | ISA_K | ISA_END:
            switch (in->imm) {
            case 16: DST = __builtin_bswap16((uint16_t)DST); break;
            case 32: DST = __builtin_bswap32((uint32_t)DST); break;
            default: DST = __builtin_bswap64(DST); break;
            }
            break;

        ALU32(ISA_ADD, D += S)
        ALU32(ISA_SUB, D -= S)
        ALU32(ISA_MUL, D *= S)
        ALU32(ISA_DIV, D = in->off ? vm_sdiv32((int32_t)D, (int32_t)S) : (S ? D / S : 0))
        ALU32(ISA_OR,  D |= S)
        ALU32(ISA_AND, D &= S)
        ALU32(ISA_LSH, D <<= (S & 31))
        ALU32(ISA_RSH, D >>= (S & 31))
        ALU32(ISA_MOD, D = in->off ? vm_smod32((int32_t)D, (int32_t)S) : (S ? D % S : D))
        ALU32(ISA_XOR, D ^= S)
        ALU32(ISA_ARSH, D = (uint32_t)((int32_t)D >> (S & 31)))
        case ISA_ALU | ISA_K | ISA_MOV:
            DST = (uint32_t)in->imm;
            break;
        case ISA_ALU | ISA_X | ISA_MOV:
            switch (in->off) {
            case 0:  DST = (uint32_t)SRC; break;
            case 8:  DST = (uint32_t)(int32_t)(int8_t)SRC; break;
            default: DST = (uint32_t)(int32_t)(int16_t)SRC; break;
            }
            break;
        case ISA_ALU | ISA_K | ISA_NEG:
            DST = (uint32_t)-(uint32_t)DST;
            break;
        case ISA_ALU | ISA_K | ISA_END:         /* to little-endian: this host already is */
            switch (in->imm) {
            case 16: DST = (uint16_t)DST; break;
            case 32: DST = (uint32_t)DST; break;
            default: break;
            }
            break;
        case ISA_ALU | ISA_X | ISA_END:         /* to big-endian */
            switch (in->imm) {
            case 16: DST = __builtin_bswap16((uint16_t)DST); break;
            case 32: DST = __builtin_bswap32((uint32_t)DST); break;
            default: DST = __builtin_bswap64(DST); break;
            }
            break;

        case ISA_JMP | ISA_K | ISA_JA:
            pc += in->off;
            break;
        case ISA_JMP32 | ISA_K | ISA_JA:
            pc += in->imm;
            break;
        JMP64(ISA_JEQ,  D == S)
        JMP64(ISA_JGT,  D > S)
        JMP64(ISA_JGE,  D >= S)
        JMP64(ISA_JSET, (D & S) != 0)
        JMP64(ISA_JNE,  D != S)
        JMP64(ISA_JSGT, (int64_t)D > (int64_t)S)
        JMP64(ISA_JSGE, (int64_t)D >= (int64_t)S)
        JMP64(ISA_JLT,  D < S)
        JMP64(ISA_JLE,  D <= S)
        JMP64(ISA_JSLT, (int64_t)D < (int64_t)S)
        JMP64(ISA_JSLE, (int64_t)D <= (int64_t)S)
        JMP32(ISA_JEQ,  D == S)
        JMP32(ISA_JGT,  D > S)
        JMP32(ISA_JGE,  D >= S)
        JMP32(ISA_JSET, (D & S) != 0)
        JMP32(ISA_JNE,  D != S)
        JMP32(ISA_JSGT, (int32_t)D > (int32_t)S)
        JMP32(ISA_JSGE, (int32_t)D >= (int32_t)S)
        JMP32(ISA_JLT,  D < S)
        JMP32(ISA_JLE,  D <= S)
        JMP32(ISA_JSLT, (int32_t)D < (int32_t)S)
        JMP32(ISA_JSLE, (int32_t)D <= (int32_t)S)
        case ISA_JMP | ISA_K | ISA_CALL: {
            const moth_helper *h;

            if (ISA_SRCREG(in) == ISA_PSEUDO_CALL) {    /* the load bounded the depth */
                uint32_t e = lb + ISA_DST(in);

                if (e >= MOTH_MAX_CALLS)
                    VM_FAULT(MOTH_FAULT_INSN, in->op);
                __builtin_memcpy(calls[e].saved, &r[6], sizeof(calls[e].saved));
                calls[e].ret = (uint16_t)(pc + 1);
                calls[e].frame = (uint16_t)in->off;
                calls[e].u.lb = (uint16_t)lb;
                lb = e + 1;
                r[10] -= (uint16_t)in->off;
                pc = (uint32_t)in->imm;
                continue;
            }
            h = &env->helpers[in->imm];

            steps += h->cost;
            r[0] = h->fn(x, r[1], r[2], r[3], r[4], r[5]);
            if (x->fault != MOTH_FAULT_NONE) {
                x->fault_pc = pc;
                x->steps = steps;
                return -(int)x->fault;
            }
            break;
        }
        case ISA_JMP | ISA_K | ISA_EXIT:
            if (lb != 0) {              /* back to the caller, r0 its answer */
                uint32_t e = lb - 1;

                __builtin_memcpy(&r[6], calls[e].saved, sizeof(calls[e].saved));
                r[10] += calls[e].frame;
                pc = calls[e].ret;
                lb = calls[e].u.lb;
                continue;
            }
            x->steps = steps;
            *ret = r[0];
            return 0;
        case ISA_JMP | ISA_K | ISA_MOTH_LOOP: {     /* dst passes, imm at most */
            uint64_t k = DST < (uint64_t)in->imm ? DST : (uint64_t)in->imm;
            uint32_t e = lb + ISA_SRCREG(in) - 1;

            DST = 0;
            if (k == 0) {               /* past its NEXT */
                pc += (uint32_t)in->off + 1;
                break;
            }
            if (e >= MOTH_MAX_CALLS)
                VM_FAULT(MOTH_FAULT_INSN, in->op);
            calls[e].u.loop.i = 0;
            calls[e].u.loop.n = (uint16_t)k;
            break;
        }
        case ISA_JMP | ISA_K | ISA_MOTH_NEXT: {     /* the next pass, dst its count, or on */
            uint32_t e = lb + ISA_SRCREG(in) - 1;

            if (++calls[e].u.loop.i < calls[e].u.loop.n) {
                DST = calls[e].u.loop.i;
                pc = (uint32_t)in->imm;
                continue;
            }
            break;
        }

        LOAD(ISA_W,  uint32_t, (uint64_t))
        LOAD(ISA_H,  uint16_t, (uint64_t))
        LOAD(ISA_B,  uint8_t,  (uint64_t))
        LOAD(ISA_DW, uint64_t, (uint64_t))
        case ISA_LDX | ISA_MEMSX | ISA_W: {
            uint64_t a = SRC + OFF; int32_t v;
            if ((m = vm_at(x, stack, a, sizeof(v), 0)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a);
            __builtin_memcpy(&v, m, sizeof(v)); DST = (uint64_t)(int64_t)v;
            break;
        }
        case ISA_LDX | ISA_MEMSX | ISA_H: {
            uint64_t a = SRC + OFF; int16_t v;
            if ((m = vm_at(x, stack, a, sizeof(v), 0)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a);
            __builtin_memcpy(&v, m, sizeof(v)); DST = (uint64_t)(int64_t)v;
            break;
        }
        case ISA_LDX | ISA_MEMSX | ISA_B: {
            uint64_t a = SRC + OFF; int8_t v;
            if ((m = vm_at(x, stack, a, sizeof(v), 0)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a);
            __builtin_memcpy(&v, m, sizeof(v)); DST = (uint64_t)(int64_t)v;
            break;
        }

        STORE(ISA_ST,  ISA_W,  uint32_t, in->imm)
        STORE(ISA_ST,  ISA_H,  uint16_t, in->imm)
        STORE(ISA_ST,  ISA_B,  uint8_t,  in->imm)
        STORE(ISA_ST,  ISA_DW, uint64_t, IMM64)
        STORE(ISA_STX, ISA_W,  uint32_t, SRC)
        STORE(ISA_STX, ISA_H,  uint16_t, SRC)
        STORE(ISA_STX, ISA_B,  uint8_t,  SRC)
        STORE(ISA_STX, ISA_DW, uint64_t, SRC)

        ATOMIC(ISA_W,  uint32_t)
        ATOMIC(ISA_DW, uint64_t)

        PLOAD(ISA_PROVEN,   ISA_W,  uint32_t, (uint64_t))
        PLOAD(ISA_PROVEN,   ISA_H,  uint16_t, (uint64_t))
        PLOAD(ISA_PROVEN,   ISA_B,  uint8_t,  (uint64_t))
        PLOAD(ISA_PROVEN,   ISA_DW, uint64_t, (uint64_t))
        PLOAD(ISA_PROVEN_X, ISA_W,  int32_t,  (uint64_t)(int64_t))
        PLOAD(ISA_PROVEN_X, ISA_H,  int16_t,  (uint64_t)(int64_t))
        PLOAD(ISA_PROVEN_X, ISA_B,  int8_t,   (uint64_t)(int64_t))
        PSTORE(ISA_ST,  ISA_W,  uint32_t, in->imm)
        PSTORE(ISA_ST,  ISA_H,  uint16_t, in->imm)
        PSTORE(ISA_ST,  ISA_B,  uint8_t,  in->imm)
        PSTORE(ISA_ST,  ISA_DW, uint64_t, IMM64)
        PSTORE(ISA_STX, ISA_W,  uint32_t, SRC)
        PSTORE(ISA_STX, ISA_H,  uint16_t, SRC)
        PSTORE(ISA_STX, ISA_B,  uint8_t,  SRC)
        PSTORE(ISA_STX, ISA_DW, uint64_t, SRC)
        PATOMIC(ISA_W,  uint32_t)
        PATOMIC(ISA_DW, uint64_t)

        case ISA_LD_IMM64:
            if (ISA_SRCREG(in) == ISA_PSEUDO_MAP_VALUE)
                DST = (uint64_t)(uintptr_t)vm_map_base(env->maps[in->imm], x->cpu)
                      + (uint64_t)(int64_t)in[1].imm;
            else
                DST = (uint64_t)(uint32_t)in->imm | ((uint64_t)(uint32_t)in[1].imm << 32);
            pc++;
            break;

        default:
            VM_FAULT(MOTH_FAULT_INSN, in->op);
        }
        pc++;
    }
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* The interpreter. A program reaches it only through moth_load, so every
   opcode, register and jump here is one the load accepted. What a run checks
   is where a load or a store lands. */
#include "moth_vm.h"
#include "isa.h"

/* What the table moth_run dispatches through is declared with, after its
   name: nothing, unless the embedder defines it. A Linux module on x86
   defines it as __annotate_jump_table, which puts the table where objtool
   reads it as one, as the kernel's own BPF interpreter does; without it
   objtool cannot follow moth_run's jumps. */
#ifndef MOTH_JUMP_TABLE
#define MOTH_JUMP_TABLE
#endif

/* An embedder defines MOTH_DISPATCH_TREE, and builds this file with
   -fno-jump-tables, to have moth_run find each handler by comparing the
   opcode, with no indirect jump: for a Linux kernel on x86, whose
   mitigations keep a processor from predicting one. Anywhere else the table
   is the faster (DESIGN.md §7). */

/* What moth_run keeps on its own stack and writes before it reads, or clears
   itself: an embedder that has its compiler clear every local, as a Linux
   kernel does with -ftrivial-auto-var-init, would clear it on every run. */
#define VM_UNCLEARED
#if defined(__has_attribute)
#if __has_attribute(__uninitialized__)
#undef VM_UNCLEARED
#define VM_UNCLEARED __attribute__((__uninitialized__))
#endif
#endif

#define VM_S64_MIN  (-0x7fffffffffffffffLL - 1)
#define VM_S32_MIN  (-0x7fffffff - 1)

#define VM_FAULT(f, addr) do {          \
        x->fault = (f);                 \
        x->fault_pc = pc;               \
        x->fault_addr = (addr);         \
        x->steps = steps;               \
        return -(int)(f);               \
    } while (0)

static inline uint8_t *vm_map_base(const moth_map *m, uint32_t lane)
{
    return m->type == MOTH_MAP_PERCPU_ARRAY ? m->data + (uint64_t)lane * m->stride : m->data;
}

/* `sz` bytes at `a`, inside the stack, the context or the block (each read
   only) or this lane's view of a map; or 0. The stack of a program that
   names r10 nowhere is not cleared, and is not its to reach. */
static inline void *vm_at(const moth_exec *x, const uint8_t *stack, uint64_t a,
                          uint32_t sz, int write)
{
    const moth_env *env = x->prog->env;
    uint64_t o;
    uint32_t i;

    o = a - (uint64_t)(uintptr_t)stack;
    if (o < MOTH_STACK && sz <= MOTH_STACK - o)
        return x->prog->uses_stack ? (void *)(uintptr_t)a : 0;
    if (!write && x->ctx != 0) {
        o = a - (uint64_t)(uintptr_t)x->ctx;
        if (o < env->ctx_size && sz <= env->ctx_size - o)
            return (void *)(uintptr_t)a;
    }
    if (!write && x->cap != 0) {
        o = a - (uint64_t)(uintptr_t)x->cap;
        if (o < env->cap_size && sz <= env->cap_size - o)
            return (void *)(uintptr_t)a;
    }
    for (i = 0; i < env->nmaps; i++) {
        const moth_map *m = env->maps[i];

        o = a - (uint64_t)(uintptr_t)vm_map_base(m, x->lane);
        if (o < m->len && sz <= m->len - o)
            return (void *)(uintptr_t)a;
    }
    return 0;
}

/* What a map holds, another thread may read or write as this one does. An
   access at an address its size divides is one access, a relaxed atomic, so
   that each sees the other's value or the one before it, whole: a memcpy is
   one only where the compiler makes it so, and with -mstrict-align on arm64
   it is a byte at a time. At any other address it is that memcpy. */
#define VM_LOAD(T, v, at) do {                                                  \
        typedef T __attribute__((__may_alias__)) W;                             \
        if (((uintptr_t)(at) & (sizeof(T) - 1)) == 0)                           \
            v = __atomic_load_n((const W *)(uintptr_t)(at), __ATOMIC_RELAXED);  \
        else                                                                    \
            __builtin_memcpy(&v, (const void *)(uintptr_t)(at), sizeof(T));     \
    } while (0)
#define VM_STORE(T, v, at) do {                                                 \
        typedef T __attribute__((__may_alias__)) W;                             \
        if (((uintptr_t)(at) & (sizeof(T) - 1)) == 0)                           \
            __atomic_store_n((W *)(uintptr_t)(at), v, __ATOMIC_RELAXED);        \
        else                                                                    \
            __builtin_memcpy((void *)(uintptr_t)(at), &v, sizeof(T));           \
    } while (0)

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
    uint64_t r[11] VM_UNCLEARED;
    uint8_t stack[MOTH_STACK] __attribute__((__aligned__(16))) VM_UNCLEARED;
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
    } calls[MOTH_MAX_CALLS] VM_UNCLEARED;
    uint32_t lb = 0;
    uint64_t steps = 0;
    uint32_t pc = 0, i;
    void *m;

    x->fault = MOTH_FAULT_NONE;
    x->fault_pc = 0;
    x->fault_addr = 0;
    for (i = 0; i < env->nmaps; i++)
        if (env->maps[i]->type == MOTH_MAP_PERCPU_ARRAY && x->lane >= env->maps[i]->nlanes)
            VM_FAULT(MOTH_FAULT_LANE, x->lane);
    if (p->needs_ctx && x->ctx == 0)    /* a proved read would find nothing there */
        VM_FAULT(MOTH_FAULT_ADDR, 0);
    if (p->needs_cap && x->cap == 0)
        VM_FAULT(MOTH_FAULT_ADDR, 0);
    if (p->uses_stack)
        __builtin_memset(stack, 0, sizeof(stack));
    /* One by one: a compiler may clear 88 bytes with a `rep stos`, as gcc does
       in a kernel, which takes longer than these. */
    r[0] = r[3] = r[4] = r[5] = r[6] = r[7] = r[8] = r[9] = 0;
    r[1] = (uint64_t)(uintptr_t)x->ctx;
    r[2] = (uint64_t)(uintptr_t)x->cap;
    r[10] = (uint64_t)(uintptr_t)stack + MOTH_STACK;

#define DST     r[in->regs & 0x0f]
#define SRC     r[in->regs >> 4]
#define IMM64   ((uint64_t)(int64_t)in->imm)
#define OFF     ((uint64_t)(int64_t)in->off)

/* Each opcode is a label, and each label ends by going to the next one's
   through the table: one indirect jump per instruction, at the end of its
   own handler, where a switch has one for them all. The empty asm, which
   makes no instruction, keeps the compiler from merging handlers' jumps
   back into one: merged, the jump after a helper call costs a fifth more.
   The tree has no jump to predict but the comparisons', and is one for all
   the handlers: a copy at the end of each is four times the code, and in a
   kernel took longer. */
#ifdef MOTH_DISPATCH_TREE
#define DISPATCH() do { in = &p->insns[pc]; steps++; goto dispatch; } while (0)
#else
#define DISPATCH() do { __asm__ volatile(""); in = &p->insns[pc]; steps++; goto *ops[in->op]; } while (0)
#endif
#define ON()       do { pc++; DISPATCH(); } while (0)

/* The ALU's operations, the jumps' conditions, and the widths of a memory
   access, each listed once: for VM_OPS and for the handlers. D is dst
   and S the operand; a signed condition reads them as ST. */
#define VM_ALU(X)                                                               \
    X(ISA_ADD, D += S)                                                          \
    X(ISA_SUB, D -= S)                                                          \
    X(ISA_MUL, D *= S)                                                          \
    X(ISA_OR,  D |= S)                                                          \
    X(ISA_AND, D &= S)                                                          \
    X(ISA_XOR, D ^= S)
#define VM_JMP(X)                                                               \
    X(ISA_JEQ,  D == S)                                                         \
    X(ISA_JGT,  D > S)                                                          \
    X(ISA_JGE,  D >= S)                                                         \
    X(ISA_JSET, (D & S) != 0)                                                   \
    X(ISA_JNE,  D != S)                                                         \
    X(ISA_JSGT, (ST)D > (ST)S)                                                  \
    X(ISA_JSGE, (ST)D >= (ST)S)                                                 \
    X(ISA_JLT,  D < S)                                                          \
    X(ISA_JLE,  D <= S)                                                         \
    X(ISA_JSLT, (ST)D < (ST)S)                                                  \
    X(ISA_JSLE, (ST)D <= (ST)S)
#define VM_SIZES(X) X(ISA_W) X(ISA_H) X(ISA_B) X(ISA_DW)

/* for ALU both are 32 bits and dst is zero-extended */
#define ALU64(code, expr)                                                       \
    a64k_##code: { uint64_t D = DST, S = IMM64; expr; DST = D; } ON();          \
    a64x_##code: { uint64_t D = DST, S = SRC;   expr; DST = D; } ON();
#define ALU32(code, expr)                                                       \
    a32k_##code: { uint32_t D = (uint32_t)DST, S = (uint32_t)in->imm; expr; DST = D; } ON(); \
    a32x_##code: { uint32_t D = (uint32_t)DST, S = (uint32_t)SRC;     expr; DST = D; } ON();
#define JMP64(code, cond)                                                       \
    j64k_##code: { typedef int64_t ST; (void)sizeof(ST); uint64_t D = DST, S = IMM64; if (cond) pc += in->off; } ON(); \
    j64x_##code: { typedef int64_t ST; (void)sizeof(ST); uint64_t D = DST, S = SRC;   if (cond) pc += in->off; } ON();
#define JMP32(code, cond)                                                       \
    j32k_##code: { typedef int32_t ST; (void)sizeof(ST); uint32_t D = (uint32_t)DST, S = (uint32_t)in->imm; if (cond) pc += in->off; } ON(); \
    j32x_##code: { typedef int32_t ST; (void)sizeof(ST); uint32_t D = (uint32_t)DST, S = (uint32_t)SRC;     if (cond) pc += in->off; } ON();
#define LOAD(size, T, CAST)                                                     \
    ldx_##size: {                                                               \
        uint64_t a = SRC + OFF; T v;                                            \
        if ((m = vm_at(x, stack, a, sizeof(T), 0)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a); \
        VM_LOAD(T, v, m); DST = CAST v; } ON();
#define LOADSX(size, T)                                                         \
    ldsx_##size: {                                                              \
        uint64_t a = SRC + OFF; T v;                                            \
        if ((m = vm_at(x, stack, a, sizeof(T), 0)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a); \
        VM_LOAD(T, v, m); DST = (uint64_t)(int64_t)v; } ON();
#define STORE(cls, size, T, VAL)                                                \
    st_##cls##_##size: {                                                        \
        uint64_t a = DST + OFF; T v = (T)(VAL);                                 \
        if ((m = vm_at(x, stack, a, sizeof(T), 1)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a); \
        VM_STORE(T, v, m); } ON();
/* An atomic at `a`, which `m` points at and is in bounds. One that answers
   nothing only has to be whole, and is relaxed: nothing after it in the run
   waits for it, which on arm64 is an ldadd where it would be an ldaddal. One
   that answers what it found is ordered with every other CPU's. */
#define ATOMIC_AT(T)                                                            \
        T *q, old = 0, s = (T)SRC;                                              \
        if (a & (sizeof(T) - 1)) VM_FAULT(MOTH_FAULT_ALIGN, a);                 \
        q = (T *)m;                                                             \
        switch (in->imm) {                                                      \
        case ISA_ADD: __atomic_fetch_add(q, s, __ATOMIC_RELAXED); break;        \
        case ISA_OR:  __atomic_fetch_or(q, s, __ATOMIC_RELAXED); break;         \
        case ISA_AND: __atomic_fetch_and(q, s, __ATOMIC_RELAXED); break;        \
        case ISA_XOR: __atomic_fetch_xor(q, s, __ATOMIC_RELAXED); break;        \
        case ISA_ADD | ISA_FETCH: old = __atomic_fetch_add(q, s, __ATOMIC_SEQ_CST); break; \
        case ISA_OR | ISA_FETCH:  old = __atomic_fetch_or(q, s, __ATOMIC_SEQ_CST); break;  \
        case ISA_AND | ISA_FETCH: old = __atomic_fetch_and(q, s, __ATOMIC_SEQ_CST); break; \
        case ISA_XOR | ISA_FETCH: old = __atomic_fetch_xor(q, s, __ATOMIC_SEQ_CST); break; \
        case ISA_XCHG: old = __atomic_exchange_n(q, s, __ATOMIC_SEQ_CST); break; \
        case ISA_CMPXCHG:                                                       \
            old = (T)r[0];                                                      \
            __atomic_compare_exchange_n(q, &old, s, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
            r[0] = old;                                                         \
            break;                                                              \
        }                                                                       \
        if ((in->imm & ISA_FETCH) && in->imm != ISA_CMPXCHG)                    \
            SRC = old;
#define ATOMIC(size, T)                                                         \
    at_##size: {                                                                \
        uint64_t a = DST + OFF;                                                 \
        if ((m = vm_at(x, stack, a, sizeof(T), 1)) == 0) VM_FAULT(MOTH_FAULT_ADDR, a); \
        { ATOMIC_AT(T) }                                                        \
    } ON();

/* The same, where the load proved the access lands inside the stack or a
   map: no region is looked for. */
#define PLOAD(mode, size, T, CAST)                                              \
    pld_##mode##_##size: {                                                      \
        uint64_t a = SRC + OFF; T v; VM_LOAD(T, v, a);                          \
        DST = CAST v; } ON();
#define PSTORE(cls, size, T, VAL)                                               \
    pst_##cls##_##size: {                                                       \
        uint64_t a = DST + OFF; T v = (T)(VAL); VM_STORE(T, v, a); } ON();
#define PATOMIC(size, T)                                                        \
    pat_##size: {                                                               \
        uint64_t a = DST + OFF;                                                 \
        m = (void *)(uintptr_t)a;                                               \
        { ATOMIC_AT(T) }                                                        \
    } ON();

/* Every opcode and its handler, which the table and the tree are both made
   from: an opcode the load accepted goes to its handler, and any other to
   `bad`, which a program from moth_load never reaches. */
#define OP_ALU(code, expr)                                                      \
    OP(ISA_ALU64 | ISA_K | code, a64k_##code) OP(ISA_ALU64 | ISA_X | code, a64x_##code) \
    OP(ISA_ALU | ISA_K | code, a32k_##code)   OP(ISA_ALU | ISA_X | code, a32x_##code)
#define OP_JMP(code, cond)                                                      \
    OP(ISA_JMP | ISA_K | code, j64k_##code)   OP(ISA_JMP | ISA_X | code, j64x_##code) \
    OP(ISA_JMP32 | ISA_K | code, j32k_##code) OP(ISA_JMP32 | ISA_X | code, j32x_##code)
#define OP_MEM(size)                                                            \
    OP(ISA_LDX | ISA_MEM | size, ldx_##size)                                    \
    OP(ISA_ST | ISA_MEM | size, st_ISA_ST_##size)                               \
    OP(ISA_STX | ISA_MEM | size, st_ISA_STX_##size)                             \
    OP(ISA_LDX | ISA_PROVEN | size, pld_ISA_PROVEN_##size)                      \
    OP(ISA_ST | ISA_PROVEN | size, pst_ISA_ST_##size)                           \
    OP(ISA_STX | ISA_PROVEN | size, pst_ISA_STX_##size)
#define OP_MEMSX(size)                                                          \
    OP(ISA_LDX | ISA_MEMSX | size, ldsx_##size)                                 \
    OP(ISA_LDX | ISA_PROVEN_X | size, pld_ISA_PROVEN_X_##size)
#define OP_ATOMIC(size)                                                         \
    OP(ISA_STX | ISA_ATOMIC | size, at_##size)                                  \
    OP(ISA_STX | ISA_PROVEN_X | size, pat_##size)
#define VM_OPS                                                                  \
    VM_ALU(OP_ALU)                                                              \
    OP_ALU(ISA_DIV, 0) OP_ALU(ISA_MOD, 0)                                       \
    OP_ALU(ISA_LSH, 0) OP_ALU(ISA_RSH, 0) OP_ALU(ISA_ARSH, 0)                   \
    OP(ISA_ALU64 | ISA_K | ISA_MOV, mov64k) OP(ISA_ALU64 | ISA_X | ISA_MOV, mov64x) \
    OP(ISA_ALU | ISA_K | ISA_MOV, mov32k)   OP(ISA_ALU | ISA_X | ISA_MOV, mov32x) \
    OP(ISA_ALU64 | ISA_K | ISA_NEG, neg64)  OP(ISA_ALU | ISA_K | ISA_NEG, neg32) \
    OP(ISA_ALU64 | ISA_K | ISA_END, bswap)  OP(ISA_ALU | ISA_K | ISA_END, tole) \
    OP(ISA_ALU | ISA_X | ISA_END, tobe)                                         \
    OP(ISA_JMP | ISA_K | ISA_JA, ja)        OP(ISA_JMP32 | ISA_K | ISA_JA, ja32) \
    VM_JMP(OP_JMP)                                                              \
    OP(ISA_JMP | ISA_K | ISA_CALL, call)    OP(ISA_JMP | ISA_K | ISA_EXIT, exit) \
    OP(ISA_JMP | ISA_K | ISA_MOTH_LOOP, loop) OP(ISA_JMP | ISA_K | ISA_MOTH_NEXT, next) \
    VM_SIZES(OP_MEM)                                                            \
    OP_MEMSX(ISA_W) OP_MEMSX(ISA_H) OP_MEMSX(ISA_B)                             \
    OP_ATOMIC(ISA_W) OP_ATOMIC(ISA_DW)                                          \
    OP(ISA_LD_IMM64, imm64)

#ifdef MOTH_DISPATCH_TREE
#define OP(op, label) case op: goto label;
#define GOTO_OP(op) switch (op) { VM_OPS default: goto bad; }
/* An opcode found before the rest: the switch inside is on a constant, so it
   is one jump, and the handler is the one VM_OPS names. */
#define FIRST(is) if (op == (is)) GOTO_OP(is)

    DISPATCH();

dispatch: {
        uint32_t op = in->op;

        /* what functions a host keeps run most, the most first */
        FIRST(ISA_ALU64 | ISA_K | ISA_MOV)
        FIRST(ISA_LD_IMM64)
        if (op >= (ISA_JMP | ISA_K | ISA_EXIT)) {
            FIRST(ISA_JMP | ISA_K | ISA_EXIT)
            FIRST(ISA_JMP | ISA_K | ISA_JLT)
            FIRST(ISA_ALU64 | ISA_X | ISA_MOV)
            FIRST(ISA_STX | ISA_PROVEN_X | ISA_DW)
            FIRST(ISA_LDX | ISA_PROVEN | ISA_DW)
            FIRST(ISA_LDX | ISA_PROVEN | ISA_W)
            FIRST(ISA_STX | ISA_ATOMIC | ISA_DW)
        } else {
            FIRST(ISA_ALU64 | ISA_K | ISA_ADD)
            FIRST(ISA_ALU64 | ISA_K | ISA_RSH)
            FIRST(ISA_ALU64 | ISA_K | ISA_LSH)
            FIRST(ISA_JMP | ISA_K | ISA_JNE)
            FIRST(ISA_JMP | ISA_K | ISA_JEQ)
            FIRST(ISA_ALU64 | ISA_X | ISA_ADD)
            FIRST(ISA_JMP | ISA_X | ISA_JNE)
        }
        GOTO_OP(op)
    }
#else
#define OP(op, label) [op] = &&label,
/* -Woverride-init: gcc's name, and clang's for -Winitializer-overrides. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
    static const void *const ops[256] MOTH_JUMP_TABLE = { [0 ... 255] = &&bad, VM_OPS };
#pragma GCC diagnostic pop

    DISPATCH();
#endif

    VM_ALU(ALU64)
    ALU64(ISA_DIV, D = in->off ? vm_sdiv64((int64_t)D, (int64_t)S) : (S ? D / S : 0))
    ALU64(ISA_MOD, D = in->off ? vm_smod64((int64_t)D, (int64_t)S) : (S ? D % S : D))
    ALU64(ISA_LSH, D <<= (S & 63))
    ALU64(ISA_RSH, D >>= (S & 63))
    ALU64(ISA_ARSH, D = (uint64_t)((int64_t)D >> (S & 63)))
mov64k:
    DST = IMM64;
    ON();
mov64x:
    switch (in->off) {
    case 0:  DST = SRC; break;
    case 8:  DST = (uint64_t)(int64_t)(int8_t)SRC; break;
    case 16: DST = (uint64_t)(int64_t)(int16_t)SRC; break;
    default: DST = (uint64_t)(int64_t)(int32_t)SRC; break;
    }
    ON();
neg64:
    DST = -DST;
    ON();
bswap:
    switch (in->imm) {
    case 16: DST = __builtin_bswap16((uint16_t)DST); break;
    case 32: DST = __builtin_bswap32((uint32_t)DST); break;
    default: DST = __builtin_bswap64(DST); break;
    }
    ON();

    VM_ALU(ALU32)
    ALU32(ISA_DIV, D = in->off ? vm_sdiv32((int32_t)D, (int32_t)S) : (S ? D / S : 0))
    ALU32(ISA_MOD, D = in->off ? vm_smod32((int32_t)D, (int32_t)S) : (S ? D % S : D))
    ALU32(ISA_LSH, D <<= (S & 31))
    ALU32(ISA_RSH, D >>= (S & 31))
    ALU32(ISA_ARSH, D = (uint32_t)((int32_t)D >> (S & 31)))
mov32k:
    DST = (uint32_t)in->imm;
    ON();
mov32x:
    switch (in->off) {
    case 0:  DST = (uint32_t)SRC; break;
    case 8:  DST = (uint32_t)(int32_t)(int8_t)SRC; break;
    default: DST = (uint32_t)(int32_t)(int16_t)SRC; break;
    }
    ON();
neg32:
    DST = (uint32_t)-(uint32_t)DST;
    ON();
tole:                                   /* to little-endian: this host already is */
    switch (in->imm) {
    case 16: DST = (uint16_t)DST; break;
    case 32: DST = (uint32_t)DST; break;
    default: break;
    }
    ON();
tobe:                                   /* to big-endian */
    switch (in->imm) {
    case 16: DST = __builtin_bswap16((uint16_t)DST); break;
    case 32: DST = __builtin_bswap32((uint32_t)DST); break;
    default: DST = __builtin_bswap64(DST); break;
    }
    ON();

ja:
    pc += in->off;
    ON();
ja32:
    pc += in->imm;
    ON();
    VM_JMP(JMP64)
    VM_JMP(JMP32)
call: {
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
            DISPATCH();
        }
        h = &env->helpers[in->imm];

        steps += h->cost;
        r[0] = h->fn(x, r[1], r[2], r[3], r[4], r[5]);
        if (x->fault != MOTH_FAULT_NONE) {
            x->fault_pc = pc;
            x->steps = steps;
            return -(int)x->fault;
        }
        ON();
    }
exit:
    if (lb != 0) {                      /* back to the caller, r0 its answer */
        uint32_t e = lb - 1;

        __builtin_memcpy(&r[6], calls[e].saved, sizeof(calls[e].saved));
        r[10] += calls[e].frame;
        pc = calls[e].ret;
        lb = calls[e].u.lb;
        DISPATCH();
    }
    x->steps = steps;
    *ret = r[0];
    return 0;
loop: {                                 /* dst passes, imm at most */
        uint64_t k = DST < (uint64_t)in->imm ? DST : (uint64_t)in->imm;
        uint32_t e = lb + ISA_SRCREG(in) - 1;

        DST = 0;
        if (k == 0) {                   /* past its NEXT */
            pc += (uint32_t)in->off + 1;
            ON();
        }
        if (e >= MOTH_MAX_CALLS)
            VM_FAULT(MOTH_FAULT_INSN, in->op);
        calls[e].u.loop.i = 0;
        calls[e].u.loop.n = (uint16_t)k;
        ON();
    }
next: {                                 /* the next pass, dst its count, or on */
        uint32_t e = lb + ISA_SRCREG(in) - 1;

        if (++calls[e].u.loop.i < calls[e].u.loop.n) {
            DST = calls[e].u.loop.i;
            pc = (uint32_t)in->imm;
            DISPATCH();
        }
        ON();
    }

    LOAD(ISA_W,  uint32_t, (uint64_t))
    LOAD(ISA_H,  uint16_t, (uint64_t))
    LOAD(ISA_B,  uint8_t,  (uint64_t))
    LOAD(ISA_DW, uint64_t, (uint64_t))
    LOADSX(ISA_W, int32_t)
    LOADSX(ISA_H, int16_t)
    LOADSX(ISA_B, int8_t)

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

imm64:
    if (ISA_SRCREG(in) == ISA_PSEUDO_MAP_VALUE)
        DST = (uint64_t)(uintptr_t)vm_map_base(env->maps[in->imm], x->lane)
              + (uint64_t)(int64_t)in[1].imm;
    else
        DST = (uint64_t)(uint32_t)in->imm | ((uint64_t)(uint32_t)in[1].imm << 32);
    pc++;
    ON();

bad:
    VM_FAULT(MOTH_FAULT_INSN, in->op);
}

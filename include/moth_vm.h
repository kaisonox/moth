/* SPDX-License-Identifier: GPL-2.0-only */
/* moth's VM: a subset of the BPF ISA (RFC 9669), checked when it is loaded
   and run with no heap. A host that compiles text includes moth.h, the
   language, which includes this; one that loads programs of its own, which
   no chunk made, includes this alone. Freestanding C99: it needs
   <stdint.h>, <stddef.h>, and the embedder's memset. */
#ifndef MOTH_VM_H
#define MOTH_VM_H

#include <stddef.h>
#include <stdint.h>

#define MOTH_STACK      512     /* bytes below r10 */
#define MOTH_MAX_INSNS  4096    /* a program's instructions, unless its env allows more */
#define MOTH_INSNS_LIMIT 32768  /* the most an env may allow: a jump's offset is 16 bits */
#define MOTH_MAX_MAPS   16
#define MOTH_MAX_CALLS  8       /* calls to a program's own functions open at once */
#define MOTH_MAX_COST   (1ull << 20)    /* steps a program's cost may be, unless the env says */

/* One 64-bit slot, laid out as RFC 9669 §3.1 on a little-endian host. */
typedef struct moth_insn {
    uint8_t op;
    uint8_t regs;               /* dst in the low nibble, src in the high */
    int16_t off;
    int32_t imm;
} moth_insn;

/* ---- what the embedder owns ---------------------------------------------- */

typedef struct moth_alloc {
    void *(*alloc)(void *ud, size_t n);
    void (*free)(void *ud, void *p);
    void *ud;
} moth_alloc;

typedef enum moth_map_type {
    MOTH_MAP_ARRAY        = 1,  /* one copy, every run writes it */
    MOTH_MAP_PERCPU_ARRAY = 2,  /* one copy per lane, as a CPU has one; a run sees its lane's */
} moth_map_type;

typedef struct moth_map {
    uint32_t type;
    uint32_t value_size;
    uint32_t max_entries;
    uint32_t nlanes;            /* its copies: 1 for MOTH_MAP_ARRAY */
    uint64_t len;               /* bytes one run can reach */
    uint64_t stride;            /* bytes between two lanes' copies, whole lines */
    uint8_t *data;              /* the first copy, on a line of its own */
    void *mem;                  /* the block the allocator gave, data inside it; 0 for a map over
                                   memory of the embedder's */
} moth_map;

struct moth_exec;

/* r0 = fn(x, r1..r5). A helper that cannot answer sets x->fault and the run
   ends there. */
typedef uint64_t (*moth_helper_fn)(struct moth_exec *x, uint64_t a1, uint64_t a2,
                                   uint64_t a3, uint64_t a4, uint64_t a5);

typedef struct moth_helper {
    int32_t id;                 /* what a CALL's imm names */
    uint32_t cost;              /* steps it counts as, for the worst case */
    moth_helper_fn fn;
    const char *name;
} moth_helper;

/* What a program may reach. It must outlive every program loaded against it. */
typedef struct moth_env {
    const moth_helper *helpers;
    uint32_t nhelpers;
    moth_map *const *maps;
    uint32_t nmaps;
    uint32_t ctx_size;          /* r1 points at this many bytes, read-only */
    uint32_t max_insns;         /* the most instructions a program may have: 0 is
                                   MOTH_MAX_INSNS, and no more than MOTH_INSNS_LIMIT.
                                   The load takes about 35 bytes for each while it runs */
    uint64_t max_cost;          /* the most steps a program's longest run may take: 0 is
                                   MOTH_MAX_COST, about 2 ms; UINT64_MAX is no bound but the
                                   cost itself. A loop multiplies, so a short
                                   program can cost far more than its length */
    uint32_t cap_size;          /* r2 points at this many bytes, read-only: the block of what
                                   the program captured, 0 for none */
    const void *owner;          /* the chunk whose programs are loaded against it, which
                                   moth_compile and moth_fn_unpack set; 0 for one the
                                   embedder makes. The VM does not read it */
} moth_env;

/* ---- maps ---------------------------------------------------------------- */

#define MOTH_MAP_LINE   64      /* a map's data starts on a line of this many bytes, and so
                                   does each lane's copy */

int moth_map_init(moth_map *m, moth_map_type type, uint32_t value_size,
                  uint32_t max_entries, uint32_t nlanes, const moth_alloc *a);

/* The bytes of data moth_map_init would allocate for such a map, whole lines;
   0 for one it refuses. */
uint64_t moth_map_bytes(moth_map_type type, uint32_t value_size, uint32_t max_entries, uint32_t nlanes);

/* The same map over `data`, that many bytes the embedder has, on a line of
   its own: memory another map may be over too, in this address space or
   another's, a program on either seeing what one on the other wrote. It is
   left as it is found, 0 where the embedder cleared it, and moth_map_fini
   does not free it. 0, or -1. */
int moth_map_over(moth_map *m, moth_map_type type, uint32_t value_size, uint32_t max_entries,
                  uint32_t nlanes, void *data);
void moth_map_fini(moth_map *m, const moth_alloc *a);
/* The value a program on `lane` sees at `idx`, or 0. `lane` is ignored for
   an array every run shares. */
void *moth_map_value(const moth_map *m, uint32_t lane, uint32_t idx);

/* ---- load ---------------------------------------------------------------- */

typedef enum moth_load_err {
    MOTH_OK = 0,
    MOTH_E_SIZE,        /* no instructions, or more than the env allows */
    MOTH_E_OPCODE,      /* not an instruction this VM runs */
    MOTH_E_FIELD,       /* a field the instruction does not use is not 0 */
    MOTH_E_REG,         /* a register past r10, or r10 written */
    MOTH_E_JUMP,        /* a target outside the program or inside a wide slot */
    MOTH_E_BACKWARD,    /* a jump that does not go forward */
    MOTH_E_WIDE,        /* a 64-bit immediate without its second slot */
    MOTH_E_HELPER,      /* a CALL to no helper in the env */
    MOTH_E_MAP,         /* a map index past the env's maps */
    MOTH_E_END,         /* the last instruction is not EXIT */
    MOTH_E_NOMEM,
    MOTH_E_CALLS,       /* calls nested past MOTH_MAX_CALLS */
    MOTH_E_STACK,       /* a called function's frame past the stack, below its callers' */
    MOTH_E_COST,        /* a longest run past the env's max_cost */
} moth_load_err;

typedef struct moth_error {
    moth_load_err code;
    uint32_t pc;
    const char *what;
} moth_error;

typedef struct moth_prog {
    moth_insn *insns;           /* the program's own copy: CALL imm is an index, and an
                                   access the load proved has a mode of its own */
    uint32_t n;
    const moth_env *env;
    uint64_t cost;              /* steps on the longest path, helpers at their cost */
    int uses_stack;             /* it names r10; one that does not has no stack to reach */
    int needs_ctx;              /* the load proved a read of the context: a run given none
                                   ends before its first instruction */
    int needs_cap;              /* the same, of the block */
} moth_prog;

moth_load_err moth_load(moth_prog *p, const moth_insn *insns, uint32_t n,
                        const moth_env *env, const moth_alloc *a, moth_error *e);
void moth_unload(moth_prog *p, const moth_alloc *a);

/* Instruction `pc`, below p->n, as moth_load was given it, where p->insns holds
   what the load made of it for p's env: a program read out so loads again, against
   another env or in another address space. */
moth_insn moth_prog_insn(const moth_prog *p, uint32_t pc);

/* ---- run ----------------------------------------------------------------- */

typedef enum moth_fault {
    MOTH_FAULT_NONE = 0,
    MOTH_FAULT_ADDR,    /* a load or store outside the stack, ctx and maps */
    MOTH_FAULT_ALIGN,   /* an atomic on an address its size does not divide */
    MOTH_FAULT_LANE,    /* a per-lane map with no copy for the run's lane */
    MOTH_FAULT_HELPER,  /* a helper set it; `addr` is the helper's */
    MOTH_FAULT_INSN,    /* an instruction the load should have refused: a bug here */
} moth_fault;

typedef struct moth_exec {
    const moth_prog *prog;
    const void *ctx;
    const void *cap;            /* the block, the env's cap_size bytes, read-only; or 0 */
    uint32_t lane;              /* which copy of a per-lane map: one run's at a time where
                                   the program writes it other than by an atomic */
    void *user;                 /* the embedder's, for helpers */
    moth_fault fault;
    uint32_t fault_pc;
    uint64_t fault_addr;
    uint64_t steps;             /* what the run took, counted as prog->cost is: no more
                                   than it, whether the run reached EXIT or a fault */
} moth_exec;

/* 0 and r0 in *ret, or -fault with x->fault_pc and x->fault_addr set. */
int moth_run(moth_exec *x, uint64_t *ret);

#endif

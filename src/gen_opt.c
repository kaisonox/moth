/* SPDX-License-Identifier: GPL-2.0-only */
/* A program the host runs, made shorter once it is laid out. The code
   generator keeps every let in a slot of the stack, and a value where the
   next instruction wants it; this puts the slots it can in registers, a
   constant in the instruction that uses it, and leaves out what then does
   nothing. A run ends as it did, with the same stores in the same order and a
   fault at the same place, in no more steps.

   It works a function at a time: the program's body, then each compiled for
   it. A *location* is a register, or a slot no address reaches. A *web* is
   the values of one location that some use may find either of, so a web may
   live anywhere as long as it lives there whole. Finding what each web is
   takes one walk forward, since a jump goes back only from a NEXT to its
   loop's first instruction. Each web then gets a register nothing else holds
   where it is live; a slot's that finds none stays on the stack, and one that
   has one gives it up to a value the code needs in a register.

   What it takes, beside the code: about 45 bytes an instruction, from the
   host's allocator, and no recursion. */
#include "gen_int.h"

#define OPT_REGS    10          /* r0 to r9 */
#define OPT_LOCS    64          /* and the first 54 slots: a bit each */
#define OPT_NOLOC   0xff
#define OPT_NOWEB   0xffff
#define OPT_ARGS    6           /* a web each for r0 to r5 as a function is entered */
#define OPT_ROUNDS  4           /* what one leaves, a move into a move, the next finds */
#define OPT_EVICTS  256         /* slots put back on the stack before a function is left as it is */
#define OPT_LOW     0x3fu       /* r0 to r5, which a call does not keep */

#define OPT_BIT(l)  (1ull << (l))

/* An instruction's flags. */
#define OPT_GONE    1           /* left out */
#define OPT_REACH   2           /* a way from the first leads to it */
#define OPT_LABEL   4           /* a jump lands on it, or a pass starts there */
#define OPT_SEEN    8           /* and the walk has a state for it */
#define OPT_COPY    16          /* its value is another web's, as it is */

typedef struct opt_web {
    uint16_t lo, hi;            /* it is live, or just written, nowhere outside these */
    uint16_t ndef;              /* the instructions that write it, and the entry */
    uint8_t home;               /* its location in the code as it is */
    uint8_t color;              /* the register it gets, or OPT_NOLOC */
    uint8_t fixed;              /* a call or an EXIT names its register */
    uint16_t next;              /* the next slot's web worth as much */
    uint32_t weight;            /* its uses and writes, those in a loop eight times over */
} opt_web;

typedef struct opt_code {
    gen_comp *g;
    gen_code *prog;
    moth_insn *in;              /* the program's, by its pc, as every array below */
    uint32_t n;
    uint32_t s, e;              /* the function's instructions */
    uint64_t held;              /* its slots that stay on the stack */
    uint8_t ctx;                /* r6 is its context */
    uint64_t *live;             /* the locations whose value is wanted before it runs */
    uint32_t *state;            /* where in `pool` a label's webs are, one for each of `live` */
    uint16_t *pool;             /* 0 where none is wanted at any label */
    uint32_t npool;
    uint16_t *to;               /* where a jump lands; a NEXT's is its loop's first */
    uint16_t *wd, *ws;          /* the webs dst and src name */
    uint16_t *up;               /* webs that are one: union-find, by the pc that writes each,
                                   then OPT_ARGS more for the entry's */
    uint16_t *temp, *var;       /* the registers held before it runs, by a register's web and
                                   by a slot's */
    uint8_t *flag;
    opt_web *webs;
} opt_code;

/* What an instruction reads and writes. */
typedef struct opt_ref {
    uint64_t use, def;
    uint8_t dst, src;           /* the location each field names, or OPT_NOLOC */
    uint8_t pure;               /* writing `def` is all it does */
    uint8_t copy;               /* and what it writes is `src`'s value, as it is */
} opt_ref;

static uint32_t opt_width(const moth_insn *in)
{
    return in->op == ISA_LD_IMM64 ? 2 : 1;
}

/* The bits of `v` that are 1: a gcc without the instruction calls a function
   of its own for the builtin, which a kernel does not have. */
static uint32_t opt_count(uint64_t v)
{
    uint32_t n = 0;

    for (; v != 0; v &= v - 1)
        n++;
    return n;
}

/* The location of the slot at r10 + `off`, or OPT_NOLOC: one that is held, or
   past the first 54. */
static uint8_t opt_slot(const opt_code *o, int off)
{
    uint32_t i = (uint32_t)(-off) / 8 - 1;

    if (off >= 0 || off % 8 != 0 || i >= OPT_LOCS - OPT_REGS || (o->held >> i & 1) != 0)
        return OPT_NOLOC;
    return (uint8_t)(OPT_REGS + i);
}

/* The registers a call takes its arguments in, r1 up. */
static uint32_t opt_nargs(const opt_code *o, uint32_t pc)
{
    const moth_insn *in = &o->in[pc];
    const moth_hostfn *fn;
    const lang_node *p;
    const gen_ool *f;
    uint32_t n = 0;

    if (ISA_SRCREG(in) == ISA_PSEUDO_CALL) {
        for (f = o->prog->ools; f != 0; f = f->next)
            if (f->start == pc + 1 + (uint32_t)in->imm)
                for (p = f->f->node->a; p != 0; p = p->next)
                    n++;
        return n;
    }
    if (in->imm == LANG_H_FAULT || in->imm == LANG_H_SUM)
        return 1;
    fn = &o->g->pv->fns[LANG_HOSTFN_AT(in->imm)];
    return (uint32_t)gen_fn_regs(fn) + ((fn->flags & MOTH_FAILS) != 0);
}

static int opt_is_fault(const moth_insn *in)
{
    return in->op == (ISA_JMP | ISA_CALL) && ISA_SRCREG(in) == 0 && in->imm == LANG_H_FAULT;
}

/* Whether a run goes on from `pc` to the next instruction: not from a call to
   a fault that a test steps over, which the code after it does not follow. */
static int opt_falls(const opt_code *o, uint32_t pc)
{
    const moth_insn *in = &o->in[pc];

    if (in->op == (ISA_JMP | ISA_JA) || in->op == (ISA_JMP | ISA_EXIT))
        return 0;
    return !(opt_is_fault(in) && pc + 1 < o->e && (o->flag[pc + 1] & OPT_LABEL));
}

static void opt_refs(const opt_code *o, uint32_t pc, opt_ref *r)
{
    const moth_insn *in = &o->in[pc];
    uint8_t d = ISA_DST(in), s = ISA_SRCREG(in), code = ISA_CODE(in->op);
    int x = ISA_SRC(in->op) == ISA_X;

    r->use = r->def = 0;
    r->dst = d < OPT_REGS ? d : OPT_NOLOC;
    r->src = OPT_NOLOC;
    r->pure = r->copy = 0;
    switch (ISA_CLASS(in->op)) {
    case ISA_ALU:
    case ISA_ALU64:
        if (x && code != ISA_END && s < OPT_REGS)
            r->src = s;
        r->def = OPT_BIT(d);
        r->use = code != ISA_MOV ? OPT_BIT(d) : 0;
        r->pure = 1;
        r->copy = in->op == (ISA_ALU64 | ISA_X | ISA_MOV) && in->off == 0 && r->src != OPT_NOLOC;
        break;
    case ISA_JMP:
    case ISA_JMP32:
        if (code == ISA_CALL) {
            r->use = (OPT_BIT(opt_nargs(o, pc)) - 1) << 1;
            r->def = OPT_BIT(0);
            r->dst = OPT_NOLOC;
        } else if (code == ISA_EXIT) {
            r->use = OPT_BIT(0);
            r->dst = OPT_NOLOC;
        } else if (code == ISA_JA) {
            r->dst = OPT_NOLOC;
        } else if (code == ISA_MOTH_NEXT) {
            r->def = OPT_BIT(d);
        } else {
            r->use = OPT_BIT(d);
            r->def = code == ISA_MOTH_LOOP ? OPT_BIT(d) : 0;
            if (x)
                r->src = s;
        }
        break;
    case ISA_LD:                        /* a 64-bit immediate */
        r->def = OPT_BIT(d);
        r->pure = 1;
        break;
    case ISA_LDX:
        r->def = OPT_BIT(d);
        r->src = s < OPT_REGS ? s : opt_slot(o, in->off);
        r->pure = r->copy = s == GEN_FP && r->src != OPT_NOLOC;
        break;
    default:                            /* ST and STX */
        if (ISA_CLASS(in->op) == ISA_STX)
            r->src = s;
        if (d == GEN_FP && (r->dst = opt_slot(o, in->off)) != OPT_NOLOC) {
            r->def = OPT_BIT(r->dst);
            r->pure = 1;
            r->copy = r->src != OPT_NOLOC;
        } else if (d != GEN_FP) {
            r->use = OPT_BIT(d);
        }
        if (ISA_MODE(in->op) == ISA_ATOMIC && in->imm == ISA_CMPXCHG) {
            r->use |= OPT_BIT(0);
            r->def = OPT_BIT(0);
        } else if (ISA_MODE(in->op) == ISA_ATOMIC && (in->imm & ISA_FETCH)) {
            r->def = OPT_BIT(s);
        }
        break;
    }
    if (r->src != OPT_NOLOC)
        r->use |= OPT_BIT(r->src);
}

/* Holds on the stack every slot something reaches other than whole. */
static void opt_hold_slots(opt_code *o)
{
    uint32_t pc, i;

    for (pc = o->s; pc < o->e; pc += opt_width(&o->in[pc])) {
        const moth_insn *in = &o->in[pc];
        uint8_t cls = ISA_CLASS(in->op);

        if ((cls == ISA_LDX && ISA_SRCREG(in) != GEN_FP) ||
            (cls != ISA_LDX && cls != ISA_ST && cls != ISA_STX) ||
            (cls != ISA_LDX && ISA_DST(in) != GEN_FP) || in->off >= 0 || in->off < -MOTH_STACK)
            continue;
        if (ISA_MODE(in->op) == ISA_MEM && ISA_SIZE(in->op) == ISA_DW && in->off % 8 == 0)
            continue;
        i = (uint32_t)(-in->off - 1) / 8;
        o->held |= 1ull << i;
        if (i > 0)                      /* and the one above, which a wide one may end in */
            o->held |= 1ull << (i - 1);
    }
}

/* Where each jump lands, and what a way leads to. */
static void opt_jumps(opt_code *o)
{
    uint32_t pc, next;

    for (pc = o->s; pc < o->e; pc++)
        o->flag[pc] &= OPT_GONE;
    o->flag[o->s] |= OPT_REACH;
    for (pc = o->s; pc < o->e; pc = next) {
        const moth_insn *in = &o->in[pc];
        uint8_t cls = ISA_CLASS(in->op), code = ISA_CODE(in->op);

        next = pc + opt_width(in);
        if (!(o->flag[pc] & OPT_REACH))
            continue;
        if (!(o->flag[pc] & OPT_GONE) && (cls == ISA_JMP || cls == ISA_JMP32) && code != ISA_CALL &&
            code != ISA_EXIT && code != ISA_MOTH_NEXT) {
            uint32_t t = pc + 1 + (uint32_t)in->off;

            if (code == ISA_MOTH_LOOP) {        /* its NEXT goes back here, and it past the NEXT */
                o->to[t] = (uint16_t)next;
                o->flag[next] |= OPT_LABEL;
                o->flag[t] |= OPT_REACH;        /* a LOOP has one, though every pass may leave */
                t++;
            }
            o->to[pc] = (uint16_t)t;
            o->flag[t] |= OPT_LABEL | OPT_REACH;
        }
        /* the load does not know a fault's call never returns, so what
           follows one is kept */
        if (next < o->e && ((o->flag[pc] & OPT_GONE) ||
                            (in->op != (ISA_JMP | ISA_JA) && in->op != (ISA_JMP | ISA_EXIT))))
            o->flag[next] |= OPT_REACH;
    }
}

/* The locations whose value is wanted once `pc` has run. */
static uint64_t opt_after(const opt_code *o, uint32_t pc)
{
    const moth_insn *in = &o->in[pc];
    uint8_t cls = ISA_CLASS(in->op), code = ISA_CODE(in->op);
    uint32_t next = pc + opt_width(in);
    uint64_t out = 0;

    if (o->flag[pc] & OPT_GONE)
        return next < o->e ? o->live[next] : 0;
    if (next < o->e && opt_falls(o, pc))
        out = o->live[next];
    if ((cls == ISA_JMP || cls == ISA_JMP32) && code != ISA_CALL && code != ISA_EXIT)
        out |= o->live[o->to[pc]];
    return out;
}

/* What is wanted before each instruction, from the last back, again for as
   long as a NEXT finds its loop's first wanting more; and then without each
   instruction that only writes what nothing wants. */
static void opt_liveness(opt_code *o)
{
    uint32_t pc;
    opt_ref r;
    int again;

    for (pc = o->s; pc < o->e; pc++)
        o->live[pc] = 0;
    do {
        again = 0;
        for (pc = o->e; pc-- > o->s;) {
            uint64_t v;

            if (pc > o->s && o->in[pc - 1].op == ISA_LD_IMM64)
                continue;               /* its second slot */
            if (!(o->flag[pc] & OPT_REACH))
                continue;
            v = opt_after(o, pc);
            if (!(o->flag[pc] & OPT_GONE)) {
                opt_refs(o, pc, &r);
                if (!r.pure || (v & r.def) != 0)
                    v = (v & ~r.def) | r.use;
            }
            if (v != o->live[pc]) {
                o->live[pc] = v;
                again = 1;
            }
        }
    } while (again);
    for (pc = o->s; pc < o->e; pc += opt_width(&o->in[pc])) {
        if ((o->flag[pc] & (OPT_REACH | OPT_GONE)) != OPT_REACH)
            continue;
        opt_refs(o, pc, &r);
        if (r.pure && (opt_after(o, pc) & r.def) == 0)
            o->flag[pc] |= OPT_GONE;
    }
}

/* What an instruction writes and nothing wants, a call's answer or a loop's
   count, still takes its register: live where the instruction leads. And a
   context a loop reads keeps r6 to the loop's end, on the ways out of it too:
   the load knows nothing of a register that a loop writes anywhere. */
static void opt_written(opt_code *o)
{
    uint32_t pc, next, i;
    opt_ref r;

    for (pc = o->s; pc < o->e; pc = next) {
        next = pc + opt_width(&o->in[pc]);
        if ((o->flag[pc] & (OPT_REACH | OPT_GONE)) != OPT_REACH)
            continue;
        opt_refs(o, pc, &r);
        if (next < o->e && opt_falls(o, pc))
            o->live[next] |= r.def;
        if (o->in[pc].op == (ISA_JMP | ISA_MOTH_LOOP) || o->in[pc].op == (ISA_JMP | ISA_MOTH_NEXT))
            o->live[o->to[pc]] |= r.def;
        if (o->ctx && o->in[pc].op == (ISA_JMP | ISA_MOTH_LOOP) && (o->live[next] >> GEN_CTX & 1))
            for (i = next; i < o->to[pc]; i++)
                o->live[i] |= OPT_BIT(GEN_CTX);
    }
}

/* ---- webs ----------------------------------------------------------------- */

static uint32_t opt_find(const opt_code *o, uint32_t w)
{
    while (o->up[w] != w) {
        o->up[w] = o->up[o->up[w]];
        w = o->up[w];
    }
    return w;
}

static opt_web *opt_web_of(const opt_code *o, uint32_t w)
{
    return &o->webs[opt_find(o, w)];
}

/* Two webs of one location that a use may find either of are one, named by
   the first instruction that writes it. */
static void opt_join(opt_code *o, uint32_t a, uint32_t b)
{
    opt_web *w, *v;

    if (a == OPT_NOWEB || b == OPT_NOWEB || (a = opt_find(o, a)) == (b = opt_find(o, b)))
        return;
    if (b < a) {
        uint32_t t = a;

        a = b;
        b = t;
    }
    w = &o->webs[a];
    v = &o->webs[b];
    o->up[b] = (uint16_t)a;
    if (v->lo < w->lo)
        w->lo = v->lo;
    if (v->hi > w->hi)
        w->hi = v->hi;
    w->ndef = (uint16_t)(w->ndef + v->ndef);
    w->fixed |= v->fixed;
    w->weight = v->weight > UINT32_MAX - w->weight ? UINT32_MAX : w->weight + v->weight;
}

static void opt_reaches(opt_code *o, uint32_t w, uint32_t pc)
{
    opt_web *v = opt_web_of(o, w);

    if (pc < v->lo)
        v->lo = (uint16_t)pc;
    if (pc > v->hi)
        v->hi = (uint16_t)pc;
}

/* A new web: `home` as the instruction or the entry `id` writes it, found
   from `pc` on. */
static void opt_web_new(opt_code *o, uint32_t id, uint8_t home, uint32_t pc)
{
    opt_web *w = &o->webs[id];

    __builtin_memset(w, 0, sizeof(*w));
    o->up[id] = (uint16_t)id;
    w->lo = w->hi = (uint16_t)pc;
    w->ndef = 1;
    w->home = home;
    w->color = OPT_NOLOC;
    w->fixed = home == GEN_CTX && o->ctx;
}

/* One way into the label `pc`, where each location holds the web `cur`
   says: what is wanted there is the same web on every way in. */
static void opt_meet(opt_code *o, uint32_t pc, const uint16_t *cur)
{
    uint32_t l, at = o->state[pc];
    uint64_t v;

    for (v = o->live[pc]; v != 0; v &= v - 1, at++) {
        l = (uint32_t)__builtin_ctzll(v);
        if (!(o->flag[pc] & OPT_SEEN) || o->pool[at] == OPT_NOWEB)
            o->pool[at] = cur[l];
        else
            opt_join(o, o->pool[at], cur[l]);
    }
    o->flag[pc] |= OPT_SEEN;
}

/* Finds the webs. -1 without memory; 1 where a value is wanted that nothing
   wrote, and the function is left as it is; else 0. */
static int opt_find_webs(opt_code *o)
{
    uint16_t cur[OPT_LOCS];
    uint32_t pc, next, i, need = 0, weight = 1;
    int falls = 1;
    opt_ref r;

    for (pc = o->s; pc < o->e; pc++)
        if ((o->flag[pc] & (OPT_LABEL | OPT_REACH)) == (OPT_LABEL | OPT_REACH)) {
            o->state[pc] = need;
            need += opt_count(o->live[pc]);
        }
    if (need > o->npool) {
        if (o->pool != 0)
            o->g->a->free(o->g->a->ud, o->pool);
        o->npool = 0;
        if ((o->pool = o->g->a->alloc(o->g->a->ud, (size_t)need * sizeof(*o->pool))) == 0)
            return -1;
        o->npool = need;
    }
    for (i = 0; i < OPT_LOCS; i++)
        cur[i] = OPT_NOWEB;
    for (i = 0; i < OPT_ARGS; i++) {
        opt_web_new(o, o->n + i, (uint8_t)i, o->s);
        o->webs[o->n + i].fixed = 1;
        if (o->live[o->s] >> i & 1)
            cur[i] = (uint16_t)(o->n + i);
    }
    for (pc = o->s; pc < o->e; pc = next) {
        const moth_insn *in = &o->in[pc];
        uint8_t code = ISA_CODE(in->op);
        uint64_t v;

        next = pc + opt_width(in);
        o->wd[pc] = o->ws[pc] = OPT_NOWEB;
        for (i = pc; i < next; i++) {   /* no web is written here, until one is */
            o->up[i] = (uint16_t)i;
            o->webs[i].ndef = 0;
        }
        if (!(o->flag[pc] & OPT_REACH))
            continue;
        if (o->flag[pc] & OPT_LABEL) {
            if (falls)
                opt_meet(o, pc, cur);
            for (v = o->live[pc], i = o->state[pc]; v != 0; v &= v - 1, i++)
                cur[__builtin_ctzll(v)] = o->pool[i];
        }
        for (v = o->live[pc]; v != 0; v &= v - 1) {
            i = cur[__builtin_ctzll(v)];
            if (i != OPT_NOWEB)
                opt_reaches(o, i, pc);
        }
        falls = 1;
        if (o->flag[pc] & OPT_GONE)
            continue;

        opt_refs(o, pc, &r);
        for (v = r.use; v != 0; v &= v - 1) {
            opt_web *w;

            i = (uint32_t)__builtin_ctzll(v);
            if (cur[i] == OPT_NOWEB)
                return 1;
            w = opt_web_of(o, cur[i]);
            w->weight = w->weight > UINT32_MAX - weight ? UINT32_MAX : w->weight + weight;
            if (r.dst != i && r.src != i)       /* a call's argument, an EXIT's answer, cas's r0 */
                w->fixed = 1;
        }
        if (r.dst != OPT_NOLOC && (r.use & OPT_BIT(r.dst)))
            o->wd[pc] = cur[r.dst];
        if (r.src != OPT_NOLOC)
            o->ws[pc] = cur[r.src];
        if (r.def != 0) {
            i = (uint32_t)__builtin_ctzll(r.def);
            opt_web_new(o, pc, (uint8_t)i, next < o->e ? next : pc);
            o->webs[pc].weight = weight;
            o->webs[pc].fixed |= r.dst != i && r.src != i;
            if (r.use & r.def)          /* the register it reads is the one it writes */
                opt_join(o, pc, cur[i]);
            if (r.dst == i)
                o->wd[pc] = (uint16_t)pc;
            cur[i] = (uint16_t)pc;
        }
        if (r.copy)
            o->flag[pc] |= OPT_COPY;

        falls = opt_falls(o, pc);
        if ((ISA_CLASS(in->op) == ISA_JMP || ISA_CLASS(in->op) == ISA_JMP32) && code != ISA_CALL &&
            code != ISA_EXIT) {
            if (code == ISA_MOTH_LOOP) {
                opt_meet(o, next, cur);
                weight = weight < 1u << 15 ? weight * 8 : weight;
            } else if (code == ISA_MOTH_NEXT) {
                weight = weight > 1 ? weight / 8 : 1;
            }
            opt_meet(o, o->to[pc], cur);
            if (r.def != 0)
                opt_reaches(o, pc, o->to[pc]);
        }
    }
    return 0;
}

/* ---- constants ------------------------------------------------------------ */

/* Whether web `w` is one constant wherever it is found, that an instruction
   can hold: into *k. */
static int opt_constant(const opt_code *o, uint32_t w, int32_t *k)
{
    const moth_insn *in;

    if (w == OPT_NOWEB || (w = opt_find(o, w)) >= o->n || o->webs[w].ndef != 1)
        return 0;
    in = &o->in[w];
    if (in->op != (ISA_ALU64 | ISA_K | ISA_MOV) && in->op != (ISA_ST | ISA_MEM | ISA_DW))
        return 0;
    *k = in->imm;
    return 1;
}

/* Each instruction whose src is a constant holds it instead, where there is
   one that does. The write of the constant is left to opt_liveness. */
static void opt_constants(opt_code *o)
{
    uint32_t pc;

    for (pc = o->s; pc < o->e; pc += opt_width(&o->in[pc])) {
        moth_insn *in = &o->in[pc];
        uint8_t cls = ISA_CLASS(in->op), code = ISA_CODE(in->op), d = ISA_DST(in);
        int32_t k;

        if ((o->flag[pc] & (OPT_REACH | OPT_GONE)) != OPT_REACH || !opt_constant(o, o->ws[pc], &k))
            continue;
        if (cls == ISA_LDX && (o->flag[pc] & OPT_COPY)) {
            *in = GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, d, 0, 0, k);
        } else if (cls == ISA_ALU64) {
            if (((code == ISA_DIV || code == ISA_MOD) && k == 0) ||
                ((code == ISA_LSH || code == ISA_RSH || code == ISA_ARSH) && (k < 0 || k > 63)) ||
                (code == ISA_MOV && in->off != 0))
                continue;
            *in = GEN_INSN(ISA_ALU64 | ISA_K | code, d, 0, in->off, k);
        } else if (cls == ISA_JMP) {
            *in = GEN_INSN(ISA_JMP | ISA_K | code, d, 0, in->off, k);
        } else if (cls == ISA_STX && ISA_MODE(in->op) == ISA_MEM) {
            *in = GEN_INSN(ISA_ST | ISA_MEM | ISA_SIZE(in->op), d, 0, in->off, k);
        }
    }
}

/* ---- registers ------------------------------------------------------------ */

/* The registers something else holds where web `w` is live: a register's
   web into *temp, a slot's into *var. */
static void opt_taken(const opt_code *o, const opt_web *w, uint32_t *temp, uint32_t *var)
{
    uint32_t pc;

    *temp = *var = 0;
    for (pc = w->lo; pc <= w->hi && pc < o->e; pc++)
        if (o->live[pc] >> w->home & 1) {
            *temp |= o->temp[pc];
            *var |= o->var[pc];
        }
}

/* Whether a register for slot's web `w` leaves one, wherever it is live, for
   each value the code has in a register there. */
static int opt_room(const opt_code *o, const opt_web *w)
{
    uint32_t pc;

    for (pc = w->lo; pc <= w->hi && pc < o->e; pc++)
        if ((o->live[pc] >> w->home & 1) &&
            opt_count(o->temp[pc] | o->var[pc]) + opt_count(o->live[pc] & 0x3ff & ~(uint64_t)o->temp[pc]) >=
                OPT_REGS)
            return 0;
    return 1;
}

/* Web `w` takes register `r` where it is live, or with `r` OPT_NOLOC gives
   up the one it has. */
static void opt_take(const opt_code *o, opt_web *w, uint8_t r)
{
    uint16_t *held = w->home < OPT_REGS ? o->temp : o->var;
    uint16_t bit = (uint16_t)(1u << (r != OPT_NOLOC ? r : w->color));
    uint32_t pc;

    for (pc = w->lo; pc <= w->hi && pc < o->e; pc++)
        if (o->live[pc] >> w->home & 1)
            held[pc] = (uint16_t)(r != OPT_NOLOC ? held[pc] | bit : held[pc] & ~bit);
    w->color = r;
}

/* The registers of the webs `id` is copied from or to: in one of them, the
   copy is left out. */
static uint32_t opt_hints(const opt_code *o, uint32_t id)
{
    const opt_web *w = &o->webs[id], *v;
    uint32_t pc, hints = 0;

    for (pc = id < o->n ? id : o->s; pc <= w->hi && pc < o->e; pc++) {
        if ((o->flag[pc] & (OPT_COPY | OPT_GONE)) != OPT_COPY)
            continue;
        if (opt_find(o, o->ws[pc]) == id)
            v = opt_web_of(o, o->wd[pc]);
        else if (opt_find(o, o->wd[pc]) == id)
            v = opt_web_of(o, o->ws[pc]);
        else
            continue;
        if (v->color != OPT_NOLOC)
            hints |= 1u << v->color;
    }
    return hints;
}

/* The register to take of those `free`: r0 to r5 first, which a value that
   lives across a call cannot have. */
static uint8_t opt_pick(uint32_t free, uint32_t hints)
{
    uint32_t in = free & hints ? free & hints : free & OPT_LOW ? free & OPT_LOW : free;

    return (uint8_t)(31 - __builtin_clz(in));
}

/* The register web `id` can share with the one it is a copy of, or
   OPT_NOLOC: nothing writes either while it is live, so both are one value,
   and no other web holds the register where that one no longer does. */
static uint8_t opt_shares(const opt_code *o, uint32_t id)
{
    const opt_web *w = &o->webs[id], *v;
    uint32_t pc;
    opt_ref r;

    if (id >= o->n || w->ndef != 1 || w->fixed || !(o->flag[id] & OPT_COPY))
        return OPT_NOLOC;
    v = opt_web_of(o, o->ws[id]);
    if (v->color == OPT_NOLOC)
        return OPT_NOLOC;
    for (pc = w->lo; pc <= w->hi && pc < o->e; pc++) {
        if ((o->live[pc] >> w->home & 1) && ((o->temp[pc] | o->var[pc]) >> v->color & 1) &&
            !(o->live[pc] >> v->home & 1))
            return OPT_NOLOC;
        if (pc == w->hi || (o->flag[pc] & (OPT_REACH | OPT_GONE)) != OPT_REACH ||
            (pc > o->s && o->in[pc - 1].op == ISA_LD_IMM64))
            continue;
        opt_refs(o, pc, &r);
        if (r.def >> v->home & 1)
            return OPT_NOLOC;
    }
    return v->color;
}

/* Puts slots back on the stack where web `w` is live, those one register
   holds, of the registers `free` the one whose slots are used least; and
   answers it. */
static uint8_t opt_evict(const opt_code *o, const opt_web *w, uint32_t free, uint32_t *evicts)
{
    uint64_t cost[OPT_REGS] = { 0 };
    uint8_t r, best = OPT_NOLOC;
    uint32_t i;

    for (i = o->s; i < o->e; i++) {
        const opt_web *v = &o->webs[i];

        if (o->up[i] == i && v->ndef != 0 && v->home >= OPT_REGS && v->color != OPT_NOLOC &&
            v->lo <= w->hi && v->hi >= w->lo)
            cost[v->color] += v->weight;
    }
    for (r = 0; r < OPT_REGS; r++)
        if ((free >> r & 1) && (best == OPT_NOLOC || cost[r] < cost[best]))
            best = r;
    for (i = o->s; i < o->e; i++) {
        opt_web *v = &o->webs[i];

        if (o->up[i] == i && v->ndef != 0 && v->home >= OPT_REGS && v->color == best &&
            v->lo <= w->hi && v->hi >= w->lo) {
            opt_take(o, v, OPT_NOLOC);
            ++*evicts;
        }
    }
    return best;
}

/* How much a slot's web is worth a register: 0 to 31, by its uses for each
   place it takes one. */
static uint32_t opt_worth(const opt_web *w)
{
    uint64_t v = ((uint64_t)w->weight << 6) / (w->hi - w->lo + 1u) + 1;

    return v > UINT32_MAX ? 31 : 31 - (uint32_t)__builtin_clz((uint32_t)v);
}

/* A register for every web that is in one, and for each slot's that finds
   one: 0, or 1 where a web that must have one finds none. */
static int opt_color(opt_code *o)
{
    uint32_t i, temp, var, evicts = 0, worth;
    uint16_t first[32];
    opt_web *w;
    uint8_t r;

    for (i = 0; i < 32; i++)
        first[i] = OPT_NOWEB;
    for (i = o->e; i-- > o->s;) {       /* the slots' webs by worth, each list in order */
        o->temp[i] = o->var[i] = 0;
        w = &o->webs[i];
        if (o->up[i] == i && w->ndef != 0 && w->home >= OPT_REGS) {
            worth = opt_worth(w);
            w->next = first[worth];
            first[worth] = (uint16_t)i;
        }
    }
    for (i = o->s; i + 1 < o->e; i++)
        if ((o->flag[i] & (OPT_REACH | OPT_GONE)) == OPT_REACH && o->in[i].op == (ISA_JMP | ISA_CALL) &&
            opt_falls(o, i) && (i == o->s || o->in[i - 1].op != ISA_LD_IMM64))
            o->temp[i + 1] |= OPT_LOW;
    for (i = o->s; i < o->n + OPT_ARGS; i = i + 1 == o->e ? o->n : i + 1) {
        w = &o->webs[i];
        if (o->up[i] == i && w->ndef != 0 && w->fixed && (i < o->n || (o->live[o->s] >> w->home & 1)))
            opt_take(o, w, w->home);
    }
    for (worth = 32; worth-- > 0;)
        for (i = first[worth]; i != OPT_NOWEB; i = w->next) {
            w = &o->webs[i];
            opt_taken(o, w, &temp, &var);
            temp = ~(temp | var) & 0x3ff;
            if (temp != 0 && opt_room(o, w))
                opt_take(o, w, opt_pick(temp, opt_hints(o, i)));
        }
    for (i = o->s; i < o->e; i++) {
        w = &o->webs[i];
        if (o->up[i] != i || w->ndef == 0 || w->home >= OPT_REGS || w->fixed)
            continue;
        if ((r = opt_shares(o, i)) == OPT_NOLOC) {
            opt_taken(o, w, &temp, &var);
            if ((temp = ~temp & 0x3ff) == 0)
                return 1;
            if (temp & ~var)
                r = opt_pick(temp & ~var, opt_hints(o, i));
            else if (evicts >= OPT_EVICTS)
                return 1;
            else
                r = opt_evict(o, w, temp, &evicts);
        }
        opt_take(o, w, r);
    }
    return 0;
}

static uint8_t opt_color_of(const opt_code *o, uint32_t w, uint8_t was)
{
    return w != OPT_NOWEB ? opt_web_of(o, w)->color : was;
}

/* Every web in the register it got: a slot's load or store is then a move,
   and one from a register to itself is left out. */
static void opt_rewrite(opt_code *o)
{
    uint32_t pc;

    for (pc = o->s; pc < o->e; pc += opt_width(&o->in[pc])) {
        moth_insn *in = &o->in[pc];
        uint8_t d = ISA_DST(in), s = ISA_SRCREG(in), cls = ISA_CLASS(in->op);
        opt_ref r;

        if ((o->flag[pc] & (OPT_REACH | OPT_GONE)) != OPT_REACH)
            continue;
        opt_refs(o, pc, &r);
        if (cls == ISA_LDX && r.copy) {
            d = opt_color_of(o, o->wd[pc], d);
            s = opt_color_of(o, o->ws[pc], s);
            if (s != OPT_NOLOC)
                *in = GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, d, s, 0, 0);
            else
                in->regs = (uint8_t)(GEN_FP << 4 | d);
        } else if ((cls == ISA_ST || cls == ISA_STX) && r.pure) {
            d = opt_color_of(o, o->wd[pc], d);
            s = opt_color_of(o, o->ws[pc], s);
            if (d != OPT_NOLOC)
                *in = cls == ISA_ST ? GEN_INSN(ISA_ALU64 | ISA_K | ISA_MOV, d, 0, 0, in->imm)
                                    : GEN_INSN(ISA_ALU64 | ISA_X | ISA_MOV, d, s, 0, 0);
            else
                in->regs = (uint8_t)(s << 4 | GEN_FP);
        } else {
            if (r.dst != OPT_NOLOC)
                d = opt_color_of(o, o->wd[pc], d);
            if (r.src != OPT_NOLOC)
                s = opt_color_of(o, o->ws[pc], s);
            in->regs = (uint8_t)(s << 4 | d);
        }
        if (in->op == (ISA_ALU64 | ISA_X | ISA_MOV) && in->off == 0 && ISA_DST(in) == ISA_SRCREG(in))
            o->flag[pc] |= OPT_GONE;
    }
}

/* ---- the program ---------------------------------------------------------- */

/* The first instruction at `pc` or after it that is not left out. */
static uint32_t opt_first(const opt_code *o, uint32_t pc)
{
    while (pc + 1 < o->e && (o->flag[pc] & OPT_GONE))
        pc += opt_width(&o->in[pc]);
    return pc;
}

/* How many instructions of the function are left out. */
static uint32_t opt_gone(const opt_code *o)
{
    uint32_t pc, n = 0;

    for (pc = o->s; pc < o->e; pc++)
        n += o->flag[pc] & OPT_GONE;
    return n;
}

/* One function, over again while that leaves more out. -1 without memory. */
static int opt_function(opt_code *o)
{
    uint32_t pc, round, gone = 0;
    int rc;

    opt_hold_slots(o);
    for (round = 0; round < OPT_ROUNDS && (round == 0 || opt_gone(o) != gone); round++) {
        gone = opt_gone(o);
        opt_jumps(o);
        opt_liveness(o);
        /* a slot read before it is written holds the stack's 0 */
        if (o->live[o->s] >> OPT_REGS != 0) {
            o->held |= o->live[o->s] >> OPT_REGS;
            opt_liveness(o);
        }
        opt_written(o);
        if ((rc = opt_find_webs(o)) == 0) {
            opt_constants(o);
            opt_jumps(o);
            opt_liveness(o);
            opt_written(o);
            rc = opt_find_webs(o);
        }
        if (rc < 0)
            return -1;
        if (rc != 0 || opt_color(o) != 0)
            break;                      /* as it is, which is as good a program */
        opt_rewrite(o);
        for (pc = o->s; pc < o->e; pc += opt_width(&o->in[pc]))
            if ((o->flag[pc] & (OPT_REACH | OPT_GONE)) == OPT_REACH && o->in[pc].op == (ISA_JMP | ISA_JA) &&
                o->in[opt_first(o, o->to[pc])].op == (ISA_JMP | ISA_EXIT))
                o->in[pc] = GEN_INSN(ISA_JMP | ISA_EXIT, 0, 0, 0, 0);
    }
    opt_jumps(o);
    return 0;
}

/* Whether a call some way leads to enters the function at `start`: its
   callers are all before it, and done with. */
static int opt_called(const opt_code *o, uint32_t start)
{
    uint32_t pc;

    for (pc = 0; pc < start; pc += opt_width(&o->in[pc]))
        if ((o->flag[pc] & (OPT_REACH | OPT_GONE)) == OPT_REACH && o->in[pc].op == (ISA_JMP | ISA_CALL) &&
            ISA_SRCREG(&o->in[pc]) == ISA_PSEUDO_CALL && pc + 1 + (uint32_t)o->in[pc].imm == start)
            return 1;
    return 0;
}

/* Closes the program up over what is left out, and moves what names a place
   in it: each jump, each loop, each call to a function of its own, each
   function's start, and each fault. `at` is, for each instruction, how many
   are kept from it to the end; a jump over none kept is itself left out. */
static void opt_close(opt_code *o, uint32_t idx, uint32_t *at)
{
    uint32_t pc, n = 0, i;
    gen_ool *f;

    at[o->n] = 0;
    for (pc = o->n; pc-- > 0;) {
        int wide = pc > 0 && o->in[pc - 1].op == ISA_LD_IMM64;
        uint8_t flag = o->flag[wide ? pc - 1 : pc];

        if ((flag & (OPT_REACH | OPT_GONE)) == OPT_REACH && !wide && o->in[pc].op == (ISA_JMP | ISA_JA) &&
            at[pc + 1 + (uint32_t)o->in[pc].off] == at[pc + 1])
            flag = o->flag[pc] |= OPT_GONE;
        at[pc] = at[pc + 1] + ((flag & (OPT_REACH | OPT_GONE)) == OPT_REACH);
    }
    for (pc = 0; pc < o->n; pc++) {
        moth_insn in = o->in[pc];
        uint8_t cls = ISA_CLASS(in.op), code = ISA_CODE(in.op);

        if (at[pc] == at[pc + 1])
            continue;
        if (pc > 0 && o->in[pc - 1].op == ISA_LD_IMM64)
            ;                           /* a second slot names no place */
        else if ((cls == ISA_JMP || cls == ISA_JMP32) && code == ISA_CALL && ISA_SRCREG(&in) == ISA_PSEUDO_CALL)
            in.imm = (int32_t)(at[pc + 1] - at[pc + 1 + (uint32_t)in.imm]);
        else if ((cls == ISA_JMP || cls == ISA_JMP32) && code != ISA_CALL && code != ISA_EXIT && code != ISA_MOTH_NEXT)
            in.off = (int16_t)(at[pc + 1] - at[pc + 1 + (uint32_t)in.off]);
        o->in[n++] = in;                /* at pc or below it, so what is read next is as it was */
    }
    for (f = o->prog->ools; f != 0; f = f->next)
        f->start = at[0] - at[f->start];
    for (i = 0; i < o->g->nfaults; i++) {
        gen_fault *t = &o->g->faults[i];

        if (t->prog != idx)
            continue;
        if (at[t->pc] == at[t->pc + 1])
            t->prog = GEN_MAX_PROGS;    /* no run reached it: no program's */
        else
            t->pc = at[0] - at[t->pc];
    }
    o->prog->n = n;
}

int gen_opt(gen_comp *g, gen_code *prog, uint32_t idx)
{
    uint32_t n = prog->n, webs = n + OPT_ARGS;
    const gen_ool *f, *next = 0;
    opt_code o;
    uint8_t *m;
    int rc = 0;

    __builtin_memset(&o, 0, sizeof(o));
    o.g = g;
    o.prog = prog;
    o.in = prog->insns;
    o.n = n;
    m = g->a->alloc(g->a->ud, (size_t)n * (sizeof(*o.live) + sizeof(*o.to) + sizeof(*o.wd) + sizeof(*o.ws) +
                                           sizeof(*o.temp) + sizeof(*o.var) + sizeof(*o.flag)) +
                              (size_t)webs * (sizeof(*o.webs) + sizeof(*o.up)) + (n + 1) * sizeof(*o.state));
    if (m == 0)
        return lang_fail(g->e, g->line, 0, "no memory for the code", 0, 0);
    o.live = (uint64_t *)m;             /* the widest first, so each is aligned */
    o.webs = (opt_web *)(o.live + n);
    o.state = (uint32_t *)(o.webs + webs);
    o.up = (uint16_t *)(o.state + n + 1);
    o.to = o.up + webs;
    o.wd = o.to + n;
    o.ws = o.wd + n;
    o.temp = o.ws + n;
    o.var = o.temp + n;
    o.flag = (uint8_t *)(o.var + n);
    __builtin_memset(o.flag, 0, n);

    /* the body, and then each function in the order they lie, after its callers */
    o.held = prog->held;
    o.ctx = prog->ctx != 0;
    for (;;) {
        for (o.e = n, next = 0, f = prog->ools; f != 0; f = f->next)
            if (f->start > o.s && f->start < o.e) {
                next = f;
                o.e = f->start;
            }
        if ((o.s == 0 || opt_called(&o, o.s)) && (rc = opt_function(&o)) != 0)
            break;
        if (next == 0)
            break;
        o.s = next->start;
        o.held = next->code.held;
        o.ctx = 0;
    }
    if (rc == 0)
        opt_close(&o, idx, o.state);
    else
        lang_fail(g->e, g->line, 0, "no memory for the code", 0, 0);
    if (o.pool != 0)
        g->a->free(g->a->ud, o.pool);
    g->a->free(g->a->ud, m);
    return rc;
}

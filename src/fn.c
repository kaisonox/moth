/* SPDX-License-Identifier: GPL-2.0-only */
/* Running what a chunk made: its top level, and the functions a host keeps,
   each with its block and its when. A run that the language ends is told its
   place in the text. */
#include "chunk.h"

/* ---- how a run ended ------------------------------------------------------ */

moth_lang_fault moth_lang_fault_of(const moth_exec *x)
{
    if (x->fault != MOTH_FAULT_HELPER || (x->fault_addr >> 32) != LANG_FAULT_TAG)
        return MOTH_LANG_NONE;
    return (moth_lang_fault)(uint32_t)x->fault_addr;
}

/* The place of the fault the language names that ended the run `x` of `p`:
   1 and its line and column, or 0 for a run that ended otherwise. */
static int fn_where(const chunk_prog *p, const moth_exec *x, uint32_t *line, uint32_t *col)
{
    uint32_t i;

    if (moth_lang_fault_of(x) == MOTH_LANG_NONE)
        return 0;
    for (i = 0; i < p->nplaces; i++)
        if (p->places[i].pc == x->fault_pc) {
            *line = p->places[i].line;
            *col = p->places[i].col;
            return 1;
        }
    return 0;
}

int moth_chunk_where(const moth_chunk *c, const moth_exec *x, uint32_t *line, uint32_t *col)
{
    uint32_t i;

    for (i = 0; i < c->nprogs; i++)
        if (x->prog == &c->progs[i].prog)
            return fn_where(&c->progs[i], x, line, col);
    return 0;
}

/* ---- a run ---------------------------------------------------------------- */

/* A run of `p`, given `in`, ended: how, into *r, each field of which is
   written here: clearing it first, and `x`, takes longer than setting them. */
static int fn_run(const chunk_prog *p, const void *cap, const moth_input *in, moth_result *r)
{
    moth_exec x = { .prog = &p->prog, .ctx = in->ctx, .cap = cap, .lane = in->lane, .user = in->user };
    int rc;

    r->answer = 0;      /* moth_run's only where it reaches its end */
    r->line = 0;
    r->col = 0;
    rc = moth_run(&x, &r->answer);
    r->steps = x.steps;
    r->fault = x.fault;
    r->fault_pc = x.fault_pc;
    r->fault_addr = x.fault_addr;
    r->lang = moth_lang_fault_of(&x);
    if (r->lang != MOTH_LANG_NONE)
        fn_where(p, &x, &r->line, &r->col);
    return rc;
}

int moth_chunk_run(moth_chunk *c, void *user, moth_result *r)
{
    moth_input in = { 0, 0, user };

    return fn_run(&c->progs[0], 0, &in, r);
}

/* ---- a function the host keeps -------------------------------------------- */

void chunk_free(moth_chunk *c, const moth_alloc *a)
{
    uint32_t i;

    for (i = 0; i < c->nprogs; i++)
        moth_unload(&c->progs[i].prog, a);
    if (c->tests != 0)
        a->free(a->ud, c->tests);
    if (c->places != 0)
        a->free(a->ud, c->places);
    if (c->slots != 0)
        a->free(a->ud, c->slots);
    a->free(a->ud, c);
}

/* Each function of it is freed once no run is inside it, on any thread: the
   last to go sees what every other did before it went. */
void chunk_put(moth_chunk *c, const moth_alloc *a)
{
    if (__atomic_sub_fetch(&c->fns, 1, __ATOMIC_ACQ_REL) == 0)
        chunk_free(c, a);
}

int chunk_fn(moth_fn **out, moth_chunk *c, uint32_t prog, const void *cap, const moth_alloc *a)
{
    const chunk_prog *p = &c->progs[prog];
    uint32_t size = p->env.cap_size;
    moth_fn *f;

    if ((f = a->alloc(a->ud, sizeof(*f) + size + p->nwhen * sizeof(*f->when))) == 0)
        return -1;
    f->p = p;
    f->own = 0;
    if (__atomic_load_n(&c->fns, __ATOMIC_RELAXED) != 0) {
        __atomic_fetch_add(&c->fns, 1, __ATOMIC_RELAXED);
        f->own = c;
    }
    f->nwhen = p->nwhen;
    f->when = (moth_test *)((uint8_t *)f->cap + size);  /* the block is a multiple of 8 bytes */
    if (size != 0)
        __builtin_memcpy(f->cap, cap, size);
    moth_when_bind(p->when, p->nwhen, size != 0 ? f->cap : 0, f->when);
    *out = f;
    return 0;
}

int moth_fn_keep(moth_fn **out, const moth_exec *x, uint64_t prog, uint64_t cap, const moth_alloc *a)
{
    moth_chunk *c = x->prog != 0 && x->prog->env != 0 ? (moth_chunk *)x->prog->env->owner : 0;

    *out = 0;
    if (c == 0 || prog == 0 || prog >= c->nprogs || c->progs[prog].prog.n == 0 ||
        (c->progs[prog].env.cap_size != 0) != (cap != 0))
        return -1;
    return chunk_fn(out, c, (uint32_t)prog, (const void *)(uintptr_t)cap, a);
}

int moth_fn_run(const moth_fn *f, const moth_input *in, moth_result *r)
{
    return fn_run(f->p, f->p->env.cap_size != 0 ? f->cap : 0, in, r);
}

moth_type moth_fn_result(const moth_fn *f)
{
    return (moth_type)f->p->result;
}

uint64_t moth_fn_cost(const moth_fn *f)
{
    return f->p->prog.cost;
}

const moth_test *moth_fn_when(const moth_fn *f, uint32_t *n)
{
    *n = f->nwhen;
    return f->nwhen != 0 ? f->when : 0;
}

uint64_t moth_fn_reads(const moth_fn *f)
{
    return f->p->reads;
}

void moth_fn_free(moth_fn *f, const moth_alloc *a)
{
    moth_chunk *c;

    if (f == 0)
        return;
    c = f->own;
    a->free(a->ud, f);
    if (c != 0)
        chunk_put(c, a);
}

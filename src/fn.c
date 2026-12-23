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

/* A run of `p`, given `in`, ended: how, into *r. */
static int fn_run(const chunk_prog *p, const void *cap, const moth_input *in, moth_result *r)
{
    moth_exec x;
    int rc;

    __builtin_memset(&x, 0, sizeof(x));
    __builtin_memset(r, 0, sizeof(*r));
    x.prog = &p->prog;
    x.ctx = in->ctx;
    x.cap = cap;
    x.lane = in->lane;
    x.user = in->user;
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

/* Its program, the block of what it captured, and its when, each test of a
   name it captured given its value. */
struct moth_fn {
    const chunk_prog *p;        /* its chunk's */
    uint32_t nwhen;
    moth_test *when;            /* after the block, in the same allocation */
    uint8_t cap[];
};

int moth_fn_keep(moth_fn **out, const moth_exec *x, uint64_t prog, uint64_t cap, const moth_alloc *a)
{
    const moth_chunk *c = x->prog != 0 && x->prog->env != 0 ? x->prog->env->owner : 0;
    const chunk_prog *p;
    uint32_t size;
    moth_fn *f;

    *out = 0;
    if (c == 0 || prog == 0 || prog >= c->nprogs)
        return -1;
    p = &c->progs[prog];
    size = p->env.cap_size;
    if ((size != 0) != (cap != 0))
        return -1;
    if ((f = a->alloc(a->ud, sizeof(*f) + size + p->nwhen * sizeof(*f->when))) == 0)
        return -1;
    f->p = p;
    f->nwhen = p->nwhen;
    f->when = (moth_test *)(f->cap + size);    /* the block is a multiple of 8 bytes */
    if (size != 0)
        __builtin_memcpy(f->cap, (const void *)(uintptr_t)cap, size);
    moth_when_bind(p->when, p->nwhen, size != 0 ? f->cap : 0, f->when);
    *out = f;
    return 0;
}

int moth_fn_run(const moth_fn *f, const moth_input *in, moth_result *r)
{
    return fn_run(f->p, f->p->env.cap_size != 0 ? f->cap : 0, in, r);
}

moth_type moth_fn_result(const moth_fn *f)
{
    return (moth_type)f->p->result;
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
    if (f != 0)
        a->free(a->ud, f);
}

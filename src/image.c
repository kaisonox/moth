/* SPDX-License-Identifier: GPL-2.0-only */
/* A function a host keeps, as bytes: written where it was compiled, and made
   a function again by a host in another address space, which needs the VM,
   the state and this, and no compiler. */
#include "chunk.h"
#include "isa.h"

/* ---- the bytes ------------------------------------------------------------ */

/* The head, then each part it counts, one after another: the program's
   instructions, as moth_load is given them; the block; the tests of its
   when, each bound to the block; the places of its faults; the host
   functions it calls, by id, and their names. Integers are as this machine
   holds them. No type here has a byte no field names, so none of the
   packer's memory leaves in one. */

/* "mfn" and the version of all this: another with any change to the bytes,
   to what an instruction means, or to the language's own helpers. */
#define IMAGE_MAGIC     0x6d666e01u

typedef struct image_head {
    uint32_t magic;
    uint32_t len;               /* the whole, this included */
    uint32_t ninsns;
    uint32_t cap_size;
    uint32_t nwhen;
    uint32_t nplaces;
    uint32_t nhostfns;
    uint32_t namebytes;         /* the names of those, one after another */
    uint32_t ctx_size;
    uint32_t slots[GEN_NKINDS]; /* the state's tables, */
    uint32_t lanes;             /* and the copies of the percpu one */
    uint32_t flags;             /* MOTH_LANES_OWNED: it uses a percpu value, plainly */
    uint32_t result;
    uint64_t reads;
} image_head;

typedef struct image_test {
    uint64_t mask, k;
    uint16_t off;
    uint8_t type, conv, cmp;
    uint8_t zero[3];
} image_test;

/* A host function, as a call to it was compiled. */
typedef struct image_hostfn {
    int32_t id;                 /* what a CALL's imm names here, each past the one before */
    uint32_t namelen;
    uint8_t params[5];
    uint8_t result;
    uint8_t fails;              /* MOTH_FAILS, or 0 */
    uint8_t zero;
} image_hostfn;

typedef char image_no_padding[sizeof(image_head) == 64 && sizeof(image_test) == 24 &&
                              sizeof(image_hostfn) == 16 && sizeof(chunk_place) == 12 &&
                              sizeof(moth_insn) == 8 ? 1 : -1];

/* Where each part starts, in bytes from the head, and where the last ends. */
typedef struct image_at {
    uint64_t insns, cap, when, places, hostfns, names, end;
} image_at;

static image_at image_layout(const image_head *h)
{
    image_at at;

    at.insns = sizeof(*h);
    at.cap = at.insns + (uint64_t)h->ninsns * sizeof(moth_insn);
    at.when = at.cap + h->cap_size;
    at.places = at.when + (uint64_t)h->nwhen * sizeof(image_test);
    at.hostfns = at.places + (uint64_t)h->nplaces * sizeof(chunk_place);
    at.names = at.hostfns + (uint64_t)h->nhostfns * sizeof(image_hostfn);
    at.end = at.names + h->namebytes;
    return at;
}

static uint32_t image_lanes(const moth_state *s)
{
    return s->nmaps > MOTH_K_PERCPU ? s->maps[MOTH_K_PERCPU].nlanes : 0;
}

/* Whether `in` calls a helper of the host's, given the id its imm names. */
static int image_calls_host(const moth_insn *in)
{
    return in->op == (ISA_JMP | ISA_K | ISA_CALL) && ISA_SRCREG(in) == 0 && in->imm < MOTH_LANG_HELPERS;
}

/* ---- to bytes ------------------------------------------------------------- */

/* The host function of the least id past `id` that the program calls: its
   id, or 0 when there is none. */
static int32_t image_next(const moth_prog *p, int32_t id)
{
    int32_t next = 0;
    uint32_t pc;

    for (pc = 0; pc < p->n; pc++) {
        moth_insn in = moth_prog_insn(p, pc);

        if (image_calls_host(&in) && in.imm > id && (next == 0 || in.imm < next))
            next = in.imm;
    }
    return next;
}

static int image_uses_percpu(const moth_prog *p)
{
    uint32_t pc;

    for (pc = 0; pc < p->n; pc++)
        if (p->insns[pc].op == ISA_LD_IMM64 && ISA_SRCREG(&p->insns[pc]) == ISA_PSEUDO_MAP_VALUE &&
            p->insns[pc].imm == MOTH_K_PERCPU)
            return 1;
    return 0;
}

uint32_t moth_fn_pack(const moth_fn *f, void *out, uint32_t room)
{
    const chunk_prog *p = f->p;
    const moth_state *s = ((const moth_chunk *)p->env.owner)->s;
    uint8_t *b = out;
    image_head h;
    image_at at;
    int32_t id;
    uint32_t i;

    __builtin_memset(&h, 0, sizeof(h));
    h.magic = IMAGE_MAGIC;
    h.ninsns = p->prog.n;
    h.cap_size = p->env.cap_size;
    h.nwhen = f->nwhen;
    h.nplaces = p->nplaces;
    h.ctx_size = p->env.ctx_size;
    for (i = 0; i < GEN_NKINDS; i++)
        h.slots[i] = s->cap[i];
    h.lanes = image_lanes(s);
    h.flags = image_uses_percpu(&p->prog) ? s->flags & MOTH_LANES_OWNED : 0;
    h.result = p->result;
    h.reads = p->reads;
    for (id = 0; (id = image_next(&p->prog, id)) != 0;) {
        const moth_hostfn *fn = &s->pv->fns[LANG_HOSTFN_AT(id)];

        /* a function handed on is another program of the chunk's, by its
           index there, which the bytes of this one do not hold */
        for (i = 0; i < 5; i++)
            if (fn->params[i] == MOTH_P_FN)
                return 0;
        h.nhostfns++;
        h.namebytes += lang_len(fn->name);
    }
    at = image_layout(&h);
    if (at.end > UINT32_MAX)
        return 0;
    h.len = (uint32_t)at.end;
    if (h.len > room)
        return h.len;

    __builtin_memcpy(b, &h, sizeof(h));
    for (i = 0; i < h.ninsns; i++) {
        moth_insn in = moth_prog_insn(&p->prog, i);

        __builtin_memcpy(b + at.insns + i * sizeof(in), &in, sizeof(in));
    }
    if (h.cap_size != 0)
        __builtin_memcpy(b + at.cap, f->cap, h.cap_size);
    for (i = 0; i < h.nwhen; i++) {
        const moth_test *t = &f->when[i];
        image_test it = { t->mask, t->k, t->off, t->type, t->conv, t->cmp, { 0, 0, 0 } };

        __builtin_memcpy(b + at.when + i * sizeof(it), &it, sizeof(it));
    }
    if (h.nplaces != 0)
        __builtin_memcpy(b + at.places, p->places, h.nplaces * sizeof(*p->places));
    for (id = 0; (id = image_next(&p->prog, id)) != 0;) {
        const moth_hostfn *fn = &s->pv->fns[LANG_HOSTFN_AT(id)];
        image_hostfn ih = { id, lang_len(fn->name), { 0, 0, 0, 0, 0 }, fn->result,
                            (uint8_t)(fn->flags & MOTH_FAILS), 0 };

        __builtin_memcpy(ih.params, fn->params, sizeof(ih.params));
        __builtin_memcpy(b + at.hostfns, &ih, sizeof(ih));
        __builtin_memcpy(b + at.names, fn->name, ih.namelen);
        at.hostfns += sizeof(ih);
        at.names += ih.namelen;
    }
    return h.len;
}

/* ---- and back ------------------------------------------------------------- */

/* A host function's id there, and here. */
typedef struct image_bind {
    int32_t there, here;
} image_bind;

/* The head's own: 0, or the bytes refused. What it says of the function, a
   run relies on; where its parts lie, all that follows does. */
static int image_check(const image_head *h, uint32_t len, const moth_state *s, moth_lang_error *e)
{
    uint32_t i;

    if (h->magic != IMAGE_MAGIC)
        return lang_fail(e, 0, 0, "not a function packed by this version of moth", 0, 0);
    if (h->len != len || image_layout(h).end != len || h->cap_size > 8 * GEN_MAX_CAPS ||
        h->cap_size % 8 != 0 || h->result > MOTH_V_HANDLE || (h->flags & ~MOTH_LANES_OWNED) != 0)
        return lang_fail(e, 0, 0, "a packed function cut short or changed", 0, 0);
    for (i = 0; i < GEN_NKINDS; i++)
        if (h->slots[i] != s->cap[i])
            break;
    if (i != GEN_NKINDS || h->lanes != image_lanes(s))
        return lang_fail(e, 0, 0, "the function was compiled against a state of other globals, "
                                  "percpu or lanes", 0, 0);
    if ((h->flags & MOTH_LANES_OWNED) && !(s->flags & MOTH_LANES_OWNED))
        return lang_fail(e, 0, 0, "the function adds to a percpu value plainly, as its state's host "
                                  "owns its lanes, and this one's does not", 0, 0);
    return 0;
}

/* The host functions it calls, each found by name in this state's provider
   and the same to call, into bind[0..h->nhostfns). */
static int image_hostfns(const image_head *h, const uint8_t *b, const moth_state *s, image_bind *bind,
                         moth_lang_error *e)
{
    image_at at = image_layout(h);
    int32_t last = 0;
    uint32_t i, j, p;

    for (i = 0; i < h->nhostfns; i++) {
        const char *name = (const char *)b + at.names;
        const moth_hostfn *fn = 0;
        image_hostfn ih;

        __builtin_memcpy(&ih, b + at.hostfns, sizeof(ih));
        if (ih.id <= last || ih.id >= MOTH_LANG_HELPERS || ih.namelen > at.end - at.names)
            return lang_fail(e, 0, 0, "a packed function cut short or changed", 0, 0);
        last = ih.id;
        at.hostfns += sizeof(ih);
        at.names += ih.namelen;
        for (j = 0; j < s->pv->nfns && fn == 0; j++)
            if (lang_eq(name, ih.namelen, s->pv->fns[j].name))
                fn = &s->pv->fns[j];
        if (fn == 0)
            return lang_fail(e, 0, 0, "the function calls a host function this provider does not have",
                             name, ih.namelen);
        for (p = 0; p < 5 && fn->params[p] == ih.params[p]; p++)
            ;
        if (p != 5 || fn->result != ih.result || (fn->flags & MOTH_FAILS) != ih.fails)
            return lang_fail(e, 0, 0, "a host function of other parameters, result or failure here",
                             name, ih.namelen);
        if (!(fn->flags & MOTH_AT_FN))
            return lang_fail(e, 0, 0, "a host function called at top level only here", name, ih.namelen);
        bind[i].there = ih.id;
        bind[i].here = LANG_HOSTFN_ID(fn - s->pv->fns);
    }
    return 0;
}

/* Each call to a host function, named by its id there, named by its id here. */
static int image_calls(moth_insn *code, uint32_t n, const image_bind *bind, uint32_t nbind,
                       moth_lang_error *e)
{
    uint32_t pc;

    for (pc = 0; pc < n; pc++) {
        uint32_t lo = 0, hi = nbind;

        if (!image_calls_host(&code[pc]))
            continue;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;

            if (bind[mid].there < code[pc].imm)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo == nbind || bind[lo].there != code[pc].imm)
            return lang_fail(e, 0, 0, "a packed function cut short or changed", 0, 0);
        code[pc].imm = bind[lo].here;
    }
    return 0;
}

/* The tests of its when: moth_when_pass reads the context by one and does
   not look where, so each lies inside it. */
static int image_when(const image_head *h, const uint8_t *b, moth_test *t, moth_lang_error *e)
{
    image_at at = image_layout(h);
    uint32_t i, w;
    int sg;

    for (i = 0; i < h->nwhen; i++) {
        image_test it;

        __builtin_memcpy(&it, b + at.when + i * sizeof(it), sizeof(it));
        w = lang_field_width(it.type, &sg);
        if (w == 0 || (uint32_t)it.off + w > h->ctx_size ||
            (it.conv != 0 && ((it.conv & MOTH_BE) || lang_field_width(it.conv, &sg) == 0)) ||
            (it.cmp & 0x0f) > MOTH_GE || (it.cmp & ~(0x0f | MOTH_SIGNED | MOTH_OR)) != 0 ||
            (i == h->nwhen - 1 && (it.cmp & MOTH_OR)))
            return lang_fail(e, 0, 0, "a packed function cut short or changed", 0, 0);
        t[i].off = it.off;
        t[i].type = it.type;
        t[i].conv = it.conv;
        t[i].cmp = it.cmp;
        t[i].mask = it.mask;
        t[i].k = it.k;
    }
    return 0;
}

int moth_fn_unpack(moth_fn **out, const moth_state *s, const void *image, uint32_t len,
                   const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e)
{
    const uint8_t *b = image;
    moth_insn *code = 0;
    image_bind *bind;
    moth_chunk *c = 0;
    chunk_prog *p;
    moth_load_err r;
    moth_error le;
    moth_test *t;
    image_head h;
    image_at at;
    size_t size;
    int rc = -1;

    __builtin_memset(e, 0, sizeof(*e));
    *out = 0;
    if (len < sizeof(h))
        return lang_fail(e, 0, 0, "a packed function cut short or changed", 0, 0);
    __builtin_memcpy(&h, b, sizeof(h));
    if (image_check(&h, len, s, e) != 0)
        return -1;
    at = image_layout(&h);

    /* each part is inside `len` bytes, so no size here passes a few of it */
    size = sizeof(*c) + 2 * sizeof(*p) + h.nwhen * sizeof(*t) + h.nplaces * sizeof(*p->places);
    if ((code = a->alloc(a->ud, h.ninsns * sizeof(*code) + h.nhostfns * sizeof(*bind) + 1)) == 0 ||
        (c = a->alloc(a->ud, size)) == 0) {
        lang_fail(e, 0, 0, "no memory for the function", 0, 0);
        goto out;
    }
    __builtin_memset(c, 0, size);
    c->s = s;
    c->fns = 1;                         /* this, until the function is made */
    c->nprogs = 2;
    p = &c->progs[1];
    t = (moth_test *)(c->progs + 2);
    bind = (image_bind *)(code + h.ninsns);
    __builtin_memcpy(code, b + at.insns, h.ninsns * sizeof(*code));
    if (image_hostfns(&h, b, s, bind, e) != 0 || image_calls(code, h.ninsns, bind, h.nhostfns, e) != 0 ||
        image_when(&h, b, t, e) != 0)
        goto out;
    p->when = t;
    p->nwhen = h.nwhen;
    if ((p->nplaces = h.nplaces) != 0) {
        p->places = (chunk_place *)(t + h.nwhen);
        __builtin_memcpy(t + h.nwhen, b + at.places, h.nplaces * sizeof(*p->places));
    }
    p->reads = h.reads;
    p->result = (uint8_t)h.result;
    chunk_env(&p->env, s, h.ctx_size, h.cap_size, lim != 0 ? lim->insns : 0, lim != 0 ? lim->cost : 0);
    p->env.owner = c;
    if ((r = moth_load(&p->prog, code, h.ninsns, &p->env, a, &le)) != MOTH_OK) {
        lang_fail_load(e, r, &le);
        goto out;
    }
    if ((rc = chunk_fn(out, c, 1, b + at.cap, a)) != 0)
        lang_fail(e, 0, 0, "no memory for the function", 0, 0);
out:
    if (code != 0)
        a->free(a->ud, code);
    if (c != 0)
        chunk_put(c, a);
    return rc;
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* A function a host keeps, as bytes: written where it was compiled, and made
   a function again by a host in another address space, which needs the VM,
   the state and this, and no compiler. */
#include "chunk.h"
#include "isa.h"

/* ---- the bytes ------------------------------------------------------------ */

/* The head, then each part it counts, one after another. The programs: the
   function's own, last, and every one a run of it may hand a host function,
   or a run of one of those may, each by its index in the chunk, which is what
   the instructions of the one that hands it on hold. Then what those have,
   each kind in the order of the programs: their instructions, as moth_load is
   given them; the tests of their whens, as the chunk holds them; the places
   of their faults. The block of the function's own, the others' being filled
   as they are handed on. And the host functions they call, by id, and their
   names. Integers are as this machine holds them. No type here has a byte no
   field names, so none of the packer's memory leaves in one. */

/* "mfn" and the version of all this: another with any change to the bytes,
   to what an instruction means, or to the language's own helpers. */
#define IMAGE_MAGIC     0x6d666e02u

typedef struct image_head {
    uint32_t magic;
    uint32_t len;               /* the whole, this included */
    uint32_t nprogs;
    uint32_t ninsns;            /* every program's, */
    uint32_t nwhen;
    uint32_t nplaces;           /* and so these two */
    uint32_t cap_size;          /* the block: the last program's */
    uint32_t nhostfns;
    uint32_t namebytes;         /* the names of those, one after another */
    uint32_t slots[GEN_NKINDS]; /* the state's tables, */
    uint32_t lanes;             /* and the copies of the percpu one */
    uint32_t flags;             /* MOTH_LANES_OWNED: one uses a percpu value, plainly */
} image_head;

typedef struct image_prog {
    uint64_t reads;
    uint32_t id;                /* its index in the chunk, each past the one before */
    uint32_t hands;             /* chunk_prog's: each before it here */
    uint32_t ninsns;
    uint32_t nwhen;
    uint32_t nplaces;
    uint32_t cap_size;
    uint32_t ctx_size;
    uint32_t result;
} image_prog;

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
    uint32_t ctx_size;          /* the context it gives a function it takes, or 0 */
    uint8_t params[5];
    uint8_t result;
    uint8_t fails;              /* MOTH_FAILS, or 0 */
    uint8_t zero;
} image_hostfn;

typedef char image_no_padding[sizeof(image_head) == 52 && sizeof(image_prog) == 40 &&
                              sizeof(image_test) == 24 && sizeof(image_hostfn) == 20 &&
                              sizeof(chunk_place) == 12 && sizeof(moth_insn) == 8 ? 1 : -1];
typedef char image_hands_fit[GEN_MAX_PROGS <= 32 ? 1 : -1];

/* Where each part starts, in bytes from the head, and where the last ends. */
typedef struct image_at {
    uint64_t progs, insns, when, places, cap, hostfns, names, end;
} image_at;

static image_at image_layout(const image_head *h)
{
    image_at at;

    at.progs = sizeof(*h);
    at.insns = at.progs + (uint64_t)h->nprogs * sizeof(image_prog);
    at.when = at.insns + (uint64_t)h->ninsns * sizeof(moth_insn);
    at.places = at.when + (uint64_t)h->nwhen * sizeof(image_test);
    at.cap = at.places + (uint64_t)h->nplaces * sizeof(chunk_place);
    at.hostfns = at.cap + h->cap_size;
    at.names = at.hostfns + (uint64_t)h->nhostfns * sizeof(image_hostfn);
    at.end = at.names + h->namebytes;
    return at;
}

/* `at` past what program `p` has of each part. */
static void image_past(image_at *at, const image_prog *p)
{
    at->progs += sizeof(*p);
    at->insns += (uint64_t)p->ninsns * sizeof(moth_insn);
    at->when += (uint64_t)p->nwhen * sizeof(image_test);
    at->places += (uint64_t)p->nplaces * sizeof(chunk_place);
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

/* The bytes of the context a function `fn` takes is run with: 0 for none, and
   for a host function that takes no function. */
static uint32_t image_gives(const moth_hostfn *fn)
{
    uint32_t i;

    for (i = 0; i < 5; i++)
        if (fn->params[i] == MOTH_P_FN)
            return fn->ctx != 0 ? fn->ctx->size : 0;
    return 0;
}

/* ---- to bytes ------------------------------------------------------------- */

/* Program `root` of `c`, and every one it hands on, or one of those does: bit
   i for program i. Each hands on programs below it, so one pass down is all. */
static uint32_t image_reach(const moth_chunk *c, uint32_t root)
{
    uint32_t set = 1u << root, i;

    for (i = root; i > 0; i--)
        if (set & (1u << i))
            set |= c->progs[i].hands;
    return set;
}

/* The host function of the least id past `id` that a program of `set` calls:
   its id, or 0 when there is none. */
static int32_t image_next(const moth_chunk *c, uint32_t set, int32_t id)
{
    int32_t next = 0;
    uint32_t i, pc;

    for (i = 0; i < c->nprogs; i++) {
        const moth_prog *p = &c->progs[i].prog;

        for (pc = 0; (set & (1u << i)) && pc < p->n; pc++) {
            moth_insn in = moth_prog_insn(p, pc);

            if (image_calls_host(&in) && in.imm > id && (next == 0 || in.imm < next))
                next = in.imm;
        }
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

/* Program `id` of `c`, and what it has of each part, at `at`, which it passes. */
static void image_put(uint8_t *b, image_at *at, const moth_chunk *c, uint32_t id)
{
    const chunk_prog *p = &c->progs[id];
    image_prog ip = { p->reads, id, p->hands, p->prog.n, p->nwhen, p->nplaces, p->env.cap_size,
                      p->env.ctx_size, p->result };
    uint32_t i;

    __builtin_memcpy(b + at->progs, &ip, sizeof(ip));
    for (i = 0; i < p->prog.n; i++) {
        moth_insn in = moth_prog_insn(&p->prog, i);

        __builtin_memcpy(b + at->insns + i * sizeof(in), &in, sizeof(in));
    }
    for (i = 0; i < p->nwhen; i++) {
        const moth_test *t = &p->when[i];
        image_test it = { t->mask, t->k, t->off, t->type, t->conv, t->cmp, { 0, 0, 0 } };

        __builtin_memcpy(b + at->when + i * sizeof(it), &it, sizeof(it));
    }
    if (p->nplaces != 0)
        __builtin_memcpy(b + at->places, p->places, p->nplaces * sizeof(*p->places));
    image_past(at, &ip);
}

uint32_t moth_fn_pack(const moth_fn *f, void *out, uint32_t room)
{
    const moth_chunk *c = f->p->env.owner;
    const moth_state *s = c->s;
    uint32_t set = image_reach(c, (uint32_t)(f->p - c->progs)), i;
    uint8_t *b = out;
    image_head h;
    image_at at;
    int32_t id;

    __builtin_memset(&h, 0, sizeof(h));
    h.magic = IMAGE_MAGIC;
    for (i = 0; i < c->nprogs; i++) {
        const chunk_prog *p = &c->progs[i];

        if (!(set & (1u << i)))
            continue;
        h.nprogs++;
        h.ninsns += p->prog.n;
        h.nwhen += p->nwhen;
        h.nplaces += p->nplaces;
        if (image_uses_percpu(&p->prog))
            h.flags = s->flags & MOTH_LANES_OWNED;
    }
    h.cap_size = f->p->env.cap_size;
    for (i = 0; i < GEN_NKINDS; i++)
        h.slots[i] = s->cap[i];
    h.lanes = image_lanes(s);
    for (id = 0; (id = image_next(c, set, id)) != 0;) {
        h.nhostfns++;
        h.namebytes += lang_len(s->pv->fns[LANG_HOSTFN_AT(id)].name);
    }
    at = image_layout(&h);
    if (at.end > UINT32_MAX)
        return 0;
    h.len = (uint32_t)at.end;
    if (h.len > room)
        return h.len;

    __builtin_memcpy(b, &h, sizeof(h));
    if (h.cap_size != 0)
        __builtin_memcpy(b + at.cap, f->cap, h.cap_size);
    for (id = 0; (id = image_next(c, set, id)) != 0;) {
        const moth_hostfn *fn = &s->pv->fns[LANG_HOSTFN_AT(id)];
        image_hostfn ih = { id, lang_len(fn->name), image_gives(fn), { 0, 0, 0, 0, 0 }, fn->result,
                            (uint8_t)(fn->flags & MOTH_FAILS), 0 };

        __builtin_memcpy(ih.params, fn->params, sizeof(ih.params));
        __builtin_memcpy(b + at.hostfns, &ih, sizeof(ih));
        __builtin_memcpy(b + at.names, fn->name, ih.namelen);
        at.hostfns += sizeof(ih);
        at.names += ih.namelen;
    }
    for (i = 0; i < c->nprogs; i++)
        if (set & (1u << i))
            image_put(b, &at, c, i);
    return h.len;
}

/* ---- and back ------------------------------------------------------------- */

/* A host function's id there, and here. */
typedef struct image_bind {
    int32_t there, here;
} image_bind;

static int image_changed(moth_lang_error *e)
{
    return lang_fail(e, 0, 0, "a packed function cut short or changed", 0, 0);
}

/* The head's own: 0, or the bytes refused. What it says of the function, a
   run relies on; where its parts lie, all that follows does. */
static int image_check(const image_head *h, uint32_t len, const moth_state *s, moth_lang_error *e)
{
    uint32_t i;

    if (h->magic != IMAGE_MAGIC)
        return lang_fail(e, 0, 0, "not a function packed by this version of moth", 0, 0);
    if (h->len != len || image_layout(h).end != len || h->nprogs == 0 || h->nprogs >= GEN_MAX_PROGS ||
        (h->flags & ~MOTH_LANES_OWNED) != 0)
        return image_changed(e);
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

/* The programs: each a function's, by an index past the one before, that hands
   on only those before it; together they have what the head counts, and the
   last, whose index goes into *root, has its block. */
static int image_progs(const image_head *h, const uint8_t *b, uint32_t *root, moth_lang_error *e)
{
    image_at at = image_layout(h), end = at;
    uint32_t i, seen = 0;
    image_prog ip;

    *root = 0;
    for (i = 0; i < h->nprogs; i++) {
        __builtin_memcpy(&ip, b + at.progs, sizeof(ip));
        if (ip.id <= *root || ip.id >= GEN_MAX_PROGS || (ip.hands & ~seen) != 0 ||
            ip.cap_size > 8 * GEN_MAX_CAPS || ip.cap_size % 8 != 0 || ip.result > MOTH_V_HANDLE)
            return image_changed(e);
        seen |= 1u << ip.id;
        *root = ip.id;
        image_past(&at, &ip);
    }
    if (at.insns != end.when || at.when != end.places || at.places != end.cap || ip.cap_size != h->cap_size)
        return image_changed(e);
    return 0;
}

/* The host functions they call, each found by name in this state's provider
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
            return image_changed(e);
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
        if (image_gives(fn) != ih.ctx_size)
            return lang_fail(e, 0, 0, "a host function that gives the function it takes a context of "
                                      "another size here", name, ih.namelen);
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
            return image_changed(e);
        code[pc].imm = bind[lo].here;
    }
    return 0;
}

/* The tests of the when of `p`, at `b`: moth_when_pass reads the context by one
   and moth_when_bind the block, and neither looks where, so each lies inside. */
static int image_when(const image_prog *p, const uint8_t *b, moth_test *t, moth_lang_error *e)
{
    uint32_t i, w;
    int sg;

    for (i = 0; i < p->nwhen; i++) {
        image_test it;

        __builtin_memcpy(&it, b + i * sizeof(it), sizeof(it));
        w = lang_field_width(it.type, &sg);
        if (w == 0 || (uint32_t)it.off + w > p->ctx_size ||
            (it.conv != 0 && ((it.conv & MOTH_BE) || lang_field_width(it.conv, &sg) == 0)) ||
            (it.cmp & 0x0f) > MOTH_GE || (it.cmp & ~(0x0f | MOTH_SIGNED | MOTH_OR | MOTH_CAP)) != 0 ||
            ((it.cmp & MOTH_CAP) && (it.k >= p->cap_size || p->cap_size - it.k < sizeof(t->k))) ||
            (i == p->nwhen - 1 && (it.cmp & MOTH_OR)))
            return image_changed(e);
        t[i].off = it.off;
        t[i].type = it.type;
        t[i].conv = it.conv;
        t[i].cmp = it.cmp;
        t[i].mask = it.mask;
        t[i].k = it.k;
    }
    return 0;
}

/* The programs into `c`, each at its index and loaded: their tests at `t` and
   the places of their faults after every one's, their instructions `code`. */
static int image_load(moth_chunk *c, const image_head *h, const uint8_t *b, const moth_insn *code,
                      moth_test *t, const moth_lang_limits *lim, const moth_alloc *a, moth_lang_error *e)
{
    image_at at = image_layout(h);
    chunk_place *places = (chunk_place *)(t + h->nwhen);
    moth_load_err r;
    moth_error le;
    uint32_t i;

    for (i = 0; i < h->nprogs; i++) {
        chunk_prog *p;
        image_prog ip;

        __builtin_memcpy(&ip, b + at.progs, sizeof(ip));
        p = &c->progs[ip.id];
        if (image_when(&ip, b + at.when, t, e) != 0)
            return -1;
        p->when = t;
        p->nwhen = ip.nwhen;
        p->places = places;
        if ((p->nplaces = ip.nplaces) != 0)
            __builtin_memcpy(places, b + at.places, ip.nplaces * sizeof(*places));
        p->reads = ip.reads;
        p->hands = ip.hands;
        p->result = (uint8_t)ip.result;
        chunk_env(&p->env, c->s, ip.ctx_size, ip.cap_size, lim != 0 ? lim->insns : 0,
                  lim != 0 ? lim->cost : 0);
        p->env.owner = c;
        if ((r = moth_load(&p->prog, code, ip.ninsns, &p->env, a, &le)) != MOTH_OK)
            return lang_fail_load(e, r, &le);
        t += ip.nwhen;
        places += ip.nplaces;
        code += ip.ninsns;
        image_past(&at, &ip);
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
    image_head h;
    image_at at;
    uint32_t root;
    size_t size;
    int rc = -1;

    __builtin_memset(e, 0, sizeof(*e));
    *out = 0;
    if (len < sizeof(h))
        return image_changed(e);
    __builtin_memcpy(&h, b, sizeof(h));
    if (image_check(&h, len, s, e) != 0 || image_progs(&h, b, &root, e) != 0)
        return -1;
    at = image_layout(&h);

    /* each part is inside `len` bytes, so no size here passes a few of it,
       but for the programs, of which a chunk has few */
    size = sizeof(*c) + (root + 1) * sizeof(c->progs[0]) + h.nwhen * sizeof(moth_test) +
           h.nplaces * sizeof(chunk_place);
    if ((code = a->alloc(a->ud, h.ninsns * sizeof(*code) + h.nhostfns * sizeof(*bind) + 1)) == 0 ||
        (c = a->alloc(a->ud, size)) == 0) {
        lang_fail(e, 0, 0, "no memory for the function", 0, 0);
        goto out;
    }
    __builtin_memset(c, 0, size);
    c->s = s;
    c->fns = 1;                         /* this, until the function is made */
    c->nprogs = root + 1;
    bind = (image_bind *)(code + h.ninsns);
    __builtin_memcpy(code, b + at.insns, h.ninsns * sizeof(*code));
    if (image_hostfns(&h, b, s, bind, e) != 0 || image_calls(code, h.ninsns, bind, h.nhostfns, e) != 0 ||
        image_load(c, &h, b, code, (moth_test *)(c->progs + c->nprogs), lim, a, e) != 0)
        goto out;
    if ((rc = chunk_fn(out, c, root, b + at.cap, a)) != 0)
        lang_fail(e, 0, 0, "no memory for the function", 0, 0);
out:
    if (code != 0)
        a->free(a->ud, code);
    if (c != 0)
        chunk_put(c, a);
    return rc;
}

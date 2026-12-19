/* SPDX-License-Identifier: GPL-2.0-only */
/* A literal's when, as the host tests it: one function's tests, bound to
   its block and passed or not by a context; and a host's index of the
   functions on one event, by their `when`. */
#include "lang.h"

/* ---- one function's tests ------------------------------------------------- */

/* What a test compares: the field as the body loads it, little-endian or
   big as it is stored, its sign extended; the conversion's low bits, extended
   as it says; and the mask. */
static uint64_t when_value(const moth_test *t, const uint8_t *ctx)
{
    int sg;
    uint32_t w = lang_field_width(t->type, &sg), i;
    uint64_t v = 0;

    for (i = 0; i < w; i++)
        v |= (uint64_t)ctx[t->off + i] << (8 * ((t->type & MOTH_BE) ? w - 1 - i : i));
    if (sg && w < 8 && ((v >> (8 * w - 1)) & 1))
        v |= ~0ULL << (8 * w);
    if (t->conv != 0 && (w = lang_field_width(t->conv, &sg)) < 8) {
        v &= (1ULL << (8 * w)) - 1;
        if (sg && ((v >> (8 * w - 1)) & 1))
            v |= ~0ULL << (8 * w);
    }
    return v & t->mask;
}

/* A test of MOTH_CAP not bound has no value to compare with: it holds. */
static int when_holds(const moth_test *t, const uint8_t *ctx)
{
    uint64_t v = when_value(t, ctx), k = t->k;
    int sg = (t->cmp & MOTH_SIGNED) != 0;

    switch (t->cmp & (0x0f | MOTH_CAP)) {
    case MOTH_EQ: return v == k;
    case MOTH_NE: return v != k;
    case MOTH_LT: return sg ? (int64_t)v < (int64_t)k : v < k;
    case MOTH_LE: return sg ? (int64_t)v <= (int64_t)k : v <= k;
    case MOTH_GT: return sg ? (int64_t)v > (int64_t)k : v > k;
    case MOTH_GE: return sg ? (int64_t)v >= (int64_t)k : v >= k;
    default: return 1;
    }
}

void moth_when_bind(const moth_test *t, uint32_t n, const void *cap, moth_test *out)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        out[i] = t[i];
        if (cap != 0 && (out[i].cmp & MOTH_CAP)) {
            __builtin_memcpy(&out[i].k, (const uint8_t *)cap + t[i].k, sizeof(out[i].k));
            out[i].cmp &= (uint8_t)~MOTH_CAP;
        }
    }
}

int moth_when_pass(const moth_test *t, uint32_t n, const void *ctx)
{
    uint32_t i;
    int clause = 0;

    for (i = 0; i < n; i++) {
        clause |= when_holds(&t[i], ctx);
        if (!(t[i].cmp & MOTH_OR)) {
            if (!clause)
                return 0;
            clause = 0;
        }
    }
    return 1;
}

/* ---- the functions on one event ------------------------------------------ */

/* The key is one field, read as a test reads it; each entry with a clause of
   `==` on it is listed under each value of that clause, sorted, so an event
   reads the key once and finds its entries by a binary search. Every other
   entry is tested on every event. An entry found is still tested whole: its
   key's clause said only that it may pass. */
typedef struct hook_key {
    uint64_t k;                 /* a value of the key's clause */
    uint32_t e;                 /* the entry it is a value of */
} hook_key;

struct moth_hook {
    moth_test key;              /* how the key is read: off, type, conv and mask */
    uint32_t n;
    void **user;                /* each entry's */
    uint32_t *at, *nt;          /* where each entry's tests are, and how many */
    moth_test *tests;           /* every entry's, one after another: there if any entry is */
    hook_key *keys;             /* by value, then by entry */
    uint32_t nkeys;
    uint32_t *rest;             /* the entries no key finds, in order */
    uint32_t nrest;
};

/* 1 when a and b read the same: one field, through one conversion and mask. */
static int hook_reads_same(const moth_test *a, const moth_test *b)
{
    return a->off == b->off && a->type == b->type && a->conv == b->conv && a->mask == b->mask;
}

/* The `which`-th clause of t[0..n) that is ==, or several joined by ||, all
   reading as `as` does, or as the clause's first does when `as` is 0, and
   none of MOTH_CAP, whose `k` is no value: its first test into *start, and
   how many it has; 0 when there is none. */
static uint32_t hook_clause(const moth_test *t, uint32_t n, const moth_test *as, uint32_t which,
                            uint32_t *start)
{
    uint32_t i = 0, j, k;
    int ok;

    while (i < n) {
        for (j = i; j + 1 < n && (t[j].cmp & MOTH_OR); j++)
            ;
        for (ok = 1, k = i; ok && k <= j; k++)
            ok = (t[k].cmp & (0x0f | MOTH_CAP)) == MOTH_EQ && hook_reads_same(&t[k], as != 0 ? as : &t[i]);
        if (ok && which-- == 0) {
            *start = i;
            return j + 1 - i;
        }
        i = j + 1;
    }
    return 0;
}

static int hook_before(const hook_key *a, const hook_key *b)
{
    return a->k < b->k || (a->k == b->k && a->e < b->e);
}

static void hook_sift(hook_key *k, uint32_t r, uint32_t end)
{
    uint32_t c;
    hook_key x;

    for (; (c = 2 * r + 1) < end; r = c) {
        if (c + 1 < end && hook_before(&k[c], &k[c + 1]))
            c++;
        if (!hook_before(&k[r], &k[c]))
            return;
        x = k[r];
        k[r] = k[c];
        k[c] = x;
    }
}

/* keys[0..n) by value, then by entry: a heap, then taken off it. */
static void hook_sort(hook_key *k, uint32_t n)
{
    uint32_t i;
    hook_key x;

    for (i = n / 2; i-- > 0; )
        hook_sift(k, i, n);
    for (i = n; i-- > 1; ) {
        x = k[0];
        k[0] = k[i];
        k[i] = x;
        hook_sift(k, 0, i);
    }
}

/* The key: the reading that the most entries have a clause of == on, the
   first of them on a tie. 0 when no entry has one. */
static const moth_test *hook_key_of(const moth_hook_entry *e, uint32_t n)
{
    const moth_test *best = 0, *as, *seen;
    uint32_t i, j, q, s, w, count, most = 0;

    for (i = 0; i < n; i++)
        for (w = 0; hook_clause(e[i].t, e[i].nt, 0, w, &s) != 0; w++) {
            as = &e[i].t[s];
            /* counted already, as an earlier entry's or an earlier clause's */
            for (seen = 0, j = 0; j <= i && seen == 0; j++)
                for (q = 0; (j < i || q < w) && hook_clause(e[j].t, e[j].nt, 0, q, &s) != 0; q++)
                    if (hook_reads_same(&e[j].t[s], as)) {
                        seen = as;
                        break;
                    }
            if (seen != 0)
                continue;
            for (count = 0, j = i; j < n; j++)
                count += hook_clause(e[j].t, e[j].nt, as, 0, &s) != 0;
            if (count > most) {
                most = count;
                best = as;
            }
        }
    return best;
}

int moth_hook_build(moth_hook **out, const moth_hook_entry *e, uint32_t n, const moth_alloc *a)
{
    const moth_test *key;
    moth_hook *h;
    uint32_t i, j, s, len, ntests = 0, nkeys = 0;

    *out = 0;
    for (i = 0; i < n; i++) {
        ntests += e[i].nt;
        if (e[i].nt != 0 && (e[i].t == 0 || ntests < e[i].nt))
            return -1;
    }
    if ((h = a->alloc(a->ud, sizeof(*h))) == 0)
        return -1;
    __builtin_memset(h, 0, sizeof(*h));
    h->n = n;
    key = hook_key_of(e, n);
    for (i = 0; key != 0 && i < n; i++)
        nkeys += hook_clause(e[i].t, e[i].nt, key, 0, &s);
    if ((n != 0 && ((h->user = a->alloc(a->ud, n * sizeof(*h->user))) == 0 ||
                    (h->at = a->alloc(a->ud, n * sizeof(*h->at))) == 0 ||
                    (h->nt = a->alloc(a->ud, n * sizeof(*h->nt))) == 0 ||
                    (h->rest = a->alloc(a->ud, n * sizeof(*h->rest))) == 0 ||
                    /* one at least, so an entry with no tests has an address of them */
                    (h->tests = a->alloc(a->ud, (ntests != 0 ? ntests : 1) * sizeof(*h->tests))) == 0)) ||
        (nkeys != 0 && (h->keys = a->alloc(a->ud, nkeys * sizeof(*h->keys))) == 0)) {
        moth_hook_free(h, a);
        return -1;
    }
    if (key != 0)
        h->key = *key;
    for (i = ntests = 0; i < n; i++) {
        h->user[i] = e[i].user;
        h->at[i] = ntests;
        h->nt[i] = e[i].nt;
        if (e[i].nt != 0)
            __builtin_memcpy(h->tests + ntests, e[i].t, e[i].nt * sizeof(*e[i].t));
        ntests += e[i].nt;
        if (key == 0 || (len = hook_clause(e[i].t, e[i].nt, key, 0, &s)) == 0) {
            h->rest[h->nrest++] = i;
            continue;
        }
        for (j = 0; j < len; j++) {
            h->keys[h->nkeys].k = e[i].t[s + j].k;
            h->keys[h->nkeys++].e = i;
        }
    }
    hook_sort(h->keys, h->nkeys);
    /* a value an entry's clause lists twice finds it once */
    for (i = j = 0; i < h->nkeys; i++)
        if (j == 0 || h->keys[i].k != h->keys[j - 1].k || h->keys[i].e != h->keys[j - 1].e)
            h->keys[j++] = h->keys[i];
    h->nkeys = j;
    *out = h;
    return 0;
}

uint32_t moth_hook_match(const moth_hook *h, const void *ctx, void **out, uint32_t max)
{
    uint32_t lo = 0, hi = h->nkeys, mid, r = 0, found = 0, e;
    uint64_t v = 0;

    if (h->nkeys != 0) {
        v = when_value(&h->key, ctx);
        while (lo < hi) {               /* the first key of value v or above */
            mid = lo + (hi - lo) / 2;
            if (h->keys[mid].k < v)
                lo = mid + 1;
            else
                hi = mid;
        }
    }
    /* the entries v finds and the rest, merged in the order they were given */
    for (;;) {
        int fk = lo < h->nkeys && h->keys[lo].k == v, fr = r < h->nrest;

        if (!fk && !fr)
            break;
        if (fk && (!fr || h->keys[lo].e < h->rest[r]))
            e = h->keys[lo++].e;
        else
            e = h->rest[r++];
        if (moth_when_pass(h->tests + h->at[e], h->nt[e], ctx)) {
            if (found < max)
                out[found] = h->user[e];
            found++;
        }
    }
    return found;
}

void moth_hook_free(moth_hook *h, const moth_alloc *a)
{
    if (h == 0)
        return;
    if (h->user != 0)
        a->free(a->ud, h->user);
    if (h->at != 0)
        a->free(a->ud, h->at);
    if (h->nt != 0)
        a->free(a->ud, h->nt);
    if (h->rest != 0)
        a->free(a->ud, h->rest);
    if (h->tests != 0)
        a->free(a->ud, h->tests);
    if (h->keys != 0)
        a->free(a->ud, h->keys);
    a->free(a->ud, h);
}

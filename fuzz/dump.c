/* SPDX-License-Identifier: GPL-2.0-only */
/* What the compiler makes of each chunk it is given, compiled the three ways
   the fuzzer compiles it: every program's instructions, cost and result, the
   names the chunk leaves, or where it is refused and why. A change that must
   not change the code made, a refactor, is one under which this is the same
   for every chunk; fuzz/same-code.sh compares it across two revisions.

     dump < paths       a hash of what each chunk makes, a line for each path
     dump -v path       what one chunk makes, to read */
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>

#include "../src/gen.h"
#include "host.h"

static int verbose;
static uint64_t hash;

/* Into the hash, or onto stdout to read. */
static void out(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int n, i;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        abort();
    if (n >= (int)sizeof(buf))
        n = sizeof(buf) - 1;
    if (verbose) {
        fwrite(buf, 1, (size_t)n, stdout);
        return;
    }
    for (i = 0; i < n; i++) {
        hash ^= (uint8_t)buf[i];
        hash *= 0x100000001b3ull;           /* FNV-1a */
    }
}

/* One way: a state of its own, as the fuzzer gives each. It is named by
   its place, not by `unroll`, so what the default is does not tell in it. */
static void dump_way(const char *src, size_t size, uint32_t way, uint32_t unroll)
{
    static const moth_lang_limits lim = { 16 << 10, 0, 0, 0 };
    moth_state *s;
    moth_chunk *c;
    moth_lang_error e;
    moth_name nm;
    uint32_t i, k;

    /* a BASE from before a state took a config, or flags, makes one as this
       one does with none */
#if MOTH_LANG_API >= 2
    if (moth_state_new(&s, &(moth_state_config){ .provider = &pv, .globals = 8, .percpu = 4, .lanes = 2 }, &A) != 0)
#elif defined(MOTH_LANES_OWNED) || defined(MOTH_LANES_SHARED)
    if (moth_state_new(&s, &pv, 8, 4, 2, 0, &A) != 0)
#else
    if (moth_state_new(&s, &pv, 8, 4, 2, &A) != 0)
#endif
        abort();
    out("way %u\n", way);
    if (lang_compile(&c, s, 0, src, size, &lim, unroll, &A, &e) != 0) {
        out("  refused %u:%u %s [%.*s]\n", e.line, e.col, e.what ? e.what : "(none)",
            (int)e.namelen, e.name ? e.name : "");
    } else {
        for (i = 0; i < moth_chunk_nprogs(c); i++) {
            const moth_prog *p = moth_chunk_prog(c, i);

            out("  prog %u: %u insns, cost %llu, result %u, stack %d, ctx %d\n", i, p->n,
                (unsigned long long)p->cost, (unsigned)moth_chunk_result(c, i), p->uses_stack,
                p->needs_ctx);
            for (k = 0; k < p->n; k++)
                out("    %4u  %02x %02x %6d %11d\n", k, p->insns[k].op, p->insns[k].regs,
                    p->insns[k].off, p->insns[k].imm);
        }
        moth_chunk_free(c, &A);
    }
    for (i = 0; moth_state_name(s, i, &nm) == 0; i++)
        out("  name %.*s space %u kind %u type %u\n", (int)nm.len, nm.name, nm.space,
            (unsigned)nm.kind, (unsigned)nm.type);
    moth_state_free(s, &A);
}

static int dump_file(const char *path)
{
    static const uint32_t ways[] = { GEN_UNROLL_NODES, 0, UINT32_MAX };
    static char src[1 << 16];
    FILE *f = fopen(path, "rb");
    size_t size;
    uint32_t i;

    if (f == 0) {
        perror(path);
        return -1;
    }
    size = fread(src, 1, sizeof(src), f);
    fclose(f);
    hash = 0xcbf29ce484222325ull;
    for (i = 0; i < sizeof(ways) / sizeof(ways[0]); i++)
        dump_way(src, size, i, ways[i]);
    if (!verbose)
        printf("%016llx  %s\n", (unsigned long long)hash, path);
    return 0;
}

int main(int argc, char **argv)
{
    char line[4096];
    int rc = 0;

    if (argc == 3 && strcmp(argv[1], "-v") == 0) {
        verbose = 1;
        return dump_file(argv[2]) != 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: dump < paths, or dump -v path\n");
        return 2;
    }
    while (fgets(line, sizeof(line), stdin) != 0) {
        line[strcspn(line, "\n")] = 0;
        if (line[0] != 0 && dump_file(line) != 0)
            rc = 1;
    }
    return rc;
}

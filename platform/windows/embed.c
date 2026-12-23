/* SPDX-License-Identifier: GPL-2.0-only */
/* The embedder a host with no C runtime is: an injected DLL, or a kernel
   module. It supplies memset and memcpy, allocates from an arena it owns
   rather than a heap, and loads and runs a program, and compiles and runs a
   chunk of text, with nothing else linked in -- no libc, no CRT startup, no
   entry point.

   build.ps1 -Dll and make win compile this freestanding, link it with
   /NODEFAULTLIB /NOENTRY, and check the DLL imports nothing at all; test.c,
   given the DLL's path, loads it and calls its export. */
#include "moth.h"
#include "../../src/isa.h"

/* ---- what the VM asks for ------------------------------------------------
   Named memset and memcpy because that is what the compiler emits a call to;
   an embedder with its own copies points these at them. */

void *memset(void *dest, int value, size_t count)
{
    unsigned char *p = (unsigned char *)dest;
    while (count--)
        *p++ = (unsigned char)value;
    return dest;
}

void *memcpy(void *dest, const void *src, size_t count)
{
    unsigned char *d = (unsigned char *)dest;
    const unsigned char *s = (const unsigned char *)src;
    while (count--)
        *d++ = *s++;
    return dest;
}

/* ---- an arena, because there is no heap ---------------------------------- */

static unsigned char arena[262144];
static size_t arena_used;

static void *arena_alloc(void *ud, size_t n)
{
    void *p;
    (void)ud;
    n = (n + 15u) & ~(size_t)15u;           /* keep every block aligned */
    if (n > sizeof(arena) - arena_used)
        return 0;
    p = &arena[arena_used];
    arena_used += n;
    return p;
}

static void arena_free(void *ud, void *p)
{
    (void)ud; (void)p;                      /* the arena is freed as a whole */
}

/* ---- the run -------------------------------------------------------------
   Exported so the linker keeps it and a caller can see the VM work with no
   runtime under it. Returns 0 when the program it loads and the chunk it
   compiles both answer 42. */

__declspec(dllexport) int moth_embed_selftest(void)
{
    moth_insn code[3];
    moth_alloc alloc;
    moth_env env;
    moth_prog prog;
    moth_exec x;
    moth_error e;
    uint64_t r = 0;
    moth_result res;
    static const char text[] = "let s = 0\nfor i in 0..10 max 10 { s += i }\nreturn s - 3\n";
    moth_provider provider;
    moth_state *s;
    moth_chunk *c;
    moth_lang_error le;

    alloc.alloc = arena_alloc;
    alloc.free = arena_free;
    alloc.ud = 0;

    /* r0 = 40; r0 += 2; exit */
    code[0].op = ISA_ALU64 | ISA_K | ISA_MOV; code[0].regs = 0; code[0].off = 0; code[0].imm = 40;
    code[1].op = ISA_ALU64 | ISA_K | ISA_ADD; code[1].regs = 0; code[1].off = 0; code[1].imm = 2;
    code[2].op = ISA_JMP | ISA_EXIT;          code[2].regs = 0; code[2].off = 0; code[2].imm = 0;

    memset(&env, 0, sizeof(env));
    memset(&prog, 0, sizeof(prog));
    memset(&x, 0, sizeof(x));

    if (moth_load(&prog, code, 3, &env, &alloc, &e) != MOTH_OK)
        return 1;
    x.prog = &prog;
    if (moth_run(&x, &r) != 0)
        return 2;
    if (r != 42)
        return 3;
    if (x.steps == 0 || x.steps > prog.cost)
        return 4;
    moth_unload(&prog, &alloc);

    /* the same answer from text, compiled here */
    memset(&provider, 0, sizeof(provider));
    if (moth_state_new(&s, &(moth_state_config){ .provider = &provider, .globals = 1 }, &alloc) != 0)
        return 5;
    if (moth_compile(&c, s, 0, text, sizeof(text) - 1, 0, &alloc, &le) != 0)
        return 6;
    if (moth_chunk_run(c, 0, &res) != 0 || res.answer != 42)
        return 7;
    moth_chunk_free(c, &alloc);
    moth_state_free(s, &alloc);
    return 0;
}

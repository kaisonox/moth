/* SPDX-License-Identifier: GPL-2.0-only */
/* The interpreter again, as moth_run_tree, finding each handler by the tree
   (MOTH_DISPATCH_TREE), for a fuzzer that runs a program both ways. */
#define MOTH_DISPATCH_TREE
#define moth_run moth_run_tree
#include "../src/vm.c"

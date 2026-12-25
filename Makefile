# SPDX-License-Identifier: GPL-2.0-only
# moth: the library, its host tests, a cross build an embedder would make, and
# a fuzzer.
#
#   make test       host tests under ASan and UBSan, moth_run going by its table and by its tree
#   make tsan       the same tests under TSan: no two threads race on a state
#   make cross      aarch64, freestanding, with the flags of a kernel module
#   make fuzz       libFuzzer on programs for FUZZ_SECONDS (default 60)
#   make fuzz-lang  libFuzzer on text
#   make fuzz-image libFuzzer on packed functions
#   make bench      time per run and per step, -O2, no sanitizer; bench-tree, by the tree
#   make same-code  whether the compiler makes the same code as at BASE (HEAD) for every
#                   chunk of the fuzz corpus: what a refactor must keep
#   make win        the library and a DLL for Windows, built here (platform/windows/windows.mk)
#   make examples   examples/host, a host in userspace, built under ASan and UBSan and run
#   make linux      examples/linux, two kernel modules, built by Kbuild against KDIR
#   make spdx       every source, build and CI file names its license

CC        ?= clang
ifeq ($(origin CC),default)
CC        := clang
endif
BUILD     ?= build
SRCS      := src/vm.c src/load.c src/map.c src/lex.c src/parse.c src/gen.c src/gen_expr.c src/gen_call.c src/gen_stmt.c src/gen_loop.c src/gen_when.c src/gen_opt.c src/chunk.c src/state.c src/fn.c src/image.c src/when.c
# What a host that only runs functions links, without the compiler.
RUN_SRCS  := src/vm.c src/load.c src/map.c src/state.c src/fn.c src/image.c src/when.c
HDRS      := include/moth.h include/moth_vm.h src/isa.h src/lang.h src/chunk.h src/gen.h src/gen_int.h
WARN      := -Wall -Wextra -Werror -Wno-unused-parameter
FUZZ_SECONDS ?= 60

HOST_CFLAGS  := -std=gnu99 -O1 -g -pthread -Iinclude $(WARN) \
                -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

# The flags a kernel module builds with: no FPSIMD, x18 kept for the shadow
# call stack, no libc, atomics inline, and a frame small enough for a kernel stack.
CROSS_CFLAGS := --target=aarch64-linux-gnu -std=gnu99 -O2 -Iinclude $(WARN) \
                -ffreestanding -nostdlibinc -fno-stack-protector \
                -mgeneral-regs-only -ffixed-x18 -mno-outline-atomics \
                -Wframe-larger-than=1024

# moth_run without its jump table, as a Linux module on x86 builds it.
TREE         := -DMOTH_DISPATCH_TREE -fno-jump-tables

all: test cross

$(BUILD)/test: $(SRCS) $(HDRS) test/test.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ $(SRCS) test/test.c

$(BUILD)/lang-test: $(SRCS) $(HDRS) test/lang.c
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ $(SRCS) test/lang.c

$(BUILD)/test-tree: $(SRCS) $(HDRS) test/test.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) $(TREE) -o $@ $(SRCS) test/test.c

$(BUILD)/lang-test-tree: $(SRCS) $(HDRS) test/lang.c
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) $(TREE) -o $@ $(SRCS) test/lang.c

test: $(BUILD)/test $(BUILD)/lang-test $(BUILD)/test-tree $(BUILD)/lang-test-tree
	$(BUILD)/test
	$(BUILD)/lang-test
	$(BUILD)/test-tree
	$(BUILD)/lang-test-tree

TSAN_CFLAGS  := -std=gnu99 -O1 -g -pthread -Iinclude $(WARN) -fsanitize=thread

$(BUILD)/test-tsan: $(SRCS) $(HDRS) test/test.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) $(TSAN_CFLAGS) -o $@ $(SRCS) test/test.c

$(BUILD)/lang-test-tsan: $(SRCS) $(HDRS) test/lang.c
	@mkdir -p $(BUILD)
	$(CC) $(TSAN_CFLAGS) -o $@ $(SRCS) test/lang.c

# TSan ends a run that raced with an exit code of its own.
tsan: $(BUILD)/test-tsan $(BUILD)/lang-test-tsan
	$(BUILD)/test-tsan
	$(BUILD)/lang-test-tsan

$(BUILD)/cross/moth.o: $(SRCS) $(HDRS)
	@mkdir -p $(BUILD)/cross
	for s in $(SRCS); do \
	    $(CC) $(CROSS_CFLAGS) -c $$s -o $(BUILD)/cross/$$(basename $$s .c).o || exit 1; \
	done
	$(CC) $(CROSS_CFLAGS) $(TREE) -c src/vm.c -o $(BUILD)/cross/vm-tree.o
	ld.lld -r -o $@ $(addprefix $(BUILD)/cross/,$(notdir $(SRCS:.c=.o)))

# The embedder supplies memset and memcpy, and nothing else.
cross: $(BUILD)/cross/moth.o
	@undef=$$(llvm-nm -u $< $(BUILD)/cross/vm-tree.o | awk 'NF == 2 {print $$2}' | grep -vxE 'memset|memcpy' || true); \
	if [ -n "$$undef" ]; then echo "cross: undefined beyond memset/memcpy: $$undef"; exit 1; fi
	@echo "cross: $< needs only memset and memcpy"
	@ld.lld -r -o $(BUILD)/cross/run.o $(addprefix $(BUILD)/cross/,$(notdir $(RUN_SRCS:.c=.o)))
	@undef=$$(llvm-nm -u $(BUILD)/cross/run.o | awk '{print $$2}' | grep -vxE 'memset|memcpy' || true); \
	if [ -n "$$undef" ]; then echo "cross: running a function needs the compiler: $$undef"; exit 1; fi
	@echo "cross: $(BUILD)/cross/run.o, to run functions, needs no compiler"
	@llvm-size $(addprefix $(BUILD)/cross/,$(notdir $(SRCS:.c=.o)))

$(BUILD)/fuzz: $(SRCS) $(HDRS) fuzz/fuzz.c fuzz/tree.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Iinclude $(WARN) -fsanitize=fuzzer,address,undefined \
	    -fno-sanitize-recover=all -o $@ $(SRCS) fuzz/fuzz.c fuzz/tree.c

fuzz: $(BUILD)/fuzz
	@mkdir -p $(BUILD)/corpus
	$(BUILD)/fuzz -max_total_time=$(FUZZ_SECONDS) -max_len=2048 $(BUILD)/corpus fuzz/seed-vm

# --wrap sends the library's calls of moth_run to fuzz/lang.c, which picks one.
$(BUILD)/fuzz-lang: $(SRCS) $(HDRS) fuzz/lang.c fuzz/host.h fuzz/tree.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Iinclude $(WARN) -fsanitize=fuzzer,address,undefined \
	    -fno-sanitize-recover=all -Wl,--wrap=moth_run -o $@ $(SRCS) fuzz/lang.c fuzz/tree.c

fuzz-lang: $(BUILD)/fuzz-lang
	@mkdir -p $(BUILD)/corpus-lang
	$(BUILD)/fuzz-lang -max_total_time=$(FUZZ_SECONDS) -max_len=1024 -dict=fuzz/lang.dict \
	    $(BUILD)/corpus-lang fuzz/seed

$(BUILD)/fuzz-image: $(SRCS) $(HDRS) fuzz/image.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Iinclude $(WARN) -fsanitize=fuzzer,address,undefined \
	    -fno-sanitize-recover=all -o $@ $(SRCS) fuzz/image.c

# Its seeds are functions it compiles itself: an input is changes to one.
fuzz-image: $(BUILD)/fuzz-image
	@mkdir -p $(BUILD)/corpus-image
	$(BUILD)/fuzz-image -max_total_time=$(FUZZ_SECONDS) -max_len=96 $(BUILD)/corpus-image

$(BUILD)/bench: $(SRCS) $(HDRS) bench/bench.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -pthread -Iinclude $(WARN) -o $@ $(SRCS) bench/bench.c

bench: $(BUILD)/bench
	$(BUILD)/bench

$(BUILD)/bench-tree: $(SRCS) $(HDRS) bench/bench.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -pthread -Iinclude $(WARN) $(TREE) -o $@ $(SRCS) bench/bench.c

bench-tree: $(BUILD)/bench-tree
	$(BUILD)/bench-tree

# examples/host: README's host, whole. It exits 0 when every answer is right.
$(BUILD)/examples/net: $(SRCS) $(HDRS) examples/host/net.c
	@mkdir -p $(BUILD)/examples
	$(CC) $(HOST_CFLAGS) -o $@ $(SRCS) examples/host/net.c

examples: $(BUILD)/examples/net
	$(BUILD)/examples/net

# examples/linux: its modules, built by the kernel's own Kbuild, with the
# kernel's compiler and flags, from a directory of links to its sources and
# the library's, so that no object lands in the tree. KBUILD_FLAGS goes to
# Kbuild as it is: LLVM=1 for a kernel clang built. It alone chooses the
# kernel's compiler: the CC and LLVM of this make, and an LLVM in the
# environment, such as CI's version of clang, do not reach Kbuild, which takes
# any LLVM but empty to mean clang.
KDIR         ?= /lib/modules/$(shell uname -r)/build
KBUILD_FLAGS ?=
LINUX_DIR    := $(abspath $(BUILD)/linux)
# How the modules' moth_run finds a handler: `table` or `tree`; empty for what
# examples/linux/Kbuild takes for the kernel's architecture.
DISPATCH     ?=

linux: MAKEOVERRIDES =
linux: $(SRCS) $(HDRS) examples/linux/Kbuild $(wildcard examples/linux/*.c) $(wildcard examples/linux/include/*.h)
	@mkdir -p $(LINUX_DIR)/moth
	ln -sfn $(abspath examples/linux/Kbuild $(wildcard examples/linux/*.c)) \
	    $(abspath examples/linux/include) $(LINUX_DIR)/
	ln -sf $(abspath $(SRCS)) $(LINUX_DIR)/moth/
	env -u LLVM $(MAKE) -C $(KDIR) M=$(LINUX_DIR) $(KBUILD_FLAGS) \
	    MOTH=$(abspath .) MOTH_DISPATCH=$(DISPATCH) MOTH_OBJS="$(notdir $(SRCS:.c=.o))" modules

# The files that name their license: every one of C, the build's and CI's.
SPDX_FILES := Makefile $(wildcard src/*.[ch] include/*.h test/*.[ch] fuzz/*.[ch] fuzz/*.sh \
                bench/*.c examples/*/*.c examples/*/Kbuild examples/*/include/*.h \
                platform/windows/*.c platform/windows/*.mk platform/windows/*.ps1 \
                platform/windows/flags .github/workflows/*.yml)

spdx:
	@missing=$$(grep -L 'SPDX-License-Identifier: GPL-2.0-only' $(SPDX_FILES)); \
	if [ -n "$$missing" ]; then echo "spdx: no SPDX-License-Identifier in:"; echo "$$missing"; exit 1; fi
	@echo "spdx: $(words $(SPDX_FILES)) files name GPL-2.0-only"

include platform/windows/windows.mk

BASE ?= HEAD
same-code:
	BUILD=$(BUILD) CC=$(CC) sh fuzz/same-code.sh $(BASE)

clean:
	rm -rf $(BUILD)

.PHONY: all test tsan cross fuzz fuzz-lang fuzz-image bench bench-tree same-code examples linux spdx clean

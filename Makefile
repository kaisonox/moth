# moth: the library, its host tests, a cross build an embedder would make, and
# a fuzzer.
#
#   make test       host tests under ASan and UBSan
#   make cross      aarch64, freestanding, with the flags of a kernel module
#   make fuzz       libFuzzer on programs for FUZZ_SECONDS (default 60)
#   make fuzz-lang  libFuzzer on text
#   make bench      time per run and per step, -O2, no sanitizer
#   make same-code  whether the compiler makes the same code as at BASE (HEAD) for every
#                   chunk of the fuzz corpus: what a refactor must keep
#   make win        the library and a DLL for Windows, built here (platform/windows/windows.mk)

CC        ?= clang
ifeq ($(origin CC),default)
CC        := clang
endif
BUILD     ?= build
SRCS      := src/vm.c src/load.c src/map.c src/lex.c src/parse.c src/gen.c src/gen_expr.c src/gen_call.c src/gen_stmt.c src/gen_loop.c src/chunk.c src/hook.c
HDRS      := include/moth.h include/moth_lang.h src/isa.h src/lang.h src/gen.h src/gen_int.h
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

all: test cross

$(BUILD)/test: $(SRCS) $(HDRS) test/test.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ $(SRCS) test/test.c

$(BUILD)/lang-test: $(SRCS) $(HDRS) test/lang.c
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ $(SRCS) test/lang.c

test: $(BUILD)/test $(BUILD)/lang-test
	$(BUILD)/test
	$(BUILD)/lang-test

$(BUILD)/cross/moth.o: $(SRCS) $(HDRS)
	@mkdir -p $(BUILD)/cross
	for s in $(SRCS); do \
	    $(CC) $(CROSS_CFLAGS) -c $$s -o $(BUILD)/cross/$$(basename $$s .c).o || exit 1; \
	done
	ld.lld -r -o $@ $(addprefix $(BUILD)/cross/,$(notdir $(SRCS:.c=.o)))

# The embedder supplies memset and memcpy, and nothing else.
cross: $(BUILD)/cross/moth.o
	@undef=$$(llvm-nm -u $< | awk '{print $$2}' | grep -vxE 'memset|memcpy' || true); \
	if [ -n "$$undef" ]; then echo "cross: undefined beyond memset/memcpy: $$undef"; exit 1; fi
	@echo "cross: $< needs only memset and memcpy"
	@llvm-size $(addprefix $(BUILD)/cross/,$(notdir $(SRCS:.c=.o)))

$(BUILD)/fuzz: $(SRCS) $(HDRS) fuzz/fuzz.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Iinclude $(WARN) -fsanitize=fuzzer,address,undefined \
	    -fno-sanitize-recover=all -o $@ $(SRCS) fuzz/fuzz.c

fuzz: $(BUILD)/fuzz
	@mkdir -p $(BUILD)/corpus
	$(BUILD)/fuzz -max_total_time=$(FUZZ_SECONDS) -max_len=2048 $(BUILD)/corpus fuzz/seed-vm

$(BUILD)/fuzz-lang: $(SRCS) $(HDRS) fuzz/lang.c fuzz/host.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Iinclude $(WARN) -fsanitize=fuzzer,address,undefined \
	    -fno-sanitize-recover=all -o $@ $(SRCS) fuzz/lang.c

fuzz-lang: $(BUILD)/fuzz-lang
	@mkdir -p $(BUILD)/corpus-lang
	$(BUILD)/fuzz-lang -max_total_time=$(FUZZ_SECONDS) -max_len=1024 -dict=fuzz/lang.dict \
	    $(BUILD)/corpus-lang fuzz/seed

$(BUILD)/bench: $(SRCS) $(HDRS) bench/bench.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O2 -pthread -Iinclude $(WARN) -o $@ $(SRCS) bench/bench.c

bench: $(BUILD)/bench
	$(BUILD)/bench

include platform/windows/windows.mk

BASE ?= HEAD
same-code:
	BUILD=$(BUILD) CC=$(CC) sh fuzz/same-code.sh $(BASE)

clean:
	rm -rf $(BUILD)

.PHONY: all test cross fuzz fuzz-lang bench same-code clean

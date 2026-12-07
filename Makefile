# moth: the library, its host tests, a cross build an embedder would make, and
# a fuzzer.
#
#   make test     host tests under ASan and UBSan
#   make cross    aarch64, freestanding, with the flags of a kernel module
#   make fuzz     libFuzzer for FUZZ_SECONDS (default 60)

CC        ?= clang
ifeq ($(origin CC),default)
CC        := clang
endif
BUILD     ?= build
SRCS      := src/vm.c src/load.c src/map.c
HDRS      := include/moth.h src/isa.h
WARN      := -Wall -Wextra -Werror -Wno-unused-parameter
FUZZ_SECONDS ?= 60

HOST_CFLAGS  := -std=gnu99 -O1 -g -Iinclude $(WARN) \
                -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

# What a KernelPatch module builds with: no FPSIMD, x18 kept for the shadow
# call stack, no libc, atomics inline, and a frame small enough for a fire.
CROSS_CFLAGS := --target=aarch64-linux-gnu -std=gnu99 -O2 -Iinclude $(WARN) \
                -ffreestanding -nostdlibinc -fno-stack-protector \
                -mgeneral-regs-only -ffixed-x18 -mno-outline-atomics \
                -Wframe-larger-than=1024

all: test cross

$(BUILD)/test: $(SRCS) $(HDRS) test/test.c test/asm.h
	@mkdir -p $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ $(SRCS) test/test.c

test: $(BUILD)/test
	$(BUILD)/test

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

$(BUILD)/fuzz: $(SRCS) $(HDRS) fuzz/fuzz.c
	@mkdir -p $(BUILD)
	$(CC) -std=gnu99 -O1 -g -Iinclude $(WARN) -fsanitize=fuzzer,address,undefined \
	    -fno-sanitize-recover=all -o $@ $(SRCS) fuzz/fuzz.c

fuzz: $(BUILD)/fuzz
	@mkdir -p $(BUILD)/corpus
	$(BUILD)/fuzz -max_total_time=$(FUZZ_SECONDS) -max_len=2048 $(BUILD)/corpus

clean:
	rm -rf $(BUILD)

.PHONY: all test cross fuzz clean

# SPDX-License-Identifier: GPL-2.0-only
# Windows, built on Linux: the library by clang-cl with the flags build.ps1
# builds it with on Windows, archived by llvm-lib and linked by lld-link. No
# Windows SDK: the library and the DLL need no C runtime.
#
#   make win         moth.lib, and a DLL of embed.c with no C runtime, audited
#   make win-kernel  moth.lib built with /kernel, as a driver links it, audited
#   make win-test    test.c built for MinGW and run by wine, the DLL loaded too
#
# WIN_ARCH is x64 (the default) or arm64; win-test runs x64 only.

WIN_ARCH    ?= x64
WIN_CL      ?= clang --driver-mode=cl
WIN_TEST_CC ?= clang --target=x86_64-w64-mingw32 -fuse-ld=lld
WIN_TEST_LIBS ?=
WINE        ?= wine

WIN_TARGET_x64    := x86_64-pc-windows-msvc
WIN_TARGET_arm64  := aarch64-pc-windows-msvc
WIN_MACHINE_x64   := X64
WIN_MACHINE_arm64 := ARM64
WIN_TARGET  := $(WIN_TARGET_$(WIN_ARCH))
WIN_MACHINE := $(WIN_MACHINE_$(WIN_ARCH))
ifeq ($(WIN_TARGET),)
$(error WIN_ARCH is x64 or arm64, not $(WIN_ARCH))
endif

WIN_FLAGS := $(shell grep -v '^[#]' platform/windows/flags)

# WIN_KERNEL=1 builds the objects a driver links, in a directory of their own.
WIN_DIR   := $(BUILD)/$(if $(WIN_KERNEL),win-kernel,win)-$(WIN_ARCH)
WIN_EXTRA := $(if $(WIN_KERNEL),/kernel)
WIN_OBJS  := $(addprefix $(WIN_DIR)/obj/,$(notdir $(SRCS:.c=.obj)))
WIN_DLL   := $(BUILD)/win-$(WIN_ARCH)/moth-embed.dll

$(WIN_DIR)/moth.lib: $(SRCS) $(HDRS) platform/windows/flags
	@mkdir -p $(WIN_DIR)/obj
	for s in $(SRCS); do \
	    $(WIN_CL) --target=$(WIN_TARGET) /nologo /c $(WIN_FLAGS) $(WIN_EXTRA) /Iinclude \
	        /Fo$(WIN_DIR)/obj/$$(basename $$s .c).obj $$s || exit 1; \
	done
	@llvm-nm --defined-only $(WIN_OBJS) | awk 'NF == 3 {print $$3}' | sort -u > $(WIN_DIR)/defined
	@undef=$$(llvm-nm -u $(WIN_OBJS) | awk 'NF == 2 {print $$2}' | sort -u | \
	    comm -23 - $(WIN_DIR)/defined | grep -vxE 'memset|memcpy' || true); \
	if [ -n "$$undef" ]; then echo "win: undefined beyond memset/memcpy: $$undef"; exit 1; fi
	llvm-lib /nologo /out:$@ $(WIN_OBJS)
	@echo "win: $@ needs only memset and memcpy"

win-lib: $(WIN_DIR)/moth.lib

$(WIN_DLL): $(BUILD)/win-$(WIN_ARCH)/moth.lib platform/windows/embed.c
	$(WIN_CL) --target=$(WIN_TARGET) /nologo /c $(WIN_FLAGS) /Iinclude \
	    /Fo$(BUILD)/win-$(WIN_ARCH)/embed.obj platform/windows/embed.c
	lld-link /nologo /dll /noentry /nodefaultlib /machine:$(WIN_MACHINE) \
	    /export:moth_embed_selftest /out:$@ $(BUILD)/win-$(WIN_ARCH)/embed.obj $<
	@if llvm-readobj --coff-imports $@ | grep -q 'Import {'; then \
	    llvm-readobj --coff-imports $@; echo "win: $@ imports something"; exit 1; fi
	@echo "win: $@ imports nothing"

win: $(WIN_DLL)

win-kernel:
	@$(MAKE) --no-print-directory win-lib WIN_KERNEL=1

$(BUILD)/win-x64/test.exe: $(BUILD)/win-x64/moth.lib platform/windows/test.c
	$(WIN_TEST_CC) -std=gnu99 -O1 -Iinclude $(WARN) -o $@ platform/windows/test.c $< $(WIN_TEST_LIBS)

win-test:
	@$(MAKE) --no-print-directory win $(BUILD)/win-x64/test.exe WIN_ARCH=x64 WIN_KERNEL=
	WINEDEBUG=-all $(WINE) $(BUILD)/win-x64/test.exe $(BUILD)/win-x64/moth-embed.dll

.PHONY: win win-lib win-kernel win-test

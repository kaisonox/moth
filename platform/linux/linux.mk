# SPDX-License-Identifier: GPL-2.0-only
# Linux, in the kernel: the modules of examples/linux-kernel, built by the
# kernel's own Kbuild, with the kernel's compiler and flags.
#
#   make linux-kernel   moth_net.ko and moth_probe.ko, against KDIR
#
# They build in a directory of links, so that no object lands in the tree:
# the modules' sources, and beside them moth/, laid out as this repository
# is, which is how a module of anyone's finds moth (moth.kbuild).
#
# KDIR is the running kernel's headers unless given. KBUILD_FLAGS goes to
# Kbuild as it is: LLVM=1 for a kernel clang built. It alone chooses the
# kernel's compiler: the CC and LLVM of this make, and an LLVM in the
# environment, such as CI's version of clang, do not reach Kbuild, which takes
# any LLVM but empty to mean clang. DISPATCH is how moth_run finds a handler,
# `table` or `tree`; empty for what moth.kbuild takes for the architecture.
KDIR         ?= /lib/modules/$(shell uname -r)/build
KBUILD_FLAGS ?=
DISPATCH     ?=

LINUX_DIR := $(abspath $(BUILD)/linux-kernel)
LINUX_MOD := examples/linux-kernel/Kbuild $(wildcard examples/linux-kernel/*.c)

linux-kernel: MAKEOVERRIDES =
linux-kernel: $(SRCS) $(HDRS) $(LINUX_MOD) platform/linux/moth.kbuild $(wildcard platform/linux/include/*.h)
	@mkdir -p $(LINUX_DIR)/moth/src
	ln -sf $(abspath $(LINUX_MOD)) $(LINUX_DIR)/
	ln -sf $(abspath $(SRCS) $(wildcard src/*.h)) $(LINUX_DIR)/moth/src/
	ln -sfn $(abspath include platform) $(LINUX_DIR)/moth/
	env -u LLVM $(MAKE) -C $(KDIR) M=$(LINUX_DIR) $(KBUILD_FLAGS) MOTH_DISPATCH=$(DISPATCH) modules

.PHONY: linux-kernel

# Building moth on a platform

moth is the files of `src/`, C with gcc's extensions, and needs `memset` and
`memcpy` of what links it. So it builds in as your own files do, and this
directory holds only what a platform asks for beyond that. Whole hosts are
in [`examples/`](../examples).

| | In a process | In the kernel |
|---|---|---|
| Linux | nothing here: your compiler, `src/*.c` and `-Iinclude`. `make examples` runs [a host](../examples/user/net.c) | [`linux/moth.kbuild`](linux/moth.kbuild), for a module's Kbuild. `make linux-kernel` builds [two modules](../examples/linux-kernel) |
| Windows | [`windows/build.ps1`](windows/build.ps1) there, `make win` on Linux: `moth.lib`, and a DLL with no C runtime | `make win-kernel`: `moth.lib` built with `/kernel`, for a driver to link. No driver is here |
| any other | your compiler, freestanding or not | `make cross` builds for aarch64 with a kernel's flags, and fails on any symbol but `memset` and `memcpy` |

CI builds each of these. It runs the host on Linux and the library on
Windows, and loads no module and no driver.

## A Linux module

With this repository in `moth/` beside the module's Kbuild:

```make
obj-m := mine.o
include $(src)/moth/platform/linux/moth.kbuild
mine-y := main.o $(MOTH_OBJS)
```

[`moth.kbuild`](linux/moth.kbuild) adds the sources, `<stdint.h>` and
`<stddef.h>` made of the kernel's own headers, and the flags each
architecture needs. On x86 it has a run make no indirect jump for each
instruction, which the kernel's mitigations make slow (`docs/DESIGN.md` §7).

`make linux-kernel` takes the kernel's headers from `KDIR`, the running
kernel's unless given, and `KBUILD_FLAGS=LLVM=1` for a kernel clang built.
[`linux.mk`](linux/linux.mk) has the rest.

## Windows

It builds with clang-cl, not cl.exe: `vm.c` dispatches through a computed
goto that MSVC cannot compile. clang-cl's objects link into a host that
cl.exe builds. [`windows/flags`](windows/flags) is the one list of flags
that `build.ps1` and `make win` both read, and
[`windows.mk`](windows/windows.mk) has `WIN_ARCH` and `make win-test`, which
runs the test under wine.

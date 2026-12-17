/* SPDX-License-Identifier: GPL-2.0-only */
/* <stdint.h> for code built in the kernel, which builds with -nostdinc:
   the kernel's own fixed-width types, and the limits moth reads. */
#ifndef MOTH_KERNEL_STDINT_H
#define MOTH_KERNEL_STDINT_H

#include <linux/limits.h>
#include <linux/types.h>

#define INT8_MAX    S8_MAX
#define INT8_MIN    S8_MIN
#define UINT8_MAX   U8_MAX
#define INT16_MAX   S16_MAX
#define INT16_MIN   S16_MIN
#define UINT16_MAX  U16_MAX
#define INT32_MAX   S32_MAX
#define INT32_MIN   S32_MIN
#define UINT32_MAX  U32_MAX
#define INT64_MAX   S64_MAX
#define INT64_MIN   S64_MIN
#define UINT64_MAX  U64_MAX
#define UINTPTR_MAX ULONG_MAX

#endif

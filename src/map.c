/* SPDX-License-Identifier: GPL-2.0-only */
/* Maps: arrays allocated whole when they are made, or over memory of the
   embedder's, so a run never allocates. */
#include "moth_vm.h"

#define MAP_MAX_BYTES   (1ULL << 30)

/* A lane's copy, in whole lines, so that two lanes' never share one. */
static uint64_t map_stride(uint64_t len)
{
    return (len + MOTH_MAP_LINE - 1) & ~(uint64_t)(MOTH_MAP_LINE - 1);
}

uint64_t moth_map_bytes(moth_map_type type, uint32_t value_size, uint32_t max_entries, uint32_t nlanes)
{
    uint64_t len = (uint64_t)value_size * max_entries;

    if (type != MOTH_MAP_ARRAY && type != MOTH_MAP_PERCPU_ARRAY)
        return 0;
    if (type == MOTH_MAP_ARRAY)
        nlanes = 1;
    if (len == 0 || nlanes == 0 || len > MAP_MAX_BYTES || map_stride(len) * nlanes > MAP_MAX_BYTES)
        return 0;
    return map_stride(len) * nlanes;
}

int moth_map_over(moth_map *m, moth_map_type type, uint32_t value_size, uint32_t max_entries,
                  uint32_t nlanes, void *data)
{
    __builtin_memset(m, 0, sizeof(*m));
    if (moth_map_bytes(type, value_size, max_entries, nlanes) == 0 || data == 0 ||
        ((uintptr_t)data & (MOTH_MAP_LINE - 1)) != 0)
        return -1;
    m->type = type;
    m->value_size = value_size;
    m->max_entries = max_entries;
    m->nlanes = type == MOTH_MAP_ARRAY ? 1 : nlanes;
    m->len = (uint64_t)value_size * max_entries;
    m->stride = map_stride(m->len);
    m->data = data;
    return 0;
}

int moth_map_init(moth_map *m, moth_map_type type, uint32_t value_size,
                  uint32_t max_entries, uint32_t nlanes, const moth_alloc *a)
{
    uint64_t total = moth_map_bytes(type, value_size, max_entries, nlanes);
    uint8_t *data;
    void *mem;

    __builtin_memset(m, 0, sizeof(*m));
    /* a line more than the copies, so they start on one whatever the
       allocator aligns to, and the last of a lane's lines is its own */
    if (total == 0 || (mem = a->alloc(a->ud, (size_t)(total + MOTH_MAP_LINE - 1))) == 0)
        return -1;
    data = (uint8_t *)(((uintptr_t)mem + MOTH_MAP_LINE - 1) & ~(uintptr_t)(MOTH_MAP_LINE - 1));
    __builtin_memset(data, 0, (size_t)total);
    if (moth_map_over(m, type, value_size, max_entries, nlanes, data) != 0) {
        a->free(a->ud, mem);
        return -1;
    }
    m->mem = mem;
    return 0;
}

void moth_map_fini(moth_map *m, const moth_alloc *a)
{
    if (m->mem != 0)
        a->free(a->ud, m->mem);
    m->mem = 0;
    m->data = 0;
}

void *moth_map_value(const moth_map *m, uint32_t lane, uint32_t idx)
{
    if (m->data == 0 || idx >= m->max_entries)
        return 0;
    if (m->type == MOTH_MAP_ARRAY)
        lane = 0;
    if (lane >= m->nlanes)
        return 0;
    return m->data + (uint64_t)lane * m->stride + (uint64_t)idx * m->value_size;
}

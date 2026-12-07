/* Maps: arrays allocated whole when they are made, so a run never allocates. */
#include "moth.h"

#define MAP_LINE        64              /* two CPUs' copies never share a line */
#define MAP_MAX_BYTES   (1ULL << 30)

int moth_map_init(moth_map *m, moth_map_type type, uint32_t value_size,
                  uint32_t max_entries, uint32_t ncpu, const moth_alloc *a)
{
    uint64_t len, stride, total;

    __builtin_memset(m, 0, sizeof(*m));
    if (value_size == 0 || max_entries == 0)
        return -1;
    if (type != MOTH_MAP_ARRAY && type != MOTH_MAP_PERCPU_ARRAY)
        return -1;
    if (type == MOTH_MAP_ARRAY)
        ncpu = 1;
    if (ncpu == 0)
        return -1;

    len = (uint64_t)value_size * max_entries;
    stride = (len + MAP_LINE - 1) & ~(uint64_t)(MAP_LINE - 1);
    if (len > MAP_MAX_BYTES || stride * ncpu > MAP_MAX_BYTES)
        return -1;
    total = stride * ncpu;

    m->data = a->alloc(a->ud, (size_t)total);
    if (m->data == 0)
        return -1;
    __builtin_memset(m->data, 0, (size_t)total);
    m->type = type;
    m->value_size = value_size;
    m->max_entries = max_entries;
    m->ncpu = ncpu;
    m->len = len;
    m->stride = stride;
    return 0;
}

void moth_map_fini(moth_map *m, const moth_alloc *a)
{
    if (m->data != 0)
        a->free(a->ud, m->data);
    m->data = 0;
}

void *moth_map_value(const moth_map *m, uint32_t cpu, uint32_t idx)
{
    if (m->data == 0 || idx >= m->max_entries)
        return 0;
    if (m->type == MOTH_MAP_ARRAY)
        cpu = 0;
    if (cpu >= m->ncpu)
        return 0;
    return m->data + (uint64_t)cpu * m->stride + (uint64_t)idx * m->value_size;
}

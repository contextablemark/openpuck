/* Host stub: there is no PSRAM here, and every allocation is plain malloc. */
#pragma once
#include <stddef.h>
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM (1u << 0)
#define MALLOC_CAP_INTERNAL (1u << 1)
#define MALLOC_CAP_DMA (1u << 2)
#define MALLOC_CAP_8BIT (1u << 3)
static inline void *heap_caps_malloc(size_t size, unsigned caps)
{
    (void)caps;
    return malloc(size);
}
static inline void *heap_caps_calloc(size_t n, size_t size, unsigned caps)
{
    (void)caps;
    return calloc(n, size);
}
static inline void heap_caps_free(void *ptr)
{
    free(ptr);
}

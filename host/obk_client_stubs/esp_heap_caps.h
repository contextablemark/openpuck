#pragma once

#include <stddef.h>
#include <stdint.h>

#define MALLOC_CAP_EXEC             (1<<0)
#define MALLOC_CAP_32BIT            (1<<1)
#define MALLOC_CAP_8BIT             (1<<2)
#define MALLOC_CAP_DMA              (1<<3)
#define MALLOC_CAP_SPIRAM           (1<<10)
#define MALLOC_CAP_INTERNAL         (1<<11)
#define MALLOC_CAP_DEFAULT          (1<<12)

/* Counted allocations: fake_http.c keeps a size header on each block, so the
 * harness can see what is live, the high-water mark, and how often a given
 * size was asked for. The caps are accepted and ignored. */
void *heap_caps_malloc(size_t size, uint32_t caps);
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void heap_caps_free(void *ptr);

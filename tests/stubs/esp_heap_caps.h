/*
 * The tests' stand-in for ESP-IDF's esp_heap_caps.h: every kind of memory is
 * the computer's own. stub_dma_free is what on-chip DMA memory claims is free.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_INTERNAL 2
#define MALLOC_CAP_DMA 4

extern size_t stub_dma_free;

static inline void *heap_caps_malloc(size_t size, uint32_t caps) { (void)caps; return malloc(size); }
static inline void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) { (void)caps; return calloc(n, size); }
static inline void *heap_caps_realloc(void *p, size_t size, uint32_t caps) { (void)caps; return realloc(p, size); }
static inline void heap_caps_free(void *p) { free(p); }
static inline size_t heap_caps_get_free_size(uint32_t caps) { (void)caps; return stub_dma_free; }
static inline void *heap_caps_aligned_alloc(size_t align, size_t size, uint32_t caps)
{
	void *p = NULL;
	(void)caps;
	return posix_memalign(&p, align, size) == 0 ? p : NULL;
}

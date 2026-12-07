#pragma once
#include <cstddef>
#include <cstdlib>
#define MALLOC_CAP_INTERNAL (1 << 0)
#define MALLOC_CAP_8BIT (1 << 1)
#define MALLOC_CAP_SPIRAM (1 << 2)
static inline void* heap_caps_malloc(size_t size, int) { return std::malloc(size); }
static inline void heap_caps_free(void* p) { std::free(p); }
static inline size_t heap_caps_get_free_size(int) { return size_t(1) << 20; }
static inline unsigned uxTaskGetStackHighWaterMark(void*) { return 1u << 20; }

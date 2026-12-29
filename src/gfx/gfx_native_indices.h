#ifndef K_GFX_NATIVE_INDICES_H
#define K_GFX_NATIVE_INDICES_H

#include <stdint.h>
#include <string.h>

// The recording thread owns one cache per index allocation. Cache only
// the maximum, never a pass/fail decision tied to a specific vertex buffer.
typedef struct {
    uint32_t first, count, highest;
} native_index_span;

typedef struct {
    native_index_span spans[16];
} native_index_cache;

static void native_indices_changed(native_index_cache *cache) {
    memset(cache, 0, sizeof *cache);
}

static int native_indices_fit(native_index_cache *cache, const void *bytes,
                              uint64_t uploaded, int32_t first, int32_t count,
                              uint64_t vertex_bytes) {
    if (!bytes || first < 0 || count <= 0 ||
        (uint64_t)first + (uint64_t)count > uploaded / sizeof(uint32_t))
        return 0;
    native_index_span *span = &cache->spans[((uint32_t)first ^ (uint32_t)count) & 15u];
    if (span->first != (uint32_t)first || span->count != (uint32_t)count) {
        const uint8_t *indices = (const uint8_t *)bytes + (size_t)first * sizeof(uint32_t);
        uint32_t highest = 0;
        for (int32_t n = 0; n < count; ++n) {
            uint32_t index;
            memcpy(&index, indices + (size_t)n * sizeof index, sizeof index);
            if (index > highest) highest = index;
        }
        span->first = (uint32_t)first;
        span->count = (uint32_t)count;
        span->highest = highest;
    }
    // KxMeshVertex consists of three 16-byte groups.
    return span->highest < vertex_bytes / 48;
}
#endif

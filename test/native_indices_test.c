// Independent byte-bound oracle for the range cache used by Metal and D3D12.
#include "../src/gfx/gfx_native_indices.h"
#include <stdio.h>

static int oracle(const uint32_t *data, size_t size, int first, int count, uint64_t vertices) {
    if (first < 0 || count <= 0) return 0;
    for (int n = 0; n < count; ++n) {
        uint64_t at = (uint64_t)first + (uint64_t)n;
        if ((at + 1) * 4 > size || ((uint64_t)data[at] + 1) * 48 > vertices) return 0;
    }
    return 1;
}

int main(void) {
    uint32_t data[35];
    native_index_cache cache;
    size_t cases = 0;
    for (unsigned round = 0; round < 5; ++round) {
        for (unsigned k = 0; k < 35; ++k) data[k] = (k * 3 + round) % 9;
        if (round == 2) data[17] = UINT32_MAX;
        native_indices_changed(&cache);
        for (int first = -1; first <= 35; ++first)
            for (int count = -1; count <= 36; ++count)
                for (size_t size = 0; size <= sizeof data; ++size)
                    for (uint64_t limit = 0; limit < 10; ++limit) {
                        uint64_t bytes = limit * 48 + (size % 2 ? 47 : 0);
                        int actual = native_indices_fit(&cache, data, size, first, count, bytes);
                        if (actual != oracle(data, size, first, count, bytes)) {
                            fprintf(stderr, "mismatch round=%u first=%d count=%d size=%zu limit=%u\n",
                                    round, first, count, size, (unsigned)limit);
                            return 1;
                        }
                        ++cases;
                    }
    }
    if (native_indices_fit(&cache, data, sizeof data, INT32_MAX, INT32_MAX, UINT64_MAX) ||
        native_indices_fit(&cache, NULL, sizeof data, 0, 1, UINT64_MAX)) return 1;
    printf("ok index cache oracle cases=%zu\n", cases);
    return 0;
}

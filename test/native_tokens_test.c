// Exercise the actual allocator in an isolated process, without a driver or
// billions of GPU allocations. No counter override is exposed by the library.
#include "../src/gfx/gfx_native_tokens.h"
#include <stdio.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

int main(void) {
    uint32_t buffers[3] = {0}, pipelines[1] = {0};
    CHECK(native_token_index(buffers, 3, 0) < 0);
    uint32_t first = native_issue_token(buffers, 2);
    CHECK(first > 1024 && native_token_index(buffers, 3, first) == 2);
    uint32_t other = 0;
    for (int i = 0; i < 2048; ++i)
        other = native_issue_token(pipelines, 0);
    CHECK(other != first && native_token_index(pipelines, 1, first) < 0);
    CHECK(native_token_index(buffers, 3, first) == 2);
    CHECK(native_token_index(buffers, 3, other) < 0);
    CHECK(native_token_index(pipelines, 1, other) == 0);
    native_last_token = UINT32_MAX - 1;
    CHECK(native_issue_token(buffers, 2) == UINT32_MAX);
    CHECK(!native_token_available());
    CHECK(native_issue_token(buffers, 2) == 0);
    CHECK(native_issue_token(pipelines, 0) == 0);
    CHECK(native_token_index(buffers, 3, first) < 0);
    CHECK(native_token_index(buffers, 3, UINT32_MAX) == 2);
    CHECK(native_token_index(pipelines, 1, other) == 0);
    puts("ok native token collisions and exhaustion");
    return 0;
}

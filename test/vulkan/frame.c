#include "gfx_api.h"
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            fprintf(stderr, "line %d: %s, native=%d SDL=%s\n", __LINE__, #x, k_gfx_native_failure_code(),    \
                    SDL_GetError());                                                                         \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
#define FAULT(x) (!strcmp(argv[1], x))
static int open_window(void) {
    return k_gfx_open((k_gfx_bytes){(uint8_t *)"WSI", 3}, 64, 64,
                      K_GFX_WINDOW_HIDDEN | K_GFX_WINDOW_RESIZABLE);
}
int main(int argc, char **argv) {
    CHECK(argc == 2);
    setenv("K_GFX_NATIVE_SWAPCHAIN", "1", 1);
    setenv("K_GFX_NATIVE_FAULT", argv[1], 1);
    if (FAULT("pixel_once")) {
        CHECK(!open_window());
        CHECK(!k_gfx_native_swapchain_available());
    }
    CHECK(open_window());
    k_gfx_flush();
    CHECK(k_gfx_backend_kind() == K_GFX_BACKEND_VULKAN);
    CHECK(!k_gfx_native_operation_supported(K_GFX_NATIVE_OP_BINDLESS_TABLE));
    for (int i = 1; i <= 17; i++)
        if (i != 4)
            CHECK(k_gfx_native_operation_supported(i));
    int count = 0;
    SDL_Window **windows = SDL_GetWindows(&count);
    CHECK(count == 1);
    SDL_Window *window = windows[0];
    SDL_free(windows);
    const int64_t o = 12345;
    CHECK(k_gfx_native_owner_acquire(o) == 1);
    CHECK(k_gfx_native_owner_acquire(o + 1) != 1);
    uint32_t stale = 0;
    for (int i = 0; i < 4; i++) {
        int w = i ? 96 : 64, h = i ? 72 : 64;
        if (i == 1) {
            CHECK(SDL_SetWindowSize(window, w, h));
            CHECK(SDL_SyncWindow(window));
            SDL_PumpEvents();
        }
        uint32_t depth = k_gfx_native_depth_create(w, h, o);
        if (!i && FAULT("target_once")) {
            CHECK(!depth && k_gfx_native_failure_code() == K_GFX_NATIVE_FAILURE_HEAP_ALLOC);
            depth = k_gfx_native_depth_create(w, h, o);
        }
        CHECK(depth && !k_gfx_native_resource_release(depth, o + 1));
        CHECK(!k_gfx_native_swapchain_acquire(w, h, o + 1));
        uint32_t dst = k_gfx_native_swapchain_acquire(w, h, o);
        if (!i && FAULT("swapchain_once")) {
            CHECK(!dst && k_gfx_native_failure_code() == K_GFX_NATIVE_FAILURE_SWAPCHAIN);
            dst = k_gfx_native_swapchain_acquire(w, h, o);
        }
        CHECK(dst && dst != stale && !k_gfx_native_swapchain_acquire(w, h, o));
        CHECK(!k_gfx_native_resource_release(stale, o));
        stale = dst;
        int64_t n = k_gfx_native_next_serial();
        CHECK(k_gfx_native_command_begin(0, n - 1, n, o) == 1);
        CHECK(!k_gfx_native_swapchain_present(dst, o));
        CHECK(k_gfx_native_render_encoder_begin_depth(dst, depth, o) == 1);
        CHECK(k_gfx_native_compute_encoder_begin(o) != 1);
        CHECK(!k_gfx_native_resource_release(depth, o));
        CHECK(k_gfx_native_encoder_end() == 1);
        CHECK(!k_gfx_native_swapchain_present(dst, o + 1));
        CHECK(k_gfx_native_swapchain_present(dst, o));
        CHECK(!k_gfx_native_swapchain_present(dst, o));
        if (i == 2) {
            k_gfx_native_command_abort();
            CHECK(k_gfx_native_resource_release(depth, o));
            continue;
        }
        int status = k_gfx_native_command_end();
        if (!i && FAULT("submit_once")) {
            CHECK(status == -2 && k_gfx_native_failure_code() == K_GFX_NATIVE_FAILURE_SUBMIT);
            CHECK(k_gfx_native_resource_release(depth, o));
            continue;
        }
        if (!i && FAULT("present_once")) {
            CHECK(status == -2 && k_gfx_native_failure_code() == K_GFX_NATIVE_FAILURE_SWAPCHAIN);
            CHECK(!k_gfx_native_swapchain_available());
        } else {
            CHECK(status == 1 && !k_gfx_native_resource_release(dst, o));
            int wait = k_gfx_native_fence_wait(0, n);
            if (!i && FAULT("fence_timeout_once")) {
                CHECK(wait == 0 && k_gfx_native_failure_code() == K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT);
                CHECK(!k_gfx_native_resource_release(depth, o));
                wait = k_gfx_native_fence_wait(0, n);
            }
            if (!i && FAULT("device_lost_once")) {
                CHECK(wait == -3 && k_gfx_native_failure_code() == K_GFX_NATIVE_FAILURE_DEVICE_LOST);
                CHECK(!k_gfx_native_swapchain_available());
            } else {
                CHECK(wait == 1 && k_gfx_native_resource_release(dst, o));
                CHECK(!k_gfx_native_resource_release(dst, o) && k_gfx_native_resource_release(depth, o));
                continue;
            }
        }
        CHECK(k_gfx_native_recover(w, h) && k_gfx_native_swapchain_available());
        CHECK(k_gfx_native_owner_acquire(o) == 1 && !k_gfx_native_resource_release(depth, o));
    }
    CHECK(k_gfx_native_owner_release(o) == 1);
    k_gfx_close();
    CHECK(!k_gfx_native_swapchain_available());
    printf("ok Vulkan WSI resize=96x72 released=1 fault=%s\n", argv[1]);
    return 0;
}

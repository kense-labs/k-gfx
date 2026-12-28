// Exercise the actual Windows implementation in a fresh process per fault.
// Keep checks active in Release builds, including calls with side effects.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "gfx_native_d3d12.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d %s failed, code=%d count=%lld\n", __FILE__, __LINE__, #expr, \
            gfx_d3d12_failure_code(), (long long)gfx_d3d12_failure_count()); return 0; \
} } while (0)

static int closed(void) {
    if (gfx_d3d12_active() || gfx_d3d12_swapchain_available()) return 0;
    for (int op = 1; op <= K_GFX_NATIVE_OP_DESCRIPTOR_TABLE; ++op)
        if (gfx_d3d12_supports(op)) return 0;
    return 1;
}

static int exercise(HWND hwnd, const char *fault) {
    const int64_t owner = 0x4b585f4433443132LL;
    const int shader = !strcmp(fault, "shader_once"), pixel = !strcmp(fault, "pixel_once");
    CHECK(SetEnvironmentVariableA("K_GFX_NATIVE_FAULT", fault));
    CHECK(closed());
    int ready = gfx_d3d12_init();
    if (shader || pixel) {
        CHECK(!ready && closed());
        CHECK(gfx_d3d12_failure_code() == (shader ? K_GFX_NATIVE_FAILURE_SUBMIT : K_GFX_NATIVE_FAILURE_INVALID));
        CHECK(gfx_d3d12_failure_count() > 0);
        CHECK(gfx_d3d12_init());
    } else CHECK(ready);
    CHECK(!gfx_d3d12_supports(K_GFX_NATIVE_OP_BINDLESS_TABLE));
    CHECK(gfx_d3d12_supports(K_GFX_NATIVE_OP_DESCRIPTOR_TABLE));
    CHECK(!gfx_d3d12_swapchain_available());
    CHECK(gfx_d3d12_attach_layer(hwnd, 64, 64));
    CHECK(gfx_d3d12_swapchain_available());
    CHECK(gfx_d3d12_owner_acquire(owner) == 1);
    CHECK(gfx_d3d12_fence_wait(0, 1) == -2);
    CHECK(gfx_d3d12_owner_acquire(owner + 1) == -2);
    uint32_t heap = gfx_d3d12_heap_create(65536, 256);
    if (!strcmp(fault, "heap_once")) {
        CHECK(!heap && gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_HEAP_ALLOC);
        heap = gfx_d3d12_heap_create(65536, 256);
    }
    CHECK(heap && gfx_d3d12_heap_release(heap) && !gfx_d3d12_heap_release(heap));
    for (int frame = 0; frame < 2; ++frame) {
        int size = frame ? 96 : 64;
        uint32_t target = gfx_d3d12_swapchain_acquire(size, size, owner);
        if (!frame && !strcmp(fault, "swapchain_once")) {
            CHECK(!target && gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_SWAPCHAIN);
            target = gfx_d3d12_swapchain_acquire(size, size, owner);
        }
        CHECK(target);
        uint32_t depth = gfx_d3d12_depth_create(size, size, owner);
        uint32_t table = gfx_d3d12_descriptor_table_create(6);
        CHECK(depth && table && !gfx_d3d12_resource_release(depth, owner + 1));
        int64_t serial = gfx_d3d12_next_serial();
        CHECK(serial > 0);
        for (int attempt = 0; ; ++attempt) {
            CHECK(gfx_d3d12_command_begin(0, serial - 1, serial, owner) == 1);
            CHECK(gfx_d3d12_render_encoder_begin_depth(target, depth, owner) == 1);
            CHECK(!gfx_d3d12_resource_release(depth, owner));
            CHECK(gfx_d3d12_encoder_end() == 1);
            CHECK(gfx_d3d12_swapchain_present(target, owner));
            int submitted = gfx_d3d12_command_end();
            if (!frame && !attempt && !strcmp(fault, "submit_once")) {
                CHECK(submitted < 0 && gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_SUBMIT);
                CHECK(!gfx_d3d12_command_active() && gfx_d3d12_next_serial() == serial);
                target = gfx_d3d12_swapchain_acquire(size, size, owner);
                CHECK(target);
                continue;
            }
            CHECK(submitted == 1);
            break;
        }
        CHECK(!gfx_d3d12_resource_release(depth, owner));
        CHECK(!gfx_d3d12_descriptor_table_release(table));
        int waited = gfx_d3d12_fence_wait(0, serial);
        if (!frame && !strcmp(fault, "device_lost_once")) {
            CHECK(waited == -3 && gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_DEVICE_LOST);
            CHECK(closed() && gfx_d3d12_recover(size, size));
            CHECK(gfx_d3d12_swapchain_available() && gfx_d3d12_owner_acquire(owner) == 1);
            CHECK(!gfx_d3d12_resource_release(depth, owner));
            continue;
        }
        if (!frame && !strcmp(fault, "fence_timeout_once")) {
            CHECK(!waited && gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT);
            CHECK(!gfx_d3d12_resource_release(depth, owner));
            waited = gfx_d3d12_fence_wait(0, serial);
        }
        CHECK(waited == 1);
        CHECK(gfx_d3d12_descriptor_table_release(table) && !gfx_d3d12_descriptor_table_release(table));
        CHECK(gfx_d3d12_resource_release(depth, owner) && !gfx_d3d12_resource_release(depth, owner));
        CHECK(gfx_d3d12_resource_release(target, owner));
    }
    uint32_t held = gfx_d3d12_descriptor_table_create(6);
    CHECK(held && !gfx_d3d12_owner_release(owner));
    CHECK(gfx_d3d12_descriptor_table_release(held));
    CHECK(gfx_d3d12_owner_release(owner) == 1);
    CHECK(gfx_d3d12_recover(64, 64) && gfx_d3d12_supports(K_GFX_NATIVE_OP_DESCRIPTOR_TABLE));
    gfx_d3d12_shutdown();
    CHECK(closed());
    printf("passed fault=%s frames=2 owner_released=1\n", fault);
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"k-gfx D3D12 E2E", WS_OVERLAPPEDWINDOW,
                                0, 0, 128, 128, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd) return 3;
    int ok = exercise(hwnd, argv[1]);
    gfx_d3d12_shutdown();
    DestroyWindow(hwnd);
    return ok ? 0 : 1;
}

#include "gfx_api.h"
#include <stdio.h>
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            fprintf(stderr, "line %d %s failure=%d\n", __LINE__, #x, k_gfx_native_failure_code());           \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
#define BYTES(x)                                                                                             \
    (k_gfx_bytes) { (uint8_t *)(x), sizeof(x) }
int main(void) {
    CHECK(k_gfx_open_headless(64, 64, 0));
    CHECK(k_gfx_backend_kind() == K_GFX_BACKEND_VULKAN);
    k_gfx_device_caps caps;
    k_gfx_get_caps(&caps);
    CHECK(caps.has_heap_aliasing && !caps.has_bindless);
    CHECK(!k_gfx_native_swapchain_available() &&
          !k_gfx_native_operation_supported(K_GFX_NATIVE_OP_RENDER_ENCODER));
    k_gfx_flush();
    k_gfx_pass_desc pass = {0};
    pass.color[0] = k_gfx_screen();
    pass.clear_color = 1;
    CHECK(k_gfx_begin_pass(&pass));
    int64_t serial = k_gfx_native_next_serial();
    CHECK(k_gfx_native_queue_submit(0, serial - 1, serial) == -2);
    CHECK(k_gfx_native_failure_code() == K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT);
    k_gfx_end_pass();
    k_gfx_flush();
    const int64_t owner = 0x4b585f564b;
    CHECK(k_gfx_native_owner_acquire(owner) == 1);
    uint32_t a = k_gfx_native_resource_create(1, 8, owner), b = k_gfx_native_resource_create(1, 8, owner);
    uint32_t out = k_gfx_native_resource_create(1, 16, owner);
    uint32_t table = k_gfx_native_descriptor_table_create(3);
    uint32_t pipe = k_gfx_native_pipeline_create(K_GFX_NATIVE_PIPELINE_INTERLEAVE, owner);
    uint32_t left[] = {5, 6}, right[] = {8, 9}, result[4] = {0};
    CHECK(a && b && out && table && pipe);
    CHECK(k_gfx_native_resource_upload(a, 0, BYTES(left), owner) == 1);
    CHECK(k_gfx_native_resource_upload(b, 0, BYTES(right), owner) == 1);
    CHECK(k_gfx_native_command_begin(0, serial - 1, serial, owner) == 1);
    CHECK(!k_gfx_begin_pass(&pass));
    CHECK(k_gfx_native_compute_encoder_begin(owner) == 1);
    CHECK(k_gfx_native_bind_interleave(a, b, out, owner) == 1);
    CHECK(k_gfx_native_dispatch(pipe, 1, 1, 1, owner) == 1);
    CHECK(k_gfx_native_encoder_end() == 1 && k_gfx_native_command_end() == 1);
    CHECK(k_gfx_native_fence_wait(0, serial) == 1);
    CHECK(k_gfx_native_resource_readback(out, BYTES(result), owner) == 1);
    CHECK(result[0] == 5 && result[1] == 8 && result[2] == 6 && result[3] == 9);
    CHECK(k_gfx_native_resource_release(a, owner) && k_gfx_native_resource_release(b, owner));
    CHECK(k_gfx_native_resource_release(out, owner) && k_gfx_native_pipeline_release(pipe, owner));
    CHECK(k_gfx_native_descriptor_table_release(table) && k_gfx_native_owner_release(owner) == 1);
    CHECK(k_gfx_begin_pass(&pass));
    k_gfx_end_pass();
    k_gfx_flush();
    k_gfx_close();
    CHECK(k_gfx_backend_kind() == K_GFX_BACKEND_SDL_GPU);
    puts("ok Vulkan compute and SDL_GPU mutual exclusion");
    return 0;
}

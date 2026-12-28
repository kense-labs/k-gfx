#define _POSIX_C_SOURCE 200809L
#include "gfx_native_vulkan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            fprintf(stderr, "%s:%d %s code=%d\n", __FILE__, __LINE__, #x, gfx_vk_failure_code());            \
            return 0;                                                                                        \
        }                                                                                                    \
    } while (0)
#define BYTES(x)                                                                                             \
    (k_gfx_bytes) { (uint8_t *)(x), sizeof(x) }
static int closed(void) {
    if (gfx_vk_active() || gfx_vk_async())
        return 0;
    for (int op = 1; op <= K_GFX_NATIVE_OP_DESCRIPTOR_TABLE; op++)
        if (gfx_vk_supports(op))
            return 0;
    return 1;
}
static int run(const char *fault) {
    CHECK(closed());
    int init_fault =
        !strcmp(fault, "feature_once") || !strcmp(fault, "shader_once") || !strcmp(fault, "readback_once");
    if (init_fault) {
        CHECK(!setenv("K_GFX_NATIVE_FAULT", fault, 1));
        CHECK(!gfx_vk_init() && closed() && gfx_vk_failure_count() > 0);
        CHECK(gfx_vk_failure_code() ==
              (!strcmp(fault, "shader_once") ? K_GFX_NATIVE_FAILURE_SUBMIT : K_GFX_NATIVE_FAILURE_INVALID));
    }
    CHECK(gfx_vk_init());
    CHECK(gfx_vk_supports(K_GFX_NATIVE_OP_DESCRIPTOR_TABLE) &&
          !gfx_vk_supports(K_GFX_NATIVE_OP_BINDLESS_TABLE));
    CHECK(!gfx_vk_supports(K_GFX_NATIVE_OP_SWAPCHAIN) && !gfx_vk_supports(K_GFX_NATIVE_OP_RENDER_ENCODER));
    CHECK(!setenv("K_GFX_NATIVE_FAULT", fault, 1));
    const int64_t owner = 0x4b585f54455354;
    uint32_t stale = 0;
    for (int frame = 0; frame < 2; frame++) {
        CHECK(gfx_vk_owner_acquire(owner) == 1 && gfx_vk_owner_acquire(owner + 1) == -2);
        int64_t serial = gfx_vk_next_serial();
        CHECK(serial > 0 && gfx_vk_fence_wait(0, serial) == -2 &&
              gfx_vk_queue_submit(0, serial, serial + 1) == -2);
        CHECK(gfx_vk_queue_submit(2, 0, 1) == -2);
        CHECK(gfx_vk_queue_submit(0, serial - 1, INT64_MAX) == -2);
        CHECK(gfx_vk_command_begin(0, serial - 1, serial, owner) == 1);
        CHECK(gfx_vk_compute_encoder_begin(owner) == 1);
        CHECK(gfx_vk_command_end() == -2);
        gfx_vk_command_abort();
        CHECK(!gfx_vk_command_active() && gfx_vk_next_serial() == serial);
        if (!gfx_vk_async())
            CHECK(gfx_vk_queue_submit(1, 0, 1) == -2);
        CHECK(!gfx_vk_heap_create(4096, 3));
        if (!frame && !strcmp(fault, "heap_once")) {
            CHECK(!gfx_vk_heap_create(4096, 256) && gfx_vk_failure_code() == K_GFX_NATIVE_FAILURE_HEAP_ALLOC);
        }
        uint32_t heap = gfx_vk_heap_create(4096, 256);
        CHECK(heap && !gfx_vk_descriptor_table_create(2));
        uint32_t table = gfx_vk_descriptor_table_create(3);
        uint32_t pipe = gfx_vk_pipeline_create(K_GFX_NATIVE_PIPELINE_INTERLEAVE, owner);
        uint32_t a = gfx_vk_resource_create(1, 68, owner), b = gfx_vk_resource_create(1, 68, owner),
                 o = gfx_vk_resource_create(1, 136, owner);
        CHECK(a && b && o && pipe && table && !gfx_vk_resource_release(stale, owner));
        stale = a;
        uint32_t x[17], y[17], result[34] = {0};
        for (int i = 0; i < 17; i++) {
            x[i] = i + frame;
            y[i] = 100 + i;
        }
        CHECK(gfx_vk_resource_upload(a, 0, BYTES(x), owner + 1) < 0 &&
              gfx_vk_resource_upload(a, 1, BYTES(x), owner) < 0);
        CHECK(gfx_vk_resource_upload(a, 0, BYTES(x), owner) == 1 &&
              gfx_vk_resource_upload(b, 0, BYTES(y), owner) == 1);
        CHECK(!gfx_vk_owner_release(owner));
        for (int attempt = 0;; attempt++) {
            CHECK(gfx_vk_command_begin(0, serial - 1, serial, owner) == 1);
            CHECK(gfx_vk_compute_encoder_begin(owner) == 1 && gfx_vk_compute_encoder_begin(owner) < 0);
            CHECK(gfx_vk_bind_interleave(a, b, a, owner) < 0 && gfx_vk_bind_interleave(a, b, o, owner) == 1);
            CHECK(gfx_vk_dispatch(pipe, 1, 1, 1, owner) < 0 && gfx_vk_dispatch(pipe, 2, 1, 1, owner) == 1);
            CHECK(gfx_vk_encoder_end() == 1);
            int submitted = gfx_vk_command_end();
            if (!frame && !attempt && !strcmp(fault, "submit_once")) {
                CHECK(submitted < 0 && gfx_vk_failure_code() == K_GFX_NATIVE_FAILURE_SUBMIT);
                CHECK(gfx_vk_next_serial() == serial && !gfx_vk_command_active());
                continue;
            }
            CHECK(submitted == 1);
            break;
        }
        CHECK(!gfx_vk_resource_release(a, owner) && !gfx_vk_pipeline_release(pipe, owner));
        CHECK(!gfx_vk_descriptor_table_release(table) && !gfx_vk_heap_release(heap));
        CHECK(gfx_vk_resource_readback(o, BYTES(result), owner) < 0);
        int waited = gfx_vk_fence_wait(0, serial);
        if (!frame && !strcmp(fault, "device_lost_once")) {
            CHECK(waited == -3 && closed() && gfx_vk_failure_code() == K_GFX_NATIVE_FAILURE_DEVICE_LOST);
            CHECK(gfx_vk_recover(64, 64));
            continue;
        }
        if (!frame && !strcmp(fault, "fence_timeout_once")) {
            CHECK(!waited && gfx_vk_failure_code() == K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT);
            CHECK(!gfx_vk_resource_release(a, owner));
            waited = gfx_vk_fence_wait(0, serial);
        }
        CHECK(waited == 1 && gfx_vk_resource_readback(o, BYTES(result), owner) == 1);
        for (int i = 0; i < 17; i++)
            CHECK(result[2 * i] == x[i] && result[2 * i + 1] == y[i]);
        CHECK(gfx_vk_resource_release(a, owner) && !gfx_vk_resource_release(a, owner));
        CHECK(gfx_vk_resource_release(b, owner) && gfx_vk_resource_release(o, owner));
        CHECK(gfx_vk_heap_release(heap) && !gfx_vk_heap_release(heap));
        CHECK(gfx_vk_descriptor_table_release(table) && !gfx_vk_descriptor_table_release(table));
        CHECK(gfx_vk_pipeline_release(pipe, owner) && !gfx_vk_pipeline_release(pipe, owner));
        CHECK(gfx_vk_owner_release(owner) == 1);
    }
    gfx_vk_shutdown();
    CHECK(closed());
    return 1;
}
int main(int argc, char **argv) {
    if (argc != 2)
        return 2;
    unsetenv("K_GFX_NATIVE_FAULT");
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int ok = run(argv[1]);
    gfx_vk_shutdown();
    clock_gettime(CLOCK_MONOTONIC, &end);
    if (ok)
        printf("ok %s readback_words=34 owner_released=1 elapsed_ms=%.3f\n", argv[1],
               (end.tv_sec - start.tv_sec) * 1000.0 + (end.tv_nsec - start.tv_nsec) * 1e-6);
    return !ok;
}

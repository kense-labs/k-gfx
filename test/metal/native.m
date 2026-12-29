// Keep checks active in Release. A real shared event orders the old command
// buffer after recovery. Only the completion status is injected.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "gfx_native_metal.h"

id<MTLCommandBuffer> gfx_metal_test_command(int fail_completion);

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d %s failed, code=%d count=%lld\n", __FILE__, __LINE__, #expr, \
            gfx_metal_failure_code(), (long long)gfx_metal_failure_count()); return 0; \
} } while (0)

static const int64_t owner = 4711;
static id<MTLSharedEvent> gate;
static id<MTLCommandBuffer> reservation;

static int verify_pixels(uint32_t target) {
    uint8_t pixels[65 * 63 * 4];
    memset(pixels, 0x5a, sizeof pixels);
    k_gfx_bytes out = {pixels, sizeof pixels};
    CHECK(gfx_metal_resource_readback(target, out, owner) == 1);
    for (size_t i = 0; i < sizeof pixels; i += 4)
        CHECK(!pixels[i] && !pixels[i + 1] && !pixels[i + 2] && pixels[i + 3] == 255);
    return 1;
}

static int record(uint32_t target) {
    CHECK(gfx_metal_render_encoder_begin(target, owner) == 1);
    CHECK(gfx_metal_encoder_end() == 1);
    CHECK(gfx_metal_command_end() == 1);
    return 1;
}

static int exercise(const char *which) {
    int late = !strcmp(which, "late_completion");
    int error = !strcmp(which, "current_error");
    CHECK(late || error || !strcmp(which, "fence_timeout"));
    CHECK(gfx_metal_init() && gfx_metal_owner_acquire(owner) == 1);
    uint32_t old = gfx_metal_texture_create(65, 63, owner);
    uint32_t heap = 0, sampler = 0, pipeline = 0;
    if (error) {
        heap = gfx_metal_heap_create(65536, 4096);
        sampler = gfx_metal_sampler_create(1, 1, 1, 0, 0, 1.0f, owner);
        pipeline = gfx_metal_pipeline_create(K_GFX_NATIVE_PIPELINE_COMPUTE_NOOP, owner);
        CHECK(heap && sampler && pipeline && gfx_metal_resource_info(old, 1) == 65);
    }
    CHECK(old && gfx_metal_command_begin(K_GFX_QUEUE_GRAPHICS, 0, 1, owner) == 1);
    id<MTLCommandBuffer> old_command = gfx_metal_test_command(late || error);
    CHECK(old_command && old_command.retainedReferences);
    if (!late && !error) {
        // Reserve an earlier queue position. Holding a scheduled GPU wait
        // for five seconds can instead trip Metal's driver watchdog.
        reservation = [old_command.commandQueue commandBuffer];
        CHECK(reservation);
        [reservation enqueue];
    }
    gate = [old_command.device newSharedEvent];
    CHECK(gate);
    [old_command encodeWaitForEvent:gate value:1];
    CHECK(record(old));
    CHECK(!gfx_metal_resource_release(old, owner));
    gfx_metal_failure_clear();
    int64_t initial = gfx_metal_failure_count();
    if (late) {
        CHECK(gfx_metal_recover(65, 63));
        CHECK(gfx_metal_owner_acquire(owner) == 1);
        CHECK(old_command.status != MTLCommandBufferStatusCompleted);
    } else if (!error) {
        uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC);
        CHECK(gfx_metal_fence_wait(K_GFX_QUEUE_GRAPHICS, 1) == 0);
        uint64_t elapsed = clock_gettime_nsec_np(CLOCK_MONOTONIC) - start;
        CHECK(elapsed >= 5000000000ULL);
        CHECK(gfx_metal_failure_code() == K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT);
        CHECK(!gfx_metal_resource_release(old, owner));
        CHECK(old_command.status == MTLCommandBufferStatusCommitted);
        [reservation commit];
        reservation = nil;
        printf("reserved queue wait=%llu ns\n", (unsigned long long)elapsed);
    }
    gate.signaledValue = 1;
    [old_command waitUntilCompleted];
    if (old_command.error) NSLog(@"Command failure %@", old_command.error);
    CHECK(old_command.status == MTLCommandBufferStatusCompleted);
    if (late) {
        CHECK(gfx_metal_active() && gfx_metal_failure_count() == initial);
        CHECK(gfx_metal_failure_code() == K_GFX_NATIVE_FAILURE_NONE);
    } else if (error) {
        CHECK(!gfx_metal_active() && gfx_metal_failure_count() == initial + 1);
        CHECK(gfx_metal_failure_code() == K_GFX_NATIVE_FAILURE_DEVICE_LOST);
        CHECK(gfx_metal_fence_wait(K_GFX_QUEUE_GRAPHICS, 1) == -3);
        CHECK(!gfx_metal_resource_info(old, 1) && !gfx_metal_texture_create(8, 8, owner));
        CHECK(!gfx_metal_resource_release(old, owner));
        CHECK(!gfx_metal_heap_release(heap));
        CHECK(!gfx_metal_pipeline_release(pipeline, owner));
        CHECK(!gfx_metal_sampler_release(sampler, owner));
        CHECK(gfx_metal_owner_release(owner) < 0);
        CHECK(gfx_metal_recover(65, 63));
        CHECK(gfx_metal_owner_acquire(owner) == 1);
    } else {
        CHECK(gfx_metal_fence_wait(K_GFX_QUEUE_GRAPHICS, 1) == 1);
        CHECK(verify_pixels(old) && gfx_metal_resource_release(old, owner));
    }
    uint32_t target = gfx_metal_texture_create(65, 63, owner);
    CHECK(target && target != old && !gfx_metal_resource_release(old, owner));
    int64_t serial = gfx_metal_next_serial();
    CHECK(serial == (late || error ? 1 : 2));
    CHECK(gfx_metal_command_begin(K_GFX_QUEUE_GRAPHICS, serial - 1, serial, owner) == 1);
    CHECK(record(target));
    CHECK(gfx_metal_fence_wait(K_GFX_QUEUE_GRAPHICS, serial) == 1);
    CHECK(verify_pixels(target));
    CHECK(gfx_metal_resource_release(target, owner));
    CHECK(gfx_metal_owner_release(owner) == 1);
    printf("passed fault=%s serial=%lld pixels=4095 owner_released=1\n", which, (long long)serial);
    return 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc != 2) return 2;
        int ok = exercise(argv[1]);
        if (reservation) [reservation commit];
        reservation = nil;
        gate.signaledValue = 1;
        gate = nil;
        gfx_metal_shutdown();
        return ok && !gfx_metal_active() ? 0 : 1;
    }
}

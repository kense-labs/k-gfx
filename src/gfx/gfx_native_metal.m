/* Adapted for K.
   This adapter owns a complete, isolated Metal command stream. SDL_GPU is
   never handed a native object and native commands never consume an SDL_GPU
   handle. KX selects this stream only after the live probe and scene resource
   setup succeed, otherwise the SDL_GPU path remains active. */

#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include "gfx_native_metal.h"
#include "gfx_native_tokens.h"
#include "gfx_native_indices.h"

#include <stdatomic.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { K_GFX_METAL_MAX_HEAPS = 256, K_GFX_METAL_MAX_RESOURCES = 512 };
static id<MTLDevice> g_device;
static id<MTLCommandQueue> g_queue;
static id<MTLSharedEvent> g_event;
static CAMetalLayer *g_layer;
static id<CAMetalDrawable> g_drawable;
static uint32_t g_drawable_resource;
// Drawable tokens are never slot IDs and never rewind across recovery.
static int g_drawable_slot = -1;
static int64_t g_drawable_owner;
static int g_drawable_presented;
static id<MTLBuffer> g_drawable_capture;

/* One native command buffer can be recording at a time. This mirrors the
   package's main-thread-only SDL_GPU contract and makes mixed submissions
   fail before Metal sees them. */
static id<MTLCommandBuffer> g_command;
static id<MTLCommandBuffer> g_profile_command;
static int64_t g_profile_serial;
static dispatch_group_t g_profile_done;
// Keep one pool per device. The recording lease is distinct from the
// retirement fence so a new unprofiled command cannot free in-flight slots.
static id<MTLCounterSampleBuffer> g_pass_storage;
static id<MTLCounterSampleBuffer> g_pass_buffer;
static uint64_t g_pass_retire;
static dispatch_group_t g_pass_retire_done;
static int g_pass_count;
static int g_pass_kinds[K_GFX_NATIVE_PASS_LIMIT];
static MTLTimestamp g_pass_cpu_start, g_pass_gpu_start, g_pass_gpu_end;
static double g_pass_ns_per_tick;

static void clear_profile(void) {
    g_pass_buffer = nil;
    g_pass_count = 0;
    g_pass_ns_per_tick = 0;
    g_profile_done = nil;
    g_profile_command = nil;
    g_profile_serial = 0;
}
static id<MTLRenderCommandEncoder> g_render_encoder;
static id<MTLComputeCommandEncoder> g_compute_encoder;
static int32_t g_command_queue = -1;
static int64_t g_command_wait_serial;
static int64_t g_command_signal_serial;
static int64_t g_command_owner;
// A command may complete after shutdown. Each device lifetime owns a
// separate counter, retained by its completion blocks. Only the submission
// thread touches the adapter globals, including the diagnostic counters.
@interface KGfxMetalCompletions : NSObject {
@public
    atomic_uint_fast64_t errors;
}
@end
@implementation KGfxMetalCompletions
@end
static KGfxMetalCompletions *g_completions;
static uint64_t g_last_submitted_serial;
static uint64_t g_completed_serial;
static int g_device_lost;

enum { K_GFX_METAL_MAX_PIPELINES = 64 };
static id<MTLHeap> g_heaps[K_GFX_METAL_MAX_HEAPS];
static id<MTLResource> g_resources[K_GFX_METAL_MAX_RESOURCES];
static uint8_t g_resource_kind[K_GFX_METAL_MAX_RESOURCES];
static uint64_t g_render_serial[K_GFX_METAL_MAX_RESOURCES];
static uint64_t saved_render_serial[K_GFX_METAL_MAX_RESOURCES];
static uint8_t g_resource_external[K_GFX_METAL_MAX_RESOURCES];
static int32_t g_resource_width[K_GFX_METAL_MAX_RESOURCES];
static int32_t g_resource_height[K_GFX_METAL_MAX_RESOURCES];
static int32_t g_resource_layers[K_GFX_METAL_MAX_RESOURCES];
static int32_t g_resource_mips[K_GFX_METAL_MAX_RESOURCES];
static uint8_t g_resource_srgb[K_GFX_METAL_MAX_RESOURCES];
static int64_t g_resource_owner[K_GFX_METAL_MAX_RESOURCES];
static uint64_t g_resource_last_serial[K_GFX_METAL_MAX_RESOURCES];
static uint64_t saved_resource_last_serial[K_GFX_METAL_MAX_RESOURCES];
static id<MTLRenderPipelineState> g_depth_pipelines[K_GFX_METAL_MAX_PIPELINES];
static id<MTLRenderPipelineState> g_render_pipelines[K_GFX_METAL_MAX_PIPELINES];
static id<MTLComputePipelineState> g_compute_pipelines[K_GFX_METAL_MAX_PIPELINES];
static id<MTLSamplerState> g_sampler;
static id<MTLDepthStencilState> g_mesh_depth;
static bool g_encoder_has_depth;
static int g_color_target;
// Shared allocations may contain bytes that the caller never initialized.
static native_index_cache g_index_cache[K_GFX_METAL_MAX_RESOURCES];
static uint64_t g_uploaded[K_GFX_METAL_MAX_RESOURCES];
static uint8_t g_layer_ready[K_GFX_METAL_MAX_RESOURCES][256];
enum { K_GFX_METAL_MAX_SAMPLERS = 64 };
static id<MTLSamplerState> g_samplers[K_GFX_METAL_MAX_SAMPLERS];
static int64_t g_sampler_owner[K_GFX_METAL_MAX_SAMPLERS];
static uint64_t g_sampler_last_serial[K_GFX_METAL_MAX_SAMPLERS];
static uint64_t saved_sampler_last_serial[K_GFX_METAL_MAX_SAMPLERS];
static uint8_t g_pipeline_kind[K_GFX_METAL_MAX_PIPELINES];
static int64_t g_pipeline_owner[K_GFX_METAL_MAX_PIPELINES];
static uint64_t g_pipeline_last_serial[K_GFX_METAL_MAX_PIPELINES];
static uint64_t saved_pipeline_last_serial[K_GFX_METAL_MAX_PIPELINES];

static int32_t g_failure_code;
static int64_t g_failure_count;
static int g_fault_submit_consumed;
static int g_fault_fence_timeout_consumed;
static int g_fault_heap_consumed;
static int g_fault_swapchain_consumed;
static int g_fault_device_lost_consumed;

static int fault_once(const char *name, int *consumed) {
    const char *fault = getenv("K_GFX_NATIVE_FAULT");
    if (!fault || strcmp(fault, name) != 0 || *consumed) return 0;
    *consumed = 1;
    return 1;
}

static int fail(int32_t code, int32_t result) {
    g_failure_code = code;
    g_failure_count += 1;
    return result;
}

static void fail_void(int32_t code) {
    g_failure_code = code;
    g_failure_count += 1;
}

static void clear_heaps(void) {
    for (int i = 0; i < K_GFX_METAL_MAX_HEAPS; ++i) g_heaps[i] = nil;
}

static void clear_resources(void) {
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        g_resources[i] = nil;
        g_resource_kind[i] = 0;
        g_resource_external[i] = 0;
        g_resource_width[i] = 0;
        g_resource_height[i] = 0;
        g_resource_layers[i] = 0;
        g_resource_mips[i] = 0;
        g_resource_srgb[i] = 0;
        g_resource_owner[i] = 0;
        g_resource_last_serial[i] = 0;
    }
}

static void clear_samplers(void) {
    for (int i = 0; i < K_GFX_METAL_MAX_SAMPLERS; ++i) {
        g_samplers[i] = nil;
        g_sampler_owner[i] = 0;
        g_sampler_last_serial[i] = 0;
    }
}

static void clear_pipelines(void) {
    for (int i = 0; i < K_GFX_METAL_MAX_PIPELINES; ++i) {
        g_render_pipelines[i] = nil;
        g_depth_pipelines[i] = nil;
        g_compute_pipelines[i] = nil;
        g_pipeline_kind[i] = 0;
        g_pipeline_owner[i] = 0;
        g_pipeline_last_serial[i] = 0;
    }
}

static void clear_drawable(void) {
    g_drawable_capture = nil;
    if (g_drawable_slot >= 0) {
        int idx = g_drawable_slot;
        g_drawable_slot = -1;
        g_resources[idx] = nil;
        g_resource_kind[idx] = 0;
        g_resource_external[idx] = 0;
        g_resource_owner[idx] = 0;
        g_resource_last_serial[idx] = 0;
        g_resource_width[idx] = 0;
        g_resource_height[idx] = 0;
        g_resource_layers[idx] = 0;
        g_resource_mips[idx] = 0;
        g_resource_srgb[idx] = 0;
    }
    g_drawable = nil;
    g_drawable_resource = 0;
    g_drawable_owner = 0;
    g_drawable_presented = 0;
}

static void clear_command_resource_marks(uint64_t serial) {
    if (serial == 0) return;
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        if (g_render_serial[i] == serial) g_render_serial[i] = saved_render_serial[i];
        if (g_resource_last_serial[i] == serial) g_resource_last_serial[i] = saved_resource_last_serial[i];
    }
}

static void clear_command_pipeline_marks(uint64_t serial) {
    if (serial == 0) return;
    for (int i = 0; i < K_GFX_METAL_MAX_PIPELINES; ++i) {
        if (g_pipeline_last_serial[i] == serial) g_pipeline_last_serial[i] = saved_pipeline_last_serial[i];
    }
}

static uint32_t g_resource_tokens[K_GFX_METAL_MAX_RESOURCES];
static uint32_t g_pipeline_tokens[K_GFX_METAL_MAX_PIPELINES];
static uint32_t g_heap_tokens[K_GFX_METAL_MAX_HEAPS];
static uint32_t g_sampler_tokens[K_GFX_METAL_MAX_SAMPLERS];

static int resource_index(uint32_t id) {
    if (!gfx_metal_active()) return -1;
    if (id && id == g_drawable_resource) return g_drawable_slot;
    int i = native_token_index(g_resource_tokens, K_GFX_METAL_MAX_RESOURCES, id);
    return i >= 0 && g_resources[i] && !g_resource_external[i] ? i : -1;
}
static int pipeline_index(uint32_t id) {
    if (!gfx_metal_active()) return -1;
    int i = native_token_index(g_pipeline_tokens, K_GFX_METAL_MAX_PIPELINES, id);
    return i >= 0 && (g_render_pipelines[i] || g_compute_pipelines[i]) ? i : -1;
}
static int heap_index(uint32_t id) {
    if (!gfx_metal_active()) return -1;
    int i = native_token_index(g_heap_tokens, K_GFX_METAL_MAX_HEAPS, id);
    return i >= 0 && g_heaps[i] ? i : -1;
}
static int sampler_index(uint32_t id) {
    if (!gfx_metal_active()) return -1;
    int i = native_token_index(g_sampler_tokens, K_GFX_METAL_MAX_SAMPLERS, id);
    return i >= 0 && g_samplers[i] ? i : -1;
}

#ifdef K_GFX_METAL_E2E
static int g_test_error;
id<MTLCommandBuffer> gfx_metal_test_command(int fail_completion) {
    g_test_error = fail_completion;
    return g_command;
}
#endif

static int device_lost(void) {
    if (g_completions && atomic_load_explicit(&g_completions->errors, memory_order_relaxed)) {
        uint64_t errors = atomic_exchange_explicit(&g_completions->errors, 0, memory_order_relaxed);
        g_device_lost = 1;
        g_failure_code = K_GFX_NATIVE_FAILURE_DEVICE_LOST;
        g_failure_count += (int64_t)errors;
    }
    return g_device_lost;
}

int gfx_metal_init(void) {
    if (gfx_metal_active()) return 1;
    if (g_device) return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, 0);
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, 0);
    id<MTLCommandQueue> queue = [device newCommandQueue];
    id<MTLSharedEvent> event = [device newSharedEvent];
    if (!queue || !event) return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, 0);

    /* A real private heap is part of the initial probe. A device object alone
       is insufficient to advertise native resource ownership. */
    MTLHeapDescriptor *probe_desc = [[MTLHeapDescriptor alloc] init];
    probe_desc.size = 64 * 1024;
    probe_desc.storageMode = MTLStorageModePrivate;
    id<MTLHeap> probe_heap = [device newHeapWithDescriptor:probe_desc];
    if (!probe_heap) return fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);

    // Binding a depth attachment alone leaves Metal depth testing disabled.
    MTLDepthStencilDescriptor *depth_desc = [[MTLDepthStencilDescriptor alloc] init];
    depth_desc.depthCompareFunction = MTLCompareFunctionLessEqual;
    depth_desc.depthWriteEnabled = YES;
    id<MTLDepthStencilState> mesh_depth = [device newDepthStencilStateWithDescriptor:depth_desc];
    if (!mesh_depth) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
    MTLSamplerDescriptor *sampler_desc = [[MTLSamplerDescriptor alloc] init];
    sampler_desc.minFilter = MTLSamplerMinMagFilterLinear;
    sampler_desc.magFilter = MTLSamplerMinMagFilterLinear;
    sampler_desc.sAddressMode = MTLSamplerAddressModeRepeat;
    sampler_desc.tAddressMode = MTLSamplerAddressModeRepeat;
    id<MTLSamplerState> sampler = [device newSamplerStateWithDescriptor:sampler_desc];
    KGfxMetalCompletions *completions = [KGfxMetalCompletions new];
    if (!sampler || !completions) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
    atomic_init(&completions->errors, 0);
    g_completions = completions;
    g_sampler = sampler;
    g_mesh_depth = mesh_depth;
    g_device = device;
    g_queue = queue;
    g_event = event;
    g_device_lost = 0;
    g_last_submitted_serial = 0;
    g_completed_serial = 0;
    clear_heaps();
    clear_resources();
    clear_pipelines();
    clear_samplers();
    clear_drawable();
    return 1;
}

void gfx_metal_shutdown(void) {
    g_pass_storage = nil;
    g_pass_retire_done = nil;
    g_pass_retire = 0;
    clear_profile();
    gfx_metal_command_abort();
    clear_drawable();
    clear_heaps();
    clear_resources();
    clear_pipelines();
    clear_samplers();
    g_render_encoder = nil;
    g_compute_encoder = nil;
    g_command = nil;
    g_event = nil;
    g_sampler = nil;
    g_mesh_depth = nil;
    g_queue = nil;
    g_device = nil;
    g_layer = nil;
    g_command_queue = -1;
    g_command_wait_serial = 0;
    g_command_signal_serial = 0;
    g_command_owner = 0;
    g_completions = nil;
    g_last_submitted_serial = 0;
    g_completed_serial = 0;
    g_device_lost = 0;
}

int gfx_metal_active(void) {
    return g_device && g_queue && g_event && g_completions && !device_lost();
}

int gfx_metal_command_active(void) {
    return g_command || g_render_encoder || g_compute_encoder ? 1 : 0;
}

int64_t gfx_metal_next_serial(void) {
    return (int64_t)(g_last_submitted_serial + 1);
}

int gfx_metal_attach_layer(void *layer, int32_t width, int32_t height) {
    if (!gfx_metal_active() || !layer || gfx_metal_command_active() || g_drawable)
        return fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
    CAMetalLayer *metal_layer = (__bridge CAMetalLayer *)layer;
    metal_layer.device = g_device;
    metal_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    metal_layer.framebufferOnly = NO;
    if (width > 0 && height > 0)
        metal_layer.drawableSize = CGSizeMake((CGFloat)width, (CGFloat)height);
    g_layer = metal_layer;
    return 1;
}

int gfx_metal_swapchain_available(void) {
    return gfx_metal_active() && g_layer != nil ? 1 : 0;
}

int gfx_metal_supports(int32_t operation) {
    if (!gfx_metal_active()) return 0;
    switch (operation) {
        case K_GFX_NATIVE_OP_QUEUE_SUBMIT:
        case K_GFX_NATIVE_OP_FENCE_WAIT:
        case K_GFX_NATIVE_OP_HEAP_ALIAS:
        case K_GFX_NATIVE_OP_COMMAND_BUFFER:
        case K_GFX_NATIVE_OP_RENDER_ENCODER:
        case K_GFX_NATIVE_OP_COMPUTE_ENCODER:
        case K_GFX_NATIVE_OP_RESOURCE_OWNERSHIP:
        case K_GFX_NATIVE_OP_INDEXED_DRAW:
        case K_GFX_NATIVE_OP_TEXTURE_UPLOAD:
        case K_GFX_NATIVE_OP_POST_PROCESS:
        case K_GFX_NATIVE_OP_TEXTURE_ARRAY:
        case K_GFX_NATIVE_OP_TEXTURE_ARRAY_IMAGE:
        case K_GFX_NATIVE_OP_DEPTH_ATTACHMENT:
        case K_GFX_NATIVE_OP_SAMPLER:
            return 1;
        case K_GFX_NATIVE_OP_SWAPCHAIN:
            return g_layer != nil ? 1 : 0;
        default:
            return 0;
    }
}

int32_t gfx_metal_owner_acquire(int64_t owner) {
    if (!gfx_metal_active() || owner <= 0) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_command_owner != 0 && g_command_owner != owner) {
        /* An owner token is a live domain lease. Releasing the last resource
           is separate from changing domains, so a second owner cannot steal
           the lease between commands. */
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    }
    g_command_owner = owner;
    return 1;
}

int32_t gfx_metal_owner_release(int64_t owner) {
    if (!gfx_metal_active() || owner <= 0 || g_command) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_command_owner != owner) return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        if (g_resources[i] && g_resource_owner[i] == owner)
            return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    }
    for (int i = 0; i < K_GFX_METAL_MAX_SAMPLERS; ++i) {
        if (g_samplers[i] && g_sampler_owner[i] == owner)
            return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    }
    for (int i = 0; i < K_GFX_METAL_MAX_PIPELINES; ++i) {
        if ((g_render_pipelines[i] || g_compute_pipelines[i]) && g_pipeline_owner[i] == owner)
            return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    }
    clear_profile();
    g_command_owner = 0;
    return 1;
}

int32_t gfx_metal_command_begin(int32_t queue, int64_t wait_serial,
                                int64_t signal_serial, int64_t owner) {
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_COMMAND_BUFFER))
        return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -1);
    if (queue != K_GFX_QUEUE_GRAPHICS || wait_serial < 0 ||
        (uint64_t)wait_serial > g_last_submitted_serial ||
        (uint64_t)signal_serial <= g_last_submitted_serial || signal_serial <= wait_serial || owner <= 0)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_command || g_render_encoder || g_compute_encoder)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    if (g_command_owner != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_drawable_presented)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    if (g_drawable_resource && g_drawable_owner != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    id<MTLCommandBuffer> command = [g_queue commandBuffer];
    if (!command) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    if (wait_serial > 0) [command encodeWaitForEvent:g_event value:(uint64_t)wait_serial];
    clear_profile();
    // A discarded recording must not retire the preceding submission's bindings.
    memcpy(saved_resource_last_serial, g_resource_last_serial, sizeof saved_resource_last_serial);
    memcpy(saved_render_serial, g_render_serial, sizeof saved_render_serial);
    memcpy(saved_pipeline_last_serial, g_pipeline_last_serial, sizeof saved_pipeline_last_serial);
    memcpy(saved_sampler_last_serial, g_sampler_last_serial, sizeof saved_sampler_last_serial);
    g_command = command;
    g_command_queue = queue;
    g_command_wait_serial = wait_serial;
    g_command_signal_serial = signal_serial;
    if (g_drawable_resource) {
        int drawable_idx = g_drawable_slot;
        g_resource_last_serial[drawable_idx] = (uint64_t)signal_serial;
    }
    return 1;
}

int32_t gfx_metal_profiled_begin(int64_t wait, int64_t signal, int64_t owner) {
    int32_t result = gfx_metal_command_begin(K_GFX_QUEUE_GRAPHICS, wait, signal, owner);
    if (result == 1) {
        // Completion is scoped to this exact command, including across serial
        // reuse after recovery. An aborted command never enters the group.
        g_profile_done = dispatch_group_create();
        g_profile_command = g_command;
        g_profile_serial = signal;
    }
    return result;
}

int32_t gfx_metal_pass_profile_begin(int64_t wait, int64_t signal, int64_t owner) {
    if (!gfx_metal_active() || owner <= 0 || owner != g_command_owner || g_command) return -2;
    if (@available(macOS 11.0, *)) {
        if (g_pass_retire > g_completed_serial ||
            (g_pass_retire_done && dispatch_group_wait(g_pass_retire_done, DISPATCH_TIME_NOW) != 0))
            return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
        if (!g_pass_storage) {
            if (![g_device supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) return -1;
            MTLCounterSampleBufferDescriptor *d = [[MTLCounterSampleBufferDescriptor alloc] init];
            for (id<MTLCounterSet> set in g_device.counterSets) {
                if ([set.name isEqualToString:MTLCommonCounterSetTimestamp]) {
                    d.counterSet = set;
                    break;
                }
            }
            if (!d.counterSet) return -1;
            d.storageMode = MTLStorageModeShared;
            d.sampleCount = 4 * K_GFX_NATIVE_PASS_LIMIT;
            g_pass_storage = [g_device newCounterSampleBufferWithDescriptor:d error:NULL];
            if (!g_pass_storage) return -1;
        }
        int32_t result = gfx_metal_profiled_begin(wait, signal, owner);
        if (result != 1) return result;
        g_pass_buffer = g_pass_storage;
        [g_device sampleTimestamps:&g_pass_cpu_start gpuTimestamp:&g_pass_gpu_start];
        return 1;
    }
    return -1;
}

static int32_t profile_complete(int64_t serial, int64_t owner) {
    if (!gfx_metal_active() || serial <= 0 || serial != g_profile_serial ||
        !g_profile_command || owner <= 0 || owner != g_command_owner)
        return -2;
    // A shared-event signal can precede the final driver timestamp.
    if (g_command || g_completed_serial < (uint64_t)serial) return 0;
    if (dispatch_group_wait(g_profile_done, DISPATCH_TIME_NOW) != 0) return 0;
    MTLCommandBufferStatus status = g_profile_command.status;
    if (status == MTLCommandBufferStatusError) return -3;
    if (status != MTLCommandBufferStatusCompleted) return 0;
    return 1;
}

int32_t gfx_metal_get_gpu_sample(int64_t serial, int64_t owner, k_gfx_native_gpu_sample *out) {
    if (!out) return -2;
    int32_t ready = profile_complete(serial, owner);
    if (ready != 1) return ready;
    double start = g_profile_command.GPUStartTime;
    double end = g_profile_command.GPUEndTime;
    double ns = (end - start) * 1e9;
    uint64_t used = g_device.currentAllocatedSize;
    uint64_t budget = g_device.recommendedMaxWorkingSetSize;
    if (!(start > 0 && ns >= 1 && ns < (double)INT64_MAX) ||
        !used || !budget || used > INT64_MAX || budget > INT64_MAX) {
        fprintf(stderr, "Metal gpu_sample invalid serial=%lld start=%.9f end=%.9f bytes=%llu budget=%llu\n",
                (long long)serial, start, end, (unsigned long long)used, (unsigned long long)budget);
        return -1;
    }
    *out = (k_gfx_native_gpu_sample){serial, (int64_t)ns, (int64_t)used, (int64_t)budget};
    return 1;
}

// Correlate the GPU clock with Metal CPU nanoseconds before and after this command.
// The calibration applies to durations only. Render stages may overlap.
static int64_t pass_duration(uint64_t first, uint64_t last) {
    if (first < g_pass_gpu_start || last > g_pass_gpu_end || last <= first ||
        last == MTLCounterErrorValue || first == MTLCounterErrorValue) return -1;
    double duration = (double)(last - first) * g_pass_ns_per_tick;
    return duration >= 1 && duration < (double)INT64_MAX ? (int64_t)duration : -1;
}

int32_t gfx_metal_get_gpu_pass(int64_t serial, int64_t owner, int32_t index, k_gfx_native_gpu_pass *out) {
    if (!out || !g_pass_buffer || index < 0 || index >= g_pass_count) return -2;
    int32_t ready = profile_complete(serial, owner);
    if (ready != 1) return ready;
    if (@available(macOS 11.0, *)) {
        if (!g_pass_ns_per_tick) {
            MTLTimestamp cpu;
            [g_device sampleTimestamps:&cpu gpuTimestamp:&g_pass_gpu_end];
            if (cpu <= g_pass_cpu_start || g_pass_gpu_end <= g_pass_gpu_start) return -3;
            g_pass_ns_per_tick = (double)(cpu - g_pass_cpu_start) / (double)(g_pass_gpu_end - g_pass_gpu_start);
        }
        int kind = g_pass_kinds[index];
        NSUInteger n = kind == K_GFX_NATIVE_PASS_RENDER ? 4 : 2;
        MTLCounterResultTimestamp ticks[4];
        @autoreleasepool {
            NSData *data = [g_pass_buffer resolveCounterRange:NSMakeRange(4 * index, n)];
            if (data.length != n * sizeof(MTLCounterResultTimestamp)) return -3;
            memcpy(ticks, data.bytes, data.length);
        }
        uint64_t first = ticks[0].timestamp, last = ticks[1].timestamp;
        int64_t vertex = -1, fragment = -1;
        if (kind == K_GFX_NATIVE_PASS_RENDER) {
            vertex = pass_duration(first, last);
            fragment = pass_duration(ticks[2].timestamp, ticks[3].timestamp);
            if (vertex <= 0 || fragment <= 0) return -3;
            first = MIN(first, ticks[2].timestamp);
            last = MAX(last, ticks[3].timestamp);
        }
        int64_t duration = pass_duration(first, last);
        if (duration <= 0) return -3;
        *out = (k_gfx_native_gpu_pass){serial, index, g_pass_count, kind, duration, vertex, fragment};
        return 1;
    }
    return -1;
}

int32_t gfx_metal_render_encoder_begin(uint32_t resource, int64_t owner) {
    return gfx_metal_render_encoder_begin_depth(resource, 0, owner);
}

int32_t gfx_metal_render_encoder_begin_depth(uint32_t resource, uint32_t depth, int64_t owner) {
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_RENDER_ENCODER))
        return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -1);
    if (depth != 0 && !gfx_metal_supports(K_GFX_NATIVE_OP_DEPTH_ATTACHMENT))
        return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -1);
    if (!g_command || g_command_owner != owner || owner <= 0)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_render_encoder || g_compute_encoder)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    int idx = resource_index(resource);
    if (g_drawable_presented && resource == g_drawable_resource)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    if (idx < 0 || g_resource_kind[idx] != K_GFX_NATIVE_RESOURCE_TEXTURE)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[idx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_resource_last_serial[idx] > g_completed_serial &&
        g_resource_last_serial[idx] != (uint64_t)g_command_signal_serial)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);

    int didx = -1;
    if (depth != 0) {
        didx = resource_index(depth);
        if (didx < 0 || g_resource_kind[didx] != K_GFX_NATIVE_RESOURCE_DEPTH_TEXTURE)
            return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
        if (g_resource_owner[didx] != owner)
            return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
        if (g_resource_width[didx] != g_resource_width[idx] ||
            g_resource_height[didx] != g_resource_height[idx])
            return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
        if (g_resource_last_serial[didx] > g_completed_serial &&
            g_resource_last_serial[didx] != (uint64_t)g_command_signal_serial)
            return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    }

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = (id<MTLTexture>)g_resources[idx];
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    if (didx >= 0) {
        pass.depthAttachment.texture = (id<MTLTexture>)g_resources[didx];
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.clearDepth = 1.0;
        pass.depthAttachment.storeAction = MTLStoreActionDontCare;
    }
    if (g_pass_buffer) {
        if (g_pass_count == K_GFX_NATIVE_PASS_LIMIT) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
        if (@available(macOS 11.0, *)) {
            MTLRenderPassSampleBufferAttachmentDescriptor *a = pass.sampleBufferAttachments[0];
            NSUInteger base = g_pass_count * 4;
            a.sampleBuffer = g_pass_buffer;
            a.startOfVertexSampleIndex = base;
            a.endOfVertexSampleIndex = base + 1;
            a.startOfFragmentSampleIndex = base + 2;
            a.endOfFragmentSampleIndex = base + 3;
        }
    }
    id<MTLRenderCommandEncoder> encoder = [g_command renderCommandEncoderWithDescriptor:pass];
    if (!encoder) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    if (g_pass_buffer) g_pass_kinds[g_pass_count++] = K_GFX_NATIVE_PASS_RENDER;
    g_encoder_has_depth = didx >= 0;
    if (g_encoder_has_depth) [encoder setDepthStencilState:g_mesh_depth];
    g_color_target = idx;
    g_render_encoder = encoder;
    g_render_serial[idx] = (uint64_t)g_command_signal_serial;
    g_resource_last_serial[idx] = (uint64_t)g_command_signal_serial;
    if (didx >= 0) g_resource_last_serial[didx] = (uint64_t)g_command_signal_serial;
    return 1;
}

int32_t gfx_metal_compute_encoder_begin(int64_t owner) {
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_COMPUTE_ENCODER))
        return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -1);
    if (!g_command || g_command_owner != owner || owner <= 0)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_render_encoder || g_compute_encoder)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    id<MTLComputeCommandEncoder> encoder = nil;
    if (g_pass_buffer) {
        if (g_pass_count == K_GFX_NATIVE_PASS_LIMIT) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
        if (@available(macOS 11.0, *)) {
            MTLComputePassDescriptor *pass = [MTLComputePassDescriptor computePassDescriptor];
            MTLComputePassSampleBufferAttachmentDescriptor *a = pass.sampleBufferAttachments[0];
            a.sampleBuffer = g_pass_buffer;
            a.startOfEncoderSampleIndex = g_pass_count * 4;
            a.endOfEncoderSampleIndex = g_pass_count * 4 + 1;
            encoder = [g_command computeCommandEncoderWithDescriptor:pass];
            if (encoder) g_pass_kinds[g_pass_count++] = K_GFX_NATIVE_PASS_COMPUTE;
        }
    } else {
        encoder = [g_command computeCommandEncoder];
    }
    if (!encoder) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    g_compute_encoder = encoder;
    return 1;
}

int32_t gfx_metal_encoder_end(void) {
    if (g_render_encoder) {
        [g_render_encoder endEncoding];
        g_render_encoder = nil;
        return 1;
    }
    if (g_compute_encoder) {
        [g_compute_encoder endEncoding];
        g_compute_encoder = nil;
        return 1;
    }
    return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
}

int32_t gfx_metal_command_end(void) {
    if (!g_command) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_render_encoder || g_compute_encoder)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    if (device_lost()) return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -3);
    if (fault_once("submit_once", &g_fault_submit_consumed))
        return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    if (g_drawable && !g_drawable_presented)
        return fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, -2);
    if (g_drawable && g_drawable_presented)
        [g_command presentDrawable:g_drawable];
    [g_command encodeSignalEvent:g_event value:(uint64_t)g_command_signal_serial];
    id<MTLCommandBuffer> command = g_command;
    dispatch_group_t done = g_profile_done;
    if (done) dispatch_group_enter(done);
    if (g_pass_buffer) {
        g_pass_retire = (uint64_t)g_command_signal_serial;
        g_pass_retire_done = done;
    }
#ifdef K_GFX_METAL_E2E
    int test_error = g_test_error;
    g_test_error = 0;
#endif
    KGfxMetalCompletions *completions = g_completions;
    [command addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        MTLCommandBufferStatus status = completed.status;
#ifdef K_GFX_METAL_E2E
        if (test_error) status = MTLCommandBufferStatusError;
#endif
        if (status == MTLCommandBufferStatusError)
            atomic_fetch_add_explicit(&completions->errors, 1, memory_order_relaxed);
        if (done) dispatch_group_leave(done);
    }];
    [command commit];
    g_last_submitted_serial = (uint64_t)g_command_signal_serial;
    g_command = nil;
    g_command_queue = -1;
    g_command_wait_serial = 0;
    g_command_signal_serial = 0;
    if (fault_once("device_lost_once", &g_fault_device_lost_consumed)) {
        g_device_lost = 1;
        g_failure_code = K_GFX_NATIVE_FAILURE_DEVICE_LOST;
        g_failure_count += 1;
    }
    return 1;
}

void gfx_metal_command_abort(void) {
    if (g_command) clear_profile();
    uint64_t aborted_serial = (uint64_t)g_command_signal_serial;
    if (g_render_encoder) [g_render_encoder endEncoding];
    if (g_compute_encoder) [g_compute_encoder endEncoding];
    clear_command_resource_marks(aborted_serial);
    clear_command_pipeline_marks(aborted_serial);
    if (aborted_serial) {
        for (int i = 0; i < K_GFX_METAL_MAX_SAMPLERS; ++i)
            if (g_sampler_last_serial[i] == aborted_serial)
                g_sampler_last_serial[i] = saved_sampler_last_serial[i];
    }
    // A submitted drawable remains owned until the explicit fence and release.
    if (g_drawable_resource && (g_command || !g_drawable_presented)) clear_drawable();
    g_render_encoder = nil;
    g_compute_encoder = nil;
    g_command = nil;
    g_command_queue = -1;
    g_command_wait_serial = 0;
    g_command_signal_serial = 0;
}

int gfx_metal_queue_submit(int32_t queue, int64_t wait_serial, int64_t signal_serial) {
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_QUEUE_SUBMIT))
        return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -1);
    if (queue != K_GFX_QUEUE_GRAPHICS || wait_serial < 0 ||
        (uint64_t)signal_serial <= g_last_submitted_serial || signal_serial <= wait_serial)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    int release_owner = 0;
    if (g_command_owner == 0) {
        int acquired = gfx_metal_owner_acquire(1);
        if (acquired != 1) return acquired;
        release_owner = 1;
    } else if (g_command_owner != 1) {
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    }
    int32_t began = gfx_metal_command_begin(queue, wait_serial, signal_serial, 1);
    if (began != 1) {
        gfx_metal_command_abort();
        if (release_owner) (void)gfx_metal_owner_release(1);
        return began;
    }
    int32_t ended = gfx_metal_command_end();
    if (ended != 1) {
        gfx_metal_command_abort();
        if (release_owner) (void)gfx_metal_owner_release(1);
        return fail(K_GFX_NATIVE_FAILURE_SUBMIT, ended);
    }
    if (release_owner) (void)gfx_metal_owner_release(1);
    return 1;
}

int gfx_metal_fence_wait(int32_t queue, int64_t serial) {
    if (device_lost()) return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -3);
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_FENCE_WAIT))
        return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -1);
    if (queue != K_GFX_QUEUE_GRAPHICS || serial < 0)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if ((uint64_t)serial > g_last_submitted_serial)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (serial > 0 && fault_once("fence_timeout_once", &g_fault_fence_timeout_consumed))
        return fail(K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT, 0);
    if (serial == 0 || g_event.signaledValue >= (uint64_t)serial) {
        if ((uint64_t)serial > g_completed_serial) g_completed_serial = (uint64_t)serial;
        return 1;
    }

    const uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC);
    while (g_event.signaledValue < (uint64_t)serial) {
        if (device_lost()) return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -3);
        if (clock_gettime_nsec_np(CLOCK_MONOTONIC) - start >= 5000000000ULL)
            return fail(K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT, 0);
        [NSThread sleepForTimeInterval:0.0001];
    }
    if (device_lost()) return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -3);
    if ((uint64_t)serial > g_completed_serial) g_completed_serial = (uint64_t)serial;
    return 1;
}

uint32_t gfx_metal_heap_create(int64_t size, int64_t alignment) {
    if (!native_token_available()) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_HEAP_ALIAS)) return 0;
    if (size <= 0 || alignment <= 0 || (alignment & (alignment - 1)) != 0 ||
        (uint64_t)size > (uint64_t)NSUIntegerMax)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    if (fault_once("heap_once", &g_fault_heap_consumed)) {
        fail_void(K_GFX_NATIVE_FAILURE_HEAP_ALLOC);
        return 0;
    }
    MTLHeapDescriptor *desc = [[MTLHeapDescriptor alloc] init];
    desc.size = (NSUInteger)size;
    desc.storageMode = MTLStorageModePrivate;
    desc.cpuCacheMode = MTLCPUCacheModeDefaultCache;
    id<MTLHeap> heap = [g_device newHeapWithDescriptor:desc];
    if (!heap) {
        fail_void(K_GFX_NATIVE_FAILURE_HEAP_ALLOC);
        return 0;
    }
    for (int i = 0; i < K_GFX_METAL_MAX_HEAPS; ++i) {
        if (!g_heaps[i]) {
            g_heaps[i] = heap;
            return native_issue_token(g_heap_tokens, i);
        }
    }
    fail_void(K_GFX_NATIVE_FAILURE_HEAP_ALLOC);
    return 0;
}

uint8_t gfx_metal_heap_release(uint32_t heap) {
    int idx = heap_index(heap);
    if (idx < 0) {
        fail_void(K_GFX_NATIVE_FAILURE_INVALID);
        return 0;
    }
    if (g_command) {
        fail_void(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE);
        return 0;
    }
    g_heaps[idx] = nil;
    return 1;
}

uint32_t gfx_metal_resource_create(int32_t kind, int64_t size, int64_t owner) {
    if (!native_token_available()) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    if (g_command_owner && g_command_owner != owner)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_RESOURCE_OWNERSHIP)) return 0;
    if ((kind != K_GFX_NATIVE_RESOURCE_BUFFER && kind != K_GFX_NATIVE_RESOURCE_TEXTURE &&
         kind != K_GFX_NATIVE_RESOURCE_INDEX_BUFFER && kind != K_GFX_NATIVE_RESOURCE_MATERIAL_BUFFER) ||
        size <= 0 || owner <= 0) {
        fail_void(K_GFX_NATIVE_FAILURE_INVALID);
        return 0;
    }
    int slot = -1;
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        if (!g_resources[i]) { slot = i; break; }
    }
    if (slot < 0) {
        fail_void(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE);
        return 0;
    }
    id<MTLResource> resource = nil;
    if (kind != K_GFX_NATIVE_RESOURCE_TEXTURE) {
        if ((uint64_t)size > (uint64_t)NSUIntegerMax) {
            fail_void(K_GFX_NATIVE_FAILURE_INVALID);
            return 0;
        }
        resource = [g_device newBufferWithLength:(NSUInteger)size options:MTLResourceStorageModeShared];
    } else {
        MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                           width:1 height:1 mipmapped:NO];
        desc.storageMode = MTLStorageModeShared;
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        resource = [g_device newTextureWithDescriptor:desc];
    }
    if (!resource) {
        fail_void(K_GFX_NATIVE_FAILURE_HEAP_ALLOC);
        return 0;
    }
    g_uploaded[slot] = 0;
    if (kind == K_GFX_NATIVE_RESOURCE_INDEX_BUFFER) native_indices_changed(&g_index_cache[slot]);
    g_layer_ready[slot][0] = 0;
    g_resources[slot] = resource;
    g_resource_kind[slot] = (uint8_t)kind;
    g_resource_external[slot] = 0;
    g_resource_owner[slot] = owner;
    g_render_serial[slot] = 0;
    g_resource_last_serial[slot] = 0;
    g_resource_width[slot] = kind == K_GFX_NATIVE_RESOURCE_TEXTURE ? 1 : 0;
    g_resource_height[slot] = kind == K_GFX_NATIVE_RESOURCE_TEXTURE ? 1 : 0;
    g_resource_layers[slot] = kind == K_GFX_NATIVE_RESOURCE_TEXTURE ? 1 : 0;
    g_resource_mips[slot] = kind == K_GFX_NATIVE_RESOURCE_TEXTURE ? 1 : 0;
    g_resource_srgb[slot] = 0;
    return native_issue_token(g_resource_tokens, slot);
}

uint32_t gfx_metal_texture_create(int32_t width, int32_t height, int64_t owner) {
    if (!native_token_available()) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    if (g_command_owner && g_command_owner != owner)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_RESOURCE_OWNERSHIP) ||
        !gfx_metal_supports(K_GFX_NATIVE_OP_TEXTURE_UPLOAD) || width <= 0 || height <= 0 || owner <= 0)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    if ((uint64_t)width * (uint64_t)height > (uint64_t)NSUIntegerMax / 4ULL)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    int slot = -1;
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        if (!g_resources[i]) { slot = i; break; }
    }
    if (slot < 0) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                       width:(NSUInteger)width
                                                                                      height:(NSUInteger)height
                                                                                   mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> texture = [g_device newTextureWithDescriptor:desc];
    if (!texture) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
    g_layer_ready[slot][0] = 0;
    g_resources[slot] = texture;
    g_resource_kind[slot] = K_GFX_NATIVE_RESOURCE_TEXTURE;
    g_resource_external[slot] = 0;
    g_resource_owner[slot] = owner;
    g_render_serial[slot] = 0;
    g_resource_last_serial[slot] = 0;
    g_resource_width[slot] = width;
    g_resource_height[slot] = height;
    g_resource_layers[slot] = 1;
    g_resource_mips[slot] = 1;
    g_resource_srgb[slot] = 0;
    return native_issue_token(g_resource_tokens, slot);
}

static int full_mip_count(int32_t width, int32_t height) {
    int count = 1;
    int size = width > height ? width : height;
    while (size > 1) { size = (size + 1) / 2; count += 1; }
    return count;
}

uint32_t gfx_metal_texture_array_create_ex(int32_t width, int32_t height, int32_t layers,
                                           int32_t mips, int32_t srgb, int64_t owner) {
    if (!native_token_available()) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    if (g_command_owner && g_command_owner != owner)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_RESOURCE_OWNERSHIP) ||
        !gfx_metal_supports(K_GFX_NATIVE_OP_TEXTURE_ARRAY) || width <= 0 || height <= 0 ||
        layers <= 0 || layers > 256 || mips < 0 || mips > 16 || owner <= 0)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    if ((uint64_t)width * (uint64_t)height > (uint64_t)NSUIntegerMax / 4ULL ||
        (uint64_t)layers > (uint64_t)NSUIntegerMax)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    int slot = -1;
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        if (!g_resources[i]) { slot = i; break; }
    }
    if (slot < 0) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    const int mip_count = mips == 0 ? full_mip_count(width, height) : mips;
    if (mip_count < 1 || mip_count > full_mip_count(width, height))
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    const MTLPixelFormat format = srgb ? MTLPixelFormatBGRA8Unorm_sRGB : MTLPixelFormatBGRA8Unorm;
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                       width:(NSUInteger)width
                                                                                      height:(NSUInteger)height
                                                                                   mipmapped:mip_count > 1];
    desc.textureType = MTLTextureType2DArray;
    desc.arrayLength = (NSUInteger)layers;
    desc.mipmapLevelCount = (NSUInteger)mip_count;
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> texture = [g_device newTextureWithDescriptor:desc];
    if (!texture) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
    g_resources[slot] = texture;
    g_resource_kind[slot] = K_GFX_NATIVE_RESOURCE_TEXTURE_ARRAY;
    g_resource_external[slot] = 0;
    g_resource_owner[slot] = owner;
    g_render_serial[slot] = 0;
    g_resource_last_serial[slot] = 0;
    g_resource_width[slot] = width;
    g_resource_height[slot] = height;
    memset(g_layer_ready[slot], 0, sizeof g_layer_ready[slot]);
    g_resource_layers[slot] = layers;
    g_resource_mips[slot] = mip_count;
    g_resource_srgb[slot] = srgb ? 1 : 0;
    return native_issue_token(g_resource_tokens, slot);
}

uint32_t gfx_metal_texture_array_create(int32_t width, int32_t height, int32_t layers, int64_t owner) {
    return gfx_metal_texture_array_create_ex(width, height, layers, 1, 0, owner);
}

uint32_t gfx_metal_texture_array_create_image(k_gfx_bytes data, int32_t layers,
                                              int32_t mips, int32_t srgb, int64_t owner) {
    if (data.len <= 0 || !data.data) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    CFDataRef encoded = CFDataCreate(kCFAllocatorDefault, data.data, (CFIndex)data.len);
    if (!encoded) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
    CGImageSourceRef source = CGImageSourceCreateWithData(encoded, NULL);
    CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, NULL) : NULL;
    if (!image) {
        if (source) CFRelease(source);
        CFRelease(encoded);
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    }
    const int32_t width = (int32_t)CGImageGetWidth(image);
    const int32_t height = (int32_t)CGImageGetHeight(image);
    CGImageRelease(image);
    CFRelease(source);
    CFRelease(encoded);
    return gfx_metal_texture_array_create_ex(width, height, layers, mips, srgb, owner);
}

uint32_t gfx_metal_depth_create(int32_t width, int32_t height, int64_t owner) {
    if (!native_token_available()) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    if (g_command_owner && g_command_owner != owner)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (!gfx_metal_supports(K_GFX_NATIVE_OP_RESOURCE_OWNERSHIP) ||
        !gfx_metal_supports(K_GFX_NATIVE_OP_DEPTH_ATTACHMENT) || width <= 0 || height <= 0 || owner <= 0)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    int slot = -1;
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        if (!g_resources[i]) { slot = i; break; }
    }
    if (slot < 0) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                       width:(NSUInteger)width
                                                                                      height:(NSUInteger)height
                                                                                   mipmapped:NO];
    desc.storageMode = MTLStorageModePrivate;
    desc.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> texture = [g_device newTextureWithDescriptor:desc];
    if (!texture) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
    g_resources[slot] = texture;
    g_resource_kind[slot] = K_GFX_NATIVE_RESOURCE_DEPTH_TEXTURE;
    g_resource_external[slot] = 0;
    g_resource_owner[slot] = owner;
    g_render_serial[slot] = 0;
    g_resource_last_serial[slot] = 0;
    g_resource_width[slot] = width;
    g_resource_height[slot] = height;
    g_resource_layers[slot] = 1;
    g_resource_mips[slot] = 1;
    g_resource_srgb[slot] = 0;
    return native_issue_token(g_resource_tokens, slot);
}

int32_t gfx_metal_resource_use(uint32_t resource, int64_t owner) {
    if (!g_command || owner <= 0 || g_command_owner != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    int idx = resource_index(resource);
    if (idx < 0) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[idx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_resource_last_serial[idx] > g_completed_serial)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    g_resource_last_serial[idx] = (uint64_t)g_command_signal_serial;
    return 1;
}

int32_t gfx_metal_resource_readback(uint32_t resource, k_gfx_bytes data, int64_t owner) {
    int i = resource_index(resource);
    if (!gfx_metal_active() || i < 0 ||
        g_resource_kind[i] != K_GFX_NATIVE_RESOURCE_TEXTURE || !data.data || data.len <= 0)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (owner <= 0 || owner != g_command_owner || owner != g_resource_owner[i])
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_command || !g_render_serial[i] || g_render_serial[i] > g_completed_serial ||
        g_resource_last_serial[i] > g_completed_serial)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    NSUInteger row = (NSUInteger)g_resource_width[i] * 4;
    NSUInteger height = (NSUInteger)g_resource_height[i];
    if ((uint64_t)data.len != row * height)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_external[i]) {
        if (!g_drawable_presented || !g_drawable_capture || !g_drawable_capture.contents)
            return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
        NSUInteger pitch = (row + 255) & ~(NSUInteger)255;
        const uint8_t *source = (const uint8_t *)g_drawable_capture.contents;
        for (NSUInteger y = 0; y < height; ++y)
            memcpy(data.data + y * row, source + y * pitch, row);
    } else {
        id<MTLTexture> texture = (id<MTLTexture>)g_resources[i];
        if (texture.storageMode != MTLStorageModeShared || texture.pixelFormat != MTLPixelFormatBGRA8Unorm)
            return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
        [texture getBytes:data.data bytesPerRow:row
               fromRegion:MTLRegionMake2D(0, 0, texture.width, texture.height) mipmapLevel:0];
    }
    for (int64_t at = 0; at < data.len; at += 4) {
        uint8_t blue = data.data[at];
        data.data[at] = data.data[at + 2];
        data.data[at + 2] = blue;
    }
    return 1;
}

int32_t gfx_metal_resource_upload(uint32_t resource, int64_t offset,
                                  k_gfx_bytes data, int64_t owner) {
    if (!gfx_metal_active() || offset < 0 || data.len < 0 || owner <= 0)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    int idx = resource_index(resource);
    if (idx < 0 || (g_resource_kind[idx] != K_GFX_NATIVE_RESOURCE_BUFFER &&
                    g_resource_kind[idx] != K_GFX_NATIVE_RESOURCE_INDEX_BUFFER &&
                    g_resource_kind[idx] != K_GFX_NATIVE_RESOURCE_MATERIAL_BUFFER))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[idx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_resource_last_serial[idx] > g_completed_serial)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    id<MTLBuffer> buffer = (id<MTLBuffer>)g_resources[idx];
    if (!buffer || (uint64_t)offset > g_uploaded[idx] ||
        (uint64_t)data.len > (uint64_t)buffer.length - (uint64_t)offset)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (!data.len || !data.data)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    memcpy((uint8_t *)buffer.contents + (size_t)offset, data.data, (size_t)data.len);
    uint64_t end = (uint64_t)offset + (uint64_t)data.len;
    if (g_resource_kind[idx] == K_GFX_NATIVE_RESOURCE_INDEX_BUFFER)
        native_indices_changed(&g_index_cache[idx]);
    if (end > g_uploaded[idx]) g_uploaded[idx] = end;
    return 1;
}

int32_t gfx_metal_texture_upload(uint32_t resource, k_gfx_bytes data, int64_t owner) {
    if (!gfx_metal_active() || data.len < 0 || owner <= 0 ||
        !gfx_metal_supports(K_GFX_NATIVE_OP_TEXTURE_UPLOAD))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    int idx = resource_index(resource);
    if (idx < 0 || g_resource_external[idx] || g_resource_kind[idx] != K_GFX_NATIVE_RESOURCE_TEXTURE)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[idx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_resource_last_serial[idx] > g_completed_serial)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    const uint64_t expected = (uint64_t)g_resource_width[idx] * (uint64_t)g_resource_height[idx] * 4ULL;
    if ((uint64_t)data.len != expected || (data.len > 0 && !data.data))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    id<MTLTexture> texture = (id<MTLTexture>)g_resources[idx];
    if (!texture) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    MTLRegion region = MTLRegionMake2D(0, 0, (NSUInteger)g_resource_width[idx],
                                       (NSUInteger)g_resource_height[idx]);
    [texture replaceRegion:region mipmapLevel:0 withBytes:data.data bytesPerRow:(NSUInteger)g_resource_width[idx] * 4U];
    g_layer_ready[idx][0] = 1;
    return 1;
}

int32_t gfx_metal_texture_array_upload(uint32_t resource, int32_t layer,
                                       k_gfx_bytes data, int64_t owner) {
    if (!gfx_metal_active() || data.len < 0 || owner <= 0 ||
        !gfx_metal_supports(K_GFX_NATIVE_OP_TEXTURE_ARRAY))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    int idx = resource_index(resource);
    if (idx < 0 || g_resource_kind[idx] != K_GFX_NATIVE_RESOURCE_TEXTURE_ARRAY ||
        layer < 0 || layer >= g_resource_layers[idx] || g_resource_mips[idx] != 1)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[idx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_resource_last_serial[idx] > g_completed_serial)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    const uint64_t expected = (uint64_t)g_resource_width[idx] * (uint64_t)g_resource_height[idx] * 4ULL;
    if ((uint64_t)data.len != expected || (data.len > 0 && !data.data))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    id<MTLTexture> texture = (id<MTLTexture>)g_resources[idx];
    if (!texture) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    MTLRegion region = MTLRegionMake2D(0, 0, (NSUInteger)g_resource_width[idx],
                                       (NSUInteger)g_resource_height[idx]);
    [texture replaceRegion:region mipmapLevel:0 slice:(NSUInteger)layer
              withBytes:data.data bytesPerRow:(NSUInteger)g_resource_width[idx] * 4U
             bytesPerImage:(NSUInteger)expected];
    g_layer_ready[idx][layer] = 1;
    return 1;
}

int32_t gfx_metal_texture_array_upload_image_ex(uint32_t resource, int32_t layer,
                                                k_gfx_bytes data, int32_t generate_mips,
                                                int64_t owner) {
    if (!gfx_metal_active() || data.len <= 0 || !data.data || owner <= 0 ||
        !gfx_metal_supports(K_GFX_NATIVE_OP_TEXTURE_ARRAY_IMAGE))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    int idx = resource_index(resource);
    if (idx < 0 || g_resource_kind[idx] != K_GFX_NATIVE_RESOURCE_TEXTURE_ARRAY ||
        layer < 0 || layer >= g_resource_layers[idx])
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[idx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (g_resource_last_serial[idx] > g_completed_serial)
        return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, -2);
    if (g_resource_width[idx] <= 0 || g_resource_height[idx] <= 0)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);

    if (g_resource_mips[idx] > 1) {
        if (!generate_mips) return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
        if (g_command) return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    }
    CFDataRef encoded = CFDataCreate(kCFAllocatorDefault, data.data, (CFIndex)data.len);
    if (!encoded) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    CGImageSourceRef source = CGImageSourceCreateWithData(encoded, NULL);
    CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, NULL) : NULL;
    if (!image) {
        if (source) CFRelease(source);
        CFRelease(encoded);
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    }
    const size_t width = (size_t)g_resource_width[idx];
    const size_t height = (size_t)g_resource_height[idx];
    if ((size_t)CGImageGetWidth(image) != width || (size_t)CGImageGetHeight(image) != height) {
        CGImageRelease(image);
        CFRelease(source);
        CFRelease(encoded);
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    }
    const size_t bytes_per_row = width * 4U;
    uint8_t *pixels = (uint8_t *)calloc(height, bytes_per_row);
    if (!pixels) {
        CGImageRelease(image);
        CFRelease(source);
        CFRelease(encoded);
        return fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, -1);
    }
    CGColorSpaceRef color_space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = color_space ? CGBitmapContextCreate(
        pixels, width, height, 8, bytes_per_row, color_space,
        kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little) : NULL;
    if (!context) {
        free(pixels);
        if (color_space) CGColorSpaceRelease(color_space);
        CGImageRelease(image);
        CFRelease(source);
        CFRelease(encoded);
        return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    }
    CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
    CGContextDrawImage(context, CGRectMake(0, 0, (CGFloat)width, (CGFloat)height), image);
    id<MTLTexture> texture = (id<MTLTexture>)g_resources[idx];
    MTLRegion region = MTLRegionMake2D(0, 0, width, height);
    g_layer_ready[idx][layer] = 0;
    [texture replaceRegion:region mipmapLevel:0 slice:(NSUInteger)layer
              withBytes:pixels bytesPerRow:bytes_per_row bytesPerImage:bytes_per_row * height];
    if (generate_mips && g_resource_mips[idx] > 1) {
        id<MTLCommandBuffer> mip_command = [g_queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = mip_command ? [mip_command blitCommandEncoder] : nil;
        if (!blit) {
            CGContextRelease(context);
            CGColorSpaceRelease(color_space);
            free(pixels);
            CGImageRelease(image);
            CFRelease(source);
            CFRelease(encoded);
            return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
        }
        [blit generateMipmapsForTexture:texture];
        [blit endEncoding];
        [mip_command commit];
        [mip_command waitUntilCompleted];
        if (mip_command.status != MTLCommandBufferStatusCompleted) {
            CGContextRelease(context);
            CGColorSpaceRelease(color_space);
            free(pixels);
            CGImageRelease(image);
            CFRelease(source);
            CFRelease(encoded);
            return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
        }
    }
    CGContextRelease(context);
    CGColorSpaceRelease(color_space);
    free(pixels);
    CGImageRelease(image);
    CFRelease(source);
    CFRelease(encoded);
    g_layer_ready[idx][layer] = 1;
    return 1;
}

int32_t gfx_metal_texture_array_upload_image(uint32_t resource, int32_t layer,
                                             k_gfx_bytes data, int64_t owner) {
    return gfx_metal_texture_array_upload_image_ex(resource, layer, data, 1, owner);
}

int32_t gfx_metal_resource_info(uint32_t resource, int32_t field) {
    int idx = resource_index(resource);
    if (idx < 0) return 0;
    if (field == 1) return g_resource_width[idx];
    if (field == 2) return g_resource_height[idx];
    if (field == 3) return g_resource_mips[idx];
    if (field == 4) return g_resource_srgb[idx] ? 1 : 0;
    return 0;
}

uint32_t gfx_metal_pipeline_create(int32_t kind, int64_t owner) {
    if (!native_token_available()) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    if (g_command_owner && g_command_owner != owner)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (!gfx_metal_active() || owner <= 0 ||
        (kind != K_GFX_NATIVE_PIPELINE_TRIANGLE && kind != K_GFX_NATIVE_PIPELINE_COMPUTE_NOOP &&
         kind != K_GFX_NATIVE_PIPELINE_MESH_TEXTURED && kind != K_GFX_NATIVE_PIPELINE_POST))
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    int slot = -1;
    for (int i = 0; i < K_GFX_METAL_MAX_PIPELINES; ++i) {
        if (!g_render_pipelines[i] && !g_compute_pipelines[i]) { slot = i; break; }
    }
    if (slot < 0) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    NSString *source = @"#include <metal_stdlib>\n"
                       "using namespace metal;\n"
                       "struct KxVertex { float4 position; float4 color; };\n"
                       "struct KxOut { float4 position [[position]]; float4 color; };\n"
                       "vertex KxOut kx_native_vertex(const device KxVertex *v [[buffer(0)]], uint i [[vertex_id]]) { KxOut o; o.position = v[i].position; o.color = v[i].color; return o; }\n"
                       "fragment float4 kx_native_fragment(KxOut in [[stage_in]]) { return in.color; }\n"
                       "struct KxMeshVertex { float4 position; float4 color; float2 uv; float2 pad; };\n"
                       "struct KxMeshOut { float4 position [[position]]; float4 color; float2 uv; };\n"
                       "struct KxMaterial { float4 base_color; float4 params; float4 texture_layers0; float4 texture_layers1; };\n"
                       "vertex KxMeshOut kx_mesh_vertex(const device KxMeshVertex *v [[buffer(0)]], uint i [[vertex_id]]) { KxMeshOut o; o.position = v[i].position; o.color = v[i].color; o.uv = v[i].uv; return o; }\n"
                       "fragment float4 kx_mesh_fragment(KxMeshOut in [[stage_in]], texture2d_array<float> tex_srgb [[texture(0)]], texture2d_array<float> tex_linear [[texture(1)]], sampler smp [[sampler(0)]], constant KxMaterial *mat [[buffer(0)]]) { uint base_layer = uint(max(0.0, mat->params.z)); float4 base = tex_srgb.sample(smp, in.uv, base_layer); float3 normal_signal = float3(0.5); float roughness = 0.5; float metallic = 0.0; float ao = 1.0; float3 emissive = float3(0.0); if (mat->texture_layers0.x >= 0.0) { float4 n = tex_linear.sample(smp, in.uv, uint(mat->texture_layers0.x)); normal_signal = n.xyz; } if (mat->texture_layers0.y >= 0.0) { roughness = tex_linear.sample(smp, in.uv, uint(mat->texture_layers0.y)).g; } if (mat->texture_layers0.z >= 0.0) { metallic = tex_linear.sample(smp, in.uv, uint(mat->texture_layers0.z)).b; } if (mat->texture_layers0.w >= 0.0) { ao = tex_linear.sample(smp, in.uv, uint(mat->texture_layers0.w)).r; } if (mat->texture_layers1.x >= 0.0) { emissive = tex_srgb.sample(smp, in.uv, uint(mat->texture_layers1.x)).rgb; } float normal_term = clamp(normal_signal.z, 0.5, 1.0); float material_term = mix(0.65, 1.0, ao) * mix(1.0, 0.8, roughness) * mix(1.0, 1.05, metallic) * normal_term; float3 rgb = base.rgb * in.color.rgb * mat->base_color.rgb * material_term + emissive * mat->base_color.rgb; return float4(rgb, base.a * in.color.a * mat->base_color.a); }\n"
                       "vertex KxMeshOut kx_post_vertex(uint i [[vertex_id]]) { const float4 p[3] = { float4(-1.0,-1.0,0.0,1.0), float4(3.0,-1.0,0.0,1.0), float4(-1.0,3.0,0.0,1.0) }; const float2 uv[3] = { float2(0.0,1.0), float2(2.0,1.0), float2(0.0,-1.0) }; KxMeshOut o; o.position = p[i]; o.color = float4(1.0); o.uv = uv[i]; return o; }\n"
                       "fragment float4 kx_post_fragment(KxMeshOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]], constant KxMaterial *mat [[buffer(0)]]) { float4 c = tex.sample(smp, in.uv); float exposure = exp2(mat->params.x); float bloom = mat->params.y; return float4(c.rgb * exposure + c.rgb * bloom, c.a); }\n"
                       "kernel void kx_native_compute(uint3 gid [[thread_position_in_grid]]) { }\n";
    NSError *error = nil;
    id<MTLLibrary> library = [g_device newLibraryWithSource:source options:nil error:&error];
    if (!library) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
    if (kind == K_GFX_NATIVE_PIPELINE_TRIANGLE || kind == K_GFX_NATIVE_PIPELINE_MESH_TEXTURED ||
        kind == K_GFX_NATIVE_PIPELINE_POST) {
        id<MTLFunction> vertex = [library newFunctionWithName:@"kx_native_vertex"];
        id<MTLFunction> fragment = [library newFunctionWithName:@"kx_native_fragment"];
        if (kind == K_GFX_NATIVE_PIPELINE_MESH_TEXTURED) {
            vertex = [library newFunctionWithName:@"kx_mesh_vertex"];
            fragment = [library newFunctionWithName:@"kx_mesh_fragment"];
        } else if (kind == K_GFX_NATIVE_PIPELINE_POST) {
            vertex = [library newFunctionWithName:@"kx_post_vertex"];
            fragment = [library newFunctionWithName:@"kx_post_fragment"];
        }
        MTLRenderPipelineDescriptor *desc = [[MTLRenderPipelineDescriptor alloc] init];
        desc.vertexFunction = vertex;
        desc.fragmentFunction = fragment;
        desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        id<MTLRenderPipelineState> pipeline = [g_device newRenderPipelineStateWithDescriptor:desc error:&error];
        if (!pipeline) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
        // A Metal PSO must match the pass even when depth writes are off.
        // Publish neither variant if creation of the second one fails.
        if (kind != K_GFX_NATIVE_PIPELINE_POST) {
            desc.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
            id<MTLRenderPipelineState> with_depth =
                [g_device newRenderPipelineStateWithDescriptor:desc error:&error];
            if (!with_depth) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
            g_depth_pipelines[slot] = with_depth;
        }
        g_render_pipelines[slot] = pipeline;
    } else {
        id<MTLFunction> compute = [library newFunctionWithName:@"kx_native_compute"];
        id<MTLComputePipelineState> pipeline = [g_device newComputePipelineStateWithFunction:compute error:&error];
        if (!pipeline) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
        g_compute_pipelines[slot] = pipeline;
    }
    g_pipeline_kind[slot] = (uint8_t)kind;
    g_pipeline_owner[slot] = owner;
    g_pipeline_last_serial[slot] = 0;
    return native_issue_token(g_pipeline_tokens, slot);
}

uint8_t gfx_metal_pipeline_release(uint32_t pipeline, int64_t owner) {
    int idx = pipeline_index(pipeline);
    if (idx < 0 || owner <= 0) {
        fail_void(K_GFX_NATIVE_FAILURE_INVALID);
        return 0;
    }
    if (g_pipeline_owner[idx] != owner) {
        fail_void(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT);
        return 0;
    }
    if (g_command || g_pipeline_last_serial[idx] > g_completed_serial) {
        fail_void(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE);
        return 0;
    }
    g_render_pipelines[idx] = nil;
    g_depth_pipelines[idx] = nil;
    g_compute_pipelines[idx] = nil;
    g_pipeline_kind[idx] = 0;
    g_pipeline_owner[idx] = 0;
    g_pipeline_last_serial[idx] = 0;
    return 1;
}

int32_t gfx_metal_draw(uint32_t pipeline, uint32_t vertex_buffer,
                       int32_t vertex_count, int32_t instance_count, int64_t owner) {
    return gfx_metal_draw_range(pipeline, vertex_buffer, 0, vertex_count, instance_count, owner);
}

int32_t gfx_metal_draw_range(uint32_t pipeline, uint32_t vertex_buffer,
                             int32_t vertex_offset, int32_t vertex_count,
                             int32_t instance_count, int64_t owner) {
    if (!g_render_encoder || owner <= 0 || g_command_owner != owner ||
        vertex_offset < 0 || vertex_count <= 0 || instance_count <= 0)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    int pidx = pipeline_index(pipeline);
    int vidx = resource_index(vertex_buffer);
    if (pidx < 0 || g_pipeline_kind[pidx] != K_GFX_NATIVE_PIPELINE_TRIANGLE ||
        g_pipeline_owner[pidx] != owner || vidx < 0 ||
        g_resource_kind[vidx] != K_GFX_NATIVE_RESOURCE_BUFFER ||
        g_resource_owner[vidx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    id<MTLRenderPipelineState> state = g_encoder_has_depth
        ? g_depth_pipelines[pidx] : g_render_pipelines[pidx];
    id<MTLBuffer> buffer = (id<MTLBuffer>)g_resources[vidx];
    if (!state || !buffer) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    const uint64_t byte_offset = (uint64_t)vertex_offset * 32ULL;
    if (byte_offset > g_uploaded[vidx] ||
        (uint64_t)vertex_count * 32ULL > g_uploaded[vidx] - byte_offset)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    [g_render_encoder setRenderPipelineState:state];
    [g_render_encoder setVertexBuffer:buffer offset:(NSUInteger)byte_offset atIndex:0];
    [g_render_encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0
                         vertexCount:(NSUInteger)vertex_count instanceCount:(NSUInteger)instance_count];
    g_resource_last_serial[vidx] = (uint64_t)g_command_signal_serial;
    g_pipeline_last_serial[pidx] = (uint64_t)g_command_signal_serial;
    return 1;
}

int32_t gfx_metal_draw_indexed_textures(uint32_t pipeline, uint32_t vertex_buffer,
                                        uint32_t index_buffer, int32_t index_offset,
                                        int32_t index_count, uint32_t srgb_texture,
                                        uint32_t linear_texture, uint32_t material,
                                        uint32_t sampler, int32_t material_slot,
                                        int64_t owner) {
    if (!g_render_encoder || owner <= 0 || g_command_owner != owner ||
        index_offset < 0 || index_count <= 0 || material_slot < 0)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    int pidx = pipeline_index(pipeline);
    int vidx = resource_index(vertex_buffer);
    int iidx = resource_index(index_buffer);
    int sidx = resource_index(srgb_texture);
    int lidx = resource_index(linear_texture);
    int midx = resource_index(material);
    if (pidx < 0 || g_pipeline_kind[pidx] != K_GFX_NATIVE_PIPELINE_MESH_TEXTURED ||
        g_pipeline_owner[pidx] != owner || vidx < 0 || iidx < 0 || sidx < 0 || lidx < 0 || midx < 0 ||
        (g_resource_kind[vidx] != K_GFX_NATIVE_RESOURCE_BUFFER) ||
        g_resource_kind[iidx] != K_GFX_NATIVE_RESOURCE_INDEX_BUFFER ||
        g_resource_kind[sidx] != K_GFX_NATIVE_RESOURCE_TEXTURE_ARRAY ||
        g_resource_kind[lidx] != K_GFX_NATIVE_RESOURCE_TEXTURE_ARRAY ||
        g_resource_kind[midx] != K_GFX_NATIVE_RESOURCE_MATERIAL_BUFFER)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[vidx] != owner || g_resource_owner[iidx] != owner ||
        g_resource_owner[sidx] != owner || g_resource_owner[lidx] != owner || g_resource_owner[midx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    int sampler_slot = sampler_index(sampler);
    if (sampler && (sampler_slot < 0 || g_sampler_owner[sampler_slot] != owner))
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    id<MTLRenderPipelineState> state = g_encoder_has_depth
        ? g_depth_pipelines[pidx] : g_render_pipelines[pidx];
    id<MTLBuffer> vertices = (id<MTLBuffer>)g_resources[vidx];
    id<MTLBuffer> indices = (id<MTLBuffer>)g_resources[iidx];
    id<MTLTexture> sampled_srgb = (id<MTLTexture>)g_resources[sidx];
    id<MTLTexture> sampled_linear = (id<MTLTexture>)g_resources[lidx];
    id<MTLBuffer> material_buffer = (id<MTLBuffer>)g_resources[midx];
    id<MTLSamplerState> sampler_state = sampler == 0 ? g_sampler : g_samplers[sampler_slot];
    if (!state || !vertices || !indices || !sampled_srgb || !sampled_linear || !material_buffer || !sampler_state)
        return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    const uint64_t index_bytes = (uint64_t)index_offset * 4ULL;
    const uint64_t material_offset = (uint64_t)material_slot * 64ULL;
    if (material_offset + 64 > g_uploaded[midx] ||
        index_bytes + (uint64_t)index_count * 4 > g_uploaded[iidx])
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    // Mirror KxMaterial in the shader. The optional linear maps occupy
    // words 8..11, while base color and emission use the sRGB array.
    float mat[16];
    memcpy(mat, (const uint8_t *)material_buffer.contents + material_offset, sizeof mat);
    for (int k = 0; k < 6; ++k) {
        float layer = mat[k ? 7 + k : 6];
        if (k && layer == -1) continue;
        int tex = k > 0 && k < 5 ? lidx : sidx;
        if (!(layer >= 0 && layer < g_resource_layers[tex]) || !g_layer_ready[tex][(int)layer])
            return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    }
    if (!native_indices_fit(&g_index_cache[iidx], indices.contents, g_uploaded[iidx],
                            index_offset, index_count, g_uploaded[vidx]))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    [g_render_encoder setRenderPipelineState:state];
    [g_render_encoder setVertexBuffer:vertices offset:0 atIndex:0];
    [g_render_encoder setFragmentTexture:sampled_srgb atIndex:0];
    [g_render_encoder setFragmentTexture:sampled_linear atIndex:1];
    [g_render_encoder setFragmentSamplerState:sampler_state atIndex:0];
    [g_render_encoder setFragmentBuffer:material_buffer offset:(NSUInteger)material_offset atIndex:0];
    [g_render_encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                                 indexCount:(NSUInteger)index_count
                                  indexType:MTLIndexTypeUInt32
                                indexBuffer:indices
                          indexBufferOffset:(NSUInteger)index_bytes];
    g_resource_last_serial[vidx] = (uint64_t)g_command_signal_serial;
    g_resource_last_serial[iidx] = (uint64_t)g_command_signal_serial;
    g_resource_last_serial[sidx] = (uint64_t)g_command_signal_serial;
    g_resource_last_serial[lidx] = (uint64_t)g_command_signal_serial;
    g_resource_last_serial[midx] = (uint64_t)g_command_signal_serial;
    if (sampler != 0) g_sampler_last_serial[sampler_slot] = (uint64_t)g_command_signal_serial;
    g_pipeline_last_serial[pidx] = (uint64_t)g_command_signal_serial;
    return 1;
}

int32_t gfx_metal_draw_indexed(uint32_t pipeline, uint32_t vertex_buffer, uint32_t index_buffer,
                               int32_t index_offset, int32_t index_count, uint32_t texture,
                               uint32_t material, int32_t material_slot, int64_t owner) {
    return gfx_metal_draw_indexed_textures(pipeline, vertex_buffer, index_buffer, index_offset,
                                           index_count, texture, texture, material, 0,
                                           material_slot, owner);
}

int32_t gfx_metal_draw_post(uint32_t pipeline, uint32_t texture, uint32_t material, int64_t owner) {
    if (!g_render_encoder || owner <= 0 || g_command_owner != owner)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    int pidx = pipeline_index(pipeline);
    int tidx = resource_index(texture);
    int midx = resource_index(material);
    if (g_encoder_has_depth || pidx < 0 || g_pipeline_kind[pidx] != K_GFX_NATIVE_PIPELINE_POST ||
        g_pipeline_owner[pidx] != owner || tidx < 0 || midx < 0 ||
        g_resource_kind[tidx] != K_GFX_NATIVE_RESOURCE_TEXTURE ||
        g_resource_kind[midx] != K_GFX_NATIVE_RESOURCE_MATERIAL_BUFFER)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    if (g_resource_owner[tidx] != owner || g_resource_owner[midx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    if (tidx == g_color_target || g_resource_external[tidx] || g_uploaded[midx] < 64 ||
        (!g_layer_ready[tidx][0] && !g_render_serial[tidx]))
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    id<MTLRenderPipelineState> state = g_render_pipelines[pidx];
    id<MTLTexture> sampled = (id<MTLTexture>)g_resources[tidx];
    id<MTLBuffer> material_buffer = (id<MTLBuffer>)g_resources[midx];
    if (!state || !sampled || !material_buffer || !g_sampler)
        return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    [g_render_encoder setRenderPipelineState:state];
    [g_render_encoder setFragmentTexture:sampled atIndex:0];
    [g_render_encoder setFragmentSamplerState:g_sampler atIndex:0];
    [g_render_encoder setFragmentBuffer:material_buffer offset:0 atIndex:0];
    [g_render_encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0
                         vertexCount:3 instanceCount:1];
    g_resource_last_serial[tidx] = (uint64_t)g_command_signal_serial;
    g_resource_last_serial[midx] = (uint64_t)g_command_signal_serial;
    g_pipeline_last_serial[pidx] = (uint64_t)g_command_signal_serial;
    return 1;
}

int32_t gfx_metal_dispatch(uint32_t pipeline, int32_t x, int32_t y, int32_t z, int64_t owner) {
    if (!g_compute_encoder || owner <= 0 || g_command_owner != owner || x <= 0 || y <= 0 || z <= 0)
        return fail(K_GFX_NATIVE_FAILURE_ENCODER_CONFLICT, -2);
    int pidx = pipeline_index(pipeline);
    if (pidx < 0 || g_pipeline_kind[pidx] != K_GFX_NATIVE_PIPELINE_COMPUTE_NOOP ||
        g_pipeline_owner[pidx] != owner)
        return fail(K_GFX_NATIVE_FAILURE_INVALID, -2);
    id<MTLComputePipelineState> state = g_compute_pipelines[pidx];
    if (!state) return fail(K_GFX_NATIVE_FAILURE_SUBMIT, -1);
    [g_compute_encoder setComputePipelineState:state];
    MTLSize grid = MTLSizeMake((NSUInteger)x, (NSUInteger)y, (NSUInteger)z);
    MTLSize threads = MTLSizeMake(1, 1, 1);
    [g_compute_encoder dispatchThreads:grid threadsPerThreadgroup:threads];
    g_pipeline_last_serial[pidx] = (uint64_t)g_command_signal_serial;
    return 1;
}

int gfx_metal_resize_ready(int64_t owner) {
    return gfx_metal_swapchain_available() && owner > 0 && owner == g_command_owner &&
           !g_command && !g_drawable && g_last_submitted_serial <= g_completed_serial;
}

uint32_t gfx_metal_swapchain_acquire(int32_t width, int32_t height, int64_t owner) {
    if (!gfx_metal_swapchain_available())
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
    if (width < 1 || height < 1 || owner <= 0 || g_drawable || g_command)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    if (g_command_owner != owner)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (fault_once("swapchain_once", &g_fault_swapchain_consumed))
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
    if (!native_token_available())
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    g_layer.drawableSize = CGSizeMake((CGFloat)width, (CGFloat)height);
    id<CAMetalDrawable> drawable = [g_layer nextDrawable];
    if (!drawable || drawable.texture.width != (NSUInteger)width ||
        drawable.texture.height != (NSUInteger)height)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
    int slot = -1;
    for (int i = 0; i < K_GFX_METAL_MAX_RESOURCES; ++i) {
        if (!g_resources[i]) { slot = i; break; }
    }
    if (slot < 0) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    g_drawable = drawable;
    g_drawable_slot = slot;
    (void)native_issue_token(&g_drawable_resource, 0);
    g_drawable_owner = owner;
    g_drawable_presented = 0;
    g_resources[slot] = drawable.texture;
    g_resource_kind[slot] = K_GFX_NATIVE_RESOURCE_TEXTURE;
    g_resource_external[slot] = 1;
    g_resource_owner[slot] = owner;
    g_render_serial[slot] = 0;
    g_resource_last_serial[slot] = 0;
    g_resource_width[slot] = width;
    g_resource_height[slot] = height;
    g_resource_mips[slot] = 1;
    g_resource_srgb[slot] = 0;
    return g_drawable_resource;
}

static uint8_t present_drawable(uint32_t resource, int64_t owner, int capture) {
    if (!g_drawable || resource == 0 || resource != g_drawable_resource ||
        owner <= 0 || owner != g_drawable_owner || !g_command)
        return (uint8_t)fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
    if (g_render_encoder || g_compute_encoder || g_drawable_presented)
        return (uint8_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    if (capture) {
        if (!gfx_metal_active() || g_drawable_slot < 0 || owner != g_command_owner ||
            g_render_serial[g_drawable_slot] != (uint64_t)g_command_signal_serial)
            return (uint8_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
        id<MTLTexture> src = g_drawable.texture;
        if (src.pixelFormat != MTLPixelFormatBGRA8Unorm || src.framebufferOnly)
            return (uint8_t)fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
        NSUInteger pitch = (src.width * 4 + 255) & ~(NSUInteger)255;
        id<MTLBuffer> dst = [g_device newBufferWithLength:pitch * src.height
                                                 options:MTLResourceStorageModeShared];
        if (!dst) return (uint8_t)fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
        id<MTLBlitCommandEncoder> blit = [g_command blitCommandEncoder];
        if (!blit) return (uint8_t)fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
        [blit copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                  sourceSize:MTLSizeMake(src.width, src.height, 1)
                    toBuffer:dst destinationOffset:0 destinationBytesPerRow:pitch
       destinationBytesPerImage:pitch * src.height];
        [blit endEncoding];
        g_drawable_capture = dst;
    }
    g_drawable_presented = 1;
    return 1;
}

uint8_t gfx_metal_swapchain_present(uint32_t resource, int64_t owner) {
    return present_drawable(resource, owner, 0);
}

uint8_t gfx_metal_swapchain_present_capture(uint32_t resource, int64_t owner) {
    return present_drawable(resource, owner, 1);
}

uint8_t gfx_metal_resource_release(uint32_t resource, int64_t owner) {
    int idx = resource_index(resource);
    if (idx < 0 || owner <= 0) {
        fail_void(K_GFX_NATIVE_FAILURE_INVALID);
        return 0;
    }
    if (g_command || g_resource_owner[idx] != owner) {
        fail_void(g_command ? K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE : K_GFX_NATIVE_FAILURE_OWNER_CONFLICT);
        return 0;
    }
    if (g_resource_last_serial[idx] > g_completed_serial) {
        fail_void(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE);
        return 0;
    }
    if (g_resource_external[idx]) {
        if (resource != g_drawable_resource || !g_drawable_presented)
            return (uint8_t)fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
        clear_drawable();
        return 1;
    }
    g_resources[idx] = nil;
    g_resource_kind[idx] = 0;
    g_resource_external[idx] = 0;
    g_resource_owner[idx] = 0;
    g_resource_last_serial[idx] = 0;
    g_resource_width[idx] = 0;
    g_resource_height[idx] = 0;
    g_resource_layers[idx] = 0;
    g_resource_mips[idx] = 0;
    g_resource_srgb[idx] = 0;
    return 1;
}

static MTLSamplerAddressMode sampler_address_mode(int32_t mode) {
    if (mode == 1) return MTLSamplerAddressModeMirrorRepeat;
    if (mode == 2) return MTLSamplerAddressModeClampToEdge;
    return MTLSamplerAddressModeRepeat;
}

uint32_t gfx_metal_sampler_create(int32_t min_filter, int32_t mag_filter,
                                  int32_t mip_filter, int32_t wrap_u, int32_t wrap_v,
                                  float max_anisotropy, int64_t owner) {
    if (!native_token_available()) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    if (g_command_owner && g_command_owner != owner)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (!gfx_metal_active() || owner <= 0 || min_filter < 0 || min_filter > 1 ||
        mag_filter < 0 || mag_filter > 1 || mip_filter < 0 || mip_filter > 1 ||
        wrap_u < 0 || wrap_u > 2 || wrap_v < 0 || wrap_v > 2)
        return (uint32_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    int slot = -1;
    for (int i = 0; i < K_GFX_METAL_MAX_SAMPLERS; ++i) {
        if (!g_samplers[i]) { slot = i; break; }
    }
    if (slot < 0) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    MTLSamplerDescriptor *desc = [[MTLSamplerDescriptor alloc] init];
    desc.minFilter = min_filter == 0 ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
    desc.magFilter = mag_filter == 0 ? MTLSamplerMinMagFilterNearest : MTLSamplerMinMagFilterLinear;
    desc.mipFilter = mip_filter == 0 ? MTLSamplerMipFilterNearest : MTLSamplerMipFilterLinear;
    desc.sAddressMode = sampler_address_mode(wrap_u);
    desc.tAddressMode = sampler_address_mode(wrap_v);
    desc.maxAnisotropy = (NSUInteger)(max_anisotropy > 1.0f ? max_anisotropy : 1.0f);
    id<MTLSamplerState> sampler = [g_device newSamplerStateWithDescriptor:desc];
    if (!sampler) return (uint32_t)fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
    g_samplers[slot] = sampler;
    g_sampler_owner[slot] = owner;
    g_sampler_last_serial[slot] = 0;
    return native_issue_token(g_sampler_tokens, slot);
}

uint8_t gfx_metal_sampler_release(uint32_t sampler, int64_t owner) {
    int idx = sampler_index(sampler);
    if (idx < 0 || owner <= 0)
        return (uint8_t)fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
    if (g_sampler_owner[idx] != owner)
        return (uint8_t)fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, 0);
    if (g_command || g_sampler_last_serial[idx] > g_completed_serial)
        return (uint8_t)fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0);
    g_samplers[idx] = nil;
    g_sampler_owner[idx] = 0;
    g_sampler_last_serial[idx] = 0;
    return 1;
}

int32_t gfx_metal_failure_code(void) {
    (void)device_lost();
    return g_failure_code;
}

int64_t gfx_metal_failure_count(void) {
    (void)device_lost();
    return g_failure_count;
}

void gfx_metal_failure_clear(void) {
    (void)device_lost();
    g_failure_code = K_GFX_NATIVE_FAILURE_NONE;
}

void gfx_metal_record_failure(int32_t code) {
    fail_void(code);
}

uint8_t gfx_metal_descriptor_table_release(uint32_t table) {
    (void)table;
    /* Metal's descriptor model is argument-buffer based and this adapter does
       not advertise bindless tables.  Keep the operation fail-closed. */
    return 0;
}

uint8_t gfx_metal_recover(int32_t width, int32_t height) {
    CAMetalLayer *layer = g_layer;
    gfx_metal_shutdown();
    if (!gfx_metal_init()) return 0;
    if (!layer) return 1;
    if (gfx_metal_attach_layer((__bridge void *)layer, width, height)) return 1;
    gfx_metal_shutdown();
    return 0;
}

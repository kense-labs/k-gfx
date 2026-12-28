// Main-thread Linux Vulkan adapter. No SDL_GPU object crosses this boundary.
#include "gfx_native_vulkan.h"
#include "interleave_spv.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

typedef struct {
    VkQueue queue;
    uint32_t family, index;
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkSemaphore timeline;
    uint64_t submitted, retired;
} Stream;

typedef struct {
    uint32_t id;
    VkBuffer buffer, alias;
    VkDeviceMemory memory;
    void *mapped;
    uint64_t size, valid;
    int kind;
} Buffer;

typedef struct {
    VkInstance instance;
    VkPhysicalDevice gpu;
    VkPhysicalDeviceProperties props;
    VkDevice device;
    Stream streams[2], *recording;
    int published, lost, async, encoder, dispatched;
    uint64_t wait, signal;
    int64_t owner;
    Buffer buffers[16], heap, *output;
    uint32_t words, table, pipeline;
    VkDescriptorPool pool;
    VkDescriptorSetLayout layout;
    VkDescriptorSet set;
    VkPipelineLayout pipeline_layout;
    VkPipeline kernel;
} Adapter;

static Adapter v;
#ifdef K_GFX_VULKAN_FRAME
#include "vulkan/frame_state.h"
#endif
// IDs never wrap or restart on device recovery.
static uint32_t counter;
static int32_t last_error;
static int64_t failures;
static int fail(int code, int result) {
    last_error = code;
    if (failures < INT64_MAX)
        ++failures;
    return result;
}
static int invalid(void) { return fail(K_GFX_NATIVE_FAILURE_INVALID, -2); }
static int busy(void) { return fail(K_GFX_NATIVE_FAILURE_RESOURCE_IN_USE, 0); }
static int check(VkResult r, int code) {
    if (r == VK_SUCCESS)
        return 1;
    if (r == VK_ERROR_DEVICE_LOST) {
        v.lost = 1;
        code = K_GFX_NATIVE_FAILURE_DEVICE_LOST;
    }
    fprintf(stderr, "Vulkan failure=%d VkResult=%d\n", code, r);
    return fail(code, 0);
}
#define OK(call) check((call), K_GFX_NATIVE_FAILURE_SUBMIT)
#ifdef K_GFX_VULKAN_E2E
static int inject(const char *name) {
    static int used;
#ifdef K_GFX_VULKAN_FRAME
    if (frame.window && !v.published && strcmp(name, "pixel_once"))
        return 0;
#endif
    const char *fault = getenv("K_GFX_NATIVE_FAULT");
    if (!used && fault && !strcmp(name, fault)) {
        used = 1;
        return 1;
    }
    return 0;
}
#else
#define inject(name) 0
#endif
int32_t gfx_vk_failure_code(void) { return last_error; }
int64_t gfx_vk_failure_count(void) { return failures; }
void gfx_vk_failure_clear(void) { last_error = 0; }
void gfx_vk_record_failure(int code) { fail(code, 0); }
int gfx_vk_active(void) { return v.published && !v.lost; }
int gfx_vk_async(void) { return gfx_vk_active() && v.async; }
int gfx_vk_supports(int op) {
    if (!gfx_vk_active())
        return 0;
#ifdef K_GFX_VULKAN_FRAME
    if (frame.verified && op >= K_GFX_NATIVE_OP_RENDER_ENCODER && op <= K_GFX_NATIVE_OP_SAMPLER)
        return 1;
#endif
    switch (op) {
    case K_GFX_NATIVE_OP_QUEUE_SUBMIT:
    case K_GFX_NATIVE_OP_FENCE_WAIT:
    case K_GFX_NATIVE_OP_COMMAND_BUFFER:
    case K_GFX_NATIVE_OP_COMPUTE_ENCODER:
    case K_GFX_NATIVE_OP_DESCRIPTOR_TABLE:
    case K_GFX_NATIVE_OP_RESOURCE_OWNERSHIP:
    case K_GFX_NATIVE_OP_HEAP_ALIAS:
        return 1;
    default:
        return 0;
    }
}
static int ready(void) { return v.device && !v.lost; }
static int owns(int64_t owner) { return ready() && owner > 0 && v.owner == owner; }
static int idle(void) {
    return !v.recording && v.streams[0].submitted == v.streams[0].retired &&
           v.streams[1].submitted == v.streams[1].retired;
}
static Stream *stream(int q) { return ready() && (q == 0 || (q == 1 && v.async)) ? &v.streams[q] : NULL; }
int64_t gfx_vk_next_serial(void) {
    return gfx_vk_active() && v.streams[0].submitted < INT64_MAX ? (int64_t)v.streams[0].submitted + 1 : 0;
}
int32_t gfx_vk_owner_acquire(int64_t owner) {
    if (!ready() || owner <= 0)
        return invalid();
    if (v.owner && owner != v.owner)
        return fail(K_GFX_NATIVE_FAILURE_OWNER_CONFLICT, -2);
    v.owner = owner;
    return 1;
}
int32_t gfx_vk_owner_release(int64_t owner) {
    if (!owns(owner))
        return invalid();
#ifdef K_GFX_VULKAN_FRAME
    if (frame_busy())
        return busy();
#endif
    if (!idle() || v.table || v.pipeline || v.heap.id)
        return busy();
    for (size_t i = 0; i < 16; ++i)
        if (v.buffers[i].id)
            return busy();
    v.owner = 0;
    return 1;
}

static void destroy_buffer(Buffer *b) {
    if (b->mapped)
        vkUnmapMemory(v.device, b->memory);
    vkDestroyBuffer(v.device, b->alias, NULL);
    vkDestroyBuffer(v.device, b->buffer, NULL);
    vkFreeMemory(v.device, b->memory, NULL);
    *b = (Buffer){0};
}
static uint32_t allocate(Buffer *b, int64_t size, int64_t alignment, int alias) {
    if (!ready() || !idle() || b->id || size <= 0 || (uint64_t)size > v.props.limits.maxStorageBufferRange ||
        alignment <= 0 || (alignment & (alignment - 1)) || alignment > 65536 || counter == UINT32_MAX)
        return 0;
    if (inject("heap_once"))
        return fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
    uint32_t families[] = {v.streams[0].family, v.streams[1].family};
    VkBufferCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                             .size = size,
                             .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    if (v.async && families[0] != families[1]) {
        ci.sharingMode = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = 2;
        ci.pQueueFamilyIndices = families;
    }
    if (!check(vkCreateBuffer(v.device, &ci, NULL, &b->buffer), K_GFX_NATIVE_FAILURE_HEAP_ALLOC))
        goto bad;
    if (alias && !check(vkCreateBuffer(v.device, &ci, NULL, &b->alias), K_GFX_NATIVE_FAILURE_HEAP_ALLOC))
        goto bad;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(v.device, b->buffer, &req);
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(v.gpu, &mem);
    VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t i;
    for (i = 0; i < mem.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == mem.memoryTypeCount) {
        fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
        goto bad;
    }
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = i};
    if (!check(vkAllocateMemory(v.device, &ai, NULL, &b->memory), K_GFX_NATIVE_FAILURE_HEAP_ALLOC) ||
        !OK(vkBindBufferMemory(v.device, b->buffer, b->memory, 0)) ||
        (alias && !OK(vkBindBufferMemory(v.device, b->alias, b->memory, 0))) ||
        !OK(vkMapMemory(v.device, b->memory, 0, size, 0, &b->mapped)))
        goto bad;
    b->size = size;
    return b->id = ++counter;
bad:
    destroy_buffer(b);
    return 0;
}
uint32_t gfx_vk_heap_create(int64_t size, int64_t alignment) { return allocate(&v.heap, size, alignment, 1); }
uint8_t gfx_vk_heap_release(uint32_t id) {
    if (!ready() || !id || id != v.heap.id)
        return 0;
    if (!idle())
        return busy();
    destroy_buffer(&v.heap);
    return 1;
}
static Buffer *lookup(uint32_t id, int64_t owner) {
    if (!id || !owns(owner))
        return NULL;
    for (size_t i = 0; i < 16; i++)
        if (v.buffers[i].id == id)
            return &v.buffers[i];
    return NULL;
}
uint32_t gfx_vk_resource_create(int kind, int64_t size, int64_t owner) {
    if (!owns(owner))
        return 0;
#ifdef K_GFX_VULKAN_FRAME
    if (!frame.surface ||
        (kind != K_GFX_NATIVE_RESOURCE_INDEX_BUFFER && kind != K_GFX_NATIVE_RESOURCE_MATERIAL_BUFFER))
#endif
        if (kind != K_GFX_NATIVE_RESOURCE_BUFFER)
            return 0;
    for (size_t i = 0; i < 16; i++)
        if (!v.buffers[i].id) {
            uint32_t id = allocate(&v.buffers[i], size, 4, 0);
            if (id)
                v.buffers[i].kind = kind;
            return id;
        }
    return 0;
}
uint8_t gfx_vk_resource_release(uint32_t id, int64_t owner) {
    Buffer *b = lookup(id, owner);
#ifdef K_GFX_VULKAN_FRAME
    if (!b)
        return frame_release(id, owner);
#endif
    if (!b)
        return 0;
    if (!idle())
        return busy();
    destroy_buffer(b);
    return 1;
}
int32_t gfx_vk_resource_upload(uint32_t id, int64_t offset, k_gfx_bytes data, int64_t owner) {
    Buffer *b = lookup(id, owner);
    if (!b || !idle() || !data.data || data.len <= 0 || offset < 0 || (uint64_t)offset > b->valid ||
        (uint64_t)data.len > b->size - (uint64_t)offset)
        return invalid();
    memcpy((uint8_t *)b->mapped + offset, data.data, data.len);
    if ((uint64_t)(offset + data.len) > b->valid)
        b->valid = offset + data.len;
    return 1;
}
int32_t gfx_vk_resource_readback(uint32_t id, k_gfx_bytes data, int64_t owner) {
    Buffer *b = lookup(id, owner);
    if (!b || !idle() || !data.data || data.len <= 0 || (uint64_t)data.len > b->valid)
        return invalid();
    memcpy(data.data, b->mapped, data.len);
    return 1;
}
int32_t gfx_vk_resource_use(uint32_t id, int64_t owner) {
    return v.encoder == 1 && lookup(id, owner) ? 1 : invalid();
}

uint32_t gfx_vk_descriptor_table_create(int capacity) {
    if (!ready() || !idle() || v.table || capacity < 3 || capacity > 4096 || counter == UINT32_MAX)
        return 0;
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, capacity};
    VkDescriptorPoolCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                     .maxSets = 1,
                                     .poolSizeCount = 1,
                                     .pPoolSizes = &size};
    if (!OK(vkCreateDescriptorPool(v.device, &ci, NULL, &v.pool)))
        return 0;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool = v.pool,
                                      .descriptorSetCount = 1,
                                      .pSetLayouts = &v.layout};
    if (!OK(vkAllocateDescriptorSets(v.device, &ai, &v.set))) {
        vkDestroyDescriptorPool(v.device, v.pool, NULL);
        v.pool = VK_NULL_HANDLE;
        return 0;
    }
    return v.table = ++counter;
}
uint8_t gfx_vk_descriptor_table_release(uint32_t id) {
    if (!ready() || !id || id != v.table)
        return 0;
    if (!idle())
        return busy();
    vkDestroyDescriptorPool(v.device, v.pool, NULL);
    v.pool = VK_NULL_HANDLE;
    v.set = VK_NULL_HANDLE;
    v.table = 0;
    return 1;
}
uint32_t gfx_vk_pipeline_create(int kind, int64_t owner) {
#ifdef K_GFX_VULKAN_FRAME
    if (kind >= 1 && kind <= 4 && owns(owner) && idle() && frame.pipelines[kind][0] && !frame.leases[kind] &&
        counter < UINT32_MAX)
        return frame.leases[kind] = ++counter;
#endif
    if (!owns(owner) || !idle() || v.pipeline || kind != K_GFX_NATIVE_PIPELINE_INTERLEAVE ||
        counter == UINT32_MAX)
        return 0;
    if (inject("shader_once"))
        return fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                   .codeSize = sizeof interleave_spv,
                                   .pCode = interleave_spv};
    VkShaderModule shader;
    if (!OK(vkCreateShaderModule(v.device, &ci, NULL, &shader)))
        return 0;
    VkComputePipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .layout = v.pipeline_layout,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                .module = shader,
                                                .pName = "main"}};
    int ok = OK(vkCreateComputePipelines(v.device, VK_NULL_HANDLE, 1, &pi, NULL, &v.kernel));
    vkDestroyShaderModule(v.device, shader, NULL);
    if (!ok)
        return 0;
    return v.pipeline = ++counter;
}
uint8_t gfx_vk_pipeline_release(uint32_t id, int64_t owner) {
#ifdef K_GFX_VULKAN_FRAME
    if (owns(owner) && id)
        for (int i = 1; i <= 4; i++)
            if (frame.leases[i] == id) {
                if (!idle())
                    return busy();
                frame.leases[i] = 0;
                return 1;
            }
#endif
    if (!owns(owner) || !id || id != v.pipeline)
        return 0;
    if (!idle())
        return busy();
    vkDestroyPipeline(v.device, v.kernel, NULL);
    v.kernel = VK_NULL_HANDLE;
    v.pipeline = 0;
    return 1;
}

int gfx_vk_command_active(void) { return v.recording != NULL; }
static int begin(int queue, int64_t wait, int64_t signal) {
    Stream *s = stream(queue);
    // One outstanding batch across both families. A host wait retires the pool and descriptors.
    if (!s || !idle() || wait < 0 || (uint64_t)wait > s->submitted || signal <= wait ||
        (uint64_t)signal != s->submitted + 1)
        return invalid();
#ifdef K_GFX_VULKAN_FRAME
    if (frame.drawable && (queue || frame.submitted))
        return invalid();
    if (!frame_prepare())
        return -3;
#endif
    if (!OK(vkResetCommandPool(v.device, s->pool, 0)))
        return -3;
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (!OK(vkBeginCommandBuffer(s->cmd, &bi)))
        return -3;
    v.recording = s;
    v.wait = wait;
    v.signal = signal;
    return 1;
}
int32_t gfx_vk_command_begin(int q, int64_t wait, int64_t signal, int64_t owner) {
    return owns(owner) ? begin(q, wait, signal) : invalid();
}
void gfx_vk_command_abort(void) {
#ifdef K_GFX_VULKAN_FRAME
    frame_cancel();
#endif
    v.recording = NULL;
    v.encoder = 0;
    v.output = NULL;
    v.dispatched = 0;
    v.words = 0;
}
int32_t gfx_vk_compute_encoder_begin(int64_t owner) {
#ifdef K_GFX_VULKAN_FRAME
    if (frame.present)
        return invalid();
#endif
    if (!owns(owner) || !v.recording || v.encoder || v.dispatched)
        return invalid();
    v.encoder = 1;
    return 1;
}
static void barrier(VkPipelineStageFlags src, VkAccessFlags from, VkPipelineStageFlags dst,
                    VkAccessFlags to) {
    VkMemoryBarrier m = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = from, .dstAccessMask = to};
    vkCmdPipelineBarrier(v.recording->cmd, src, dst, 0, 1, &m, 0, NULL, 0, NULL);
}
int32_t gfx_vk_bind_interleave(uint32_t left, uint32_t right, uint32_t output, int64_t owner) {
    Buffer *a = lookup(left, owner), *b = lookup(right, owner), *out = lookup(output, owner);
    if (v.encoder != 1 || !v.table || v.output || !a || !b || !out || out == a || out == b || !a->valid ||
        a->valid % 4 || a->valid != b->valid || out->size < a->valid * 2)
        return invalid();
    VkDescriptorBufferInfo info[] = {
        {a->buffer, 0, a->valid}, {b->buffer, 0, b->valid}, {out->buffer, 0, a->valid * 2}};
    VkWriteDescriptorSet writes[2] = {0};
    for (uint32_t i = 0; i < 2; i++)
        writes[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                           .dstSet = v.set,
                                           .dstBinding = i,
                                           .descriptorCount = 2 - i,
                                           .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                           .pBufferInfo = &info[i * 2]};
    vkUpdateDescriptorSets(v.device, 2, writes, 0, NULL);
    v.output = out;
    v.words = (uint32_t)(a->valid / 2);
    return 1;
}
int32_t gfx_vk_dispatch(uint32_t id, int x, int y, int z, int64_t owner) {
#ifdef K_GFX_VULKAN_FRAME
    if (id && id == frame.leases[2])
        return frame_dispatch(id, x, y, z, owner);
#endif
    if (!owns(owner) || v.encoder != 1 || v.dispatched || !v.output || !id || id != v.pipeline || x <= 0 ||
        (uint32_t)x != (v.words + 31) / 32 || (uint32_t)x > v.props.limits.maxComputeWorkGroupCount[0] ||
        y != 1 || z != 1)
        return invalid();
    VkCommandBuffer cmd = v.recording->cmd;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v.kernel);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, v.pipeline_layout, 0, 1, &v.set, 0, NULL);
    vkCmdPushConstants(cmd, v.pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &v.words);
    vkCmdDispatch(cmd, x, y, z);
    barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_HOST_READ_BIT);
    v.dispatched = 1;
    return 1;
}
int32_t gfx_vk_encoder_end(void) {
#ifdef K_GFX_VULKAN_FRAME
    if (v.encoder == 2)
        return frame_end_render();
#endif
    if (!v.encoder || (v.output && !v.dispatched))
        return invalid();
    v.encoder = 0;
    return 1;
}
int32_t gfx_vk_command_end(void) {
    Stream *s = v.recording;
    if (!ready() || !s || v.encoder)
        return invalid();
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo timeline = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                              .waitSemaphoreValueCount = 1,
                                              .pWaitSemaphoreValues = &v.wait,
                                              .signalSemaphoreValueCount = 1,
                                              .pSignalSemaphoreValues = &v.signal};
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                           .pNext = &timeline,
                           .waitSemaphoreCount = 1,
                           .pWaitSemaphores = &s->timeline,
                           .pWaitDstStageMask = &stage,
                           .commandBufferCount = 1,
                           .pCommandBuffers = &s->cmd,
                           .signalSemaphoreCount = 1,
                           .pSignalSemaphores = &s->timeline};
    int ok = OK(vkEndCommandBuffer(s->cmd));
    if (ok && inject("submit_once"))
        ok = fail(K_GFX_NATIVE_FAILURE_SUBMIT, 0);
#ifdef K_GFX_VULKAN_FRAME
    if (ok && frame.drawable)
        ok = frame_submit(s, &submit);
    else
#endif
        if (ok)
        ok = OK(vkQueueSubmit(s->queue, 1, &submit, VK_NULL_HANDLE));
    if (ok) {
#ifdef K_GFX_VULKAN_FRAME
        for (int i = 0; i < 32; i++)
            if (frame.resources[i].sampled == 2)
                frame.resources[i].sampled = 1;
#endif
        s->submitted = v.signal;
        if (v.dispatched)
            v.output->valid = (uint64_t)v.words * 4;
    }
    gfx_vk_command_abort();
    return ok ? 1 : (v.lost ? -3 : -2);
}
int32_t gfx_vk_queue_submit(int queue, int64_t wait, int64_t signal) {
    int r = begin(queue, wait, signal);
    return r == 1 ? gfx_vk_command_end() : r;
}
int32_t gfx_vk_fence_wait(int queue, int64_t serial) {
    Stream *s = stream(queue);
    if (!s || serial < 0 || (uint64_t)serial > s->submitted || v.recording)
        return invalid();
    if ((uint64_t)serial <= s->retired)
        return 1;
    uint64_t target = serial;
    VkSemaphoreWaitInfo wi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                              .semaphoreCount = 1,
                              .pSemaphores = &s->timeline,
                              .pValues = &target};
    // Exercise a real unsignalled timeline wait without delaying the test by five seconds.
    uint64_t timeout = 5000000000ull;
    if (inject("fence_timeout_once")) {
        target = s->submitted + 1;
        timeout = 0;
    }
    VkResult r = vkWaitSemaphores(v.device, &wi, timeout);
    if (r == VK_TIMEOUT)
        return fail(K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT, 0);
    if (!OK(r))
        return -3;
    if (inject("device_lost_once")) {
        v.lost = 1;
        return fail(K_GFX_NATIVE_FAILURE_DEVICE_LOST, -3);
    }
    uint64_t actual = 0;
    if (!OK(vkGetSemaphoreCounterValue(v.device, s->timeline, &actual)) || actual < target)
        return -3;
    s->retired = actual;
    return 1;
}

static int choose(VkPhysicalDevice gpu) {
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(gpu, &p);
#ifdef K_GFX_VULKAN_FRAME
    if (frame.window && p.apiVersion < VK_API_VERSION_1_3)
        return 0;
#endif
    if (p.apiVersion < VK_API_VERSION_1_2)
        return 0;
#ifdef K_GFX_TEST_LAVAPIPE
    if (p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
        return 0;
#else
    if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
        return 0;
#endif
    VkPhysicalDeviceVulkan12Features f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f};
#ifdef K_GFX_VULKAN_FRAME
    VkPhysicalDeviceDynamicRenderingFeatures dr = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    if (frame.window)
        f.pNext = &dr;
#endif
    vkGetPhysicalDeviceFeatures2(gpu, &features);
#ifdef K_GFX_VULKAN_FRAME
    if (frame.window && (!dr.dynamicRendering || !features.features.samplerAnisotropy))
        return 0;
#endif
    if (!f.timelineSemaphore || !f.descriptorIndexing || !f.runtimeDescriptorArray ||
        !f.shaderStorageBufferArrayNonUniformIndexing)
        return 0;
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, NULL);
    VkQueueFamilyProperties *families = calloc(count, sizeof *families);
    if (!families)
        return 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families);
    uint32_t graphics = UINT32_MAX, compute = UINT32_MAX;
    for (uint32_t i = 0; i < count; i++) {
        if (!families[i].queueCount || !(families[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
            continue;
        if (!(families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            compute = i;
        else if (graphics == UINT32_MAX) {
#ifdef K_GFX_VULKAN_FRAME
            VkBool32 present = VK_FALSE;
            if (frame.window &&
                (vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, frame.surface, &present) != VK_SUCCESS ||
                 !present))
                continue;
#endif
            graphics = i;
        }
    }
    if (graphics == UINT32_MAX) {
        free(families);
        return 0;
    }
    v.streams[0].family = graphics;
    v.streams[1].family = compute == UINT32_MAX ? graphics : compute;
    v.async = compute != UINT32_MAX || families[graphics].queueCount >= 2;
    v.streams[1].index = compute == UINT32_MAX && v.async;
    free(families);
    v.props = p;
    v.gpu = gpu;
    return 1;
}
static int create_device(void) {
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .pApplicationName = "KX",
                             .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
#ifdef K_GFX_VULKAN_FRAME
    if (frame.window) {
        app.apiVersion = VK_API_VERSION_1_3;
        ci.ppEnabledExtensionNames = SDL_Vulkan_GetInstanceExtensions(&ci.enabledExtensionCount);
        if (!ci.ppEnabledExtensionNames)
            return 0;
    }
#endif
    if (!OK(vkCreateInstance(&ci, NULL, &v.instance)))
        return 0;
#ifdef K_GFX_VULKAN_FRAME
    if (frame.window && !SDL_Vulkan_CreateSurface(frame.window, v.instance, NULL, &frame.surface))
        return 0;
#endif
    uint32_t count = 0;
    if (!OK(vkEnumeratePhysicalDevices(v.instance, &count, NULL)) || !count)
        return 0;
    VkPhysicalDevice *gpus = calloc(count, sizeof *gpus);
    if (!gpus)
        return 0;
    if (OK(vkEnumeratePhysicalDevices(v.instance, &count, gpus)) && !inject("feature_once"))
        for (uint32_t i = 0; i < count; i++)
            if (choose(gpus[i]))
                break;
    free(gpus);
    if (!v.gpu)
        return 0;
    float priorities[] = {1, 1};
    VkDeviceQueueCreateInfo queues[2];
    for (int i = 0; i < 2; i++)
        queues[i] = (VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                              .queueFamilyIndex = v.streams[i].family,
                                              .queueCount = i == 0 ? 1 + v.streams[1].index : 1,
                                              .pQueuePriorities = priorities};
    VkPhysicalDeviceVulkan12Features f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                          .timelineSemaphore = VK_TRUE,
                                          .descriptorIndexing = VK_TRUE,
                                          .runtimeDescriptorArray = VK_TRUE,
                                          .shaderStorageBufferArrayNonUniformIndexing = VK_TRUE};
    VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                             .pNext = &f,
                             .queueCreateInfoCount =
                                 queues[0].queueFamilyIndex == queues[1].queueFamilyIndex ? 1 : 2,
                             .pQueueCreateInfos = queues};
#ifdef K_GFX_VULKAN_FRAME
    VkPhysicalDeviceDynamicRenderingFeatures dr = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, .dynamicRendering = VK_TRUE};
    VkPhysicalDeviceFeatures basic = {.samplerAnisotropy = VK_TRUE};
    const char *extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (frame.window) {
        f.pNext = &dr;
        di.pEnabledFeatures = &basic;
        di.enabledExtensionCount = 1;
        di.ppEnabledExtensionNames = &extension;
    }
#endif
    if (!OK(vkCreateDevice(v.gpu, &di, NULL, &v.device)))
        return 0;
    for (int i = 0; i <= v.async; i++) {
        Stream *s = &v.streams[i];
        vkGetDeviceQueue(v.device, s->family, s->index, &s->queue);
        VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                        .queueFamilyIndex = s->family};
        if (!OK(vkCreateCommandPool(v.device, &pool, NULL, &s->pool)))
            return 0;
        VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                          .commandPool = s->pool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
        VkSemaphoreTypeCreateInfo type = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                          .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
        VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
        if (!OK(vkAllocateCommandBuffers(v.device, &ai, &s->cmd)) ||
            !OK(vkCreateSemaphore(v.device, &sem, NULL, &s->timeline)))
            return 0;
    }
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                              .bindingCount = 2,
                                              .pBindings = bindings};
    if (!OK(vkCreateDescriptorSetLayout(v.device, &layout, NULL, &v.layout)))
        return 0;
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &v.layout,
                                     .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &range};
    return OK(vkCreatePipelineLayout(v.device, &pi, NULL, &v.pipeline_layout));
}

static int probe(void) {
    const int64_t owner = 0x4b58564b;
    if (gfx_vk_owner_acquire(owner) != 1)
        return 0;
    uint32_t h = gfx_vk_heap_create(256, 256);
    uint32_t table = gfx_vk_descriptor_table_create(3);
    uint32_t pipeline = gfx_vk_pipeline_create(K_GFX_NATIVE_PIPELINE_INTERLEAVE, owner);
    uint32_t a = gfx_vk_resource_create(K_GFX_NATIVE_RESOURCE_BUFFER, 16, owner);
    uint32_t b = gfx_vk_resource_create(K_GFX_NATIVE_RESOURCE_BUFFER, 16, owner);
    uint32_t out = gfx_vk_resource_create(K_GFX_NATIVE_RESOURCE_BUFFER, 32, owner);
    if (!h || !table || !pipeline || !a || !b || !out)
        return 0;
    uint32_t right[] = {11, 22, 33, 44}, result[8] = {0};
    if (gfx_vk_resource_upload(b, 0, (k_gfx_bytes){(uint8_t *)right, sizeof right}, owner) != 1)
        return 0;
    for (int q = 0; q <= v.async; q++) {
        if (gfx_vk_command_begin(q, 0, 1, owner) != 1)
            return 0;
        VkCommandBuffer cmd = v.recording->cmd;
        // Write through one VkBuffer and read through its distinct alias at the same memory offset.
        uint32_t pattern = 0x13579b00u + q;
        vkCmdFillBuffer(cmd, v.heap.buffer, 0, 16, pattern);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferCopy copy = {0, 0, 16};
        vkCmdCopyBuffer(cmd, v.heap.alias, lookup(a, owner)->buffer, 1, &copy);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        lookup(a, owner)->valid = 16;
        if (gfx_vk_compute_encoder_begin(owner) != 1 || gfx_vk_bind_interleave(a, b, out, owner) != 1 ||
            gfx_vk_dispatch(pipeline, 1, 1, 1, owner) != 1 || gfx_vk_encoder_end() != 1 ||
            gfx_vk_command_end() != 1 || gfx_vk_fence_wait(q, 1) != 1 ||
            gfx_vk_resource_readback(out, (k_gfx_bytes){(uint8_t *)result, sizeof result}, owner) != 1)
            return 0;
        if (inject("readback_once"))
            result[0] ^= 1;
        for (int i = 0; i < 4; i++)
            if (result[i * 2] != pattern || result[i * 2 + 1] != right[i])
                return fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
#ifdef K_GFX_VULKAN_E2E
        printf("Vulkan device=%s family=%u index=%u timeline=%llu interleaved_bytes=%zu alias=%08x\n",
               v.props.deviceName, v.streams[q].family, v.streams[q].index,
               (unsigned long long)v.streams[q].retired, sizeof result, result[0]);
#endif
    }
    return gfx_vk_resource_release(a, owner) && gfx_vk_resource_release(b, owner) &&
           gfx_vk_resource_release(out, owner) && gfx_vk_pipeline_release(pipeline, owner) &&
           gfx_vk_descriptor_table_release(table) && gfx_vk_heap_release(h) &&
           gfx_vk_owner_release(owner) == 1;
}
#ifdef K_GFX_VULKAN_FRAME
#include "vulkan/frame.inc"
#endif
void gfx_vk_shutdown(void) {
    v.published = 0;
    if (v.device) {
        vkDeviceWaitIdle(v.device);
        for (int i = 0; i < 2; i++) {
            vkDestroyCommandPool(v.device, v.streams[i].pool, NULL);
            vkDestroySemaphore(v.device, v.streams[i].timeline, NULL);
        }
#ifdef K_GFX_VULKAN_FRAME
        frame_destroy();
#endif
        vkDestroyPipeline(v.device, v.kernel, NULL);
        vkDestroyDescriptorPool(v.device, v.pool, NULL);
        vkDestroyPipelineLayout(v.device, v.pipeline_layout, NULL);
        vkDestroyDescriptorSetLayout(v.device, v.layout, NULL);
        destroy_buffer(&v.heap);
        for (int i = 0; i < 16; i++)
            destroy_buffer(&v.buffers[i]);
        vkDestroyDevice(v.device, NULL);
    }
#ifdef K_GFX_VULKAN_FRAME
    if (frame.surface)
        SDL_Vulkan_DestroySurface(v.instance, frame.surface, NULL);
    frame = (Frame){0};
#endif
    if (v.instance)
        vkDestroyInstance(v.instance, NULL);
    v = (Adapter){0};
}
int gfx_vk_init(void) {
    if (gfx_vk_active())
        return 1;
    gfx_vk_shutdown();
    last_error = 0;
    if (!create_device() || !probe()) {
        if (!last_error)
            fail(K_GFX_NATIVE_FAILURE_INVALID, 0);
        fprintf(stderr, "Vulkan native probe rejected code=%d; compute and aliasing unavailable\n",
                last_error);
        gfx_vk_shutdown();
        return 0;
    }
    v.published = 1;
    return 1;
}
uint8_t gfx_vk_recover(int width, int height) {
    if (width < 1 || height < 1 || v.recording)
        return 0;
#ifdef K_GFX_VULKAN_FRAME
    if (frame.window)
        return gfx_vk_init_window(frame.window);
#endif
    gfx_vk_shutdown();
    return gfx_vk_init();
}

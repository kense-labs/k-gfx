/*
 * Direct3D 12 native adapter.
 *
 * This file is compiled only on Windows.  The adapter owns its command queues,
 * allocators, fences, heaps and descriptor heaps.  SDL_GPU never receives an
 * object from this file and a native command stream is never mixed with an SDL
 * command buffer.  The adapter is deliberately conservative: every native
 * capability is reported only after the object was created and used by the
 * live probe in gfx_d3d12_init().
 */

#ifndef _WIN32
#error "gfx_native_d3d12.c is a Windows-only source"
#endif

#define COBJMACROS
#define NOMINMAX
#include <windows.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <d3dcompiler.h>

#include "gfx_native_d3d12.h"
#include "gfx_native_tokens.h"
#include "gfx_native_indices.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define D3D12_MAX_HEAPS 256
#define D3D12_MAX_RESOURCES 1024
#define D3D12_MAX_SAMPLERS 128
#define D3D12_MAX_PIPELINES 64
#define D3D12_MAX_TABLES 64
#define D3D12_QUEUE_COUNT 2
#define D3D12_FRAME_COUNT 2
#define D3D12_TIMEOUT_MS 5000
#define D3D12_ALIGN_64K 65536ULL

#define D3D12_BIND_SRV_COUNT 3U

/* Matches the K constants while keeping this source independent of the K
   compiler. */
enum {
    RESOURCE_BUFFER = 1,
    RESOURCE_TEXTURE = 2,
    RESOURCE_INDEX = 3,
    RESOURCE_MATERIAL = 4,
    RESOURCE_DEPTH = 5,
    RESOURCE_ARRAY = 6
};
enum { INFO_WIDTH = 1, INFO_HEIGHT = 2, INFO_MIPS = 3, INFO_SRGB = 4 };
enum {
    FAILURE_NONE = 0,
    FAILURE_INVALID = 1,
    FAILURE_DEVICE_LOST = 2,
    FAILURE_SUBMIT = 3,
    FAILURE_FENCE_TIMEOUT = 4,
    FAILURE_HEAP_ALLOC = 5,
    FAILURE_OWNER_CONFLICT = 6,
    FAILURE_ENCODER_CONFLICT = 7,
    FAILURE_RESOURCE_IN_USE = 8,
    FAILURE_SWAPCHAIN = 9
};
enum { QUEUE_DIRECT = 0, QUEUE_COMPUTE = 1 };
enum {
    OP_QUEUE_SUBMIT = 1,
    OP_FENCE_WAIT = 2,
    OP_HEAP_ALIAS = 3,
    OP_BINDLESS_TABLE = 4,
    OP_COMMAND_BUFFER = 5,
    OP_RENDER_ENCODER = 6,
    OP_COMPUTE_ENCODER = 7,
    OP_RESOURCE_OWNERSHIP = 8,
    OP_SWAPCHAIN = 9,
    OP_INDEXED_DRAW = 10,
    OP_TEXTURE_UPLOAD = 11,
    OP_POST_PROCESS = 12,
    OP_TEXTURE_ARRAY = 13,
    OP_DEPTH_ATTACHMENT = 14,
    OP_TEXTURE_ARRAY_IMAGE = 15,
    OP_SAMPLER = 16
};

typedef struct {
    ID3D12Resource *resource;
    ID3D12Heap *heap;
    UINT64 allocation_size;
    D3D12_RESOURCE_STATES state;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv;
    D3D12_CPU_DESCRIPTOR_HANDLE srv;
    UINT64 uploaded;
    float *materials;
    uint8_t *indices;
    native_index_cache index_cache;
    uint8_t ready[2048];
    uint8_t saved_ready;
    D3D12_RESOURCE_STATES saved_state;
    int has_rtv, has_dsv, has_srv, external;
    int kind, width, height, layers, mips, srgb;
    int64_t owner;
    uint64_t last_serial;
} d3d12_resource_slot;

typedef struct {
    ID3D12Heap *heap;
    UINT64 size, alignment;
    int64_t owner;
} d3d12_heap_slot;

typedef struct {
    ID3D12DescriptorHeap *heap;
    UINT capacity;
    int64_t owner;
} d3d12_table_slot;

typedef struct {
    ID3D12PipelineState *depth_pso;
    ID3D12PipelineState *pso;
    ID3D12RootSignature *root;
    int kind;
    int64_t owner;
    uint64_t last_serial;
} d3d12_pipeline_slot;

typedef struct {
    ID3D12CommandQueue *queue;
    ID3D12Fence *fence;
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
    uint64_t public_serial, next_serial;
    uint64_t completed_serial;
    // An executed list owns its references even if the subsequent Signal fails.
    uint64_t unfenced_serial;
    HANDLE event;
    uint64_t armed_serial;
} d3d12_queue;

static ID3D12Resource *pending_upload;
static ID3D12Device *g_device;
static IDXGIFactory6 *g_factory;
static IDXGIAdapter3 *g_memory_adapter;
static ID3D12QueryHeap *g_timestamp_heap;
static ID3D12Resource *g_timestamp_readback;
static UINT64 g_timestamp_frequency;
static int64_t g_profile_serial;
static int g_profile_ready;
enum { PROFILE_QUERIES = 2 + 2 * K_GFX_NATIVE_PASS_LIMIT };
static int g_pass_profile;
static int g_pass_count;
static int g_pass_kinds[K_GFX_NATIVE_PASS_LIMIT];
static d3d12_queue g_queues[D3D12_QUEUE_COUNT];
// The alias probe can fail after submission, before any resource slots exist.
static ID3D12Resource *pending_probe_buffer, *pending_probe_alias;
static ID3D12Heap *pending_probe_heap;
static ID3D12DescriptorHeap *g_srv_heap;
static ID3D12DescriptorHeap *g_default_table;
static d3d12_table_slot *g_table;
static UINT g_cursor;
static int g_probing, g_fault_swap;
static int g_target = -1, g_depth;
static int probe_material(void);
static ID3D12DescriptorHeap *g_rtv_heap;
static ID3D12DescriptorHeap *g_dsv_heap;
static ID3D12DescriptorHeap *g_sampler_heap;
static UINT g_srv_increment, g_rtv_increment, g_dsv_increment, g_sampler_increment;

static d3d12_heap_slot g_heaps[D3D12_MAX_HEAPS];
static d3d12_resource_slot g_resources[D3D12_MAX_RESOURCES];
static d3d12_table_slot g_tables[D3D12_MAX_TABLES];
static d3d12_pipeline_slot g_pipelines[D3D12_MAX_PIPELINES];
static uint8_t g_sampler_live[D3D12_MAX_SAMPLERS];
static int64_t g_sampler_owner[D3D12_MAX_SAMPLERS];

static HWND g_hwnd;
static IDXGISwapChain3 *g_swapchain;
static uint32_t g_swap_resources[D3D12_FRAME_COUNT];
static int g_swap_width, g_swap_height;
static int g_swap_available;
static int g_present_pending;
// Keep the DXGI buffer slots private. Issue a fresh public token on every
// acquire, including after an abort or device recovery.
static uint32_t g_drawable_token;
static int g_drawable_submitted;
static ID3D12Resource *g_drawable_capture;
static int64_t g_capture_serial;
static int g_capture_ready;
static int g_drawable_slot = -1;
static int g_active_queue = -1;
static int64_t g_active_owner;
static int64_t g_owner;
static int64_t g_active_wait;
static int64_t g_active_signal;
static int g_encoder_kind;
static int g_probe_ok;
static int g_device_lost;
static int g_fault_submit, g_fault_timeout, g_fault_heap, g_fault_device_lost;
static int g_com_initialized;
#ifdef K_GFX_D3D12_E2E
ID3D12Device *gfx_d3d12_test_device(void) { return g_device; }
ID3D12CommandQueue *gfx_d3d12_test_queue(int queue) { return g_queues[queue].queue; }
static unsigned shader_mask;
static int bad_shader, bad_pixel, fail_registration;
void gfx_d3d12_test_fail_registration(void) { fail_registration = 1; }
#endif
static int32_t g_failure_code;
static int64_t g_failure_count;

static int failure(int32_t code, int result) {
    g_failure_code = code;
    g_failure_count += 1;
    return result;
}
static void failure_void(int32_t code) { (void)failure(code, 0); }
static int fault_once(const char *name, int *consumed) {
    if (g_probing && strcmp(name, "shader_once") && strcmp(name, "pixel_once"))
        return 0;
    char value[128];
    DWORD n = GetEnvironmentVariableA("K_GFX_NATIVE_FAULT", value, sizeof value);
    return n > 0 && n < sizeof value && strcmp(value, name) == 0 && !(*consumed) ? (*consumed = 1, 1) : 0;
}
static D3D12_HEAP_PROPERTIES heap_properties(D3D12_HEAP_TYPE type) {
    D3D12_HEAP_PROPERTIES p;
    memset(&p, 0, sizeof p);
    p.Type = type;
    p.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    p.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    p.CreationNodeMask = 1;
    p.VisibleNodeMask = 1;
    return p;
}
static D3D12_RESOURCE_DESC buffer_desc(UINT64 size) {
    D3D12_RESOURCE_DESC d;
    memset(&d, 0, sizeof d);
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Alignment = 0;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}
static D3D12_RESOURCE_DESC texture_desc(int width, int height, int layers, int mips, int depth, int srgb) {
    D3D12_RESOURCE_DESC d;
    memset(&d, 0, sizeof d);
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = (UINT64)width;
    d.Height = (UINT)height;
    d.DepthOrArraySize = (UINT16)(layers > 0 ? layers : 1);
    d.MipLevels = (UINT16)(mips > 0 ? mips : 1);
    d.Format =
        depth ? DXGI_FORMAT_D32_FLOAT : (srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags = depth ? D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    return d;
}
static int queue_index(int queue) {
    return queue == QUEUE_COMPUTE ? QUEUE_COMPUTE : queue == QUEUE_DIRECT ? QUEUE_DIRECT : -1;
}
static uint32_t g_resource_tokens[D3D12_MAX_RESOURCES];
static uint32_t g_pipeline_tokens[D3D12_MAX_PIPELINES];
static uint32_t g_heap_tokens[D3D12_MAX_HEAPS];
static uint32_t g_sampler_tokens[D3D12_MAX_SAMPLERS];
static uint32_t g_table_tokens[D3D12_MAX_TABLES];

#ifdef K_GFX_D3D12_E2E
// Inspect retention while all public resource lookups are disabled.
int gfx_d3d12_test_retained(uint32_t target, uint32_t pipeline, int compute) {
    int pi = native_token_index(g_pipeline_tokens, D3D12_MAX_PIPELINES, pipeline);
    int ri = compute ? native_token_index(g_resource_tokens, D3D12_MAX_RESOURCES, target)
                     : (g_drawable_token == target && g_drawable_capture ? g_drawable_slot : -1);
    return pi >= 0 && g_pipelines[pi].pso && ri >= 0 && g_resources[ri].resource;
}
#endif

static int resource_index(uint32_t id) {
    if (!gfx_d3d12_active()) return -1;
    if (id && id == g_drawable_token) return g_drawable_slot;
    int i = native_token_index(g_resource_tokens, D3D12_MAX_RESOURCES, id);
    return i >= 0 && g_resources[i].resource && !g_resources[i].external ? i : -1;
}
static int pipeline_index(uint32_t id) {
    if (!gfx_d3d12_active()) return -1;
    int i = native_token_index(g_pipeline_tokens, D3D12_MAX_PIPELINES, id);
    return i >= 0 && g_pipelines[i].pso ? i : -1;
}
static int heap_index(uint32_t id) {
    if (!gfx_d3d12_active()) return -1;
    int i = native_token_index(g_heap_tokens, D3D12_MAX_HEAPS, id);
    return i >= 0 && g_heaps[i].heap ? i : -1;
}
static int sampler_index(uint32_t id) {
    if (!gfx_d3d12_active()) return -1;
    int i = native_token_index(g_sampler_tokens, D3D12_MAX_SAMPLERS, id);
    return i >= 0 && g_sampler_live[i] ? i : -1;
}
static int table_index(uint32_t id) {
    if (!gfx_d3d12_active()) return -1;
    int i = native_token_index(g_table_tokens, D3D12_MAX_TABLES, id);
    return i >= 0 && g_tables[i].heap ? i : -1;
}

static int owner_ok(d3d12_resource_slot *r, int64_t owner) {
    return r && r->resource && r->owner == owner && owner > 0;
}

static void clear_drawable_capture(void) {
    if (g_drawable_capture) ID3D12Resource_Release(g_drawable_capture);
    g_drawable_capture = NULL;
    g_capture_serial = 0;
    g_capture_ready = 0;
}

static void release_backbuffers(void) {
    clear_drawable_capture();
    g_drawable_slot = -1;
    g_drawable_token = 0;
    g_swap_available = 0;
    for (int i = 0; i < D3D12_FRAME_COUNT; ++i) {
        int idx = (int)g_swap_resources[i] - 1;
        if (idx >= 0) {
            d3d12_resource_slot *r = &g_resources[idx];
            if (r->resource)
                ID3D12Resource_Release(r->resource);
            memset(r, 0, sizeof *r);
        }
        g_swap_resources[i] = 0;
    }
}
static void release_swapchain(void) {
    release_backbuffers();
    if (g_swapchain)
        IDXGISwapChain3_Release(g_swapchain);
    g_swapchain = NULL;
    g_swap_available = 0;
    g_present_pending = 0;
}
static void release_all_objects(void) {
    release_swapchain();
    for (int i = 0; i < D3D12_MAX_PIPELINES; ++i) {
        if (g_pipelines[i].depth_pso)
            ID3D12PipelineState_Release(g_pipelines[i].depth_pso);
        if (g_pipelines[i].pso)
            ID3D12PipelineState_Release(g_pipelines[i].pso);
        if (g_pipelines[i].root)
            ID3D12RootSignature_Release(g_pipelines[i].root);
        memset(&g_pipelines[i], 0, sizeof g_pipelines[i]);
    }
    for (int i = 0; i < D3D12_MAX_RESOURCES; ++i) {
        if (g_resources[i].resource && !g_resources[i].external)
            ID3D12Resource_Release(g_resources[i].resource);
        free(g_resources[i].indices);
        free(g_resources[i].materials);
        if (g_resources[i].heap)
            ID3D12Heap_Release(g_resources[i].heap);
        memset(&g_resources[i], 0, sizeof g_resources[i]);
    }
    for (int i = 0; i < D3D12_MAX_HEAPS; ++i) {
        if (g_heaps[i].heap)
            ID3D12Heap_Release(g_heaps[i].heap);
        memset(&g_heaps[i], 0, sizeof g_heaps[i]);
    }
    for (int i = 0; i < D3D12_MAX_TABLES; ++i) {
        if (g_tables[i].heap)
            ID3D12DescriptorHeap_Release(g_tables[i].heap);
        memset(&g_tables[i], 0, sizeof g_tables[i]);
    }
    memset(g_sampler_live, 0, sizeof g_sampler_live);
    memset(g_sampler_owner, 0, sizeof g_sampler_owner);
    g_table = NULL;
}

static int device_removed(void) {
    return g_device && FAILED(ID3D12Device_GetDeviceRemovedReason(g_device));
}

static int wait_serial(int queue, uint64_t serial) {
    int qi = queue_index(queue);
    if (qi < 0 || !g_queues[qi].fence || serial == 0)
        return serial == 0;
    d3d12_queue *q = &g_queues[qi];
    ULONGLONG start = GetTickCount64();
    for (;;) {
        UINT64 completed = ID3D12Fence_GetCompletedValue(q->fence);
        if (completed == UINT64_MAX) {
            g_device_lost = 1;
            return failure(FAILURE_DEVICE_LOST, 0);
        }
        if (completed >= serial) {
            if (completed > q->completed_serial) q->completed_serial = completed;
            if (completed >= q->armed_serial) q->armed_serial = 0;
            return 1;
        }
        // A timeout does not cancel SetEventOnCompletion. Reuse an outstanding
        // registration for this value. A late wake is only a hint to recheck
        // the fence, and never restarts the original timeout.
        if (q->armed_serial != serial) {
            HRESULT hr;
#ifdef K_GFX_D3D12_E2E
            if (fail_registration) {
                fail_registration = 0;
                hr = E_OUTOFMEMORY;
            } else
#endif
            {
                hr = ID3D12Fence_SetEventOnCompletion(q->fence, serial, q->event);
            }
            if (FAILED(hr)) {
                if (device_removed()) g_device_lost = 1;
                return failure(g_device_lost ? FAILURE_DEVICE_LOST : FAILURE_SUBMIT, 0);
            }
            q->armed_serial = serial;
        }
        ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= D3D12_TIMEOUT_MS) return failure(FAILURE_FENCE_TIMEOUT, 0);
        DWORD result = WaitForSingleObject(q->event, D3D12_TIMEOUT_MS - (DWORD)elapsed);
        if (result != WAIT_OBJECT_0 && result != WAIT_TIMEOUT)
            return failure(FAILURE_SUBMIT, 0);
    }
}
static int signal_queue(int queue, uint64_t serial) {
    int qi = queue_index(queue);
    if (qi < 0 || !g_queues[qi].queue || !g_queues[qi].fence)
        return failure(FAILURE_INVALID, 0);
    UINT64 actual_serial = serial <= g_queues[qi].next_serial ? g_queues[qi].next_serial + 1 : serial;
#ifdef K_GFX_D3D12_E2E
    static int fail_signal;
    if (fault_once("signal_once", &fail_signal)) return failure(FAILURE_SUBMIT, 0);
#endif
    HRESULT hr = ID3D12CommandQueue_Signal(g_queues[qi].queue, g_queues[qi].fence, actual_serial);
    if (FAILED(hr)) {
        if (g_device && FAILED(ID3D12Device_GetDeviceRemovedReason(g_device)))
            g_device_lost = 1;
        return failure(g_device_lost ? FAILURE_DEVICE_LOST : FAILURE_SUBMIT, 0);
    }
    g_queues[qi].next_serial = actual_serial;
    g_queues[qi].unfenced_serial = 0;
    return 1;
}
static int command_reset(int qi) {
    if (qi < 0 || qi >= D3D12_QUEUE_COUNT)
        return failure(FAILURE_INVALID, 0);
    if (!wait_serial(qi, g_queues[qi].next_serial))
        return 0;
    g_cursor = 0;
    if (FAILED(ID3D12CommandAllocator_Reset(g_queues[qi].allocator)))
        return failure(FAILURE_SUBMIT, 0);
    if (FAILED(ID3D12GraphicsCommandList_Reset(g_queues[qi].list, g_queues[qi].allocator, NULL)))
        return failure(FAILURE_SUBMIT, 0);
    return 1;
}
static int command_close_execute(int qi, uint64_t serial) {
    if (FAILED(ID3D12GraphicsCommandList_Close(g_queues[qi].list)))
        return failure(FAILURE_SUBMIT, 0);
    ID3D12CommandList *lists[1] = {(ID3D12CommandList *)g_queues[qi].list};
    ID3D12CommandQueue_ExecuteCommandLists(g_queues[qi].queue, 1, lists);
    g_queues[qi].unfenced_serial = serial;
    if (signal_queue(qi, serial)) return 1;
    g_probe_ok = 0;
    return 0;
}

static int create_descriptor_heaps(void) {
    D3D12_DESCRIPTOR_HEAP_DESC desc;
    memset(&desc, 0, sizeof desc);
    desc.NumDescriptors = 4096;
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(g_device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void **)&g_default_table)))
        return 0;
    // CopyDescriptorsSimple requires a non shader-visible source.
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(g_device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void **)&g_srv_heap)))
        return 0;
    desc.NumDescriptors = 4096;
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(g_device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void **)&g_rtv_heap)))
        return 0;
    desc.NumDescriptors = 2048;
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(g_device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void **)&g_dsv_heap)))
        return 0;
    desc.NumDescriptors = 2048;
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(ID3D12Device_CreateDescriptorHeap(g_device, &desc, &IID_ID3D12DescriptorHeap,
                                                 (void **)&g_sampler_heap)))
        return 0;
    g_srv_increment =
        ID3D12Device_GetDescriptorHandleIncrementSize(g_device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_rtv_increment = ID3D12Device_GetDescriptorHandleIncrementSize(g_device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    g_dsv_increment = ID3D12Device_GetDescriptorHandleIncrementSize(g_device, D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    g_sampler_increment =
        ID3D12Device_GetDescriptorHandleIncrementSize(g_device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    return g_srv_increment && g_rtv_increment && g_dsv_increment && g_sampler_increment;
}
static D3D12_CPU_DESCRIPTOR_HANDLE descriptor_at(ID3D12DescriptorHeap *heap, UINT increment, UINT index) {
    D3D12_CPU_DESCRIPTOR_HANDLE h;
    heap->lpVtbl->GetCPUDescriptorHandleForHeapStart(heap, &h);
    h.ptr += (SIZE_T)increment * index;
    return h;
}
static D3D12_GPU_DESCRIPTOR_HANDLE gpu_descriptor_at(ID3D12DescriptorHeap *heap, UINT increment, UINT index) {
    D3D12_GPU_DESCRIPTOR_HANDLE h;
    heap->lpVtbl->GetGPUDescriptorHandleForHeapStart(heap, &h);
    h.ptr += (UINT64)increment * index;
    return h;
}
static ID3D12DescriptorHeap *binding_srv_heap(void) { return g_table ? g_table->heap : g_default_table; }

static int create_device_objects(void) {
    UINT flags = 0;
    HRESULT hr = CreateDXGIFactory2(flags, &IID_IDXGIFactory6, (void **)&g_factory);
    if (FAILED(hr))
        return failure(FAILURE_DEVICE_LOST, 0);
    IDXGIAdapter1 *adapter = NULL;
#ifdef K_GFX_TEST_WARP
    // Only the standalone CTest executable can select the software adapter.
    if (FAILED(IDXGIFactory6_EnumWarpAdapter(g_factory, &IID_IDXGIAdapter1, (void **)&adapter)))
        return failure(FAILURE_DEVICE_LOST, 0);
    hr = D3D12CreateDevice((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0,
                           &IID_ID3D12Device, (void **)&g_device);
    if (FAILED(hr)) fprintf(stderr, "WARP device creation failed 0x%08lx\n", (unsigned long)hr);
#else
    for (UINT i = 0; ; ++i) {
        hr = IDXGIFactory6_EnumAdapterByGpuPreference(g_factory, i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                      &IID_IDXGIAdapter1, (void **)&adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) return failure(FAILURE_DEVICE_LOST, 0);
        DXGI_ADAPTER_DESC1 ad;
        if (!adapter)
            return failure(FAILURE_DEVICE_LOST, 0);
        if (FAILED(IDXGIAdapter1_GetDesc1(adapter, &ad))) {
            IDXGIAdapter1_Release(adapter);
            return failure(FAILURE_DEVICE_LOST, 0);
        }
        if (ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            IDXGIAdapter1_Release(adapter);
            adapter = NULL;
            continue;
        }
        if (SUCCEEDED(D3D12CreateDevice((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device,
                                        (void **)&g_device)))
            break;
        IDXGIAdapter1_Release(adapter);
        adapter = NULL;
    }
#endif
    if (adapter) {
#ifdef K_GFX_D3D12_E2E
        // Record the adapter that actually created the test device, including
        // devices selected again during recovery on multi-adapter hosts.
        DXGI_ADAPTER_DESC1 selected;
        if (FAILED(IDXGIAdapter1_GetDesc1(adapter, &selected))) {
            IDXGIAdapter1_Release(adapter);
            return failure(FAILURE_DEVICE_LOST, 0);
        }
        printf("adapter vendor=%04x device=%04x software=%d dedicated_bytes=%llu\n",
               selected.VendorId, selected.DeviceId, !!(selected.Flags & DXGI_ADAPTER_FLAG_SOFTWARE),
               (unsigned long long)selected.DedicatedVideoMemory);
#endif
        // Diagnostics are optional. Missing DXGI accounting never enables
        // a synthetic memory estimate or disables ordinary rendering.
        IDXGIAdapter1_QueryInterface(adapter, &IID_IDXGIAdapter3, (void **)&g_memory_adapter);
        IDXGIAdapter1_Release(adapter);
    }
    if (!g_device)
        return failure(FAILURE_DEVICE_LOST, 0);
    for (int i = 0; i < D3D12_QUEUE_COUNT; ++i) {
        D3D12_COMMAND_QUEUE_DESC q;
        memset(&q, 0, sizeof q);
        q.Type = i == QUEUE_COMPUTE ? D3D12_COMMAND_LIST_TYPE_COMPUTE : D3D12_COMMAND_LIST_TYPE_DIRECT;
        q.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        if (FAILED(ID3D12Device_CreateCommandQueue(g_device, &q, &IID_ID3D12CommandQueue,
                                                   (void **)&g_queues[i].queue)))
            return 0;
        if (FAILED(ID3D12Device_CreateFence(g_device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                            (void **)&g_queues[i].fence)))
            return 0;
        if (FAILED(ID3D12Device_CreateCommandAllocator(g_device, q.Type, &IID_ID3D12CommandAllocator,
                                                       (void **)&g_queues[i].allocator)))
            return 0;
        if (FAILED(ID3D12Device_CreateCommandList(g_device, 0, q.Type, g_queues[i].allocator, NULL,
                                                  &IID_ID3D12GraphicsCommandList,
                                                  (void **)&g_queues[i].list)))
            return 0;
        ID3D12GraphicsCommandList_Close(g_queues[i].list);
        g_queues[i].public_serial = g_queues[i].next_serial = 0;
        g_queues[i].completed_serial = 0;
        g_queues[i].event = CreateEventA(NULL, FALSE, FALSE, NULL);
        if (!g_queues[i].event) return 0;
    }
    if (!create_descriptor_heaps())
        return 0;
    return 1;
}

static int probe_real_objects(void) {
    if (fault_once("heap_once", &g_fault_heap))
        return failure(FAILURE_HEAP_ALLOC, 0);
    D3D12_HEAP_DESC hd;
    memset(&hd, 0, sizeof hd);
    hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    hd.SizeInBytes = D3D12_ALIGN_64K;
    hd.Properties = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
    hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    ID3D12Heap *heap = NULL;
    ID3D12Resource *buffer = NULL;
    D3D12_RESOURCE_DESC bd = buffer_desc(4096);
    if (FAILED(ID3D12Device_CreateHeap(g_device, &hd, &IID_ID3D12Heap, (void **)&heap)))
        return failure(FAILURE_HEAP_ALLOC, 0);
    if (FAILED(ID3D12Device_CreatePlacedResource(g_device, heap, 0, &bd, D3D12_RESOURCE_STATE_COMMON, NULL,
                                                 &IID_ID3D12Resource, (void **)&buffer))) {
        ID3D12Heap_Release(heap);
        return failure(FAILURE_HEAP_ALLOC, 0);
    }
    ID3D12Resource *alias = NULL;
    if (FAILED(ID3D12Device_CreatePlacedResource(g_device, heap, 0, &bd, D3D12_RESOURCE_STATE_COMMON, NULL,
                                                 &IID_ID3D12Resource, (void **)&alias)) ||
        !command_reset(QUEUE_DIRECT)) {
        if (alias)
            ID3D12Resource_Release(alias);
        ID3D12Resource_Release(buffer);
        ID3D12Heap_Release(heap);
        return 0;
    }
    D3D12_RESOURCE_BARRIER barrier = {0};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    barrier.Aliasing.pResourceBefore = buffer;
    barrier.Aliasing.pResourceAfter = alias;
    ID3D12GraphicsCommandList_ResourceBarrier(g_queues[QUEUE_DIRECT].list, 1, &barrier);
    if (!command_close_execute(QUEUE_DIRECT, 1) || !wait_serial(QUEUE_DIRECT, 1)) {
        pending_probe_alias = alias;
        pending_probe_buffer = buffer;
        pending_probe_heap = heap;
        return 0;
    }
    ID3D12Resource_Release(alias);
    if (!command_reset(QUEUE_COMPUTE) || !command_close_execute(QUEUE_COMPUTE, 1) ||
        !wait_serial(QUEUE_COMPUTE, 1)) {
        ID3D12Resource_Release(buffer);
        ID3D12Heap_Release(heap);
        return 0;
    }
    ID3D12Resource_Release(buffer);
    ID3D12Heap_Release(heap);
    return g_srv_heap && g_rtv_heap && g_dsv_heap && g_sampler_heap;
}

static int release_device(void);

int gfx_d3d12_init(void) {
    if (gfx_d3d12_active()) return 1;
    if (!release_device()) return 0;
    {
        HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        g_com_initialized = SUCCEEDED(com) ? 1 : 0;
    }
    g_failure_code = FAILURE_NONE;
    g_device_lost = 0;
    g_probing = 1;
#ifdef K_GFX_D3D12_E2E
    shader_mask = 0;
#endif
    g_probe_ok = create_device_objects() && probe_real_objects();
    int ok = g_probe_ok && probe_material();
    g_probing = 0;
    if (!ok) {
        if (!g_failure_code)
            failure_void(FAILURE_SUBMIT);
        gfx_d3d12_shutdown();
        return 0;
    }
    for (int i = 0; i < 2; i++)
        g_queues[i].public_serial = 0;
    return 1;
}
// Only the runtime can confirm removal. A Present error, an injected
// failure or a timeout may leave a healthy queue executing submitted work.
static int drain_queues(void) {
    if (device_removed()) return 1;
    for (int i = 0; i < D3D12_QUEUE_COUNT; ++i) {
        d3d12_queue *q = &g_queues[i];
        if (q->unfenced_serial && !signal_queue(i, q->unfenced_serial))
            return device_removed();
        if (q->next_serial && !wait_serial(i, q->next_serial))
            return device_removed();
    }
    return 1;
}

static int release_device(void) {
    if (g_active_queue >= 0)
        gfx_d3d12_command_abort();
    // Keep the entire generation intact on failure. No public handles can
    // be used until a later recovery has safely retired both queues.
    g_probe_ok = 0;
    if (!drain_queues()) return 0;
    if (pending_probe_alias) ID3D12Resource_Release(pending_probe_alias);
    if (pending_probe_buffer) ID3D12Resource_Release(pending_probe_buffer);
    if (pending_probe_heap) ID3D12Heap_Release(pending_probe_heap);
    pending_probe_alias = pending_probe_buffer = NULL;
    pending_probe_heap = NULL;
    if (g_memory_adapter) IDXGIAdapter3_Release(g_memory_adapter);
    if (g_timestamp_heap) ID3D12QueryHeap_Release(g_timestamp_heap);
    if (g_timestamp_readback) ID3D12Resource_Release(g_timestamp_readback);
    g_memory_adapter = NULL;
    g_timestamp_heap = NULL;
    g_timestamp_readback = NULL;
    g_timestamp_frequency = 0;
    g_profile_serial = 0;
    g_active_queue = -1;
    g_encoder_kind = 0;
    g_owner = 0;
    release_all_objects();
    if (pending_upload)
        ID3D12Resource_Release(pending_upload);
    pending_upload = NULL;
    if (g_srv_heap)
        ID3D12DescriptorHeap_Release(g_srv_heap);
    g_srv_heap = NULL;
    if (g_default_table)
        ID3D12DescriptorHeap_Release(g_default_table);
    g_default_table = NULL;
    if (g_rtv_heap)
        ID3D12DescriptorHeap_Release(g_rtv_heap);
    g_rtv_heap = NULL;
    if (g_dsv_heap)
        ID3D12DescriptorHeap_Release(g_dsv_heap);
    g_dsv_heap = NULL;
    if (g_sampler_heap)
        ID3D12DescriptorHeap_Release(g_sampler_heap);
    g_sampler_heap = NULL;
    for (int i = 0; i < D3D12_QUEUE_COUNT; ++i) {
        if (g_queues[i].list)
            ID3D12GraphicsCommandList_Release(g_queues[i].list);
        g_queues[i].list = NULL;
        if (g_queues[i].allocator)
            ID3D12CommandAllocator_Release(g_queues[i].allocator);
        g_queues[i].allocator = NULL;
        if (g_queues[i].fence)
            ID3D12Fence_Release(g_queues[i].fence);
        g_queues[i].fence = NULL;
        if (g_queues[i].queue)
            ID3D12CommandQueue_Release(g_queues[i].queue);
        if (g_queues[i].event) CloseHandle(g_queues[i].event);
        memset(&g_queues[i], 0, sizeof g_queues[i]);
    }
    if (g_device)
        ID3D12Device_Release(g_device);
    g_device = NULL;
    if (g_factory)
        IDXGIFactory6_Release(g_factory);
    g_factory = NULL;
    g_swap_available = 0;
    g_hwnd = NULL;
    if (g_com_initialized) {
        CoUninitialize();
        g_com_initialized = 0;
    }
    return 1;
}

void gfx_d3d12_shutdown(void) {
    // The caller may destroy its window even if retirement needs a retry.
    g_hwnd = NULL;
    (void)release_device();
}

int gfx_d3d12_active(void) { return g_probe_ok && g_device && !g_device_lost; }
int gfx_d3d12_command_active(void) { return g_active_queue >= 0; }
int64_t gfx_d3d12_next_serial(void) {
    return gfx_d3d12_active() ? (int64_t)(g_queues[QUEUE_DIRECT].public_serial + 1) : 0;
}

static int bind_backbuffers(void) {
    for (int i = 0; i < D3D12_FRAME_COUNT; ++i) {
        ID3D12Resource *back = NULL;
        if (FAILED(IDXGISwapChain3_GetBuffer(g_swapchain, i, &IID_ID3D12Resource, (void **)&back)))
            goto fail;
        int slot = -1;
        for (int j = 0; j < D3D12_MAX_RESOURCES; ++j)
            if (!g_resources[j].resource) {
                slot = j;
                break;
            }
        if (slot < 0) {
            ID3D12Resource_Release(back);
            goto fail;
        }
        d3d12_resource_slot *r = &g_resources[slot];
        memset(r, 0, sizeof *r);
        r->resource = back;
        r->external = 1;
        r->kind = RESOURCE_TEXTURE;
        r->width = g_swap_width;
        r->height = g_swap_height;
        r->layers = 1;
        r->mips = 1;
        r->state = D3D12_RESOURCE_STATE_PRESENT;

        r->rtv = descriptor_at(g_rtv_heap, g_rtv_increment, slot);
        r->has_rtv = 1;
        ID3D12Device_CreateRenderTargetView(g_device, back, NULL, r->rtv);
        g_swap_resources[i] = (uint32_t)slot + 1;
    }
    g_swap_available = 1;
    return 1;
fail:
    release_swapchain();
    return failure(FAILURE_SWAPCHAIN, 0);
}
static int create_swapchain(int width, int height) {
    if (!g_hwnd || !g_device || !g_queues[QUEUE_DIRECT].queue)
        return 0;
    release_swapchain();
    DXGI_SWAP_CHAIN_DESC1 d;
    memset(&d, 0, sizeof d);
    d.Width = width > 0 ? (UINT)width : 1;
    d.Height = height > 0 ? (UINT)height : 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.BufferCount = D3D12_FRAME_COUNT;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.SampleDesc.Count = 1;
    IDXGISwapChain1 *sc1 = NULL;
    if (FAILED(IDXGIFactory6_CreateSwapChainForHwnd(g_factory, (IUnknown *)g_queues[QUEUE_DIRECT].queue,
                                                    g_hwnd, &d, NULL, NULL, &sc1)))
        return failure(FAILURE_SWAPCHAIN, 0);
    if (FAILED(IDXGISwapChain1_QueryInterface(sc1, &IID_IDXGISwapChain3, (void **)&g_swapchain))) {
        IDXGISwapChain1_Release(sc1);
        return failure(FAILURE_SWAPCHAIN, 0);
    }
    IDXGISwapChain1_Release(sc1);
    g_swap_width = d.Width;
    g_swap_height = d.Height;
    return bind_backbuffers();
}

static int resize_swapchain(int width, int height) {
    // Caller has retired the direct queue and holds no drawable. DXGI
    // requires all application references to old buffers to be dropped.
    release_backbuffers();
    HRESULT hr = IDXGISwapChain3_ResizeBuffers(g_swapchain, D3D12_FRAME_COUNT,
                                               (UINT)width, (UINT)height,
                                               DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    if (FAILED(hr)) {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            g_device_lost = 1;
            return failure(FAILURE_DEVICE_LOST, 0);
        }
        // On failure DXGI retains the previous dimensions. Restore the old
        // bindings for a later retry, but never return a mismatched target.
        (void)bind_backbuffers();
        return failure(FAILURE_SWAPCHAIN, 0);
    }
    g_swap_width = width;
    g_swap_height = height;
    return bind_backbuffers();
}

int gfx_d3d12_resize_ready(int64_t owner) {
    return gfx_d3d12_swapchain_available() && owner > 0 && owner == g_owner &&
           g_active_queue < 0 && !g_drawable_token &&
           g_queues[QUEUE_DIRECT].next_serial <= g_queues[QUEUE_DIRECT].completed_serial;
}

int gfx_d3d12_attach_layer(void *hwnd, int32_t width, int32_t height) {
    g_hwnd = (HWND)hwnd;
    return g_hwnd && gfx_d3d12_active() && create_swapchain(width, height);
}
int gfx_d3d12_swapchain_available(void) { return g_swap_available && gfx_d3d12_active(); }
uint32_t gfx_d3d12_swapchain_acquire(int32_t width, int32_t height, int64_t owner) {
    if (!gfx_d3d12_swapchain_available() || owner <= 0 || g_active_queue >= 0)
        return 0;
    if (width <= 0 || height <= 0 || owner != g_owner || fault_once("swapchain_once", &g_fault_swap))
        return failure(FAILURE_SWAPCHAIN, 0);
    if (g_drawable_token || !native_token_available())
        return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (width != g_swap_width || height != g_swap_height) {
        if (g_queues[QUEUE_DIRECT].next_serial &&
            !wait_serial(QUEUE_DIRECT, g_queues[QUEUE_DIRECT].next_serial))
            return 0;
        if (!resize_swapchain(width, height))
            return 0;
    }
    UINT index = IDXGISwapChain3_GetCurrentBackBufferIndex(g_swapchain);
    if (index >= D3D12_FRAME_COUNT)
        return 0;
    int idx = (int)g_swap_resources[index] - 1;
    if (idx < 0 || g_resources[idx].owner != 0)
        return 0;
    g_resources[idx].owner = owner;
    g_resources[idx].ready[0] = 0;
    g_resources[idx].state = D3D12_RESOURCE_STATE_PRESENT;
    g_drawable_slot = idx;
    g_drawable_submitted = 0;
    (void)native_issue_token(&g_drawable_token, 0);
    g_present_pending = 0;
    return g_drawable_token;
}
static int transition_resource(d3d12_resource_slot *r, D3D12_RESOURCE_STATES state) {
    if (!r || !r->resource || g_active_queue < 0 || r->state == state)
        return 1;
    D3D12_RESOURCE_BARRIER b;
    memset(&b, 0, sizeof b);
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r->resource;
    b.Transition.StateBefore = r->state;
    b.Transition.StateAfter = state;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    ID3D12GraphicsCommandList_ResourceBarrier(g_queues[g_active_queue].list, 1, &b);
    r->state = state;
    return 1;
}
static UINT readback_pitch(const d3d12_resource_slot *r) {
    UINT row = (UINT)r->width * 4;
    return (row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
}

static ID3D12Resource *new_readback_buffer(const d3d12_resource_slot *r) {
    UINT64 bytes = (UINT64)readback_pitch(r) * r->height;
    D3D12_HEAP_PROPERTIES props = heap_properties(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC desc = buffer_desc(bytes);
    ID3D12Resource *buffer = NULL;
    if (FAILED(ID3D12Device_CreateCommittedResource(g_device, &props, D3D12_HEAP_FLAG_NONE, &desc,
                D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource, (void **)&buffer)))
        return NULL;
    return buffer;
}

static void record_readback(d3d12_resource_slot *r, ID3D12Resource *buffer) {
    UINT pitch = readback_pitch(r);
    transition_resource(r, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION src = {0}, dst = {0};
    src.pResource = r->resource;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = buffer;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    D3D12_SUBRESOURCE_FOOTPRINT footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, (UINT)r->width, (UINT)r->height, 1, pitch};
    dst.PlacedFootprint.Footprint = footprint;
    ID3D12GraphicsCommandList_CopyTextureRegion(g_queues[0].list, &dst, 0, 0, 0, &src, NULL);
}

static int unpack_readback(const d3d12_resource_slot *r, ID3D12Resource *buffer, k_gfx_bytes data) {
    UINT row = (UINT)r->width * 4;
    UINT pitch = readback_pitch(r);
    D3D12_RANGE range = {0, (SIZE_T)pitch * r->height}, written = {0, 0};
    uint8_t *mapped = NULL;
    if (FAILED(ID3D12Resource_Map(buffer, 0, &range, (void **)&mapped)))
        return failure(FAILURE_INVALID, 0);
    for (int y = 0; y < r->height; ++y)
        memcpy(data.data + (size_t)y * row, mapped + (size_t)y * pitch, row);
    ID3D12Resource_Unmap(buffer, 0, &written);
    return 1;
}

static uint8_t present_drawable(uint32_t resource, int64_t owner, int capture) {
    int idx = resource_index(resource);
    if (!g_swap_available || idx < 0 || !owner_ok(&g_resources[idx], owner) || g_active_queue != QUEUE_DIRECT)
        return 0;
    if (g_encoder_kind || g_active_owner != owner || g_present_pending || !g_resources[idx].external)
        return 0;
    if (capture) {
        d3d12_resource_slot *r = &g_resources[idx];
        if (!gfx_d3d12_active() || !r->ready[0] || g_drawable_capture ||
            r->state != D3D12_RESOURCE_STATE_RENDER_TARGET)
            return failure(FAILURE_INVALID, 0);
        g_drawable_capture = new_readback_buffer(r);
        if (!g_drawable_capture) return failure(FAILURE_HEAP_ALLOC, 0);
        record_readback(r, g_drawable_capture);
        g_capture_serial = g_active_signal;
        g_capture_ready = 0;
    }
    transition_resource(&g_resources[idx], D3D12_RESOURCE_STATE_PRESENT);
    g_present_pending = 1;
    return 1;
}
uint8_t gfx_d3d12_swapchain_present(uint32_t resource, int64_t owner) {
    return present_drawable(resource, owner, 0);
}
uint8_t gfx_d3d12_swapchain_present_capture(uint32_t resource, int64_t owner) {
    return present_drawable(resource, owner, 1);
}
uint8_t gfx_d3d12_recover(int32_t width, int32_t height) {
    HWND hwnd = g_hwnd;
    if (!release_device() || !gfx_d3d12_init())
        return 0;
    if (hwnd && !gfx_d3d12_attach_layer(hwnd, width, height)) {
        gfx_d3d12_shutdown();
        return failure(FAILURE_SWAPCHAIN, 0);
    }
    return 1;
}

int gfx_d3d12_supports(int32_t operation) {
    if (g_probing || !gfx_d3d12_active() || operation < OP_QUEUE_SUBMIT || operation > K_GFX_NATIVE_OP_DESCRIPTOR_TABLE ||
        operation == OP_BINDLESS_TABLE)
        return 0;
    if (operation == OP_SWAPCHAIN)
        return g_swap_available;
    return 1;
}
int64_t gfx_d3d12_failure_count(void) { return g_failure_count; }
int32_t gfx_d3d12_failure_code(void) { return g_failure_code; }
void gfx_d3d12_failure_clear(void) { g_failure_code = FAILURE_NONE; }
void gfx_d3d12_record_failure(int32_t code) { failure_void(code); }

int gfx_d3d12_fence_wait(int queue, int64_t serial) {
    int qi = queue_index(queue);
    if (!gfx_d3d12_active() || qi < 0 || serial < 0 || g_active_queue >= 0 ||
        (UINT64)serial > g_queues[qi].public_serial)
        return failure(FAILURE_INVALID, -2);
    if (fault_once("device_lost_once", &g_fault_device_lost)) {
        // Injected removal still has a healthy queue. Drain it before teardown.
        if (!wait_serial(qi, g_queues[qi].next_serial)) return -3;
        g_device_lost = 1;
        return failure(FAILURE_DEVICE_LOST, -3);
    }
    if (fault_once("fence_timeout_once", &g_fault_timeout))
        return failure(FAILURE_FENCE_TIMEOUT, 0);
    int completed = wait_serial(qi, g_queues[qi].next_serial);
    if (!completed && g_failure_code != FAILURE_FENCE_TIMEOUT) return -3;
    if (completed && qi == QUEUE_DIRECT && g_drawable_submitted && g_drawable_capture &&
        serial == g_capture_serial)
        g_capture_ready = 1;
    if (completed && qi == QUEUE_DIRECT && serial == g_profile_serial)
        g_profile_ready = 1;
    return completed;
}
int gfx_d3d12_queue_submit(int queue, int64_t wait, int64_t signal) {
    int qi = queue_index(queue);
    if (!gfx_d3d12_active() || qi < 0 || wait < 0 || signal <= wait || g_active_queue >= 0 ||
        (UINT64)wait > g_queues[qi].public_serial || (UINT64)signal <= g_queues[qi].public_serial)
        return failure(FAILURE_INVALID, -2);
    if (!command_reset(qi) || !command_close_execute(qi, g_queues[qi].next_serial + 1))
        return -3;
    if (qi == QUEUE_DIRECT) g_profile_serial = 0;
    g_queues[qi].public_serial = signal;
    return 1;
}
int32_t gfx_d3d12_command_begin(int queue, int64_t wait, int64_t signal, int64_t owner) {
    int qi = queue_index(queue);
    if (!gfx_d3d12_active() || qi < 0 || owner <= 0 || wait < 0 || signal <= wait || g_active_queue >= 0)
        return failure(FAILURE_INVALID, -2);
    if (g_drawable_token && g_drawable_submitted)
        return failure(FAILURE_RESOURCE_IN_USE, -2);
    if (owner != g_owner || (UINT64)wait > g_queues[qi].public_serial ||
        (UINT64)signal <= g_queues[qi].public_serial)
        return failure(FAILURE_INVALID, -2);
    for (int i = 0; i < D3D12_MAX_RESOURCES; i++) {
        g_resources[i].saved_state = g_resources[i].state;
        g_resources[i].saved_ready = g_resources[i].ready[0];
    }
    if (!command_reset(qi))
        return -3;
    if (qi == QUEUE_DIRECT) g_profile_serial = 0;
    g_active_queue = qi;
    g_active_owner = owner;
    g_active_wait = wait;
    g_active_signal = signal;
    g_encoder_kind = 0;
    return 1;
}
// A frame pair followed by pass pairs. command_reset waits for the preceding
// submission before reusing its allocator and these query slots.
static int create_timestamps(void) {
    if (g_timestamp_heap) return 1;
    if (!g_memory_adapter ||
        FAILED(ID3D12CommandQueue_GetTimestampFrequency(g_queues[QUEUE_DIRECT].queue,
                                                       &g_timestamp_frequency)) ||
        !g_timestamp_frequency) return 0;
    D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, PROFILE_QUERIES, 0};
    ID3D12QueryHeap *heap = NULL;
    if (FAILED(ID3D12Device_CreateQueryHeap(g_device, &desc, &IID_ID3D12QueryHeap,
                                           (void **)&heap))) return 0;
    D3D12_HEAP_PROPERTIES props = heap_properties(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC buffer = buffer_desc(PROFILE_QUERIES * sizeof(UINT64));
    if (FAILED(ID3D12Device_CreateCommittedResource(g_device, &props, D3D12_HEAP_FLAG_NONE,
                &buffer, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                (void **)&g_timestamp_readback))) {
        ID3D12QueryHeap_Release(heap);
        return 0;
    }
    g_timestamp_heap = heap;
    return 1;
}

int32_t gfx_d3d12_profiled_begin(int64_t wait, int64_t signal, int64_t owner) {
    if (!gfx_d3d12_active() || g_active_queue >= 0 || owner <= 0 || owner != g_owner) return -2;
    if (!create_timestamps()) return -1;
    int result = gfx_d3d12_command_begin(QUEUE_DIRECT, wait, signal, owner);
    if (result == 1) {
        g_pass_profile = 0;
        g_pass_count = 0;
        g_profile_serial = signal;
        g_profile_ready = 0;
        ID3D12GraphicsCommandList_EndQuery(g_queues[QUEUE_DIRECT].list, g_timestamp_heap,
                                           D3D12_QUERY_TYPE_TIMESTAMP, 0);
    }
    return result;
}

int32_t gfx_d3d12_pass_profile_begin(int64_t wait, int64_t signal, int64_t owner) {
    int32_t result = gfx_d3d12_profiled_begin(wait, signal, owner);
    if (result == 1) g_pass_profile = 1;
    return result;
}

static int profile_pass_active(void) {
    return g_active_queue == QUEUE_DIRECT && g_pass_profile && g_profile_serial > 0 &&
           g_profile_serial == g_active_signal;
}

static int start_pass_timestamp(int kind) {
    if (!profile_pass_active()) return 1;
    if (g_pass_count == K_GFX_NATIVE_PASS_LIMIT) return failure(FAILURE_INVALID, 0);
    ID3D12GraphicsCommandList_EndQuery(g_queues[QUEUE_DIRECT].list, g_timestamp_heap,
                                       D3D12_QUERY_TYPE_TIMESTAMP, 2u + 2u * (UINT)g_pass_count);
    g_pass_kinds[g_pass_count++] = kind;
    return 1;
}

static int64_t timestamp_duration(UINT first) {
    UINT64 ticks[2];
    SIZE_T offset = (SIZE_T)first * sizeof(UINT64);
    D3D12_RANGE read = {offset, offset + sizeof ticks}, written = {0, 0};
    void *mapped = NULL;
    if (FAILED(ID3D12Resource_Map(g_timestamp_readback, 0, &read, &mapped))) return -3;
    memcpy(ticks, (const uint8_t *)mapped + offset, sizeof ticks);
    ID3D12Resource_Unmap(g_timestamp_readback, 0, &written);
    if (ticks[1] <= ticks[0] || !g_timestamp_frequency) {
        fprintf(stderr, "D3D12 operation=timestamp_duration code=-1 serial=%lld query=%u "
                        "first=%llu last=%llu frequency=%llu impact=sample_unavailable\n",
                (long long)g_profile_serial, first, (unsigned long long)ticks[0],
                (unsigned long long)ticks[1], (unsigned long long)g_timestamp_frequency);
        return -1;
    }
    double ns = (double)(ticks[1] - ticks[0]) * 1e9 / (double)g_timestamp_frequency;
    return ns >= 1 && ns < (double)INT64_MAX ? (int64_t)ns : -1;
}

int32_t gfx_d3d12_get_gpu_pass(int64_t serial, int64_t owner, int32_t index, k_gfx_native_gpu_pass *out) {
    if (!gfx_d3d12_active() || !out || serial <= 0 || serial != g_profile_serial ||
        owner <= 0 || owner != g_owner || !g_timestamp_readback || !g_pass_profile ||
        index < 0 || index >= g_pass_count) return -2;
    if (!g_profile_ready || g_active_queue == QUEUE_DIRECT) return 0;
    int64_t ns = timestamp_duration(2u + 2u * (UINT)index);
    if (ns <= 0) return (int32_t)ns;
    *out = (k_gfx_native_gpu_pass){serial, index, g_pass_count, g_pass_kinds[index], ns, -1, -1};
    return 1;
}

int32_t gfx_d3d12_get_gpu_sample(int64_t serial, int64_t owner, k_gfx_native_gpu_sample *out) {
    if (!gfx_d3d12_active() || !out || serial <= 0 || serial != g_profile_serial ||
        owner <= 0 || owner != g_owner || !g_timestamp_readback || !g_memory_adapter) return -2;
    if (!g_profile_ready || g_active_queue == QUEUE_DIRECT) return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO info;
    if (FAILED(IDXGIAdapter3_QueryVideoMemoryInfo(g_memory_adapter, 0,
                DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) ||
        !info.CurrentUsage || !info.Budget || info.CurrentUsage > INT64_MAX ||
        info.Budget > INT64_MAX) return -1;
    int64_t ns = timestamp_duration(0);
    if (ns <= 0) return (int32_t)ns;
    *out = (k_gfx_native_gpu_sample){serial, ns,
                                     (int64_t)info.CurrentUsage, (int64_t)info.Budget};
    return 1;
}

void gfx_d3d12_command_abort(void) {
    if (g_active_queue == QUEUE_DIRECT) g_profile_serial = 0;
    if (g_active_queue >= 0) {
        for (int i = 0; i < D3D12_MAX_RESOURCES; i++) {
            g_resources[i].state = g_resources[i].saved_state;
            g_resources[i].ready[0] = g_resources[i].saved_ready;
        }
        ID3D12GraphicsCommandList_Close(g_queues[g_active_queue].list);
        g_active_queue = -1;
    }
    if (g_drawable_token && !g_drawable_submitted) {
        clear_drawable_capture();
        g_resources[g_drawable_slot].owner = 0;
        g_drawable_slot = -1;
        g_drawable_token = 0;
    }
    g_active_owner = 0;
    g_active_wait = 0;
    g_active_signal = 0;
    g_encoder_kind = 0;
    g_present_pending = 0;
}
int32_t gfx_d3d12_encoder_end(void) {
    if (g_active_queue < 0 || !g_encoder_kind)
        return failure(FAILURE_INVALID, -2);
    if (profile_pass_active()) {
        ID3D12GraphicsCommandList_EndQuery(g_queues[QUEUE_DIRECT].list, g_timestamp_heap,
                D3D12_QUERY_TYPE_TIMESTAMP, 1u + 2u * (UINT)g_pass_count);
    }
    if (g_encoder_kind == 1)
        g_resources[g_target].ready[0] = 1;
    g_encoder_kind = 0;
    return 1;
}
int32_t gfx_d3d12_command_end(void) {
    if (g_active_queue < 0 || g_encoder_kind)
        return failure(FAILURE_INVALID, -2);
    int qi = g_active_queue;
    if (qi == QUEUE_DIRECT && g_drawable_token && !g_present_pending)
        return failure(FAILURE_SWAPCHAIN, -2);
    uint64_t signal = (uint64_t)g_active_signal;
    if (fault_once("submit_once", &g_fault_submit)) {
        gfx_d3d12_command_abort();
        return failure(FAILURE_SUBMIT, -2);
    }
    if (qi == QUEUE_DIRECT && g_profile_serial == (int64_t)signal) {
        ID3D12GraphicsCommandList_EndQuery(g_queues[qi].list, g_timestamp_heap,
                                           D3D12_QUERY_TYPE_TIMESTAMP, 1);
        ID3D12GraphicsCommandList_ResolveQueryData(g_queues[qi].list, g_timestamp_heap,
                D3D12_QUERY_TYPE_TIMESTAMP, 0, 2u + 2u * (UINT)g_pass_count, g_timestamp_readback, 0);
    }
    int ok = command_close_execute(qi, g_queues[qi].next_serial + 1);
    if (ok)
        g_queues[qi].public_serial = signal;
    else {
        g_probe_ok = 0;
        if (qi == QUEUE_DIRECT && g_drawable_token && g_queues[qi].unfenced_serial)
            g_drawable_submitted = 1;
    }
    if (ok && g_present_pending && g_swapchain) {
        g_drawable_submitted = 1;
        HRESULT hr;
#ifdef K_GFX_D3D12_E2E
        static int fail_present;
        if (fault_once("present_once", &fail_present)) hr = E_FAIL;
        else
#endif
            hr = IDXGISwapChain3_Present(g_swapchain, 1, 0);
        if (FAILED(hr)) {
            g_present_pending = 0;
            g_probe_ok = 0;
            g_device_lost = device_removed();
            failure_void(g_device_lost ? FAILURE_DEVICE_LOST : FAILURE_SWAPCHAIN);
            ok = 0;
        }
    }
    g_active_queue = -1;
    g_active_owner = 0;
    g_active_wait = 0;
    g_active_signal = 0;
    g_encoder_kind = 0;
    g_present_pending = 0;
    return ok ? 1 : -3;
}

static int create_placed_resource(int kind, int width, int height, int layers, int mips, int srgb,
                                  UINT64 bytes, int64_t owner, uint32_t *out) {
    if (!native_token_available()) return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (!gfx_d3d12_active() || g_active_queue >= 0 || width < 1 || height < 1 || width > 16384 ||
        height > 16384 || layers < 1 || layers > 2048 || owner <= 0 || bytes == 0 || bytes > UINT_MAX ||
        (kind == RESOURCE_MATERIAL && bytes % 64) || (g_owner != 0 && g_owner != owner))
        return 0;
    if (fault_once("heap_once", &g_fault_heap)) {
        failure_void(FAILURE_HEAP_ALLOC);
        return 0;
    }
    D3D12_RESOURCE_DESC desc = kind == RESOURCE_BUFFER || kind == RESOURCE_INDEX || kind == RESOURCE_MATERIAL
                                   ? buffer_desc(bytes)
                                   : texture_desc(width, height, layers, mips, kind == RESOURCE_DEPTH, srgb);
    D3D12_RESOURCE_ALLOCATION_INFO info;
    g_device->lpVtbl->GetResourceAllocationInfo(g_device, &info, 0, 1, &desc);
    if (!info.SizeInBytes || info.SizeInBytes == UINT64_MAX)
        return 0;
    D3D12_HEAP_DESC hd;
    memset(&hd, 0, sizeof hd);
    hd.SizeInBytes = info.SizeInBytes;
    hd.Alignment = info.Alignment;
    hd.Properties = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
    hd.Flags = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS
                                                                 : D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
    ID3D12Heap *heap = NULL;
    ID3D12Resource *res = NULL;
    if (FAILED(ID3D12Device_CreateHeap(g_device, &hd, &IID_ID3D12Heap, (void **)&heap)))
        return failure(FAILURE_HEAP_ALLOC, 0);
    D3D12_RESOURCE_STATES initial =
        kind == RESOURCE_DEPTH ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_COPY_DEST;
    D3D12_CLEAR_VALUE clear_value;
    const D3D12_CLEAR_VALUE *clear_ptr = NULL;
    memset(&clear_value, 0, sizeof clear_value);
    if (kind == RESOURCE_DEPTH) {
        clear_value.Format = DXGI_FORMAT_D32_FLOAT;
        clear_value.DepthStencil.Depth = 1.0f;
        clear_value.DepthStencil.Stencil = 0;
        clear_ptr = &clear_value;
    }
    if (FAILED(ID3D12Device_CreatePlacedResource(g_device, heap, 0, &desc, initial, clear_ptr,
                                                 &IID_ID3D12Resource, (void **)&res))) {
        ID3D12Heap_Release(heap);
        return failure(FAILURE_HEAP_ALLOC, 0);
    }
    int slot = -1;
    for (int i = 0; i < D3D12_MAX_RESOURCES; ++i)
        if (!g_resources[i].resource) {
            slot = i;
            break;
        }
    if (slot < 0) {
        ID3D12Resource_Release(res);
        ID3D12Heap_Release(heap);
        return 0;
    }
    d3d12_resource_slot *r = &g_resources[slot];
    memset(r, 0, sizeof *r);
    r->resource = res;
    r->heap = heap;
    r->allocation_size = bytes;
    r->state = initial;
    r->kind = kind;
    r->width = width;
    r->height = height;
    r->layers = layers > 0 ? layers : 1;
    r->mips = mips > 0 ? mips : 1;
    r->srgb = srgb != 0;
    r->owner = owner;
    if (kind == RESOURCE_TEXTURE || kind == RESOURCE_ARRAY) {
        if (kind == RESOURCE_TEXTURE) {
            r->rtv = descriptor_at(g_rtv_heap, g_rtv_increment, slot);
            r->has_rtv = 1;
            ID3D12Device_CreateRenderTargetView(g_device, res, NULL, r->rtv);
        }
        {
            r->srv = descriptor_at(g_srv_heap, g_srv_increment, slot);
            r->has_srv = 1;
            D3D12_SHADER_RESOURCE_VIEW_DESC sd;
            memset(&sd, 0, sizeof sd);
            sd.Format = desc.Format;
            sd.ViewDimension =
                kind == RESOURCE_ARRAY ? D3D12_SRV_DIMENSION_TEXTURE2DARRAY : D3D12_SRV_DIMENSION_TEXTURE2D;
            sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            if (kind == RESOURCE_ARRAY) {
                sd.Texture2DArray.MipLevels = r->mips;
                sd.Texture2DArray.ArraySize = r->layers;
            } else
                sd.Texture2D.MipLevels = r->mips;
            ID3D12Device_CreateShaderResourceView(g_device, res, &sd, r->srv);
        }
    } else if (kind == RESOURCE_INDEX) {
        // A default-heap index buffer cannot be inspected through Map.
        // Only the contiguous prefix copied after a successful fence is valid.
        r->indices = malloc((size_t)bytes);
        if (!r->indices) {
            ID3D12Resource_Release(res);
            ID3D12Heap_Release(heap);
            memset(r, 0, sizeof *r);
            return failure(FAILURE_HEAP_ALLOC, 0);
        }
    } else if (kind == RESOURCE_MATERIAL) {
        /* NativeSceneMaterial is four float4 values. Expose the cooked
           material buffer as a structured SRV at t2. */
        r->materials = calloc(1, (size_t)bytes);
        if (!r->materials) {
            ID3D12Resource_Release(res);
            ID3D12Heap_Release(heap);
            memset(r, 0, sizeof *r);
            return 0;
        }
        r->srv = descriptor_at(g_srv_heap, g_srv_increment, slot);
        r->has_srv = 1;
        D3D12_SHADER_RESOURCE_VIEW_DESC sd;
        memset(&sd, 0, sizeof sd);
        sd.Format = DXGI_FORMAT_UNKNOWN;
        sd.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Buffer.NumElements = (UINT)(bytes / 16);
        sd.Buffer.StructureByteStride = 16;
        ID3D12Device_CreateShaderResourceView(g_device, res, &sd, r->srv);
    } else if (kind == RESOURCE_DEPTH) {
        r->dsv = descriptor_at(g_dsv_heap, g_dsv_increment, slot);
        r->has_dsv = 1;
        D3D12_DEPTH_STENCIL_VIEW_DESC dd;
        memset(&dd, 0, sizeof dd);
        dd.Format = DXGI_FORMAT_D32_FLOAT;
        dd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        ID3D12Device_CreateDepthStencilView(g_device, res, &dd, r->dsv);
    }
    *out = native_issue_token(g_resource_tokens, slot);
    return 1;
}
uint32_t gfx_d3d12_heap_create(int64_t size, int64_t alignment) {
    if (!native_token_available()) return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (!gfx_d3d12_active() || size <= 0 || alignment <= 0)
        return 0;
    if (fault_once("heap_once", &g_fault_heap))
        return failure(FAILURE_HEAP_ALLOC, 0);
    if (alignment > 65536 || (alignment & (alignment - 1)))
        return failure(FAILURE_INVALID, 0);
    UINT64 requested_alignment = (UINT64)alignment < D3D12_ALIGN_64K ? D3D12_ALIGN_64K : (UINT64)alignment;
    UINT64 actual_size = (UINT64)size < D3D12_ALIGN_64K ? D3D12_ALIGN_64K : (UINT64)size;
    actual_size = (actual_size + requested_alignment - 1) / requested_alignment * requested_alignment;
    D3D12_HEAP_DESC d;
    memset(&d, 0, sizeof d);
    d.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    d.SizeInBytes = actual_size;
    d.Alignment = requested_alignment;
    d.Properties = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
    ID3D12Heap *heap = NULL;
    if (FAILED(ID3D12Device_CreateHeap(g_device, &d, &IID_ID3D12Heap, (void **)&heap)))
        return failure(FAILURE_HEAP_ALLOC, 0);
    for (int i = 0; i < D3D12_MAX_HEAPS; ++i)
        if (!g_heaps[i].heap) {
            g_heaps[i].heap = heap;
            g_heaps[i].size = (UINT64)actual_size;
            g_heaps[i].alignment = (UINT64)requested_alignment;
            return native_issue_token(g_heap_tokens, i);
        }
    ID3D12Heap_Release(heap);
    return 0;
}
uint8_t gfx_d3d12_heap_release(uint32_t heap) {
    int i = heap_index(heap);
    if (i < 0)
        return 0;
    if (g_active_queue >= 0)
        return 0;
    ID3D12Heap_Release(g_heaps[i].heap);
    memset(&g_heaps[i], 0, sizeof g_heaps[i]);
    return 1;
}
uint32_t gfx_d3d12_descriptor_table_create(int capacity) {
    if (!native_token_available()) return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (!gfx_d3d12_active() || g_table || g_active_queue >= 0 || capacity < 3 || capacity > 4096)
        return 0;
    for (int i = 0; i < D3D12_MAX_TABLES; ++i)
        if (!g_tables[i].heap) {
            D3D12_DESCRIPTOR_HEAP_DESC d;
            memset(&d, 0, sizeof d);
            d.NumDescriptors = (UINT)capacity;
            d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            d.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (FAILED(ID3D12Device_CreateDescriptorHeap(g_device, &d, &IID_ID3D12DescriptorHeap,
                                                         (void **)&g_tables[i].heap)))
                return 0;
            g_tables[i].capacity = (UINT)capacity;
            g_tables[i].owner = g_owner;
            g_table = &g_tables[i];
            return native_issue_token(g_table_tokens, i);
        }
    return 0;
}
uint8_t gfx_d3d12_descriptor_table_release(uint32_t table) {
    int idx = table_index(table);
    if (idx < 0 || g_active_queue >= 0)
        return 0;
    if (g_table != &g_tables[idx] || g_queues[0].next_serial > g_queues[0].completed_serial)
        return 0;
    g_table = NULL;
    ID3D12DescriptorHeap_Release(g_tables[idx].heap);
    memset(&g_tables[idx], 0, sizeof g_tables[idx]);
    return 1;
}
int32_t gfx_d3d12_owner_acquire(int64_t owner) {
    if (!gfx_d3d12_active() || owner <= 0)
        return 0;
    if (g_owner != 0 && g_owner != owner)
        return failure(FAILURE_OWNER_CONFLICT, -2);
    if (g_table && g_table->owner && g_table->owner != owner)
        return failure(FAILURE_OWNER_CONFLICT, -2);
    if (g_table)
        g_table->owner = owner;
    g_owner = owner;
    return 1;
}
int32_t gfx_d3d12_owner_release(int64_t owner) {
    if (!gfx_d3d12_active()) return 0;
    if (g_table && g_table->owner == owner)
        return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (owner <= 0 || g_owner != owner || g_active_queue >= 0)
        return 0;
    for (int i = 0; i < D3D12_MAX_RESOURCES; ++i)
        if (g_resources[i].resource && g_resources[i].owner == owner)
            return failure(FAILURE_RESOURCE_IN_USE, 0);
    for (int i = 0; i < D3D12_MAX_SAMPLERS; ++i)
        if (g_sampler_live[i] && g_sampler_owner[i] == owner)
            return failure(FAILURE_RESOURCE_IN_USE, 0);
    for (int i = 0; i < D3D12_MAX_PIPELINES; ++i)
        if (g_pipelines[i].pso && g_pipelines[i].owner == owner)
            return failure(FAILURE_RESOURCE_IN_USE, 0);
    g_profile_serial = 0;
    g_owner = 0;
    return 1;
}
uint32_t gfx_d3d12_resource_create(int kind, int64_t size, int64_t owner) {
    if (size <= 0 || kind < 1 || kind > 4)
        return 0;
    uint32_t id = 0;
    return create_placed_resource(kind, 1, 1, 1, 1, 0, (UINT64)(size > 0 ? size : 1), owner, &id) ? id : 0;
}
uint32_t gfx_d3d12_texture_create(int width, int height, int64_t owner) {
    uint32_t id = 0;
    return create_placed_resource(RESOURCE_TEXTURE, width, height, 1, 1, 0, 1, owner, &id) ? id : 0;
}
uint32_t gfx_d3d12_texture_array_create(int width, int height, int layers, int64_t owner) {
    return gfx_d3d12_texture_array_create_ex(width, height, layers, 1, 0, owner);
}
uint32_t gfx_d3d12_texture_array_create_ex(int width, int height, int layers, int mips, int srgb,
                                           int64_t owner) {
    int max_mips = 1;
    for (int size = width > height ? width : height; size > 1; size /= 2)
        max_mips++;
    if (mips < 0 || mips > max_mips)
        return 0;
    uint32_t id = 0;
    return create_placed_resource(RESOURCE_ARRAY, width, height, layers, mips ? mips : max_mips, srgb, 1,
                                  owner, &id)
               ? id
               : 0;
}
static int create_upload_buffer(UINT64 size, ID3D12Resource **out) {
    D3D12_HEAP_PROPERTIES p = heap_properties(D3D12_HEAP_TYPE_UPLOAD);
    D3D12_RESOURCE_DESC d = buffer_desc(size);
    return SUCCEEDED(ID3D12Device_CreateCommittedResource(g_device, &p, D3D12_HEAP_FLAG_NONE, &d,
                                                          D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                                                          &IID_ID3D12Resource, (void **)out));
}
static int begin_upload_if_needed(int64_t owner, int *temporary) {
    // Reset waits internally. Never let an upload drain an outstanding frame
    // after the caller saw a timeout, or disturb a recording in progress.
    if (g_active_queue >= 0 || pending_upload ||
        g_queues[QUEUE_DIRECT].next_serial > g_queues[QUEUE_DIRECT].completed_serial)
        return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (!gfx_d3d12_active() || (g_owner && g_owner != owner) ||
        !command_reset(QUEUE_DIRECT))
        return 0;
    *temporary = 1;
    g_active_queue = QUEUE_DIRECT;
    g_active_owner = owner;
    g_active_signal = g_queues[0].next_serial + 1;
    for (int i = 0; i < D3D12_MAX_RESOURCES; i++) {
        g_resources[i].saved_state = g_resources[i].state;
        g_resources[i].saved_ready = g_resources[i].ready[0];
    }
    return 1;
}

static int finish_upload(ID3D12Resource *upload) {
    UINT64 signal = g_active_signal;
    int ok = command_close_execute(0, signal) && wait_serial(0, signal);
    g_active_queue = -1;
    g_active_owner = 0;
    g_active_signal = 0;
    if (ok)
        ID3D12Resource_Release(upload);
    else {
        pending_upload = upload;
        g_probe_ok = 0;
    }
    return ok;
}
int32_t gfx_d3d12_resource_readback(uint32_t resource, k_gfx_bytes data, int64_t owner) {
    int i = resource_index(resource);
    if (!gfx_d3d12_active() || i < 0 || !data.data || data.len <= 0)
        return failure(FAILURE_INVALID, -2);
    d3d12_resource_slot *r = &g_resources[i];
    if (!owner_ok(r, owner) || owner != g_owner)
        return failure(FAILURE_OWNER_CONFLICT, -2);
    if (r->kind != RESOURCE_TEXTURE || !r->has_rtv || !r->ready[0] ||
        r->width <= 0 || r->height <= 0 || (UINT64)data.len != (UINT64)r->width * r->height * 4)
        return failure(FAILURE_INVALID, -2);
    if (g_active_queue >= 0 || pending_upload || g_queues[0].next_serial > g_queues[0].completed_serial)
        return failure(FAILURE_RESOURCE_IN_USE, -2);

    if (r->external) {
        if (!g_drawable_submitted || !g_drawable_capture || !g_capture_ready)
            return failure(FAILURE_INVALID, -2);
        return unpack_readback(r, g_drawable_capture, data) ? 1 : -3;
    }
    ID3D12Resource *buffer = new_readback_buffer(r);
    if (!buffer) return failure(FAILURE_HEAP_ALLOC, -3);
    int temporary = 0;
    if (!begin_upload_if_needed(owner, &temporary)) {
        ID3D12Resource_Release(buffer);
        return failure(FAILURE_SUBMIT, -3);
    }
    D3D12_RESOURCE_STATES prior = r->state;
    record_readback(r, buffer);
    transition_resource(r, prior);
    // finish_upload consumes one reference or retains it for recovery on failure.
    ID3D12Resource_AddRef(buffer);
    int ok = finish_upload(buffer);
    if (ok) ok = unpack_readback(r, buffer, data);
    ID3D12Resource_Release(buffer);
    return ok ? 1 : -3;
}

int32_t gfx_d3d12_resource_upload(uint32_t resource, int64_t offset, k_gfx_bytes data, int64_t owner) {
    int idx = resource_index(resource);
    if (idx < 0 || data.len <= 0 || offset < 0 || !owner_ok(&g_resources[idx], owner) ||
        (g_resources[idx].kind != RESOURCE_BUFFER && g_resources[idx].kind != RESOURCE_INDEX &&
         g_resources[idx].kind != RESOURCE_MATERIAL))
        return -2;
    if (!data.data || (UINT64)offset > g_resources[idx].uploaded ||
        (UINT64)offset + (UINT64)data.len > g_resources[idx].allocation_size)
        return -2;
    int temporary = 0;
    if (!begin_upload_if_needed(owner, &temporary))
        return -3;
    ID3D12Resource *upload = NULL;
    if (!create_upload_buffer((UINT64)data.len, &upload)) {
        if (temporary)
            gfx_d3d12_command_abort();
        return failure(FAILURE_HEAP_ALLOC, -3);
    }
    void *mapped = NULL;
    D3D12_RANGE range = {0, 0};
    if (FAILED(ID3D12Resource_Map(upload, 0, &range, &mapped))) {
        ID3D12Resource_Release(upload);
        if (temporary)
            gfx_d3d12_command_abort();
        return -3;
    }
    memcpy(mapped, data.data, (size_t)data.len);
    ID3D12Resource_Unmap(upload, 0, NULL);
    transition_resource(&g_resources[idx], D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyBufferRegion(g_queues[g_active_queue].list, g_resources[idx].resource,
                                               (UINT64)offset, upload, 0, (UINT64)data.len);
    transition_resource(&g_resources[idx], (g_resources[idx].kind == RESOURCE_INDEX)
                                               ? D3D12_RESOURCE_STATE_INDEX_BUFFER
                                           : (g_resources[idx].kind == RESOURCE_MATERIAL)
                                               ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                                               : D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    g_resources[idx].last_serial = (uint64_t)g_active_signal;
    if (!finish_upload(upload))
        return -3;
    if (g_resources[idx].materials)
        memcpy((uint8_t *)g_resources[idx].materials + offset, data.data, data.len);
    if (g_resources[idx].indices) {
        memcpy(g_resources[idx].indices + (size_t)offset, data.data, (size_t)data.len);
        native_indices_changed(&g_resources[idx].index_cache);
    }
    const UINT64 end = (UINT64)offset + (UINT64)data.len;
    if (end > g_resources[idx].uploaded) g_resources[idx].uploaded = end;
    return 1;
}

static int decode_image(const uint8_t *bytes, size_t length, uint8_t **out, UINT *width, UINT *height) {
    if (!bytes || length > UINT_MAX || !length || !out || !width || !height)
        return 0;
    if (length >= 8 && !memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) &&
        (length < 20 || memcmp(bytes + length - 8, "IEND\xae\x42\x60\x82", 8)))
        return 0;
    IWICImagingFactory *factory = NULL;
    IStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *converter = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                (void **)&factory)))
        return 0;
    stream = SHCreateMemStream(bytes, (UINT)length);
    if (!stream ||
        FAILED(IWICImagingFactory_CreateDecoderFromStream(factory, stream, NULL, WICDecodeMetadataCacheOnLoad,
                                                          &decoder)) ||
        FAILED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)) ||
        FAILED(IWICImagingFactory_CreateFormatConverter(factory, &converter)) ||
        FAILED(IWICFormatConverter_Initialize(converter, (IWICBitmapSource *)frame,
                                              &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL,
                                              0.0, WICBitmapPaletteTypeCustom))) {
        if (converter)
            IWICFormatConverter_Release(converter);
        if (frame)
            IWICBitmapFrameDecode_Release(frame);
        if (decoder)
            IWICBitmapDecoder_Release(decoder);
        if (stream)
            IStream_Release(stream);
        IWICImagingFactory_Release(factory);
        return 0;
    }
    UINT w = 0, h = 0;
    IWICBitmapSource_GetSize((IWICBitmapSource *)converter, &w, &h);
    uint8_t *rgba = w && h && w <= 16384 && h <= 16384 ? (uint8_t *)malloc((size_t)w * h * 4) : NULL;
    if (!rgba || FAILED(IWICFormatConverter_CopyPixels(converter, NULL, w * 4, w * h * 4, rgba))) {
        free(rgba);
        rgba = NULL;
    }
    if (converter)
        IWICFormatConverter_Release(converter);
    if (frame)
        IWICBitmapFrameDecode_Release(frame);
    if (decoder)
        IWICBitmapDecoder_Release(decoder);
    if (stream)
        IStream_Release(stream);
    IWICImagingFactory_Release(factory);
    if (!rgba)
        return 0;
    *out = rgba;
    *width = w;
    *height = h;
    return 1;
}
static int texture_upload_pixels_mip(uint32_t resource, int layer, int mip, const uint8_t *pixels, UINT width,
                                     UINT height, int64_t owner) {
    int idx = resource_index(resource);
    if (idx < 0 || !owner_ok(&g_resources[idx], owner) ||
        (g_resources[idx].kind != RESOURCE_TEXTURE && g_resources[idx].kind != RESOURCE_ARRAY) || layer < 0 ||
        layer >= g_resources[idx].layers || mip < 0 || mip >= g_resources[idx].mips || width == 0 ||
        height == 0 || !pixels ||
        width != (UINT)(g_resources[idx].width >> mip ? g_resources[idx].width >> mip : 1) ||
        height != (UINT)(g_resources[idx].height >> mip ? g_resources[idx].height >> mip : 1))
        return -2;
    int temporary = 0;
    if (!begin_upload_if_needed(owner, &temporary))
        return -3;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    UINT rows = 0;
    UINT64 row_bytes = 0, total = 0;
    D3D12_RESOURCE_DESC rd;
    g_resources[idx].resource->lpVtbl->GetDesc(g_resources[idx].resource, &rd);
    ID3D12Device_GetCopyableFootprints(g_device, &rd, (UINT)(layer * g_resources[idx].mips + mip), 1, 0,
                                       &footprint, &rows, &row_bytes, &total);
    ID3D12Resource *upload = NULL;
    if (!create_upload_buffer(total, &upload)) {
        if (temporary)
            gfx_d3d12_command_abort();
        return -3;
    }
    uint8_t *mapped = NULL;
    D3D12_RANGE r = {0, 0};
    if (FAILED(ID3D12Resource_Map(upload, 0, &r, (void **)&mapped))) {
        ID3D12Resource_Release(upload);
        if (temporary)
            gfx_d3d12_command_abort();
        return -3;
    }
    for (UINT y = 0; y < rows; ++y)
        memcpy(mapped + footprint.Offset + (size_t)y * footprint.Footprint.RowPitch,
               pixels + (size_t)y * width * 4, (size_t)width * 4);
    ID3D12Resource_Unmap(upload, 0, NULL);
    D3D12_TEXTURE_COPY_LOCATION src, dst;
    memset(&src, 0, sizeof src);
    memset(&dst, 0, sizeof dst);
    src.pResource = upload;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = footprint;
    dst.pResource = g_resources[idx].resource;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = (UINT)(layer * g_resources[idx].mips + mip);
    transition_resource(&g_resources[idx], D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyTextureRegion(g_queues[g_active_queue].list, &dst, 0, 0, 0, &src, NULL);
    transition_resource(&g_resources[idx], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    g_resources[idx].last_serial = (uint64_t)g_active_signal;
    if (!finish_upload(upload))
        return -3;
    g_resources[idx].ready[layer] = mip + 1 == g_resources[idx].mips;
    return 1;
}
static int texture_upload_pixels(uint32_t resource, int layer, const uint8_t *pixels, UINT width, UINT height,
                                 int64_t owner) {
    return texture_upload_pixels_mip(resource, layer, 0, pixels, width, height, owner);
}
int32_t gfx_d3d12_texture_upload(uint32_t resource, k_gfx_bytes data, int64_t owner) {
    int idx = resource_index(resource);
    if (idx < 0 || g_resources[idx].external || g_resources[idx].kind != RESOURCE_TEXTURE ||
        data.len < (int64_t)g_resources[idx].width * g_resources[idx].height * 4)
        return -2;
    return texture_upload_pixels(resource, 0, data.data, (UINT)g_resources[idx].width,
                                 (UINT)g_resources[idx].height, owner);
}
int32_t gfx_d3d12_texture_array_upload(uint32_t resource, int layer, k_gfx_bytes data, int64_t owner) {
    int idx = resource_index(resource);
    if (idx < 0 || g_resources[idx].kind != RESOURCE_ARRAY || g_resources[idx].mips != 1 ||
        data.len < (int64_t)g_resources[idx].width * g_resources[idx].height * 4)
        return -2;
    return texture_upload_pixels(resource, layer, data.data, (UINT)g_resources[idx].width,
                                 (UINT)g_resources[idx].height, owner);
}
int32_t gfx_d3d12_texture_array_upload_image(uint32_t resource, int layer, k_gfx_bytes data, int64_t owner) {
    return gfx_d3d12_texture_array_upload_image_ex(resource, layer, data, 0, owner);
}
int32_t gfx_d3d12_texture_array_upload_image_ex(uint32_t resource, int layer, k_gfx_bytes data,
                                                int generate_mips, int64_t owner) {
    int idx = resource_index(resource);
    if (idx < 0 || !owner_ok(&g_resources[idx], owner) || g_resources[idx].kind != RESOURCE_ARRAY ||
        layer < 0 || layer >= g_resources[idx].layers || (!generate_mips && g_resources[idx].mips > 1))
        return -2;
    uint8_t *rgba = NULL;
    UINT w = 0, h = 0;
    if (!decode_image(data.data, (size_t)data.len, &rgba, &w, &h))
        return failure(FAILURE_INVALID, -2);
    int result = texture_upload_pixels_mip(resource, layer, 0, rgba, w, h, owner);
    if (result == 1 && generate_mips && g_resources[idx].mips > 1) {
        uint8_t *current = rgba;
        UINT cw = w, ch = h;
        for (int mip = 1; mip < g_resources[idx].mips && result == 1; ++mip) {
            UINT nw = cw > 1 ? cw / 2 : 1, nh = ch > 1 ? ch / 2 : 1;
            uint8_t *next = (uint8_t *)malloc((size_t)nw * nh * 4);
            if (!next) {
                result = failure(FAILURE_HEAP_ALLOC, -3);
                break;
            }
            for (UINT y = 0; y < nh; ++y)
                for (UINT x = 0; x < nw; ++x) {
                    UINT sx = x * 2, sy = y * 2, count = 0;
                    unsigned sum[4] = {0, 0, 0, 0};
                    for (UINT oy = 0; oy < 2 && sy + oy < ch; ++oy)
                        for (UINT ox = 0; ox < 2 && sx + ox < cw; ++ox) {
                            const uint8_t *p = current + ((size_t)(sy + oy) * cw + sx + ox) * 4;
                            for (int c = 0; c < 4; ++c)
                                sum[c] += p[c];
                            ++count;
                        }
                    uint8_t *q = next + ((size_t)y * nw + x) * 4;
                    for (int c = 0; c < 4; ++c)
                        q[c] = (uint8_t)(sum[c] / count);
                }
            if (current != rgba)
                free(current);
            result = texture_upload_pixels_mip(resource, layer, mip, next, nw, nh, owner);
            current = next;
            cw = nw;
            ch = nh;
        }
        if (current != rgba)
            free(current);
    }
    free(rgba);
    return result;
}
uint32_t gfx_d3d12_texture_array_create_image(k_gfx_bytes data, int layers, int mips, int srgb,
                                              int64_t owner) {
    uint8_t *rgba = NULL;
    UINT w = 0, h = 0;
    if (!decode_image(data.data, (size_t)data.len, &rgba, &w, &h))
        return 0;
    uint32_t id = gfx_d3d12_texture_array_create_ex((int)w, (int)h, layers, mips, srgb, owner);
    free(rgba);
    return id;
}
uint32_t gfx_d3d12_depth_create(int width, int height, int64_t owner) {
    uint32_t id = 0;
    return create_placed_resource(RESOURCE_DEPTH, width, height, 1, 1, 0, 1, owner, &id) ? id : 0;
}
int32_t gfx_d3d12_resource_info(uint32_t resource, int field) {
    int i = resource_index(resource);
    if (i < 0)
        return 0;
    if (field == INFO_WIDTH)
        return g_resources[i].width;
    if (field == INFO_HEIGHT)
        return g_resources[i].height;
    if (field == INFO_MIPS)
        return g_resources[i].mips;
    if (field == INFO_SRGB)
        return g_resources[i].srgb;
    return 0;
}
int32_t gfx_d3d12_resource_use(uint32_t resource, int64_t owner) {
    int i = resource_index(resource);
    return i >= 0 && owner_ok(&g_resources[i], owner) ? 1 : -2;
}
uint8_t gfx_d3d12_resource_release(uint32_t resource, int64_t owner) {
    int i = resource_index(resource);
    if (i < 0 || !owner_ok(&g_resources[i], owner))
        return 0;
    if (g_queues[0].next_serial > g_queues[0].completed_serial)
        return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (g_resources[i].external) {
        if (!g_drawable_submitted || g_active_queue >= 0 ||
            g_resources[i].state != D3D12_RESOURCE_STATE_PRESENT || (g_drawable_capture && !g_capture_ready))
            return 0;
        clear_drawable_capture();
        g_resources[i].owner = 0;
        g_drawable_token = 0;
        g_drawable_slot = -1;
        return 1;
    }
    if (g_active_queue >= 0 ||
        (g_resources[i].last_serial && g_resources[i].last_serial > g_queues[QUEUE_DIRECT].completed_serial))
        return (uint8_t)failure(FAILURE_RESOURCE_IN_USE, 0);
    free(g_resources[i].indices);
    free(g_resources[i].materials);
    if (g_resources[i].resource)
        ID3D12Resource_Release(g_resources[i].resource);
    if (g_resources[i].heap)
        ID3D12Heap_Release(g_resources[i].heap);
    memset(&g_resources[i], 0, sizeof g_resources[i]);
    return 1;
}
uint32_t gfx_d3d12_sampler_create(int min_filter, int mag_filter, int mip_filter, int wrap_u, int wrap_v,
                                  float anisotropy, int64_t owner) {
    if (!native_token_available()) return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (!gfx_d3d12_active() || owner <= 0 || (g_owner && g_owner != owner) || g_active_queue >= 0 ||
        (unsigned)wrap_u > 2 || (unsigned)wrap_v > 2 || (unsigned)min_filter > 1 ||
        (unsigned)mag_filter > 1 || (unsigned)mip_filter > 1 || !(anisotropy >= 0 && anisotropy <= 16))
        return 0;
    for (int i = 0; i < D3D12_MAX_SAMPLERS; i++)
        if (!g_sampler_live[i]) {
            D3D12_SAMPLER_DESC d = {0};
            d.Filter = anisotropy > 1 ? D3D12_FILTER_ANISOTROPIC
                                      : (D3D12_FILTER)((min_filter << 4) | (mag_filter << 2) | mip_filter);
            d.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            d.AddressU = (D3D12_TEXTURE_ADDRESS_MODE)(1 + wrap_u);
            d.AddressV = (D3D12_TEXTURE_ADDRESS_MODE)(1 + wrap_v);
            d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            d.MaxAnisotropy = anisotropy > 1 ? (UINT)(anisotropy > 16 ? 16 : anisotropy) : 1;
            d.MinLOD = 0;
            d.MaxLOD = D3D12_FLOAT32_MAX;
            D3D12_CPU_DESCRIPTOR_HANDLE h = descriptor_at(g_sampler_heap, g_sampler_increment, i);
            ID3D12Device_CreateSampler(g_device, &d, h);
            g_sampler_live[i] = 1;
            g_sampler_owner[i] = owner;
            return native_issue_token(g_sampler_tokens, i);
        }
    return 0;
}
uint8_t gfx_d3d12_sampler_release(uint32_t sampler, int64_t owner) {
    int sampler_slot = sampler_index(sampler);
    if (sampler_slot < 0 ||
        g_sampler_owner[sampler_slot] != owner || g_active_queue >= 0 ||
        g_queues[0].next_serial > g_queues[0].completed_serial)
        return 0;
    g_sampler_live[sampler_slot] = 0;
    g_sampler_owner[sampler_slot] = 0;
    return 1;
}

static ID3DBlob *compile_shader(const char *source, const char *target) {
    ID3DBlob *blob = NULL, *errors = NULL;
    UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS;
#ifdef K_GFX_D3D12_E2E
    if (g_probing && fault_once("shader_once", &bad_shader)) source = "invalid shader";
#endif
    HRESULT hr =
        D3DCompile(source, strlen(source), NULL, NULL, NULL, "main", target, flags, 0, &blob, &errors);
    if (FAILED(hr)) {
        fprintf(stderr, "D3DCompile %s failed 0x%08lx %s\n", target, (unsigned long)hr,
                errors ? (const char *)ID3D10Blob_GetBufferPointer(errors) : "");
        if (blob) ID3D10Blob_Release(blob);
        blob = NULL;
        failure_void(FAILURE_SUBMIT);
    }
    if (errors) ID3D10Blob_Release(errors);
#ifdef K_GFX_D3D12_E2E
    if (blob && ID3D10Blob_GetBufferSize(blob))
        shader_mask |= !strcmp(target, "vs_5_0") ? 1u : !strcmp(target, "ps_5_0") ? 2u :
                       !strcmp(target, "cs_5_0") ? 4u : 0u;
#endif
    return blob;
}
static int create_pipeline_objects(int kind, int depth, ID3D12RootSignature **root_out,
                                   ID3D12PipelineState **pso_out) {
    const char *vs_text = "struct V { float4 p:POSITION; float4 c:COLOR; float2 uv:TEXCOORD0; };"
                          "struct O { float4 p:SV_POSITION; float4 c:COLOR; float2 uv:TEXCOORD0; };"
                          "O main(V v){ O o; o.p=v.p; o.c=v.c; o.uv=v.uv; return o; }";
    const char *post_vs_text = "float4 main(uint id:SV_VertexID):SV_POSITION{ float2 p[3] = { float2(-1,-1), "
                               "float2(-1,3), float2(3,-1) }; return float4(p[id],0,1); }";
    const char *ps_text =
        "float4 main(float4 p:SV_POSITION,float4 c:COLOR,float2 uv:TEXCOORD0):SV_TARGET{return c;}";
    // Bind validation and the Metal shader truncate nonnegative layer IDs.
    // Explicitly select that slice before D3D rounds array coordinates.
    const char *mesh_ps_text =
        "Texture2DArray AlbedoSrgb:register(t0); Texture2DArray AlbedoLinear:register(t1);"
        "StructuredBuffer<float4> Materials:register(t2); SamplerState Samp:register(s0);"
        "cbuffer Draw:register(b0){uint MaterialSlot;}"
        "float4 main(float4 p:SV_POSITION,float4 c:COLOR,float2 uv:TEXCOORD0):SV_TARGET{"
        "uint i=MaterialSlot*4;float4 m=Materials[i];float4 l=Materials[i+2];float e=Materials[i+3].x;"
        "float4 a=AlbedoSrgb.Sample(Samp,float3(uv,floor(Materials[i+1].z)));"
        "float n=l.x<0?0.5:AlbedoLinear.Sample(Samp,float3(uv,floor(l.x))).b;"
        "float r=l.y<0?0.5:AlbedoLinear.Sample(Samp,float3(uv,floor(l.y))).g;"
        "float b=l.z<0?0:AlbedoLinear.Sample(Samp,float3(uv,floor(l.z))).b;"
        "float ao=l.w<0?1:AlbedoLinear.Sample(Samp,float3(uv,floor(l.w))).r;"
        "float3 emission=e<0?float3(0,0,0):AlbedoSrgb.Sample(Samp,float3(uv,floor(e))).rgb;"
        "float f=lerp(0.65,1,ao)*lerp(1,0.8,r)*lerp(1,1.05,b)*clamp(n,0.5,1);"
        "return float4((a.rgb*c.rgb*f+emission)*m.rgb,a.a*c.a*m.a);}";
    const char *post_ps_text =
        "StructuredBuffer<float4> Materials:register(t2);Texture2D PostTex:register(t0); SamplerState "
        "Samp:register(s0);"
        "float4 main(float4 p:SV_POSITION):SV_TARGET{uint w,h; PostTex.GetDimensions(w,h); float4 "
        "a=PostTex.Sample(Samp,p.xy/float2(w,h));float2 m=Materials[1].xy;return "
        "float4(a.rgb*(exp2(m.x)+m.y),a.a);}";
    const char *cs_text = "[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID){}";
    ID3DBlob *vs = NULL, *ps = NULL, *cs = NULL, *sig = NULL, *errors = NULL;
    D3D12_DESCRIPTOR_RANGE srv_range, sampler_range;
    D3D12_ROOT_PARAMETER params[3];
    memset(&srv_range, 0, sizeof srv_range);
    memset(&sampler_range, 0, sizeof sampler_range);
    memset(params, 0, sizeof params);
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 3;
    srv_range.BaseShaderRegister = 0;
    srv_range.RegisterSpace = 0;
    srv_range.OffsetInDescriptorsFromTableStart = 0;
    sampler_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    sampler_range.NumDescriptors = 1;
    sampler_range.BaseShaderRegister = 0;
    sampler_range.RegisterSpace = 0;
    sampler_range.OffsetInDescriptorsFromTableStart = 0;
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].ShaderVisibility = kind == 2 ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
    params[0].DescriptorTable.NumDescriptorRanges = 1;
    params[0].DescriptorTable.pDescriptorRanges = &srv_range;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].ShaderVisibility = kind == 2 ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &sampler_range;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].ShaderVisibility = kind == 2 ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_PIXEL;
    params[2].Constants.Num32BitValues = 1;
    params[2].Constants.ShaderRegister = 0;
    D3D12_ROOT_SIGNATURE_DESC rsd;
    memset(&rsd, 0, sizeof rsd);
    rsd.NumParameters = 3;
    rsd.pParameters = params;
    rsd.Flags = kind == 2 ? D3D12_ROOT_SIGNATURE_FLAG_NONE
                          : D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &errors))) {
        if (errors)
            ID3D10Blob_Release(errors);
        return 0;
    }
    ID3D12RootSignature *root = NULL;
    if (FAILED(ID3D12Device_CreateRootSignature(g_device, 0, ID3D10Blob_GetBufferPointer(sig),
                                                ID3D10Blob_GetBufferSize(sig), &IID_ID3D12RootSignature,
                                                (void **)&root))) {
        ID3D10Blob_Release(sig);
        return 0;
    }
    ID3D10Blob_Release(sig);
    if (kind == 2) {
        cs = compile_shader(cs_text, "cs_5_0");
        if (!cs) {
            ID3D12RootSignature_Release(root);
            return 0;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC d;
        memset(&d, 0, sizeof d);
        d.pRootSignature = root;
        d.CS.pShaderBytecode = ID3D10Blob_GetBufferPointer(cs);
        d.CS.BytecodeLength = ID3D10Blob_GetBufferSize(cs);
        ID3D12PipelineState *pso = NULL;
        HRESULT hr =
            ID3D12Device_CreateComputePipelineState(g_device, &d, &IID_ID3D12PipelineState, (void **)&pso);
        ID3D10Blob_Release(cs);
        if (FAILED(hr)) {
            ID3D12RootSignature_Release(root);
            return 0;
        }
        *root_out = root;
        *pso_out = pso;
        return 1;
    }
    vs = compile_shader(kind == 4 ? post_vs_text
                        : kind == 1
                            ? "struct O{float4 p:SV_POSITION;float4 c:COLOR;float2 uv:TEXCOORD0;}; O "
                              "main(float4 p:POSITION,float4 c:COLOR){O o;o.p=p;o.c=c;o.uv=0;return o;}"
                            : vs_text,
                        "vs_5_0");
    ps = compile_shader(ps_text, "ps_5_0");
    if (!vs || !ps) {
        if (vs)
            ID3D10Blob_Release(vs);
        if (ps)
            ID3D10Blob_Release(ps);
        ID3D12RootSignature_Release(root);
        return 0;
    }
    D3D12_INPUT_ELEMENT_DESC input[3];
    memset(input, 0, sizeof input);
    input[0].SemanticName = "POSITION";
    input[0].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    input[0].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
    input[1].SemanticName = "COLOR";
    input[1].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    input[1].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
    input[1].AlignedByteOffset = 16;
    input[2].SemanticName = "TEXCOORD";
    input[2].Format = DXGI_FORMAT_R32G32_FLOAT;
    input[2].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
    input[2].AlignedByteOffset = 32;
    if (kind == 3) {
        ID3D10Blob_Release(ps);
        ps = compile_shader(mesh_ps_text, "ps_5_0");
        if (!ps) {
            ID3D10Blob_Release(vs);
            ID3D12RootSignature_Release(root);
            return 0;
        }
    } else if (kind == 4) {
        ID3D10Blob_Release(ps);
        ps = compile_shader(post_ps_text, "ps_5_0");
        if (!ps) {
            ID3D10Blob_Release(vs);
            ID3D12RootSignature_Release(root);
            return 0;
        }
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
    memset(&d, 0, sizeof d);
    d.pRootSignature = root;
    d.VS.pShaderBytecode = ID3D10Blob_GetBufferPointer(vs);
    d.VS.BytecodeLength = ID3D10Blob_GetBufferSize(vs);
    d.PS.pShaderBytecode = ID3D10Blob_GetBufferPointer(ps);
    d.PS.BytecodeLength = ID3D10Blob_GetBufferSize(ps);
    d.InputLayout.pInputElementDescs = input;
    d.InputLayout.NumElements = kind == 4 ? 0 : kind == 1 ? 2 : 3;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.SampleMask = UINT_MAX;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.DSVFormat = depth ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.RasterizerState.FrontCounterClockwise = TRUE;
    d.RasterizerState.DepthClipEnable = TRUE;
    D3D12_RENDER_TARGET_BLEND_DESC *blend = &d.BlendState.RenderTarget[0];
    blend->SrcBlend = blend->SrcBlendAlpha = D3D12_BLEND_ONE;
    blend->DestBlend = blend->DestBlendAlpha = D3D12_BLEND_ZERO;
    blend->BlendOp = blend->BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend->LogicOp = D3D12_LOGIC_OP_NOOP;
    blend->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.DepthStencilState.FrontFace.StencilFailOp = D3D12_STENCIL_OP_KEEP;
    d.DepthStencilState.FrontFace.StencilDepthFailOp = D3D12_STENCIL_OP_KEEP;
    d.DepthStencilState.FrontFace.StencilPassOp = D3D12_STENCIL_OP_KEEP;
    d.DepthStencilState.FrontFace.StencilFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    d.DepthStencilState.BackFace = d.DepthStencilState.FrontFace;
    d.DepthStencilState.DepthEnable = depth;
    d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    ID3D12PipelineState *pso = NULL;
    HRESULT hr =
        ID3D12Device_CreateGraphicsPipelineState(g_device, &d, &IID_ID3D12PipelineState, (void **)&pso);
    ID3D10Blob_Release(vs);
    ID3D10Blob_Release(ps);
    if (FAILED(hr)) {
        ID3D12RootSignature_Release(root);
        return 0;
    }
    *root_out = root;
    *pso_out = pso;
    return 1;
}
uint32_t gfx_d3d12_pipeline_create(int kind, int64_t owner) {
    if (!native_token_available()) return failure(FAILURE_RESOURCE_IN_USE, 0);
    if (!gfx_d3d12_active() || owner <= 0 || (g_owner != 0 && g_owner != owner) || (kind < 1 || kind > 4))
        return 0;
    for (int i = 0; i < D3D12_MAX_PIPELINES; ++i)
        if (!g_pipelines[i].pso) {
            ID3D12RootSignature *root = NULL;
            ID3D12PipelineState *pso = NULL;
            if (!create_pipeline_objects(kind, 0, &root, &pso))
                return 0;
            if (kind == 3 || kind == 1) {
                ID3D12RootSignature *other = NULL;
                if (!create_pipeline_objects(kind, 1, &other, &g_pipelines[i].depth_pso)) {
                    ID3D12RootSignature_Release(root);
                    ID3D12PipelineState_Release(pso);
                    return 0;
                }
                ID3D12RootSignature_Release(other);
            }
            g_pipelines[i].root = root;
            g_pipelines[i].pso = pso;
            g_pipelines[i].kind = kind;
            g_pipelines[i].owner = owner;
            return native_issue_token(g_pipeline_tokens, i);
        }
    return 0;
}
uint8_t gfx_d3d12_pipeline_release(uint32_t pipeline, int64_t owner) {
    int i = pipeline_index(pipeline);
    if (i < 0 || g_pipelines[i].owner != owner || g_active_queue >= 0 ||
        g_queues[0].next_serial > g_queues[0].completed_serial ||
        g_queues[1].next_serial > g_queues[1].completed_serial)
        return 0;
    if (g_pipelines[i].depth_pso)
        ID3D12PipelineState_Release(g_pipelines[i].depth_pso);
    ID3D12PipelineState_Release(g_pipelines[i].pso);
    ID3D12RootSignature_Release(g_pipelines[i].root);
    memset(&g_pipelines[i], 0, sizeof g_pipelines[i]);
    return 1;
}

static void start_target(int i, int depth) {
    d3d12_resource_slot *rt = &g_resources[i];
    ID3D12GraphicsCommandList *cmd = g_queues[0].list;
    float black[4] = {0, 0, 0, 1};
    ID3D12GraphicsCommandList_ClearRenderTargetView(cmd, rt->rtv, black, 0, NULL);
    D3D12_VIEWPORT vp = {0, 0, (float)rt->width, (float)rt->height, 0, 1};
    D3D12_RECT rect = {0, 0, rt->width, rt->height};
    ID3D12GraphicsCommandList_RSSetViewports(cmd, 1, &vp);
    ID3D12GraphicsCommandList_RSSetScissorRects(cmd, 1, &rect);
    g_target = i;
    g_depth = depth;
    g_encoder_kind = 1;
}
int32_t gfx_d3d12_render_encoder_begin(uint32_t resource, int64_t owner) {
    int i = resource_index(resource);
    if (g_active_owner != owner || g_active_queue != QUEUE_DIRECT || i < 0 ||
        !owner_ok(&g_resources[i], owner) || !g_resources[i].has_rtv || g_encoder_kind)
        return -2;
    if (g_present_pending && g_resources[i].external) return -2;
    if (!start_pass_timestamp(K_GFX_NATIVE_PASS_RENDER)) return -2;
    transition_resource(&g_resources[i], D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12GraphicsCommandList_OMSetRenderTargets(g_queues[QUEUE_DIRECT].list, 1, &g_resources[i].rtv, FALSE,
                                                 NULL);
    start_target(i, 0);
    return 1;
}
int32_t gfx_d3d12_render_encoder_begin_depth(uint32_t color, uint32_t depth, int64_t owner) {
    int ci = resource_index(color), di = resource_index(depth);
    if (g_active_owner != owner || g_active_queue != QUEUE_DIRECT || ci < 0 || di < 0 ||
        !owner_ok(&g_resources[ci], owner) || !owner_ok(&g_resources[di], owner) ||
        (g_present_pending && g_resources[ci].external) ||
        !g_resources[ci].has_rtv || !g_resources[di].has_dsv ||
        g_resources[di].width != g_resources[ci].width || g_resources[di].height != g_resources[ci].height ||
        g_encoder_kind)
        return -2;
    if (!start_pass_timestamp(K_GFX_NATIVE_PASS_RENDER)) return -2;
    transition_resource(&g_resources[ci], D3D12_RESOURCE_STATE_RENDER_TARGET);
    transition_resource(&g_resources[di], D3D12_RESOURCE_STATE_DEPTH_WRITE);
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = g_resources[di].dsv;
    ID3D12GraphicsCommandList_OMSetRenderTargets(g_queues[QUEUE_DIRECT].list, 1, &g_resources[ci].rtv, FALSE,
                                                 &dsv);
    ID3D12GraphicsCommandList_ClearDepthStencilView(g_queues[0].list, dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0,
                                                    NULL);
    start_target(ci, 1);
    return 1;
}
int32_t gfx_d3d12_compute_encoder_begin(int64_t owner) {
    if ((g_active_queue != QUEUE_DIRECT && g_active_queue != QUEUE_COMPUTE) || g_active_owner != owner ||
        g_encoder_kind)
        return -2;
    if (!start_pass_timestamp(K_GFX_NATIVE_PASS_COMPUTE)) return -2;
    g_encoder_kind = 2;
    return 1;
}
static int draw_setup(uint32_t pipeline, uint32_t vertex, int64_t owner, int kind) {
    int pi = pipeline_index(pipeline), vi = resource_index(vertex);
    if (g_active_owner != owner || g_active_queue != QUEUE_DIRECT || g_encoder_kind != 1 || pi < 0 ||
        vi < 0 || g_resources[vi].kind != RESOURCE_BUFFER || !g_resources[vi].uploaded ||
        g_pipelines[pi].kind != kind || g_pipelines[pi].owner != owner || !owner_ok(&g_resources[vi], owner))
        return 0;
    transition_resource(&g_resources[vi], D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    ID3D12DescriptorHeap *heaps[2] = {binding_srv_heap(), g_sampler_heap};
    ID3D12GraphicsCommandList_SetDescriptorHeaps(g_queues[QUEUE_DIRECT].list, 2, heaps);
    ID3D12GraphicsCommandList_SetPipelineState(g_queues[QUEUE_DIRECT].list,
                                               g_depth ? g_pipelines[pi].depth_pso : g_pipelines[pi].pso);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(g_queues[QUEUE_DIRECT].list, g_pipelines[pi].root);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(g_queues[QUEUE_DIRECT].list,
                                                     D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW vb;
    vb.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(g_resources[vi].resource);
    vb.SizeInBytes = (UINT)g_resources[vi].uploaded;
    vb.StrideInBytes = kind == 1 ? 32 : 48;
    ID3D12GraphicsCommandList_IASetVertexBuffers(g_queues[QUEUE_DIRECT].list, 0, 1, &vb);
    return 1;
}
static int bind_graphics_descriptors(uint32_t srgb, uint32_t linear, uint32_t material, uint32_t sampler,
                                     int material_slot, int64_t owner, int post) {
    int sampler_slot = sampler_index(sampler);
    int si = resource_index(srgb), li = resource_index(linear), mi = resource_index(material);
    if (si < 0 || li < 0 || mi < 0 || !owner_ok(&g_resources[si], owner) ||
        !owner_ok(&g_resources[li], owner) || !owner_ok(&g_resources[mi], owner) ||
        !g_resources[si].has_srv || !g_resources[li].has_srv || !g_resources[mi].has_srv ||
        sampler_slot < 0 || g_sampler_owner[sampler_slot] != owner)
        return 0;
    int ids[3] = {si, li, mi};
    d3d12_resource_slot *m = &g_resources[mi];
    if (material_slot < 0 || !m->materials || (UINT64)material_slot >= m->uploaded / 64 || si == g_target ||
        li == g_target)
        return 0;
    if (post) {
        if (g_resources[si].kind != RESOURCE_TEXTURE || !g_resources[si].ready[0])
            return 0;
    } else {
        if (g_resources[si].kind != RESOURCE_ARRAY || g_resources[li].kind != RESOURCE_ARRAY)
            return 0;
        float *data = m->materials + (size_t)material_slot * 16;
        for (int k = 0; k < 6; k++) {
            float layer = data[k ? 7 + k : 6];
            if (k && layer == -1)
                continue;
            d3d12_resource_slot *r = &g_resources[ids[k > 0 && k < 5]];
            if (!(layer >= 0 && layer < r->layers) || !r->ready[(int)layer])
                return 0;
        }
    }
    // Each recorded draw owns an immutable slice through the direct fence.
    if ((g_table && g_table->owner != owner) ||
        g_cursor + D3D12_BIND_SRV_COUNT > (g_table ? g_table->capacity : 4096))
        return 0;
    ID3D12DescriptorHeap *heaps[2] = {binding_srv_heap(), g_sampler_heap};
    ID3D12GraphicsCommandList *cmd = g_queues[0].list;
    for (int i = 0; i < 3; i++) {
        transition_resource(&g_resources[ids[i]], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        ID3D12Device_CopyDescriptorsSimple(g_device, 1,
                                           descriptor_at(heaps[0], g_srv_increment, g_cursor + i),
                                           g_resources[ids[i]].srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    ID3D12GraphicsCommandList_SetDescriptorHeaps(cmd, 2, heaps);
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        cmd, 0, gpu_descriptor_at(heaps[0], g_srv_increment, g_cursor));
    ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(
        cmd, 1, gpu_descriptor_at(heaps[1], g_sampler_increment, sampler_slot));
    ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstant(cmd, 2, material_slot, 0);
    g_cursor += D3D12_BIND_SRV_COUNT;
    return 1;
}
int32_t gfx_d3d12_draw(uint32_t p, uint32_t v, int n, int instances, int64_t owner) {
    return gfx_d3d12_draw_range(p, v, 0, n, instances, owner);
}
int32_t gfx_d3d12_draw_range(uint32_t pipeline, uint32_t vertex_buffer, int vertex_offset, int vertex_count,
                             int instance_count, int64_t owner) {
    if (vertex_offset < 0 || vertex_count <= 0 || instance_count <= 0 ||
        !draw_setup(pipeline, vertex_buffer, owner, 1) ||
        (UINT64)vertex_offset + vertex_count > g_resources[resource_index(vertex_buffer)].uploaded / 32)
        return -2;
    ID3D12GraphicsCommandList_DrawInstanced(g_queues[QUEUE_DIRECT].list, (UINT)vertex_count,
                                            (UINT)instance_count, (UINT)vertex_offset, 0);
    return 1;
}
static uint32_t first_sampler_token(int64_t owner) {
    for (int i = 0; i < D3D12_MAX_SAMPLERS; ++i)
        if (g_sampler_live[i] && g_sampler_owner[i] == owner)
            return g_sampler_tokens[i];
    return 0;
}

int32_t gfx_d3d12_draw_indexed(uint32_t pipeline, uint32_t vertex_buffer, uint32_t index_buffer,
                               int index_offset, int index_count, uint32_t texture, uint32_t material,
                               int material_slot, int64_t owner) {
    uint32_t sampler = first_sampler_token(owner);
    if (!sampler) return -2;
    return gfx_d3d12_draw_indexed_textures(pipeline, vertex_buffer, index_buffer, index_offset,
                                           index_count, texture, texture, material, sampler,
                                           material_slot, owner);
}
int32_t gfx_d3d12_draw_indexed_textures(uint32_t pipeline, uint32_t vertex_buffer, uint32_t index_buffer,
                                        int index_offset, int index_count, uint32_t srgb, uint32_t linear,
                                        uint32_t material, uint32_t sampler, int material_slot,
                                        int64_t owner) {
    int ii = resource_index(index_buffer), vi = resource_index(vertex_buffer);
    if (ii < 0 || vi < 0 || g_resources[ii].kind != RESOURCE_INDEX ||
        g_resources[vi].kind != RESOURCE_BUFFER || !owner_ok(&g_resources[ii], owner) ||
        !owner_ok(&g_resources[vi], owner) ||
        !native_indices_fit(&g_resources[ii].index_cache, g_resources[ii].indices,
                            g_resources[ii].uploaded, index_offset, index_count, g_resources[vi].uploaded) ||
        !draw_setup(pipeline, vertex_buffer, owner, 3) ||
        !bind_graphics_descriptors(srgb, linear, material, sampler, material_slot, owner, 0))
        return failure(FAILURE_INVALID, -2);
    transition_resource(&g_resources[ii], D3D12_RESOURCE_STATE_INDEX_BUFFER);
    D3D12_INDEX_BUFFER_VIEW ib;
    ib.BufferLocation = ID3D12Resource_GetGPUVirtualAddress(g_resources[ii].resource);
    ib.SizeInBytes = (UINT)g_resources[ii].uploaded;
    ib.Format = DXGI_FORMAT_R32_UINT;
    ID3D12GraphicsCommandList_IASetIndexBuffer(g_queues[QUEUE_DIRECT].list, &ib);
    ID3D12GraphicsCommandList_DrawIndexedInstanced(g_queues[QUEUE_DIRECT].list, (UINT)index_count, 1,
                                                   (UINT)index_offset, 0, 0);
    return 1;
}
int32_t gfx_d3d12_draw_post(uint32_t pipeline, uint32_t texture, uint32_t material, int64_t owner) {
    int pi = pipeline_index(pipeline);
    if (g_active_owner != owner || g_active_queue != QUEUE_DIRECT || g_encoder_kind != 1 || pi < 0 ||
        g_pipelines[pi].owner != owner || g_depth || g_pipelines[pi].kind != 4)
        return -2;
    ID3D12GraphicsCommandList_SetPipelineState(g_queues[QUEUE_DIRECT].list,
                                               g_depth ? g_pipelines[pi].depth_pso : g_pipelines[pi].pso);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(g_queues[QUEUE_DIRECT].list, g_pipelines[pi].root);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(g_queues[QUEUE_DIRECT].list,
                                                     D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    uint32_t sampler = first_sampler_token(owner);
    if (!bind_graphics_descriptors(texture, texture, material, sampler, 0, owner, 1))
        return -2;
    ID3D12GraphicsCommandList_DrawInstanced(g_queues[QUEUE_DIRECT].list, 3, 1, 0, 0);
    return 1;
}
int32_t gfx_d3d12_dispatch(uint32_t pipeline, int x, int y, int z, int64_t owner) {
    int pi = pipeline_index(pipeline);
    if (x <= 0 || y <= 0 || z <= 0 || (g_active_queue != QUEUE_DIRECT && g_active_queue != QUEUE_COMPUTE) ||
        g_encoder_kind != 2 || pi < 0 || g_pipelines[pi].owner != owner || g_pipelines[pi].kind != 2)
        return -2;
    ID3D12GraphicsCommandList_SetPipelineState(g_queues[g_active_queue].list, g_pipelines[pi].pso);
    ID3D12GraphicsCommandList_SetComputeRootSignature(g_queues[g_active_queue].list, g_pipelines[pi].root);
    ID3D12GraphicsCommandList_Dispatch(g_queues[g_active_queue].list, (UINT)x, (UINT)y, (UINT)z);
    return 1;
}

// Publish the adapter only after two distinct tables in one command list
// produce the expected pixel. Any failure tears down the entire probe device.
static int probe_material(void) {
    const int64_t owner = 1;
    float vertices[36] = {-1, -1, 0, 1, 1, 1, 1, 1,  0, 0, 0, 0, -1, 3, 0, 1, 1, 1,
                          1,  1,  0, 0, 0, 0, 3, -1, 0, 1, 1, 1, 1,  1, 0, 0, 0, 0};
    UINT indices[] = {0, 1, 2};
    float materials[32] = {0,   0, 0, 0, 0, 0, 0, 0, 0, 0, 0,  0, 0,  0, 0, 0,
                           .5f, 1, 1, 1, 0, 0, 1, 0, 0, 0, -1, 0, -1, 0, 0, 0};
    uint8_t red[] = {137, 80,  78, 71, 13, 10,  26,  10, 0,   0,   0,   13,  73,  72,  68,  82, 0, 0,
                     0,   1,   0,  0,  0,  1,   8,   6,  0,   0,   0,   31,  21,  196, 137, 0,  0, 0,
                     13,  73,  68, 65, 84, 120, 156, 99, 248, 207, 192, 240, 31,  0,   5,   0,  1, 255,
                     137, 153, 61, 29, 0,  0,   0,   0,  73,  69,  78,  68,  174, 66,  96,  130},
            normal[] = {255, 0, 255, 255};
#ifdef K_GFX_D3D12_E2E
    // Change the submitted tint, leaving the readback predicate intact.
    if (fault_once("pixel_once", &bad_pixel)) materials[16] = 0.0f;
#endif
    if (gfx_d3d12_owner_acquire(owner) != 1)
        return 0;
    uint32_t table = gfx_d3d12_descriptor_table_create(6);
    uint32_t v = gfx_d3d12_resource_create(RESOURCE_BUFFER, sizeof vertices, owner);
    uint32_t i = gfx_d3d12_resource_create(RESOURCE_INDEX, sizeof indices, owner);
    uint32_t m = gfx_d3d12_resource_create(RESOURCE_MATERIAL, sizeof materials, owner);
    uint32_t a = gfx_d3d12_texture_array_create_ex(1, 1, 2, 1, 1, owner);
    uint32_t l = gfx_d3d12_texture_array_create(1, 1, 1, owner);
    uint32_t rt = gfx_d3d12_texture_create(1, 1, owner), out = gfx_d3d12_texture_create(1, 1, owner);
    uint32_t depth = gfx_d3d12_depth_create(1, 1, owner);
    uint32_t sampler = gfx_d3d12_sampler_create(1, 1, 1, 0, 0, 1, owner);
    uint32_t mesh = gfx_d3d12_pipeline_create(3, owner), post = gfx_d3d12_pipeline_create(4, owner),
             cs = gfx_d3d12_pipeline_create(2, owner);
    if (!table || !sampler || !mesh || !post || !cs || !depth || !rt || !out)
        return 0;
#define PROBE_BYTES(x)                                                                                       \
    (k_gfx_bytes) { (uint8_t *)(x), sizeof(x) }
    if (gfx_d3d12_resource_upload(v, 0, PROBE_BYTES(vertices), owner) != 1 ||
        gfx_d3d12_resource_upload(i, 0, PROBE_BYTES(indices), owner) != 1 ||
        gfx_d3d12_resource_upload(m, 0, PROBE_BYTES(materials), owner) != 1 ||
        gfx_d3d12_texture_array_upload_image(a, 1, PROBE_BYTES(red), owner) != 1 ||
        gfx_d3d12_texture_array_upload(l, 0, PROBE_BYTES(normal), owner) != 1)
        return 0;
#undef PROBE_BYTES
    if (gfx_d3d12_command_begin(1, 0, 1, owner) != 1 || gfx_d3d12_compute_encoder_begin(owner) != 1 ||
        gfx_d3d12_dispatch(cs, 1, 1, 1, owner) != 1 || gfx_d3d12_encoder_end() != 1 ||
        gfx_d3d12_command_end() != 1 || gfx_d3d12_fence_wait(1, 1) != 1 ||
        gfx_d3d12_command_begin(0, 0, 1, owner) != 1 ||
        gfx_d3d12_render_encoder_begin_depth(rt, depth, owner) != 1 ||
        gfx_d3d12_draw_indexed_textures(mesh, v, i, 0, 3, a, l, m, sampler, 1, owner) != 1 ||
        gfx_d3d12_encoder_end() != 1 || gfx_d3d12_render_encoder_begin(out, owner) != 1 ||
        gfx_d3d12_draw_post(post, rt, m, owner) != 1 || gfx_d3d12_encoder_end() != 1)
        return 0;
    D3D12_HEAP_PROPERTIES props = heap_properties(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC desc = buffer_desc(256);
    ID3D12Resource *readback = NULL;
    if (FAILED(ID3D12Device_CreateCommittedResource(g_device, &props, D3D12_HEAP_FLAG_NONE, &desc,
                                                    D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                    (void **)&readback)))
        return 0;
    d3d12_resource_slot *target = &g_resources[resource_index(out)];
    transition_resource(target, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION src = {0}, dst = {0};
    src.pResource = target->resource;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    D3D12_SUBRESOURCE_FOOTPRINT footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 256};
    dst.PlacedFootprint.Footprint = footprint;
    ID3D12GraphicsCommandList_CopyTextureRegion(g_queues[0].list, &dst, 0, 0, 0, &src, NULL);
    if (gfx_d3d12_command_end() != 1 || gfx_d3d12_fence_wait(0, 1) != 1) {
        pending_upload = readback;
        return 0;
    }
    uint8_t *pixel = NULL;
    D3D12_RANGE range = {0, 4};
    int ok = 0;
    if (SUCCEEDED(ID3D12Resource_Map(readback, 0, &range, (void **)&pixel))) {
        ok = pixel[0] >= 127 && pixel[0] <= 128 && !pixel[1] && !pixel[2] && pixel[3] == 255;
#ifdef K_GFX_D3D12_E2E
        printf("shader_mask=%u rgba=%u,%u,%u,%u direct=%llu compute=%llu\n", shader_mask,
               pixel[0], pixel[1], pixel[2], pixel[3], (unsigned long long)g_queues[0].completed_serial,
               (unsigned long long)g_queues[1].completed_serial);
        ok = ok && shader_mask == 7;
#endif
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
    ID3D12Resource_Release(readback);
    if (!ok) failure_void(FAILURE_INVALID);
    uint32_t resources[] = {v, i, m, a, l, rt, out, depth};
    for (int j = 0; j < 8; j++)
        if (!gfx_d3d12_resource_release(resources[j], owner))
            return 0;
    return ok && gfx_d3d12_descriptor_table_release(table) && gfx_d3d12_sampler_release(sampler, owner) &&
           gfx_d3d12_pipeline_release(mesh, owner) && gfx_d3d12_pipeline_release(post, owner) &&
           gfx_d3d12_pipeline_release(cs, owner) && gfx_d3d12_owner_release(owner) == 1;
}

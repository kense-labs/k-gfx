// Exercise the actual Windows implementation in a fresh process per fault.
// Keep checks active in Release builds, including calls with side effects.
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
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

// These borrowed interfaces only exist in the hardware test executable.
// No reset of the system adapter or change to the driver's watchdog is needed.
ID3D12Device *gfx_d3d12_test_device(void);
ID3D12CommandQueue *gfx_d3d12_test_queue(int queue);
int gfx_d3d12_test_retained(uint32_t target, uint32_t pipeline, int compute);
void gfx_d3d12_test_fail_registration(void);
static ID3D12Fence *gate;

static int block_queue(int queue, UINT64 value) {
    ID3D12Device *device = gfx_d3d12_test_device();
    if (!gate)
        CHECK(SUCCEEDED(ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE,
                                                 &IID_ID3D12Fence, (void **)&gate)));
    CHECK(SUCCEEDED(ID3D12CommandQueue_Wait(gfx_d3d12_test_queue(queue), gate, value)));
    return 1;
}

static int unblock(void) {
    if (!gate) return 1;
    HRESULT hr = ID3D12Fence_Signal(gate, UINT64_MAX - 1);
    ID3D12Fence_Release(gate);
    gate = NULL;
    return SUCCEEDED(hr);
}

static int late_notification(void) {
    // A timed out direct wait leaves a notification behind. Make that
    // notification arrive before waiting for the still-blocked compute queue.
    CHECK(block_queue(0, 1));
    CHECK(gfx_d3d12_queue_submit(0, 0, 1) == 1);
    gfx_d3d12_test_fail_registration();
    CHECK(gfx_d3d12_fence_wait(0, 1) == -3);
    CHECK(gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_SUBMIT && gfx_d3d12_active());
    puts("failed event registration rejected, retry pending");
    CHECK(SUCCEEDED(ID3D12CommandQueue_Signal(gfx_d3d12_test_queue(0), gate, 2)));
    CHECK(!gfx_d3d12_fence_wait(0, 1));
    CHECK(gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT);
    CHECK(SUCCEEDED(ID3D12Fence_Signal(gate, 1)));
    ULONGLONG start = GetTickCount64();
    while (ID3D12Fence_GetCompletedValue(gate) < 2 && GetTickCount64() - start < 5000) Sleep(1);
    CHECK(ID3D12Fence_GetCompletedValue(gate) == 2 && gfx_d3d12_fence_wait(0, 1) == 1);
    CHECK(block_queue(1, 3));
    CHECK(gfx_d3d12_queue_submit(1, 0, 1) == 1);
    start = GetTickCount64();
    CHECK(!gfx_d3d12_fence_wait(1, 1));
    ULONGLONG elapsed = GetTickCount64() - start;
    printf("late notification compute wait=%llu ms\n", (unsigned long long)elapsed);
    CHECK(elapsed >= 5000 && gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT);
    CHECK(unblock() && gfx_d3d12_fence_wait(1, 1) == 1);
    return 1;
}

static int removed_device(int64_t owner) {
    ID3D12Device *device = gfx_d3d12_test_device();
    ID3D12Device5 *instance = NULL;
    CHECK(SUCCEEDED(ID3D12Device_QueryInterface(device, &IID_ID3D12Device5, (void **)&instance)));
    uint32_t stale = gfx_d3d12_texture_create(32, 32, owner);
    CHECK(stale && gfx_d3d12_queue_submit(0, 0, 1) == 1);
    ID3D12Device5_RemoveDevice(instance);
    ID3D12Device5_Release(instance);
    HRESULT reason = ID3D12Device_GetDeviceRemovedReason(device);
    int status = gfx_d3d12_fence_wait(0, 1);
    printf("RemoveDevice reason=0x%08lx fence=%d\n", (unsigned long)reason, status);
    CHECK(FAILED(reason) && status == -3 && closed());
    CHECK(gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_DEVICE_LOST);
    CHECK(gfx_d3d12_recover(64, 64) && gfx_d3d12_owner_acquire(owner) == 1);
    CHECK(!gfx_d3d12_resource_release(stale, owner));
    return 1;
}

// Place the gate in front of a real clear/copy or compute dispatch. Recovery
// must not destroy these resources until the blocked queue actually drains.
static int blocked_recovery(int64_t owner, const char *fault) {
    int compute = !strcmp(fault, "blocked_compute");
    int signal_error = !strcmp(fault, "signal_once");
    int present_error = !strcmp(fault, "present_once");
    int queue = compute ? 1 : 0;
    ID3D12Device *device = gfx_d3d12_test_device();
    uint32_t pipeline = gfx_d3d12_pipeline_create(2, owner);
    uint32_t target = compute ? gfx_d3d12_texture_create(64, 64, owner)
                              : gfx_d3d12_swapchain_acquire(64, 64, owner);
    CHECK(pipeline && target && block_queue(queue, 1));
    CHECK(gfx_d3d12_command_begin(queue, 0, 1, owner) == 1);
    if (compute) {
        CHECK(gfx_d3d12_compute_encoder_begin(owner) == 1);
        CHECK(gfx_d3d12_dispatch(pipeline, 1, 1, 1, owner) == 1);
        CHECK(gfx_d3d12_encoder_end() == 1);
    } else {
        CHECK(gfx_d3d12_render_encoder_begin(target, owner) == 1);
        CHECK(gfx_d3d12_encoder_end() == 1);
        CHECK(gfx_d3d12_swapchain_present_capture(target, owner));
    }
    int result = gfx_d3d12_command_end();
    if (signal_error || present_error) {
        CHECK(result == -3 && closed());
        CHECK(gfx_d3d12_failure_code() == (signal_error ? K_GFX_NATIVE_FAILURE_SUBMIT :
                                                        K_GFX_NATIVE_FAILURE_SWAPCHAIN));
        gfx_d3d12_command_abort();
    } else {
        CHECK(result == 1);
        CHECK(!gfx_d3d12_pipeline_release(pipeline, owner));
    }
    ULONGLONG start = GetTickCount64();
    CHECK(!gfx_d3d12_recover(64, 64));
    ULONGLONG elapsed = GetTickCount64() - start;
    CHECK(elapsed >= 5000 && gfx_d3d12_failure_code() == K_GFX_NATIVE_FAILURE_FENCE_TIMEOUT);
    CHECK(closed() && gfx_d3d12_test_device() == device);
    CHECK(gfx_d3d12_test_retained(target, pipeline, compute));
    CHECK(!gfx_d3d12_resource_release(target, owner));
    CHECK(!gfx_d3d12_pipeline_release(pipeline, owner));
    CHECK(gfx_d3d12_resource_use(target, owner) < 0);
    CHECK(!gfx_d3d12_texture_create(8, 8, owner));
    CHECK(!gfx_d3d12_swapchain_acquire(64, 64, owner));
    CHECK(gfx_d3d12_command_begin(queue, 1, 2, owner) < 0);
    CHECK(!gfx_d3d12_owner_release(owner));
    CHECK(unblock());
    CHECK(gfx_d3d12_recover(64, 64));
    CHECK(gfx_d3d12_owner_acquire(owner) == 1);
    CHECK(!gfx_d3d12_resource_release(target, owner));
    CHECK(!gfx_d3d12_pipeline_release(pipeline, owner));
    CHECK(!gfx_d3d12_test_retained(target, pipeline, compute));
    printf("retired queue=%d wait=%llu ms old handles rejected\n", queue, (unsigned long long)elapsed);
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
    if (!strcmp(fault, "removed_device")) CHECK(removed_device(owner));
    if (!strcmp(fault, "late_notification")) CHECK(late_notification());
    if (!strcmp(fault, "blocked_compute") || !strcmp(fault, "signal_once") ||
        !strcmp(fault, "present_once"))
        CHECK(blocked_recovery(owner, fault));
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
    // Check the replacement swapchain as well as the original plain Present
    // path. An odd width forces a different GPU row pitch from the CPU buffer.
    uint32_t captured = gfx_d3d12_swapchain_acquire(65, 63, owner);
    int64_t serial = gfx_d3d12_next_serial();
    CHECK(captured && serial > 0);
    CHECK(gfx_d3d12_command_begin(0, serial - 1, serial, owner) == 1);
    CHECK(gfx_d3d12_render_encoder_begin(captured, owner) == 1);
    CHECK(gfx_d3d12_encoder_end() == 1);
    CHECK(gfx_d3d12_swapchain_present_capture(captured, owner));
    CHECK(gfx_d3d12_command_end() == 1);
    uint8_t pixels[65 * 63 * 4];
    memset(pixels, 0x5a, sizeof pixels);
    k_gfx_bytes bytes = {pixels, sizeof pixels};
    CHECK(gfx_d3d12_resource_readback(captured, bytes, owner) < 0);
    CHECK(gfx_d3d12_fence_wait(0, serial) == 1);
    CHECK(gfx_d3d12_resource_readback(captured, bytes, owner) == 1);
    for (size_t i = 0; i < sizeof pixels; i += 4)
        CHECK(!pixels[i] && !pixels[i + 1] && !pixels[i + 2] && pixels[i + 3] == 255);
    CHECK(gfx_d3d12_resource_release(captured, owner));
    printf("captured 65x63 serial=%lld rgba=0,0,0,255\n", (long long)serial);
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
    if (!unblock()) ok = 0;
    gfx_d3d12_shutdown();
    DestroyWindow(hwnd);
    return ok ? 0 : 1;
}

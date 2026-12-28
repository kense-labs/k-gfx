// Native frame E2E for the Metal/D3D12 swapchain contract. On other platforms
// the native swapchain path must remain unsupported and fail closed.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open("K native frame E2E", 64, 64, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();

    let backend = gfx::backend_kind();
    let native = gfx::native_rhi_device(gfx::caps(), backend);
    if backend == gfx::BACKEND_VULKAN && !gfx::native_swapchain_available(native) {
        assert(gfx::native_operation_supported(gfx::NATIVE_OP_COMPUTE_ENCODER));
        assert(!gfx::native_swapchain_available(native));
        assert(!gfx::native_operation_supported(gfx::NATIVE_OP_RENDER_ENCODER));
        assert(gfx::native_swapchain_acquire(native, 64, 64, 1) == 0);
        return;
    }
    if !gfx::native_swapchain_available(native) {
        assert(backend == gfx::BACKEND_SDL_GPU);
        assert(!gfx::native_operation_supported(gfx::NATIVE_OP_SWAPCHAIN));
        return;
    }

    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12 || backend == gfx::BACKEND_VULKAN);
    assert(gfx::native_operation_supported(gfx::NATIVE_OP_SWAPCHAIN));
    let owner: i64 = 0x4B585F53574348;
    assert(gfx::native_owner_acquire(native, owner) == 1);

    // A heap allocation failure is observable and recoverable without
    // poisoning the command stream.
    let bad_heap = gfx::native_heap_create(native, 4096, 256);
    if bad_heap.id == 0 {
        assert(gfx::native_failure_code() == gfx::NATIVE_FAILURE_HEAP_ALLOC);
        let retry_heap = gfx::native_heap_create(native, 4096, 256);
        assert(retry_heap.id != 0);
        assert(gfx::native_heap_release(native, retry_heap));
        print("recovered heap_once");
    } else {
        assert(gfx::native_heap_release(native, bad_heap));
    }

    let target = gfx::native_swapchain_acquire(native, 64, 64, owner);
    if target == 0 {
        assert(gfx::native_failure_code() == gfx::NATIVE_FAILURE_SWAPCHAIN);
        let retry = gfx::native_swapchain_acquire(native, 64, 64, owner);
        assert(retry != 0);
        let depth = gfx::native_depth_create(native, 64, 64, owner);
        assert(depth != 0);
        assert(gfx::native_command_begin(native, gfx::QUEUE_GRAPHICS, 0, 1, owner) == 1);
        assert(gfx::native_render_encoder_begin_depth(native, retry, depth, owner) == 1);
        assert(gfx::native_encoder_end(native) == 1);
        assert(gfx::native_swapchain_present(native, retry, owner));
        assert(gfx::native_command_end(native) == 1);
        let waited = gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1);
        if waited == gfx::RHI_INVALID || waited == 0 {
            assert(gfx::native_failure_code() == gfx::NATIVE_FAILURE_FENCE_TIMEOUT);
            assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1) == 1);
        } else { assert(waited == 1); }
        assert(gfx::native_resource_release(native, retry, owner));
        assert(gfx::native_resource_release(native, depth, owner));
        print("recovered swapchain_once");
    } else {
        let depth = gfx::native_depth_create(native, 64, 64, owner);
        assert(depth != 0);
        assert(gfx::native_command_begin(native, gfx::QUEUE_GRAPHICS, 0, 1, owner) == 1);
        assert(gfx::native_render_encoder_begin_depth(native, target, depth, owner) == 1);
        assert(gfx::native_encoder_end(native) == 1);
        assert(gfx::native_swapchain_present(native, target, owner));
        let ended = gfx::native_command_end(native);
        if ended == gfx::RHI_UNSUPPORTED || ended == gfx::RHI_INVALID {
            assert(gfx::native_failure_code() == gfx::NATIVE_FAILURE_SUBMIT);
            gfx::native_command_abort(native);
            assert(gfx::native_resource_release(native, depth, owner));
            let retry = gfx::native_swapchain_acquire(native, 64, 64, owner);
            assert(retry != 0);
            let retry_depth = gfx::native_depth_create(native, 64, 64, owner);
            assert(retry_depth != 0);
            assert(gfx::native_command_begin(native, gfx::QUEUE_GRAPHICS, 0, 1, owner) == 1);
            assert(gfx::native_render_encoder_begin_depth(native, retry, retry_depth, owner) == 1);
            assert(gfx::native_encoder_end(native) == 1);
            assert(gfx::native_swapchain_present(native, retry, owner));
            assert(gfx::native_command_end(native) == 1);
            assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1) == 1);
            assert(gfx::native_resource_release(native, retry, owner));
            assert(gfx::native_resource_release(native, retry_depth, owner));
            print("recovered submit_once");
        } else {
            assert(ended == 1);
            let waited = gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1);
            if waited == 0 {
                assert(gfx::native_failure_code() == gfx::NATIVE_FAILURE_FENCE_TIMEOUT);
                assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1) == 1);
                print("recovered fence_timeout_once");
            } else if waited == gfx::RHI_UNSUPPORTED || waited == -3 {
                assert(gfx::native_failure_code() == gfx::NATIVE_FAILURE_DEVICE_LOST);
                assert(gfx::native_recover(native, 64, 64));
                gfx::native_failure_clear();
                assert(gfx::native_owner_acquire(native, owner) == 1);
                print("recovered device_lost_once");
            } else { assert(waited == 1); }
            if waited >= 0 {
                assert(gfx::native_resource_release(native, target, owner));
                assert(gfx::native_resource_release(native, depth, owner));
            }
        }
    }
    assert(gfx::native_owner_release(native, owner) == 1);
    print("ok native swapchain frame E2E");
}

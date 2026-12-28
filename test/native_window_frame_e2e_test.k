// Optional regular-window native swapchain E2E. The test stays portable by
// accepting the SDL fallback when K_GFX_NATIVE_SWAPCHAIN is unset or absent.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open("K native window frame E2E", 64, 64, gfx::WINDOW_HIDDEN));
    defer gfx::close();
    gfx::flush();

    let backend = gfx::backend_kind();
    let native = gfx::native_rhi_device(gfx::caps(), backend);
    if !gfx::native_swapchain_available(native) {
        assert(!gfx::native_operation_supported(gfx::NATIVE_OP_SWAPCHAIN));
        return;
    }

    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12 || backend == gfx::BACKEND_VULKAN);
    let owner: i64 = 0x4B585F57494E44;
    assert(gfx::native_owner_acquire(native, owner) == 1);
    let target = gfx::native_swapchain_acquire(native, 64, 64, owner);
    assert(target != 0);
    assert(gfx::native_command_begin(native, gfx::QUEUE_GRAPHICS, 0, 1, owner) == 1);
    assert(gfx::native_render_encoder_begin(native, target, owner) == 1);
    assert(gfx::native_encoder_end(native) == 1);
    assert(gfx::native_swapchain_present(native, target, owner));
    assert(gfx::native_command_end(native) == 1);
    assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1) == 1);
    assert(gfx::native_resource_release(native, target, owner));
    assert(gfx::native_owner_release(native, owner) == 1);
    print("ok native regular-window frame E2E");
}

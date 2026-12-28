// Windows D3D12 native queue, descriptor heap, Fence and recovery E2E.
// Other platforms keep this test as a no-op so the same suite remains portable.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open("K native D3D12 E2E", 64, 64, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();
    let backend = gfx::backend_kind();
    if backend != gfx::BACKEND_D3D12 { return; }
    let caps = gfx::caps();
    assert(caps.has_async_compute && caps.has_heap_aliasing && !caps.has_bindless);
    let native = gfx::native_rhi_device(caps, backend);
    assert(gfx::native_swapchain_available(native));
    assert(gfx::native_operation_supported(gfx::NATIVE_OP_DESCRIPTOR_TABLE));
    assert(!gfx::native_operation_supported(gfx::NATIVE_OP_BINDLESS_TABLE));
    assert(gfx::native_descriptor_table_create(native, 2).id == 0);
    assert(gfx::native_descriptor_table_create(native, 4097).id == 0);
    let owner: i64 = 0x4B585F4433443132;
    assert(gfx::native_owner_acquire(native, owner) == 1);
    assert(gfx::native_owner_acquire(native, owner + 1) == gfx::RHI_INVALID);
    let table = gfx::native_descriptor_table_create(native, 64);
    assert(table.id != 0 && !table.bindless);
    assert(gfx::native_descriptor_table_create(native, 3).id == 0);
    assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1) == gfx::RHI_INVALID);
    assert(gfx::native_queue_submit(native, gfx::QUEUE_GRAPHICS, 0, 1) == 1);
    assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1) == 1);
    let compute = gfx::native_pipeline_create(native, gfx::NATIVE_PIPELINE_COMPUTE_NOOP, owner);
    assert(compute != 0);
    assert(gfx::native_command_begin(native, gfx::QUEUE_COMPUTE, 0, 1, owner) == 1);
    assert(gfx::native_compute_encoder_begin(native, owner) == 1);
    assert(gfx::native_dispatch(native, compute, 1, 1, 1, owner) == 1);
    assert(gfx::native_encoder_end(native) == 1);
    assert(gfx::native_command_end(native) == 1);
    assert(gfx::native_fence_wait(native, gfx::QUEUE_COMPUTE, 1) == 1);
    assert(gfx::native_pipeline_release(native, compute, owner));
    assert(gfx::native_descriptor_table_release(native, table));
    assert(!gfx::native_descriptor_table_release(native, table));
    assert(gfx::native_owner_release(native, owner) == 1);
    assert(gfx::native_recover(native, 64, 64));
    assert(gfx::native_operation_supported(gfx::NATIVE_OP_DESCRIPTOR_TABLE));
    assert(gfx::native_swapchain_available(native));
    print("ok D3D12 material readback and recovery");
}

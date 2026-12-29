// Exhaust handle slots with tiny buffers, never the machine's VRAM.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open("Native handle capacity", 64, 64, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();
    let backend = gfx::backend_kind();
    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12);
    let dev = gfx::native_rhi_device(gfx::caps(), backend);
    let owner: i64 = 837;
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    // D3D12 reserves two resources for its attached swapchain.
    let capacity: i64 = if backend == gfx::BACKEND_METAL { 512 } else { 1022 };
    assert(gfx::native_swapchain_available(dev));
    var slots: u32[1024] = [0; 1024];
    for n in capacity {
        slots[n] = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 64, owner);
        assert(slots[n] != 0);
    }
    assert(gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 64, owner) == 0);
    assert(!gfx::native_resource_release(dev, slots[0], owner + 1));
    assert(gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 64, owner) == 0);
    assert(gfx::native_resource_release(dev, slots[0], owner));
    assert(!gfx::native_resource_release(dev, slots[0], owner));
    let stale = slots[0];
    slots[0] = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 64, owner);
    assert(slots[0] != 0);
    assert(!gfx::native_resource_release(dev, stale, owner));
    assert(stale != slots[0]);
    assert(gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 64, owner) == 0);
    for n in capacity { assert(gfx::native_resource_release(dev, slots[n], owner)); }
    // A live object of a different type must never be released by a slot alias.
    let desc = gfx::SamplerDesc { max_anisotropy: 1.0, .. };
    assert(gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 64, owner + 1) == 0);
    assert(gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_COMPUTE_NOOP, owner + 1) == 0);
    assert(gfx::native_sampler_create(dev, desc, owner + 1) == 0);
    let pipe0 = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_COMPUTE_NOOP, owner);
    assert(pipe0 != 0);
    assert(gfx::native_owner_release(dev, owner) != 1);
    assert(gfx::native_owner_acquire(dev, owner + 1) != 1);
    assert(gfx::native_pipeline_release(dev, pipe0, owner));
    let pipe1 = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_COMPUTE_NOOP, owner);
    assert(pipe1 != 0 && pipe1 != pipe0);
    assert(!gfx::native_pipeline_release(dev, pipe0, owner));
    let sampler0 = gfx::native_sampler_create(dev, desc, owner);
    assert(sampler0 != 0 && gfx::native_sampler_release(dev, sampler0, owner));
    let sampler1 = gfx::native_sampler_create(dev, desc, owner);
    assert(sampler1 != 0 && sampler1 != sampler0);
    assert(!gfx::native_sampler_release(dev, sampler0, owner));
    let tex = gfx::native_texture_create(dev, 8, 4, owner);
    assert(tex != 0);
    assert(!gfx::native_resource_release(dev, pipe1, owner));
    assert(!gfx::native_sampler_release(dev, tex, owner));
    assert(!gfx::native_pipeline_release(dev, sampler1, owner));
    let heap0 = gfx::native_heap_create(dev, 4096, 256);
    assert(heap0.id != 0 && gfx::native_heap_release(dev, heap0));
    let heap1 = gfx::native_heap_create(dev, 4096, 256);
    assert(heap1.id != 0 && heap1.id != heap0.id);
    assert(!gfx::native_heap_release(dev, heap0));
    assert(gfx::native_heap_release(dev, heap1));
    if backend == gfx::BACKEND_D3D12 {
        let t0 = gfx::native_descriptor_table_create(dev, 32);
        assert(t0.id != 0 && gfx::native_descriptor_table_release(dev, t0));
        let t1 = gfx::native_descriptor_table_create(dev, 32);
        assert(t1.id != 0 && t1.id != t0.id);
        assert(!gfx::native_descriptor_table_release(dev, t0));
        assert(gfx::native_descriptor_table_release(dev, t1));
    }
    // Recreate the device while these handles are live. The client may
    // reacquire the same owner, but cannot touch its previous allocation.
    assert(gfx::native_recover(dev, 64, 64));
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    let fresh = gfx::native_texture_create(dev, 9, 5, owner);
    let sampler2 = gfx::native_sampler_create(dev, desc, owner);
    let pipe2 = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_COMPUTE_NOOP, owner);
    assert(fresh != 0 && sampler2 != 0 && pipe2 != 0);
    assert(fresh != tex && sampler2 != sampler1 && pipe2 != pipe1);
    assert(gfx::native_resource_info(dev, tex, gfx::NATIVE_RESOURCE_INFO_WIDTH) == 0);
    assert(!gfx::native_resource_release(dev, tex, owner));
    assert(!gfx::native_sampler_release(dev, sampler1, owner));
    assert(!gfx::native_pipeline_release(dev, pipe1, owner));
    assert(gfx::native_resource_info(dev, fresh, gfx::NATIVE_RESOURCE_INFO_WIDTH) == 9);
    assert(gfx::native_resource_release(dev, fresh, owner));
    assert(gfx::native_sampler_release(dev, sampler2, owner));
    assert(gfx::native_pipeline_release(dev, pipe2, owner));
    print("ok stale handle rejection after reuse, cross-type access and recovery");
    assert(gfx::native_owner_release(dev, owner) == 1);
    print("ok native capacity backend=", backend, " released=", capacity);
}

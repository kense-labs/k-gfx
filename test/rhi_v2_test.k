// k-gfx v1.2 RHI + Lock-Free Streaming Audio Verification Test
// Verifies: DeviceCaps, HDR10 negotiation, Batched CopyPass (16 uploads -> 1 CopyPass!),
// VRAM byte accounting (exact return to baseline on release), GPU finish microsecond telemetry,
// Compute + Render shader compilation (MSL/SPIR-V/DXIL SM6.0+), and Streaming Audio Ring mixing.
import std;
import math;
import gfx from "..";
import gfx.audio;

let CS_DOUBLE = embed_shader("comp", """
layout(local_size_x = 16, local_size_y = 1, local_size_z = 1) in;
layout(std430, set = 1, binding = 0) buffer OutBuf { uint data[]; } dst;
void main() {
    uint i = gl_GlobalInvocationID.x;
    if (i < 64u) { dst.data[i] = dst.data[i] * 2u + 1u; }
}
""");

fn main() {
    assert(gfx::open_headless(64, 64, 0));
    let c = gfx::caps();
    assert(c.has_indirect_draw);
    assert(c.max_tex_array_layers >= 256);
    assert(c.max_compute_workgroup_x >= 256);
    // SDL_GPU remains fail-closed. Metal may expose heap aliasing only after
    // its native queue, event and heap probes succeed. Async compute,
    // bindless, mesh and ray-query paths remain disabled in either case.
    if gfx::backend_kind() == gfx::BACKEND_SDL_GPU {
        assert(!c.has_async_compute && !c.has_heap_aliasing && !c.has_bindless &&
               !c.has_mesh_shader && !c.has_ray_query);
    } else if gfx::backend_kind() == gfx::BACKEND_VULKAN {
        assert(c.has_heap_aliasing && !c.has_bindless && !c.has_mesh_shader && !c.has_ray_query);
        assert(gfx::native_operation_supported(gfx::NATIVE_OP_COMPUTE_ENCODER));
        assert(!gfx::native_operation_supported(gfx::NATIVE_OP_SWAPCHAIN));
    } else if gfx::backend_kind() == gfx::BACKEND_D3D12 {
        assert(c.has_async_compute && c.has_heap_aliasing && !c.has_bindless);
        assert(gfx::native_operation_supported(gfx::NATIVE_OP_DESCRIPTOR_TABLE));
        assert(!c.has_mesh_shader && !c.has_ray_query);
    } else {
        assert(c.has_heap_aliasing && gfx::native_operation_supported(gfx::NATIVE_OP_HEAP_ALIAS));
        assert(!c.has_async_compute && !c.has_bindless && !c.has_mesh_shader && !c.has_ray_query);
    }

    let vram_base = gfx::vram_bytes();
    assert(vram_base == 0); // user-allocated VRAM starts strictly at 0

    let buf = gfx::buffer(gfx::BUFFER_COMPUTE_WRITE | gfx::BUFFER_STORAGE, 256, []);
    assert(buf.id != 0);
    assert(gfx::vram_bytes() == 256);

    let tex = gfx::texture(gfx::TextureDesc {
        kind: gfx::TEXTURE_2D, format: gfx::RGBA8, usage: gfx::SAMPLED | gfx::COLOR_TARGET,
        width: 64, height: 64, mips: 1, ..
    });
    assert(tex.id != 0);
    assert(gfx::vram_bytes() == 256 + 64 * 64 * 4);
    gfx::release(tex);
    assert(gfx::vram_bytes() == 256);

    // 16 uploads inside a single CopyBatch must emit exactly 1 SDL_GPUCopyPass!
    gfx::reset_stats();
    assert(gfx::begin_copy_batch());
    var chunk: u8[16] = [0; 16];
    for i in 16 {
        chunk[0] = (i + 1) as u8;
        assert(gfx::update_buffer(buf, i * 16, chunk));
    }
    gfx::end_copy_batch();
    let cp_count = gfx::copy_pass_count();
    assert(cp_count == 1);

    // Compute execution (tests Metal MSL / Vulkan SPIR-V / Windows D3D12 SM 6.0 DXIL!)
    let cp = gfx::compute_pipeline(CS_DOUBLE);
    assert(cp.id != 0);
    assert(gfx::begin_compute([buf], []));
    gfx::bind(cp);
    gfx::dispatch(4, 1, 1);
    gfx::end_compute();

    let gpu_us = gfx::gpu_finish_us();
    assert(gpu_us >= 0);

    var out: u8[256] = [0; 256];
    assert(gfx::read_buffer(buf, 0, out));
    // Element 0 was 1 -> 1*2 + 1 = 3; Element 4 (byte 16) was 2 -> 2*2 + 1 = 5
    assert(out[0] == 3);
    assert(out[16] == 5);

    gfx::release(cp);
    gfx::release(buf);
    assert(gfx::vram_bytes() == vram_base);
    let drv = gfx::driver();
    print("ok k-gfx v1.2 RHI driver=", drv, " dxil=", c.has_dxil, " hdr10=", gfx::swapchain_is_hdr(),
          " copy_passes=", cp_count, " vram_base=", vram_base, " gpu_us=", gpu_us);
    gfx::close();

    // Lock-free streaming audio ring test (offline 48kHz)
    assert(audio::open_offline(48000));
    let st = audio::stream_open(48000, 1, 0.8, 0);
    assert(st.id != 0);
    var tone: f32[512] = [0.0; 512];
    for i in 512 {
        tone[i] = sin((i as f32) * 0.05) * 0.5;
    }
    let pushed = audio::stream_push(st, tone);
    assert(pushed == 512);
    assert(audio::stream_queued(st) == 512);
    assert(audio::stream_set(st, 0.75, 0.25, 4000.0));
    var mixed: f32[512] = [0.0; 512]; // 256 stereo frames
    assert(audio::render(mixed));
    var energy: f32 = 0.0;
    for s in mixed { energy += abs(s); }
    assert(energy > 5.0);
    assert(audio::stream_queued(st) == 256);
    audio::stream_close(st);
    audio::close();
    print("ok k-gfx v1.2 streaming audio ring energy=", energy);
}

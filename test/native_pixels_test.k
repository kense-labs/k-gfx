// Odd width forces row padding on D3D12. Both adapters must return packed RGBA.
import std;
import os;
import gfx from "..";

fn main() {
    assert(gfx::open("Native RGBA8", 64, 64, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();
    let backend = gfx::backend_kind();
    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12);
    let dev = gfx::native_rhi_device(gfx::caps(), backend);
    let owner: i64 = 7342;
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    let table = if backend == gfx::BACKEND_D3D12 {
        let t = gfx::native_descriptor_table_create(dev, 32);
        assert(t.id != 0);
        t
    } else { gfx::NativeDescriptorTable {} };
    let mesh = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_MESH_TEXTURED, owner);
    let post = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_POST, owner);
    let sampler = gfx::native_sampler_create(dev, gfx::SamplerDesc { min_filter: gfx::LINEAR,
        mag_filter: gfx::LINEAR, mip_filter: gfx::LINEAR, max_anisotropy: 1.0, .. }, owner);
    assert(mesh != 0 && post != 0 && sampler != 0);
    let vertices: f32[36] = [
        -1,-1,0,1, 1,1,1,1, 0,0,0,0,
        -1, 3,0,1, 1,1,1,1, 0,0,0,0,
         3,-1,0,1, 1,1,1,1, 0,0,0,0,
    ];
    let indices: u32[3] = [0,1,2];
    let mats: f32[32] = [
        0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
        0.5,1,1,1, 0,0,1,0, 0,0,-1,0, -1,0,0,0,
    ];
    let v = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, bytes_of(vertices).len, owner);
    let i = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_INDEX_BUFFER, bytes_of(indices).len, owner);
    let m = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_MATERIAL_BUFFER, bytes_of(mats).len, owner);
    assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices), owner) == 1);
    assert(gfx::native_resource_upload(dev, i, 0, bytes_of(indices), owner) == 1);
    assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mats), owner) == 1);
    let albedo = gfx::native_texture_array_create_ex(dev, 1, 1, 2, 1, true, owner);
    let linear = gfx::native_texture_array_create(dev, 1, 1, 1, owner);
    let red: u8[70] = [137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,
        8,6,0,0,0,31,21,196,137,0,0,0,13,73,68,65,84,120,156,99,248,207,192,240,31,0,5,
        0,1,255,137,153,61,29,0,0,0,0,73,69,78,68,174,66,96,130];
    let normal: u8[4] = [255,0,255,255];
    assert(gfx::native_texture_array_upload_image(dev, albedo, 1, red[..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, linear, 0, normal[..], owner) == 1);
    let rt = gfx::native_texture_create(dev, 7, 3, owner);
    let out = gfx::native_texture_create(dev, 7, 3, owner);
    let depth = gfx::native_depth_create(dev, 7, 3, owner);
    var pixels: u8[84] = [42; 84];
    assert(gfx::native_resource_readback(dev, out, pixels[..], owner) != 1);
    let serial = gfx::native_next_serial(dev);
    assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial - 1, serial, owner) == 1);
    assert(gfx::native_render_encoder_begin_depth(dev, rt, depth, owner) == 1);
    assert(gfx::native_draw_indexed_textures(dev, mesh, v, i, 0, 3, albedo, linear, m, sampler, 1, owner) == 1);
    assert(gfx::native_encoder_end(dev) == 1);
    assert(gfx::native_render_encoder_begin(dev, out, owner) == 1);
    assert(gfx::native_draw_post(dev, post, rt, m, owner) == 1);
    assert(gfx::native_encoder_end(dev) == 1);
    assert(gfx::native_resource_upload(dev, i, 0, bytes_of(indices), owner) != 1);
    assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mats), owner) != 1);
    assert(gfx::native_texture_upload(dev, rt, pixels[..], owner) != 1);
    assert(gfx::native_texture_array_upload(dev, linear, 0, normal[..], owner) != 1);
    assert(gfx::native_texture_array_upload_image(dev, albedo, 1, red[..], owner) != 1);
    assert(gfx::native_resource_readback(dev, out, pixels[..], owner) != 1);
    assert(gfx::native_command_end(dev) == 1);
    assert(gfx::native_resource_readback(dev, out, pixels[..], owner) != 1);
    if backend == gfx::BACKEND_METAL {
        // Reuse input bindings in a later recording, then discard only that recording.
        let spare = gfx::native_texture_create(dev, 7, 3, owner);
        let extra = gfx::native_depth_create(dev, 7, 3, owner);
        assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial, serial+1, owner) == 1);
        assert(gfx::native_render_encoder_begin_depth(dev, spare, extra, owner) == 1);
        assert(gfx::native_draw_indexed_textures(dev, mesh, v, i, 0, 3, albedo, linear, m, sampler, 1, owner) == 1);
        gfx::native_command_abort(dev);
        assert(!gfx::native_pipeline_release(dev, mesh, owner));
        assert(!gfx::native_sampler_release(dev, sampler, owner));
        assert(gfx::native_resource_release(dev, extra, owner));
        assert(gfx::native_resource_release(dev, spare, owner));
    }
    assert(gfx::native_resource_upload(dev, i, 0, bytes_of(indices), owner) != 1);
    assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mats), owner) != 1);
    assert(gfx::native_texture_upload(dev, rt, pixels[..], owner) != 1);
    assert(gfx::native_texture_array_upload(dev, linear, 0, normal[..], owner) != 1);
    assert(gfx::native_texture_array_upload_image(dev, albedo, 1, red[..], owner) != 1);
    assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial) == 1);
    assert(gfx::native_resource_readback(dev, out, pixels[..83], owner) != 1);
    assert(gfx::native_resource_readback(dev, out, pixels[..], owner + 1) != 1);
    assert(gfx::native_resource_readback(dev, depth, pixels[..], owner) != 1);
    for byte in pixels { assert(byte == 42); }
    assert(gfx::native_resource_readback(dev, out, pixels[..], owner) == 1);
    print("backend=", backend, " rgba=", pixels[0], ",", pixels[1], ",", pixels[2], ",", pixels[3]);
    for n in 21 {
        assert(pixels[4*n] >= 127 && pixels[4*n] <= 128);
        assert(pixels[4*n+1] == 0 && pixels[4*n+2] == 0 && pixels[4*n+3] == 255);
    }
    assert(gfx::native_resource_upload(dev, i, 0, bytes_of(indices), owner) == 1);
    assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mats), owner) == 1);
    assert(gfx::native_texture_upload(dev, rt, pixels[..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, linear, 0, normal[..], owner) == 1);
    assert(gfx::native_texture_array_upload_image(dev, albedo, 1, red[..], owner) == 1);
    // Validate the pre-present image separately from the timed offscreen frames.
    var captures: u8[>..] = [];
    let white: u8[4] = [255,255,255,255];
    assert(gfx::native_texture_array_upload(dev, albedo, 0, white[..], owner) == 1);
    check_scene(dev, mesh, post, sampler, albedo, linear, owner, captures, 324, 180);
    check_scene(dev, mesh, post, sampler, albedo, linear, owner, captures, 644, 360);
    check_scene(dev, mesh, post, sampler, albedo, linear, owner, captures, 1280, 720);
    let ids: u32[8] = [out,rt,depth,v,i,m,albedo,linear];
    for id in ids { assert(gfx::native_resource_release(dev, id, owner)); }
    assert(gfx::native_resource_readback(dev, out, pixels[..], owner) != 1);
    assert(gfx::native_sampler_release(dev, sampler, owner));
    assert(gfx::native_pipeline_release(dev, mesh, owner));
    assert(gfx::native_pipeline_release(dev, post, owner));
    if table.id != 0 { assert(gfx::native_descriptor_table_release(dev, table)); }
    assert(gfx::native_owner_release(dev, owner) == 1);
    let argv = args();
    assert(argv.len == 1 || (argv.len == 3 && argv[1] == "--capture" && argv[2].len > 0));
    assert(captures.len == (324*180 + 644*360 + 1280*720) * 4);
    if argv.len == 3 { assert(write_file(argv[2], captures[..])); }
    print("ok native RGBA8 7x3");
}

// The foreground overlaps the middle layer. Drawing the far plane last
// distinguishes a working depth test from draw-order compositing.
fn check_scene(dev: const gfx::NativeRhiDevice&, mesh: u32, post: u32, sampler: u32,
               albedo: u32, linear: u32, owner: i64, captures: u8[>..]&, w: i32, h: i32)
    requires w > 0 && w <= 4096 && h > 0 && h <= 4096
{
    let vertices: f32[132] = [
        -1,1,0.25,1, 1,0,0,1, 0,0,0,0,
        0.5,1,0.25,1, 1,0,0,1, 0,0,0,0,
        0.5,0,0.25,1, 1,0,0,1, 0,0,0,0,
        -1,0,0.25,1, 1,0,0,1, 0,0,0,0,
        -0.5,0.5,0.5,1, 0,1,0,1, 0,0,0,0,
        1,0.5,0.5,1, 0,1,0,1, 0,0,0,0,
        1,-1,0.5,1, 0,1,0,1, 0,0,0,0,
        -0.5,-1,0.5,1, 0,1,0,1, 0,0,0,0,
        -1,-1,0.75,1, 0,0,1,1, 0,0,0,0,
        -1, 3,0.75,1, 0,0,1,1, 0,0,0,0,
         3,-1,0.75,1, 0,0,1,1, 0,0,0,0,
    ];
    let indices: u32[15] = [0,1,2,0,2,3, 4,5,6,4,6,7, 8,9,10];
    let mats: f32[16] = [1,1,1,1, 0,0,0,0, 0,0,-1,0, -1,0,0,0];
    let v = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, bytes_of(vertices).len, owner);
    let i = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_INDEX_BUFFER, bytes_of(indices).len, owner);
    let m = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_MATERIAL_BUFFER, bytes_of(mats).len, owner);
    assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices), owner) == 1);
    assert(gfx::native_resource_upload(dev, i, 0, bytes_of(indices), owner) == 1);
    assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mats), owner) == 1);
    let rt = gfx::native_texture_create(dev, w, h, owner);
    let depth = gfx::native_depth_create(dev, w, h, owner);
    let out = gfx::native_texture_create(dev, w, h, owner);
    let profile = w == 1280;
    let frames = if profile { 120 } else { 1 };
    var sample = gfx::NativeGpuSample { serial: -1, .. };
    if profile {
        let next = gfx::native_next_serial(dev);
        assert(gfx::native_profiled_begin(dev, next - 1, next, owner + 1) < 0);
        assert(gfx::native_profiled_begin(dev, next - 1, next, owner) == 1);
        gfx::native_command_abort(dev);
        assert(gfx::native_gpu_sample(dev, next, owner, sample) < 0);
        assert(sample.serial == -1 && gfx::native_next_serial(dev) == next);
    }
    for frame in frames {
        let serial = gfx::native_next_serial(dev);
        let start = gfx::ticks_us();
        if profile {
            assert(gfx::native_profiled_begin(dev, serial - 1, serial, owner) == 1);
            assert(gfx::native_gpu_sample(dev, serial - 1, owner, sample) < 0);
            assert(gfx::native_gpu_sample(dev, serial, owner, sample) == 0);
        } else {
            assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial - 1, serial, owner) == 1);
        }
        encode_scene(dev, mesh, post, sampler, albedo, linear, owner, rt, depth, out, v, i, m);
        assert(gfx::native_command_end(dev) == 1);
        let submitted = gfx::ticks_us();
        if profile {
            assert(gfx::native_gpu_sample(dev, serial, owner, sample) == 0);
            assert(gfx::native_gpu_sample(dev, serial, owner + 1, sample) < 0);
            assert(sample.serial != serial);
        }
        let wait_start = gfx::ticks_us();
        assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial) == 1);
        let finished = gfx::ticks_us();
        if profile {
            var result = gfx::native_gpu_sample(dev, serial, owner, sample);
            while result == 0 && gfx::ticks_us() - finished < 1000000 {
                result = gfx::native_gpu_sample(dev, serial, owner, sample);
            }
            assert(result == 1 && sample.serial == serial && sample.gpu_ns > 0);
            assert(sample.memory_bytes > 0 && sample.budget_bytes > 0);
            print("profile ", frame, " ", serial, " ", sample.gpu_ns, " ", submitted - start,
                  " ", finished - wait_start, " ", sample.memory_bytes, " ", sample.budget_bytes);
        } else {
            assert(gfx::native_gpu_sample(dev, serial, owner, sample) < 0);
        }
    }
    var pixels: u8[>..] = [];
    pixels.resize(w * h * 4, 0);
    let targets: u32[2] = [rt, out];
    for target in targets {
        assert(gfx::native_resource_readback(dev, target, pixels[..], owner) == 1);
        var errors: i64 = 0;
        for y in h {
            for x in w {
                let front = x < w * 3 / 4 && y < h / 2;
                let middle = !front && x >= w / 4 && y >= h / 4;
                let offset = (y * w + x) * 4;
                let red: u8 = if front { 255 } else { 0 };
                let green: u8 = if middle { 255 } else { 0 };
                let blue: u8 = if front || middle { 0 } else { 255 };
                if pixels[offset] != red || pixels[offset+1] != green ||
                   pixels[offset+2] != blue || pixels[offset+3] != 255 { errors += 1; }
            }
        }
        print("scene ", w, "x", h, " post=", target == out, " mismatches=", errors);
        assert(errors == 0);
    }
    let drawable = gfx::native_swapchain_acquire(dev, w, h, owner);
    let capture_serial = gfx::native_next_serial(dev);
    assert(drawable != 0);
    assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, capture_serial-1, capture_serial, owner) == 1);
    assert(!gfx::native_swapchain_present_capture(dev, drawable, owner));
    encode_scene(dev, mesh, post, sampler, albedo, linear, owner, rt, depth, drawable, v, i, m);
    assert(!gfx::native_swapchain_present_capture(dev, out, owner));
    assert(!gfx::native_swapchain_present_capture(dev, drawable, owner+1));
    assert(gfx::native_swapchain_present_capture(dev, drawable, owner));
    assert(!gfx::native_swapchain_present_capture(dev, drawable, owner));
    assert(!gfx::native_swapchain_present(dev, drawable, owner));
    assert(gfx::native_command_end(dev) == 1);
    var captured: u8[>..] = [];
    captured.resize(pixels.len, 42);
    assert(gfx::native_resource_readback(dev, drawable, captured[..], owner) != 1);
    assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, capture_serial) == 1);
    assert(gfx::native_resource_readback(dev, drawable, captured[..], owner+1) != 1);
    assert(gfx::native_resource_readback(dev, drawable, captured[..captured.len-1], owner) != 1);
    for byte in captured { assert(byte == 42); }
    assert(gfx::native_resource_readback(dev, drawable, captured[..], owner) == 1);
    assert(captured[..] == pixels[..]);
    captures.append(captured);
    assert(gfx::native_resource_release(dev, drawable, owner));
    assert(gfx::native_resource_readback(dev, drawable, captured[..], owner) != 1);
    print("present ", w, "x", h, " bytes=", captured.len, " mismatches=0");
    let ids: u32[6] = [out,rt,depth,v,i,m];
    for id in ids { assert(gfx::native_resource_release(dev, id, owner)); }
}


fn encode_scene(dev: const gfx::NativeRhiDevice&, mesh: u32, post: u32, sampler: u32,
                albedo: u32, linear: u32, owner: i64, rt: u32, depth: u32, drawable: u32,
                v: u32, i: u32, m: u32) {
    assert(gfx::native_render_encoder_begin_depth(dev, rt, depth, owner) == 1);
    for layer in 3 {
        let count: i32 = if layer == 2 { 3 } else { 6 };
        assert(gfx::native_draw_indexed_textures(dev, mesh, v, i, (layer * 6) as i32, count,
                                                albedo, linear, m, sampler, 0, owner) == 1);
    }
    assert(gfx::native_encoder_end(dev) == 1);
    assert(gfx::native_render_encoder_begin(dev, drawable, owner) == 1);
    assert(gfx::native_draw_post(dev, post, rt, m, owner) == 1);
    assert(gfx::native_encoder_end(dev) == 1);
}

// Every 5x4 pixel cell contains two triangles with distinct, constant RGB IDs.
// The diagonal misses all pixel centers, so neither backend needs a tolerance.
import std;
import os;
import gfx from "..";

fn main() {
    let argv = args();
    let timed = argv.len == 3 && argv[2] == "--passes";
    assert(argv.len == 2 || timed);
    assert(gfx::open("Native dense grid", 1250, 800, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();
    let backend = gfx::backend_kind();
    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12);
    let dev = gfx::native_rhi_device(gfx::caps(), backend);
    let owner: i64 = 6721;
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    let table = if backend == gfx::BACKEND_D3D12 {
        let t = gfx::native_descriptor_table_create(dev, 603);
        assert(t.id != 0);
        t
    } else { gfx::NativeDescriptorTable {} };
    let mesh = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_MESH_TEXTURED, owner);
    let post = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_POST, owner);
    let sampler = gfx::native_sampler_create(dev, gfx::SamplerDesc { min_filter: gfx::LINEAR,
        mag_filter: gfx::LINEAR, mip_filter: gfx::LINEAR, max_anisotropy: 1.0, .. }, owner);
    assert(mesh != 0 && post != 0 && sampler != 0);
    var vertices: f32[>..] = [];
    var indices: u32[>..] = [];
    vertices.resize(3600000, 0);
    indices.resize(300000, 0);
    for row in 200 {
        for col in 250 {
            let start = (row*250 + col)*6;
            for n in 6 {
                let at = (start+n)*12;
                let x = if n == 1 || n == 2 || n == 4 { col+1 } else { col };
                let y = if n == 2 || n >= 4 { row+1 } else { row };
                vertices[at] = (x as f32)/125.0 - 1.0;
                vertices[at+1] = 1.0 - (y as f32)/100.0;
                vertices[at+2] = 0.5;
                vertices[at+3] = 1.0;
                vertices[at+4] = ((col+1) as f32)/255.0;
                vertices[at+5] = ((row+1) as f32)/255.0;
                vertices[at+6] = if n < 3 { 64.0/255.0 } else { 192.0/255.0 };
                vertices[at+7] = 1.0;
                indices[start+n] = (start+n) as u32;
            }
        }
    }
    // CPU binding checks and Metal truncate nonnegative layer coordinates.
    // Neighboring slices deliberately have different colors and material terms.
    let mats: f32[16] = [1,1,1,1, 0,0,0.75,0, 0.75,0.75,1.75,0.75, 1.75,0,0,0];
    let white: u8[4] = [255; 4];
    let black: u8[4] = [0,0,0,255];
    let green: u8[4] = [0,255,0,255];
    let normal: u8[4] = [255,0,255,255];
    let a = gfx::native_texture_array_create_ex(dev, 1, 1, 3, 1, true, owner);
    let l = gfx::native_texture_array_create(dev, 1, 1, 3, owner);
    assert(gfx::native_texture_array_upload(dev, a, 0, white[..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, a, 1, black[..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, a, 2, white[..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, l, 0, normal[..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, l, 1, green[..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, l, 2, white[..], owner) == 1);
    let v = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, bytes_of(vertices[..]).len, owner);
    let i = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_INDEX_BUFFER, bytes_of(indices[..]).len, owner);
    let m = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_MATERIAL_BUFFER, bytes_of(mats).len, owner);
    assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices[..]), owner) == 1);
    assert(gfx::native_resource_upload(dev, i, 0, bytes_of(indices[..]), owner) == 1);
    assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mats), owner) == 1);
    let rt = gfx::native_texture_create(dev, 1250, 800, owner);
    let depth = gfx::native_depth_create(dev, 1250, 800, owner);
    let out = gfx::native_texture_create(dev, 1250, 800, owner);
    var pixels: u8[>..] = [];
    pixels.resize(4000000, 0);
    var sample = gfx::NativeGpuSample { serial: -1, .. };
    var span = gfx::NativeGpuPass { .. };
    for mode in 2 {
        let draws = if mode == 0 { 1 } else { 200 };
        let count: i32 = if mode == 0 { 300000 } else { 1500 };
        for frame in 121 {
            let capture = frame == 120;
            let target = if capture { gfx::native_swapchain_acquire(dev, 1250, 800, owner) } else { out };
            let serial = gfx::native_next_serial(dev);
            let start = gfx::ticks_us();
            if capture {
                assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial-1, serial, owner) == 1);
            } else if timed {
                assert(gfx::native_pass_profile_begin(dev, serial-1, serial, owner) == 1);
            } else {
                assert(gfx::native_profiled_begin(dev, serial-1, serial, owner) == 1);
            }
            assert(gfx::native_render_encoder_begin_depth(dev, rt, depth, owner) == 1);
            for part in draws {
                assert(gfx::native_draw_indexed_textures(dev, mesh, v, i, (part as i32)*count,
                    count, a, l, m, sampler, 0, owner) == 1);
            }
            assert(gfx::native_encoder_end(dev) == 1);
            assert(gfx::native_render_encoder_begin(dev, target, owner) == 1);
            assert(gfx::native_draw_post(dev, post, rt, m, owner) == 1);
            assert(gfx::native_encoder_end(dev) == 1);
            let before = span;
            if timed && !capture {
                assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) == 0);
                assert(gfx::native_gpu_pass(dev, serial, owner+1, 0, span) < 0);
                assert(gfx::native_gpu_pass(dev, serial, owner, 2, span) < 0);
                assert(gfx::native_gpu_pass(dev, serial-1, owner, 0, span) < 0);
                assert(span.serial == before.serial && span.gpu_ns == before.gpu_ns);
            }
            if capture { assert(gfx::native_swapchain_present_capture(dev, target, owner)); }
            assert(gfx::native_command_end(dev) == 1);
            let submitted = gfx::ticks_us();
            if timed && !capture { assert(gfx::native_gpu_pass(dev, serial, owner, 1, span) == 0); }
            assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial) == 1);
            let finished = gfx::ticks_us();
            if !capture {
                var status = gfx::native_gpu_sample(dev, serial, owner, sample);
                while status == 0 && gfx::ticks_us() - finished < 1000000 {
                    status = gfx::native_gpu_sample(dev, serial, owner, sample);
                }
                assert(status == 1 && sample.serial == serial && sample.gpu_ns > 0);
                print("grid ", draws, " ", frame, " ", serial, " ", sample.gpu_ns, " ", submitted-start,
                      " ", finished-submitted, " ", sample.memory_bytes, " ", sample.budget_bytes);
            }
            if timed && !capture {
                for index in 2 {
                    assert(gfx::native_gpu_pass(dev, serial, owner, index as i32, span) == 1);
                    assert(span.pass_count == 2 && span.pass_index == index && span.serial == serial);
                    assert(span.kind == gfx::NATIVE_PASS_RENDER && span.gpu_ns > 0 && span.gpu_ns <= sample.gpu_ns);
                    if backend == gfx::BACKEND_METAL {
                        assert(span.vertex_ns > 0 && span.fragment_ns > 0 &&
                               span.vertex_ns <= span.gpu_ns && span.fragment_ns <= span.gpu_ns);
                    } else { assert(span.vertex_ns == -1 && span.fragment_ns == -1); }
                    let elapsed = span.gpu_ns;
                    assert(gfx::native_gpu_pass(dev, serial, owner, index as i32, span) == 1 && elapsed == span.gpu_ns);
                    print("pass ", draws, " ", frame, " ", serial, " ", index, " ",
                          span.gpu_ns, " ", span.vertex_ns, " ", span.fragment_ns);
                }
            } else {
                assert(gfx::native_gpu_pass(dev, serial, owner, 0, span) < 0);
                assert(span.serial == before.serial && span.gpu_ns == before.gpu_ns);
            }
            if frame == 0 || frame == 119 || capture {
                assert(gfx::native_resource_readback(dev, target, pixels[..], owner) == 1);
                var errors: i64 = 0;
                for y in 800 {
                    for x in 1250 {
                        let at = (y*1250+x)*4;
                        let b: u8 = if (x%5*2+1)*4 > (y%4*2+1)*5 { 64 } else { 192 };
                        if pixels[at] != (x/5+1) as u8 || pixels[at+1] != (y/4+1) as u8 ||
                           pixels[at+2] != b || pixels[at+3] != 255 { errors += 1; }
                    }
                }
                print("visible ", draws, " ", frame, " mismatches=", errors, " rgb=", pixels[0], ",", pixels[1], ",", pixels[2]);
                assert(errors == 0);
            }
            if capture {
                assert(gfx::native_resource_release(dev, target, owner));
                if mode == 1 { assert(write_file(argv[1], pixels[..])); }
            }
        }
    }
    let ids: u32[8] = [a,l,v,i,m,rt,depth,out];
    for id in ids { assert(gfx::native_resource_release(dev, id, owner)); }
    assert(gfx::native_sampler_release(dev, sampler, owner));
    assert(gfx::native_pipeline_release(dev, mesh, owner));
    assert(gfx::native_pipeline_release(dev, post, owner));
    if table.id != 0 { assert(gfx::native_descriptor_table_release(dev, table)); }
    assert(gfx::native_owner_release(dev, owner) == 1);
    print("ok visible triangles=100000 backend=", backend);
}

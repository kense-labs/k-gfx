// A rejected binding must leave the encoder usable for a valid draw.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open("Native inputs", 64, 64, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();
    let backend = gfx::backend_kind();
    assert(backend == gfx::BACKEND_METAL || backend == gfx::BACKEND_D3D12);
    let dev = gfx::native_rhi_device(gfx::caps(), backend);
    let owner: i64 = 3814;
    assert(gfx::native_owner_acquire(dev, owner) == 1);
    let table = if backend == gfx::BACKEND_D3D12 {
        let t = gfx::native_descriptor_table_create(dev, 32);
        assert(t.id != 0);
        t
    } else { gfx::NativeDescriptorTable {} };
    let sampler = gfx::native_sampler_create(dev, gfx::SamplerDesc { min_filter: gfx::LINEAR,
        mag_filter: gfx::LINEAR, mip_filter: gfx::LINEAR, max_anisotropy: 1.0, .. }, owner);
    assert(sampler != 0);
    let mesh = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_MESH_TEXTURED, owner);
    let post = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_POST, owner);
    let tri = gfx::native_pipeline_create(dev, gfx::NATIVE_PIPELINE_TRIANGLE, owner);
    assert(mesh != 0 && post != 0 && tri != 0);
    let rt = gfx::native_texture_create(dev, 2, 2, owner);
    let src = gfx::native_texture_create(dev, 2, 2, owner);
    let old = gfx::native_texture_array_create(dev, 1, 1, 2, owner);
    let texel: u8[4] = [255; 4];
    assert(old != 0 && gfx::native_texture_array_upload(dev, old, 1, texel[..], owner) == 1);
    assert(gfx::native_resource_release(dev, old, owner));
    let arr = gfx::native_texture_array_create(dev, 1, 1, 2, owner);
    let v = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 192, owner);
    let i = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_INDEX_BUFFER, 16, owner);
    let m = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_MATERIAL_BUFFER, 128, owner);
    let ids: u32[6] = [rt,src,arr,v,i,m];
    for id in ids { assert(id != 0); }
    let mat: f32[16] = [1,1,1,1, 0,0,0,0, 1,-1,-1,-1, -1,0,0,0];
    let vertices: f32[36] = [
        -1,-1,0,1, 1,1,1,1, 0,0,0,0,
        -1, 3,0,1, 1,1,1,1, 0,0,0,0,
         3,-1,0,1, 1,1,1,1, 0,0,0,0,
    ];
    let bad: u32[3] = [0,1,3];
    let good: u32[3] = [0,1,2];
    let mip = gfx::native_texture_array_create_ex(dev, 2, 2, 1, 2, false, owner);
    let raw: u8[16] = [255; 16];
    let serial = gfx::native_next_serial(dev);
    assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial-1, serial, owner) == 1);
    assert(gfx::native_render_encoder_begin(dev, arr, owner) != 1);
    assert(gfx::native_render_encoder_begin(dev, src, owner) == 1);
    assert(gfx::native_draw(dev, tri, v, 3, 1, owner) != 1);
    gfx::native_command_abort(dev);
    assert(mip != 0 && gfx::native_texture_array_upload(dev, mip, 0, raw[..], owner) != 1);
    assert(gfx::native_resource_release(dev, mip, owner));
    assert(gfx::native_resource_upload(dev, v, 48, bytes_of(vertices), owner) != 1);
    assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices), owner) == 1);
    assert(gfx::native_resource_upload(dev, i, 0, bytes_of(good), owner) == 1);
    assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mat)[..60], owner) == 1);
    assert(gfx::native_texture_upload(dev, rt, raw[..], owner) == 1);
    assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial-1, serial, owner) == 1);
    assert(gfx::native_render_encoder_begin(dev, src, owner) == 1);
    assert(gfx::native_draw_post(dev, post, rt, m, owner) != 1);
    gfx::native_command_abort(dev);
    assert(gfx::native_resource_upload(dev, m, 60, bytes_of(mat)[60..], owner) == 1);
    assert(gfx::native_texture_array_upload(dev, arr, 0, texel[..], owner) == 1);
    for phase in 3 {
        assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, serial-1, serial, owner) == 1);
        assert(gfx::native_render_encoder_begin(dev, rt, owner) == 1);
        assert(gfx::native_draw_post(dev, post, rt, m, owner) != 1);
        assert(gfx::native_draw_post(dev, post, src, m, owner) != 1);
        assert(gfx::native_draw(dev, tri, v, 5, 1, owner) != 1);
        assert(gfx::native_draw_indexed(dev, mesh, v, i, 0, 4, arr, m, 0, owner) != 1);
        assert(gfx::native_draw_indexed(dev, mesh, v, i, 0, 3, arr, m, 1, owner) != 1);
        if phase < 2 {
            assert(gfx::native_draw_indexed(dev, mesh, v, i, 0, 3, arr, m, 0, owner) != 1);
            gfx::native_command_abort(dev);
            if phase == 0 {
                assert(gfx::native_resource_upload(dev, i, 0, bytes_of(bad), owner) == 1);
                assert(gfx::native_texture_array_upload(dev, arr, 1, texel[..], owner) == 1);
            } else {
                assert(gfx::native_resource_upload(dev, i, 8, bytes_of(good)[8..], owner) == 1);
                // A prefix edit must preserve the initialized suffix.
                assert(gfx::native_resource_upload(dev, i, 0, bytes_of(good)[..1], owner) == 1);
                assert(gfx::native_resource_upload(dev, v, 0, bytes_of(vertices)[..4], owner) == 1);
                assert(gfx::native_resource_upload(dev, m, 0, bytes_of(mat)[..4], owner) == 1);
            }
        } else {
            assert(gfx::native_draw_indexed(dev, mesh, v, i, 0, 3, arr, m, 0, owner) == 1);
            assert(gfx::native_encoder_end(dev) == 1);
            assert(gfx::native_render_encoder_begin(dev, src, owner) == 1);
            assert(gfx::native_draw_post(dev, post, rt, m, owner) == 1);
            assert(gfx::native_encoder_end(dev) == 1);
            assert(gfx::native_command_end(dev) == 1);
            assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, serial) == 1);
        }
    }
    var pixels: u8[16] = [0; 16];
    assert(gfx::native_resource_readback(dev, src, pixels[..], owner) == 1);
    for n in 4 { assert(pixels[4*n] > 0 && pixels[4*n+3] == 255); }
    // One non-degenerate triangle at the end of a large subrange. The first
    // word is deliberately outside the view and must never be consumed.
    var big: u32[>..] = [];
    big.resize(300001, 0);
    big[0] = 4294967295;
    big[299999] = 1;
    big[300000] = 2;
    let large = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_INDEX_BUFFER, bytes_of(big[..]).len, owner);
    let short_v = gfx::native_resource_create(dev, gfx::NATIVE_RESOURCE_BUFFER, 144, owner);
    assert(large != 0 && short_v != 0);
    assert(gfx::native_resource_upload(dev, short_v, 0, bytes_of(vertices)[..143], owner) == 1);
    assert(gfx::native_resource_upload(dev, large, 0, bytes_of(big[..]), owner) == 1);
    for step in 3 {
        let next = gfx::native_next_serial(dev);
        assert(gfx::native_command_begin(dev, gfx::QUEUE_GRAPHICS, next-1, next, owner) == 1);
        assert(gfx::native_render_encoder_begin(dev, rt, owner) == 1);
        assert(gfx::native_draw_indexed(dev, mesh, v, large, 0, 300000, arr, m, 0, owner) != 1);
        if step == 1 {
            assert(gfx::native_draw_indexed(dev, mesh, v, large, 1, 300000, arr, m, 0, owner) != 1);
            // These spans collide in the cache. Only the longer one reads the bad tail.
            assert(gfx::native_draw_indexed(dev, mesh, v, large, 1, 299952, arr, m, 0, owner) == 1);
            assert(gfx::native_draw_indexed(dev, mesh, v, large, 1, 300000, arr, m, 0, owner) != 1);
            gfx::native_command_abort(dev);
            assert(gfx::native_resource_upload(dev, large, 1200000, bytes_of(good)[8..9], owner) == 1);
            continue;
        }
        let start = gfx::ticks_us();
        assert(gfx::native_draw_indexed(dev, mesh, v, large, 1, 300000, arr, m, 0, owner) == 1);
        let first = gfx::ticks_us();
        assert(gfx::native_draw_indexed(dev, mesh, short_v, large, 1, 300000, arr, m, 0, owner) != 1);
        assert(gfx::native_draw_indexed(dev, mesh, v, large, 1, 300000, arr, m, 0, owner) == 1);
        let second = gfx::ticks_us();
        print("index range 300000 first_us=", first-start, " rebind_pair_us=", second-first);
        assert(gfx::native_encoder_end(dev) == 1);
        assert(gfx::native_command_end(dev) == 1);
        assert(gfx::native_fence_wait(dev, gfx::QUEUE_GRAPHICS, next) == 1);
        assert(gfx::native_resource_readback(dev, rt, pixels[..], owner) == 1);
        for n in 4 { assert(pixels[4*n] > 0 && pixels[4*n+3] == 255); }
        if step == 0 {
            assert(gfx::native_resource_upload(dev, large, 1200000, bytes_of(bad)[8..9], owner) == 1);
        }
    }
    assert(gfx::native_resource_release(dev, short_v, owner));
    assert(gfx::native_resource_release(dev, large, owner));
    for id in ids { assert(gfx::native_resource_release(dev, id, owner)); }
    assert(gfx::native_pipeline_release(dev, mesh, owner));
    assert(gfx::native_pipeline_release(dev, post, owner));
    assert(gfx::native_pipeline_release(dev, tri, owner));
    assert(gfx::native_sampler_release(dev, sampler, owner));
    if table.id != 0 { assert(gfx::native_descriptor_table_release(dev, table)); }
    assert(gfx::native_owner_release(dev, owner) == 1);
    print("ok native input bounds and aborted target backend=", backend);
}

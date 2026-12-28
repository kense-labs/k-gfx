// Live Metal GPU + SDL3 Audio Verification for k-gfx v0.9.0 Upgrades:
// 1. GPU-Driven Compute -> draw_indexed_indirect (zero CPU readback!)
// 2. GPU Compute -> dispatch_indirect
// 3. Mip-aware begin_compute_targets (real GPU 5-mip Hi-Z max-depth pyramid!)
// 4. GPU-to-GPU copy_buffer & hardware blit_texture
// 5. Hardware frame_stats telemetry
// 6. 128-voice audio capacity + real-time per-voice LPF occlusion filter + soft-knee limiter
import std;
import math;
import vec;
import gfx from "..";
import gfx.audio;

let FILL_INDIRECT_CS = """
    layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;
    layout(set = 1, binding = 0) buffer IndirectDrawBuf {
        uint cmd[]; // IndexedIndirectDrawCmd: num_indices, num_instances, first_index, vertex_offset, first_instance
    };
    layout(set = 1, binding = 1) buffer IndirectDispBuf {
        uint dcmd[]; // IndirectDispatchCmd: x, y, z
    };
    void main() {
        cmd[0] = 6u;
        cmd[1] = 1u;
        cmd[2] = 0u;
        cmd[3] = 0u;
        cmd[4] = 0u;
        dcmd[0] = 4u;
        dcmd[1] = 1u;
        dcmd[2] = 1u;
    }
""";

let INDIRECT_WORK_CS = """
    layout(local_size_x = 8, local_size_y = 1, local_size_z = 1) in;
    layout(set = 1, binding = 0) buffer OutBuf {
        uint out_data[];
    };
    void main() {
        uint gid = gl_GlobalInvocationID.x;
        out_data[gid] = 0xCAFE0000u + gid;
    }
""";

let HIZ_SEED_CS = """
    layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
    layout(set = 1, binding = 0, r32f) uniform writeonly image2D dst_mip;
    void main() {
        ivec2 p = ivec2(gl_GlobalInvocationID.xy);
        if (p.x >= 64 || p.y >= 32) return;
        float d = (p.x < 32) ? 0.25 : 0.75;
        imageStore(dst_mip, p, vec4(d, 0.0, 0.0, 1.0));
    }
""";

let HIZ_DOWN_CS = """
    layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
    layout(set = 0, binding = 0) uniform sampler2D src_tex;
    layout(set = 1, binding = 0, r32f) uniform writeonly image2D dst_mip;
    layout(set = 2, binding = 0) uniform DownUBO {
        vec4 info; // x: dst_w, y: dst_h, z: src_mip, w: unused
    };
    void main() {
        ivec2 p = ivec2(gl_GlobalInvocationID.xy);
        int dw = int(info.x + 0.5);
        int dh = int(info.y + 0.5);
        if (p.x >= dw || p.y >= dh) return;
        int smip = int(info.z + 0.5);
        float d00 = texelFetch(src_tex, p * 2 + ivec2(0, 0), smip).r;
        float d10 = texelFetch(src_tex, p * 2 + ivec2(1, 0), smip).r;
        float d01 = texelFetch(src_tex, p * 2 + ivec2(0, 1), smip).r;
        float d11 = texelFetch(src_tex, p * 2 + ivec2(1, 1), smip).r;
        float mx = max(max(d00, d10), max(d01, d11));
        imageStore(dst_mip, p, vec4(mx, 0.0, 0.0, 1.0));
    }
""";

let QUAD_VS = """
    layout(location = 0) in vec2 a_pos;
    void main() {
        gl_Position = vec4(a_pos, 0.0, 1.0);
    }
""";

let QUAD_FS = """
    layout(location = 0) out vec4 out_col;
    void main() {
        out_col = vec4(0.2, 0.85, 0.45, 1.0);
    }
""";

struct DownUBO { info: float4 }
struct V2 { p: float2 }

fn test_audio_128_and_realtime_lpf() {
    assert(audio::open_offline(48000));
    let n: i64 = 4096;
    var sine8k: f32[>..] = [];
    sine8k.resize(n, 0.0);
    for i in n { sine8k[i] = sin(6.2831853 * 8000.0 * (i as f32) / 48000.0) * 0.5; }
    let snd = audio::create_sound(sine8k[..], 48000, 1);
    assert(snd.id != 0);

    // 1. Unfiltered 8 kHz baseline RMS
    let v0 = audio::play(snd, 1.0, 0.0, 1.0, true);
    assert(v0.id != 0);
    var out0: f32[>..] = [];
    out0.resize(2048, 0.0);
    assert(audio::render(out0[..]));
    var rms_raw: f32 = 0.0;
    for i in 256..1024 { rms_raw += out0[i * 2] * out0[i * 2]; }
    rms_raw = sqrt(rms_raw / 768.0);
    audio::stop(v0);

    // 2. Real-time per-voice 500 Hz occlusion LPF inside C audio callback!
    let v1 = audio::play(snd, 1.0, 0.0, 1.0, true);
    assert(v1.id != 0 && audio::set_voice_filter(v1, 500.0));
    var out1: f32[>..] = [];
    out1.resize(2048, 0.0);
    assert(audio::render(out1[..]));
    var rms_lpf: f32 = 0.0;
    for i in 256..1024 { rms_lpf += out1[i * 2] * out1[i * 2]; }
    rms_lpf = sqrt(rms_lpf / 768.0);
    assert(rms_raw > 0.30 && rms_lpf < rms_raw * 0.15); // >16 dB real-time attenuation!
    audio::stop(v1);

    // 3. 100 simultaneous voices (exceeding old 64-voice limit!) + soft-knee limiter ceiling!
    var voices: audio::Voice[>..] = [];
    for _i in 100 {
        let v = audio::play(snd, 0.4, 0.0, 1.0, true);
        assert(v.id != 0);
        voices.push(v);
    }
    var hot: f32[>..] = [];
    hot.resize(512, 0.0);
    assert(audio::render(hot[..]));
    var peak: f32 = 0.0;
    for x in hot { if abs(x) > peak { peak = abs(x); } }
    assert(peak > 0.90 && peak <= 1.0); // smooth soft-knee saturation!

    audio::stop_all();
    assert(audio::release_sound(snd));
    audio::close();
    print("ok k-gfx audio 128-voice + realtime LPF + soft-limiter (raw_rms=", rms_raw, ", lpf_rms=", rms_lpf, ", 100v_peak=", peak, ")");
}

fn main() {
    test_audio_128_and_realtime_lpf();

    assert(gfx::open_headless(256, 256));
    gfx::reset_stats();

    let fill_cp = gfx::compute_pipeline(embed_shader("comp", FILL_INDIRECT_CS));
    let work_cp = gfx::compute_pipeline(embed_shader("comp", INDIRECT_WORK_CS));
    let seed_cp = gfx::compute_pipeline(embed_shader("comp", HIZ_SEED_CS));
    let down_cp = gfx::compute_pipeline(embed_shader("comp", HIZ_DOWN_CS));
    let quad_p  = gfx::pipeline(embed_shader("vert", QUAD_VS), embed_shader("frag", QUAD_FS));
    let near_s  = gfx::sampler(gfx::NEAREST, gfx::CLAMP);

    let zero20: u8[20] = [0; 20];
    let zero12: u8[12] = [0; 12];
    var zero128: u8[>..] = [];
    zero128.resize(128, 0);

    let ind_draw_buf = gfx::buffer(gfx::BUFFER_INDIRECT | gfx::BUFFER_COMPUTE_WRITE, zero20[..]);
    let ind_disp_buf = gfx::buffer(gfx::BUFFER_INDIRECT | gfx::BUFFER_COMPUTE_WRITE, zero12[..]);
    let work_out_buf = gfx::buffer(gfx::BUFFER_STORAGE | gfx::BUFFER_COMPUTE_WRITE, zero128[..]);
    let copy_dst_buf = gfx::buffer(gfx::BUFFER_STORAGE, zero128[..]);

    // 1. GPU Compute fills BOTH indirect draw & indirect dispatch command buffers!
    let rw_ind: gfx::Buffer[2] = [ind_draw_buf, ind_disp_buf];
    assert(gfx::begin_compute(rw_ind[..]));
    gfx::bind(fill_cp);
    gfx::dispatch(1, 1, 1);
    gfx::end_compute();

    // 2. Execute GPU-driven `dispatch_indirect` (4 groups x 8 lanes = 32 uints = 128 bytes)!
    let rw_work: gfx::Buffer[1] = [work_out_buf];
    assert(gfx::begin_compute(rw_work[..]));
    gfx::bind(work_cp);
    gfx::dispatch_indirect(ind_disp_buf, 0);
    gfx::end_compute();

    // 3. GPU-to-GPU `copy_buffer` -> verify exact 32 uint sentinel values!
    assert(gfx::copy_buffer(work_out_buf, 0, copy_dst_buf, 0, 128));
    var rb_bytes: u8[>..] = [];
    rb_bytes.resize(128, 0);
    assert(gfx::read_buffer(copy_dst_buf, 0, rb_bytes[..]));
    // First uint (little endian) = 0xCAFE0000 -> [0x00, 0x00, 0xFE, 0xCA]; last uint (#31) = 0xCAFE001F -> [0x1F, 0x00, 0xFE, 0xCA]
    assert(rb_bytes[0] == 0x00 && rb_bytes[2] == 0xFE && rb_bytes[3] == 0xCA);
    assert(rb_bytes[124] == 0x1F && rb_bytes[126] == 0xFE && rb_bytes[127] == 0xCA);
    print("ok k-gfx GPU dispatch_indirect + copy_buffer verified");

    // A completed queue fence permits staging reuse. Pending copies to
    // distinct offsets must still see their own bytes before each fence.
    for batch in 4 {
        for part in 8 {
            let tag = (batch * 8 + part + 1) as u8;
            let chunk: u8[16] = [tag; 16];
            assert(gfx::update_buffer(copy_dst_buf, part * 16, chunk[..]));
        }
        gfx::flush();
        assert(gfx::read_buffer(copy_dst_buf, 0, rb_bytes[..]));
        for byte_idx in 128 {
            assert(rb_bytes[byte_idx] == (batch * 8 + byte_idx / 16 + 1) as u8);
        }
    }

    // 4. Execute GPU-driven `draw_indexed_indirect` into `rt_src`, then hardware `blit` to `screen()`!
    let verts: V2[4] = [
        V2 { p: float2 { -0.8, -0.8 } }, V2 { p: float2 {  0.8, -0.8 } },
        V2 { p: float2 {  0.8,  0.8 } }, V2 { p: float2 { -0.8,  0.8 } },
    ];
    let idxs: u16[6] = [0, 1, 2, 0, 2, 3];
    let vb = gfx::vertex_buffer(bytes_of(verts));
    let ib = gfx::index_buffer(bytes_of(idxs));
    let rt_src = gfx::texture(gfx::TextureDesc {
        format: gfx::RGBA8, usage: gfx::SAMPLED | gfx::COLOR_TARGET, width: 256, height: 256, mips: 1,
    });

    assert(gfx::begin_pass(rt_src, gfx::Texture { 0 }, float4 { 0.0, 0.0, 0.0, 1.0 }));
    gfx::bind(quad_p);
    gfx::bind_vertex_buffer(vb);
    gfx::bind_index_buffer(ib, 2);
    gfx::draw_indexed_indirect(ind_draw_buf, 0, 1);
    gfx::end_pass();

    assert(gfx::blit(rt_src, gfx::screen(), gfx::LINEAR));
    let px = gfx::read_pixels(gfx::screen());
    var green_px: i64 = 0;
    var pi: i64 = 0;
    while pi + 3 < px.len {
        if px[pi + 1] > 180 && px[pi + 0] < 90 { green_px += 1; }
        pi += 4;
    }
    assert(green_px > 35000);
    print("ok k-gfx GPU draw_indexed_indirect + hardware blit (green_px=", green_px, ")");

    // 5. Real GPU 5-Mip Compute Hi-Z Pyramid via `begin_compute_targets`!
    let hiz = gfx::texture(gfx::TextureDesc {
        format: gfx::R32F, usage: gfx::SAMPLED | gfx::COMPUTE_WRITE, width: 64, height: 32, mips: 5,
    });
    let no_bufs: gfx::Buffer[>..] = [];
    let t0: gfx::ComputeTexTarget[1] = [gfx::ComputeTexTarget { tex: hiz, mip: 0, layer: 0, cycle: false }];
    assert(gfx::begin_compute_targets(no_bufs, t0[..]));
    gfx::bind(seed_cp);
    gfx::dispatch(8, 4, 1);
    gfx::end_compute();

    var mw: i64 = 32;
    var mh: i64 = 16;
    for m in 1..5 {
        let tm: gfx::ComputeTexTarget[1] = [gfx::ComputeTexTarget { tex: hiz, mip: m as i32, layer: 0, cycle: false }];
        assert(gfx::begin_compute_targets(no_bufs, tm[..]));
        gfx::bind(down_cp);
        gfx::bind_texture(gfx::COMPUTE, 0, hiz, near_s);
        gfx::uniforms(gfx::COMPUTE, 0, DownUBO { info: float4 { mw, mh, (m - 1), 0.0 } });
        gfx::dispatch((mw + 7) / 8, (mh + 7) / 8, 1);
        gfx::end_compute();
        mw = max(1, mw / 2);
        mh = max(1, mh / 2);
    }
    // Read back mip 4 (4x2 R32F = 32 bytes): x=0,1 must be 0.25f (0x3E800000), x=2,3 must be 0.75f (0x3F400000)!
    var m4: u8[>..] = [];
    m4.resize(32, 0);
    let r4 = gfx::Region { mip: 4, layer: 0, x: 0, y: 0, z: 0, w: 4, h: 2, d: 1 };
    assert(gfx::read_texture(hiz, r4, m4[..]));
    // 0.25f little-endian = [0x00, 0x00, 0x80, 0x3E]; 0.75f little-endian = [0x00, 0x00, 0x40, 0x3F]
    assert(m4[2] == 0x80 && m4[3] == 0x3E);
    assert(m4[10] == 0x40 && m4[11] == 0x3F);
    print("ok k-gfx GPU 5-mip Hi-Z pyramid via begin_compute_targets (mip4 exact 0.25/0.75)");

    // 6. Verify Hardware Telemetry `frame_stats()`!
    let st = gfx::frame_stats();
    assert(st.indirect_draws == 1 && st.compute_dispatches == 7 && st.render_passes == 1 && st.bytes_uploaded > 0);
    print("ok k-gfx hardware frame_stats (indirect=", st.indirect_draws, ", dispatches=", st.compute_dispatches, ", passes=", st.render_passes, ", uploaded=", st.bytes_uploaded, "B)");

    gfx::release(hiz);
    gfx::release(rt_src);
    gfx::release(ib);
    gfx::release(vb);
    gfx::release(copy_dst_buf);
    gfx::release(work_out_buf);
    gfx::release(ind_disp_buf);
    gfx::release(ind_draw_buf);
    gfx::release(near_s);
    gfx::release(quad_p);
    gfx::release(down_cp);
    gfx::release(seed_cp);
    gfx::release(work_cp);
    gfx::release(fill_cp);
    gfx::close();
    print("ok k-gfx v0.9.0 ALL LIVE METAL GPU & AUDIO TESTS PASSED");
}

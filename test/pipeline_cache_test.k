// Live managed PSO cache. All draws go through the same checked attachment
// descriptions as warm-up. No native queue is opened in this process.
import std;
import os;
import gfx from "..";

let VS = embed_shader("vert", """
void main() {
    vec2 v = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(v * 2.0 - 1.0, 0.5, 1.0);
}
""");
let FS = embed_shader("frag", """
layout(location=0) out vec4 color;
void main() { color = vec4(1.0, 0.0, 1.0, 1.0); }
""");

fn check_image(t: gfx::Texture) {
    var px: u8[>..] = [];
    px.resize(16*16*4, 0);
    assert(gfx::read_texture(t, gfx::Region { .. }, px[..]));
    for i in 256 {
        assert(px[4*i] == 255 && px[4*i+1] == 0 && px[4*i+2] == 255 && px[4*i+3] == 255);
    }
}

fn render(p: gfx::Pipeline, pass: gfx::PassDesc) {
    assert(gfx::begin_pass(pass));
    gfx::bind(p);
    gfx::draw(3);
    gfx::end_pass();
}

let STORE = embed_shader("comp", """
layout(local_size_x=1) in;
layout(set=1, binding=0) buffer Output { uint data[]; };
void main() { data[0] = 0x12345678u; }
""");

fn grow_tables(color: gfx::Texture) {
    var pass = gfx::PassDesc {};
    pass.color[0] = color;
    let p = gfx::pipeline(VS, FS);
    assert(p.id != 0 && gfx::warm_pipeline(p, pass));
    var more: gfx::Pipeline[>..] = [];
    assert(gfx::begin_pass(pass));
    gfx::bind(p);
    for i in 129 {
        let item = gfx::pipeline(VS, FS);
        assert(item.id != 0);
        more.push(item);
    }
    gfx::draw(3);
    gfx::end_pass();
    check_image(color);
    for item in more { gfx::release(item); }
    gfx::release(p);
    let compute = gfx::compute_pipeline(STORE);
    var extra: gfx::ComputePipeline[>..] = [];
    let zeros: u8[4] = [0; 4];
    let out = gfx::buffer(gfx::BUFFER_STORAGE | gfx::BUFFER_COMPUTE_WRITE, zeros[..]);
    assert(compute.id != 0 && out.id != 0);
    let targets: gfx::Buffer[1] = [out];
    assert(gfx::begin_compute(targets[..]));
    gfx::bind(compute);
    for i in 65 {
        let item = gfx::compute_pipeline(STORE);
        assert(item.id != 0);
        extra.push(item);
    }
    gfx::dispatch(1,1,1);
    gfx::end_compute();
    var bytes: u8[4] = [0; 4];
    assert(gfx::read_buffer(out, 0, bytes[..]));
    assert(bytes[0] == 120 && bytes[1] == 86 && bytes[2] == 52 && bytes[3] == 18);
    for item in extra { gfx::release(item); }
    gfx::release(compute);
    gfx::release(out);
    print("ok bound tables grew graphics=129 compute=65");
}

fn failed_bind(color: gfx::Texture) {
    let flat = gfx::pipeline(VS, FS);
    let depth = gfx::pipeline(VS, FS, gfx::PipelineDesc { depth_write: true, .. });
    assert(flat.id != 0 && depth.id != 0);
    let cp = gfx::compute_pipeline(STORE);
    let noop = gfx::compute_pipeline(embed_shader("comp", """
layout(local_size_x=1) in;
void main() {}
"""));
    let zeros: u8[4] = [0; 4];
    let out = gfx::buffer(gfx::BUFFER_STORAGE | gfx::BUFFER_COMPUTE_WRITE, zeros[..]);
    let targets: gfx::Buffer[1] = [out];
    assert(cp.id != 0 && noop.id != 0 && out.id != 0);
    gfx::reset_stats();
    assert(gfx::begin_compute(targets[..]));
    gfx::bind(cp);
    gfx::bind(noop);
    gfx::dispatch(1,1,1);
    assert(gfx::frame_stats().compute_dispatches == 0 && gfx::misuse_count() == 2);
    gfx::bind(cp);
    gfx::dispatch(1,1,1);
    gfx::end_compute();
    var bytes: u8[4] = [0; 4];
    assert(gfx::frame_stats().compute_dispatches == 1 && gfx::read_buffer_into(out, 0, bytes[..]));
    assert(bytes[0] == 120 && bytes[1] == 86 && bytes[2] == 52 && bytes[3] == 18);
    gfx::release(noop);
    gfx::release(cp);
    gfx::release(out);
    var pass = gfx::PassDesc {};
    pass.color[0] = color;
    var hole = pass;
    hole.color[2] = color;
    gfx::reset_stats();
    assert(!gfx::begin_pass(hole));
    assert(gfx::begin_pass(pass));
    gfx::bind(flat);
    gfx::bind(depth);
    gfx::draw(3);
    assert(gfx::frame_stats().draw_calls == 0 && gfx::misuse_count() == 5);
    gfx::bind(flat);
    gfx::draw(3);
    gfx::end_pass();
    assert(gfx::frame_stats().draw_calls == 1);
    var s = gfx::PipelineStats {};
    assert(gfx::pipeline_stats(depth, s) && s.bind_rejects == 1 && s.bind_creates == 0);
    assert(gfx::pipeline_stats(flat, s) && s.bind_creates == 1 && s.bind_hits == 1);
    assert(s.warmed_bind_hits == 0 && s.bind_rejects == 0);
    // Check the submitted recovery pixel before the public check() reports
    // the five deliberate misuses. Never clear or suppress the misuse count.
    var pixel: u8[4] = [0; 4];
    let area = gfx::Region { w: 1, h: 1, .. };
    assert(gfx::read_texture_into(color, area, pixel[..]));
    assert(pixel[0] == 255 && pixel[1] == 0 && pixel[2] == 255 && pixel[3] == 255);
    gfx::release(depth);
    gfx::release(flat);
}

fn variants(color: gfx::Texture, depth: gfx::Texture) {
    let p = gfx::pipeline(VS, FS);
    let hdr = gfx::render_target(16, 16, gfx::RGBA16F);
    let msaa = gfx::texture(gfx::TextureDesc {
        format: gfx::RGBA8, usage: gfx::COLOR_TARGET, width: 16, height: 16, samples: 4, ..
    });
    let sampled = gfx::texture2d(16, 16);
    assert(p.id != 0 && hdr.id != 0 && msaa.id != 0 && sampled.id != 0);
    var pass = gfx::PassDesc {};
    pass.color[0] = color;
    render(p, pass);
    render(p, pass);
    var s = gfx::PipelineStats {};
    assert(gfx::pipeline_stats(p, s) && s.bind_creates == 1 && s.bind_hits == 1);
    assert(s.warmed_bind_hits == 0 && s.warm_creates == 0);
    assert(gfx::warm_pipeline(p, pass));
    render(p, pass);
    pass.depth = depth;
    render(p, pass);
    pass.depth = gfx::Texture { 0 };
    pass.color[0] = hdr;
    assert(gfx::warm_pipeline(p, pass));
    render(p, pass);
    pass.color[0] = msaa;
    pass.resolve[0] = sampled;
    assert(!gfx::warm_pipeline(p, pass));
    pass.resolve[0] = hdr;
    assert(!gfx::warm_pipeline(p, pass));
    pass.resolve[0] = color;
    assert(gfx::warm_pipeline(p, pass));
    render(p, pass);
    check_image(color);
    assert(gfx::pipeline_stats(p, s));
    assert(s.warm_creates == 2 && s.warm_hits == 1 && s.warm_rejects == 2);
    assert(s.bind_creates == 2 && s.bind_hits == 4 && s.warmed_bind_hits == 3 && s.bind_rejects == 0);
    assert(s.warm_create_ns > 0 && s.bind_create_ns > 0);
    print("variants warm_creates=", s.warm_creates, " warm_hits=", s.warm_hits, " warm_rejects=", s.warm_rejects,
          " bind_creates=", s.bind_creates, " bind_hits=", s.bind_hits, " warmed_bind_hits=", s.warmed_bind_hits,
          " warm_create_ns=", s.warm_create_ns, " bind_create_ns=", s.bind_create_ns);
    gfx::release(sampled);
    gfx::release(msaa);
    gfx::release(hdr);
    gfx::release(p);
}

fn main() {
    assert(gfx::open_headless(32, 32));
    defer gfx::close();
    let color = gfx::render_target(16, 16, gfx::RGBA8);
    let argv = args();
    if argv.len == 2 {
        assert(argv[1] == "--failed-bind");
        failed_bind(color);
        gfx::release(color);
        assert(gfx::misuse_count() == 5 && gfx::vram_bytes() == 0);
        print("ok rejected stale draw driver=", gfx::driver());
        return;
    }
    assert(argv.len == 1);
    let depth = gfx::depth_target(16, 16);
    let desc = gfx::PipelineDesc { depth_test: true, depth_write: true, .. };
    let p = gfx::pipeline(VS, FS, desc);
    assert(p.id != 0 && depth.id != 0 && color.id != 0);
    var pass = gfx::PassDesc {};
    pass.color[0] = color;
    assert(!gfx::warm_pipeline(p, pass));
    pass.depth = depth;
    var invalid = pass;
    invalid.resolve[0] = color;
    assert(!gfx::warm_pipeline(p, invalid));
    invalid = pass;
    invalid.color[2] = color;
    assert(!gfx::warm_pipeline(p, invalid));
    invalid = pass;
    invalid.color[1] = color;
    assert(!gfx::warm_pipeline(p, invalid));
    invalid = pass;
    invalid.resolve[2] = color;
    assert(!gfx::warm_pipeline(p, invalid));
    invalid = pass;
    invalid.mip = 1;
    assert(!gfx::warm_pipeline(p, invalid));
    invalid = pass;
    invalid.layer = -1;
    assert(!gfx::warm_pipeline(p, invalid));
    invalid = pass;
    invalid.depth = gfx::screen_depth();
    assert(!gfx::warm_pipeline(p, invalid));
    var s = gfx::PipelineStats {};
    assert(gfx::pipeline_stats(p, s));
    assert(s.warm_rejects == 8 && s.warm_creates == 0 && s.warm_hits == 0 && s.warm_create_ns == 0);
    assert(gfx::warm_pipeline(p, pass));
    render(p, pass);
    check_image(color);
    var other = gfx::PassDesc { depth: gfx::screen_depth(), .. };
    other.color[0] = gfx::screen();
    assert(gfx::warm_pipeline(p, other));
    render(p, other);
    gfx::flush();
    gfx::reset_stats();
    assert(gfx::pipeline_stats(p, s));
    assert(s.warm_hits == 1 && s.warm_creates == 1 && s.warm_rejects == 8);
    assert(s.bind_creates == 0 && s.bind_hits == 2 && s.warmed_bind_hits == 2 && s.bind_rejects == 0);
    assert(s.warm_create_ns > 0 && s.bind_create_ns == 0);
    print("depth warm_rejects=", s.warm_rejects, " warm_create_ns=", s.warm_create_ns);
    gfx::release(p);
    let next = gfx::pipeline(VS, FS, desc);
    assert(next.id != 0 && next.id != p.id);
    assert(!gfx::pipeline_stats(p, s));
    assert(s.warm_creates == 0 && s.warm_rejects == 0 && s.bind_hits == 0 && s.warm_create_ns == 0);
    assert(gfx::pipeline_stats(next, s) && s.warm_creates == 0 && s.bind_hits == 0);
    gfx::release(next);
    variants(color, depth);
    grow_tables(color);
    gfx::release(depth);
    gfx::release(color);
    assert(gfx::vram_bytes() == 0 && gfx::misuse_count() == 0);
    print("ok PSO variants and MSAA driver=", gfx::driver());
}

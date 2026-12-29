// Match the repeated Fence pattern of synchronous managed frame clients.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open_headless(640, 360));
    defer gfx::close();
    assert(gfx::shader_format_active() == gfx::SHADER_FMT_MSL);
    var targets: gfx::Texture[32] = [gfx::Texture { 0 }; 32];
    for n in 32 {
        targets[n] = gfx::render_target(256, 256, gfx::RGBA8);
        assert(targets[n].id != 0);
    }
    for i in 180 {
        assert(gfx::frame());
        let clear = float4 { (i % 2) as f32, 0, 0, 1 };
        for t in targets {
            assert(gfx::begin_pass(t, gfx::Texture { 0 }, clear));
            gfx::end_pass();
        }
        gfx::flush();
    }
    for t in targets {
        let px = gfx::read_pixels(t);
        assert(px.len == 262144 && px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
        gfx::release(t);
    }
    print("ok 180 frames, 32 targets");
}

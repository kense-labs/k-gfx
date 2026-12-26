// k-gfx v1.3 Runtime Shader Bytecode Loader + VRAM Budget + Active Shader Format Verification.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open_headless(128, 128, 0));
    defer gfx::close();

    let fmt = gfx::shader_format_active();
    let budget = gfx::vram_budget();
    assert(fmt == gfx::SHADER_FMT_SPIRV || fmt == gfx::SHADER_FMT_DXBC ||
           fmt == gfx::SHADER_FMT_DXIL  || fmt == gfx::SHADER_FMT_MSL);
    assert(budget >= 256 * 1024 * 1024);

    // 1. Fail-closed rejection of invalid magic / truncated bytecode with ZERO misuse abort!
    let bad_bytes: u8[8] = [0xDE, 0xAD, 0xBE, 0xEF, 0, 0, 0, 0];
    let p_bad_spv = gfx::compute_from_bytecode(bad_bytes[..], "main", gfx::BytecodeDesc {
        format: gfx::SHADER_FMT_SPIRV, num_storage_buf_rw: 1, local_x: 1, ..
    });
    assert(p_bad_spv.id == 0 && gfx::misuse_count() == 0);
    let p_bad_dx = gfx::compute_from_bytecode(bad_bytes[..], "main", gfx::BytecodeDesc {
        format: gfx::SHADER_FMT_DXIL, num_storage_buf_rw: 1, local_x: 1, ..
    });
    assert(p_bad_dx.id == 0 && gfx::misuse_count() == 0);

    // 2. Live GPU execution test when Metal MSL runtime source is active:
    var msl_ran = false;
    if fmt == gfx::SHADER_FMT_MSL {
        let msl_src = """
#include <metal_stdlib>
using namespace metal;
kernel void k_v3_add(device uint *out_buf [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    if (gid < 4u) { out_buf[gid] = gid * 10u + 7u; }
}
""";
        let cp = gfx::compute_from_bytecode(msl_src, "k_v3_add", gfx::BytecodeDesc {
            format: gfx::SHADER_FMT_MSL, num_storage_buf_rw: 1, local_x: 4, local_y: 1, local_z: 1, ..
        });
        assert(cp.id != 0);
        let z: u32[4] = [0, 0, 0, 0];
        let buf = gfx::buffer(gfx::BUFFER_COMPUTE_WRITE, bytes_of(z));
        assert(buf.id != 0);
        let _ = gfx::frame();
        assert(gfx::begin_compute([buf]));
        gfx::bind(cp);
        gfx::dispatch(1, 1, 1);
        gfx::end_compute();
        gfx::flush();
        var raw: u8[16] = [0; 16];
        assert(gfx::read_buffer(buf, 0, raw[..]));
        var vals: u32[>..] = [];
        gfx::append_as<u32>(raw[..], vals);
        assert(vals.len == 4 && vals[0] == 7 && vals[1] == 17 && vals[2] == 27 && vals[3] == 37);
        gfx::release(buf);
        gfx::release(cp);
        msl_ran = true;
    }
    assert(gfx::vram_bytes() == 0 && gfx::misuse_count() == 0);
    print("ok k-gfx v1.3 bytecode loader fmt=", fmt, " budget_mb=", budget / (1024 * 1024),
          " live_msl_exec=", msl_ran, " vram_end=0");
}

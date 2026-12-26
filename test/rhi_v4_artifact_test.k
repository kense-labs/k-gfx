// k-gfx v2.0 first vertical slice. Cooked shader artifacts are validated,
// inserted into the live pipeline table, and warmed for a concrete target.
import std;
import gfx from "..";

let VS = embed_shader("vert", """
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); }
""");
let FS = embed_shader("frag", """
layout(location = 0) out vec4 color;
void main() { color = vec4(1.0); }
""");

fn main() {
    // The metadata validator is independent of a GPU and rejects stale bytes.
    let valid = gfx::ShaderArtifact {
        format: gfx::SHADER_FMT_SPIRV,
        stage: gfx::COMPUTE,
        entry_hash: gfx::artifact_hash("main"),
        byte_len: 4,
        byte_hash: gfx::artifact_hash([1, 2, 3, 4]),
        ..
    };
    let bytes: u8[4] = [1, 2, 3, 4];
    assert(gfx::artifact_valid(valid, bytes[..]));
    assert(gfx::artifact_valid_entry(valid, bytes[..], "main"));
    assert(!gfx::artifact_valid_entry(valid, bytes[..], "stale"));
    assert(!gfx::artifact_valid(valid, [1, 2, 3, 5]));

    assert(gfx::open_headless(64, 64, 0));
    defer gfx::close();
    let fmt = gfx::shader_format_active();
    let va = gfx::ShaderArtifact {
        format: fmt, stage: gfx::VERTEX, byte_len: VS.len,
        byte_hash: gfx::artifact_hash(VS), ..
    };
    let fa = gfx::ShaderArtifact {
        format: fmt, stage: gfx::FRAGMENT, byte_len: FS.len,
        byte_hash: gfx::artifact_hash(FS), ..
    };
    let target = gfx::texture(gfx::TextureDesc {
        kind: gfx::TEXTURE_2D, format: gfx::RGBA8,
        usage: gfx::SAMPLED | gfx::COLOR_TARGET, width: 64, height: 64,
        mips: 1, ..
    });
    assert(target.id != 0);
    var pass = gfx::PassDesc {};
    pass.color[0] = target;
    pass.layer = 0;
    pass.mip = 0;
    pass.clear_color = true;
    let pso = gfx::PsoArtifact {
        vertex_hash: va.byte_hash, fragment_hash: fa.byte_hash,
        color_count: 1, color_formats: [gfx::RGBA8, 0, 0, 0], samples: 1, ..
    };
    assert(gfx::pso_artifact_valid(pso));
    let p = gfx::pipeline_from_pso_artifact(VS, FS, va, fa, pso, pass, gfx::PipelineDesc {});
    assert(p.id != 0);
    gfx::release(target);
    gfx::release(p);
    assert(gfx::vram_bytes() == 0 && gfx::misuse_count() == 0);
    print("ok k-gfx v2.0 artifact validation and PSO warm-up");
}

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
    let digest = gfx::artifact_digest256(bytes[..]);
    assert(digest.word0 != 0 && digest.word1 != 0 && digest.word2 != 0 && digest.word3 != 0 &&
           digest.word4 != 0 && digest.word5 != 0 && digest.word6 != 0 && digest.word7 != 0);
    assert(gfx::artifact_digest_equal(digest, gfx::artifact_digest256(bytes[..])));
    assert(!gfx::artifact_digest_equal(digest, gfx::artifact_digest256([1, 2, 3, 5])));
    let known = gfx::artifact_digest256("abc");
    assert(known.word0 == 0xba7816bf && known.word1 == 0x8f01cfea &&
           known.word2 == 0x414140de && known.word3 == 0x5dae2223 &&
           known.word4 == 0xb00361a3 && known.word5 == 0x96177a9c &&
           known.word6 == 0xb410ff61 && known.word7 == 0xf20015ad);
    let valid_v2 = gfx::ShaderArtifact { byte_digest: digest, ..valid };
    assert(gfx::artifact_valid(valid_v2, bytes[..]));
    assert(!gfx::artifact_valid(valid, bytes[..]));
    let valid_v1 = gfx::ShaderArtifact {
        magic: gfx::ARTIFACT_V1_MAGIC, version: gfx::ARTIFACT_V1_VERSION, ..valid
    };
    assert(gfx::artifact_valid(valid_v1, bytes[..]));
    var manifest_bytes: u8[>..] = [];
    let manifest = gfx::ArtifactManifestHeader {
        backend: gfx::BACKEND_SDL_GPU, device_hash: 17, compiler_hash: 19,
        record_count: 0, body_digest: gfx::artifact_digest256("manifest"), ..
    };
    assert(gfx::artifact_manifest_encode_header(manifest, manifest_bytes));
    assert(manifest_bytes.len == gfx::ARTIFACT_MANIFEST_HEADER_BYTES);
    var decoded = gfx::ArtifactManifestHeader {};
    assert(gfx::artifact_manifest_decode_header(manifest_bytes[..], decoded));
    assert(decoded.magic == manifest.magic && decoded.version == manifest.version &&
           decoded.device_hash == manifest.device_hash && decoded.compiler_hash == manifest.compiler_hash &&
           gfx::artifact_digest_equal(decoded.body_digest, manifest.body_digest));
    var record_bytes: u8[>..] = [];
    let record = gfx::ArtifactManifestRecord {
        kind: 1, stage: gfx::COMPUTE, format: gfx::SHADER_FMT_SPIRV,
        byte_len: 4, byte_digest: digest, entry_hash: 23,
        resource_layout_hash: 29, target_hash: 31, ..
    };
    assert(gfx::artifact_manifest_encode_record(record, record_bytes));
    assert(record_bytes.len == gfx::ARTIFACT_MANIFEST_RECORD_BYTES && record_bytes.len == 80);
    var decoded_record = gfx::ArtifactManifestRecord {};
    assert(gfx::artifact_manifest_decode_record(record_bytes[..], decoded_record));
    assert(decoded_record.kind == record.kind && decoded_record.byte_len == record.byte_len &&
           decoded_record.entry_hash == record.entry_hash &&
           gfx::artifact_digest_equal(decoded_record.byte_digest, record.byte_digest));
    let records: gfx::ArtifactManifestRecord[1] = [record];
    let body_digest = gfx::artifact_manifest_body_digest(records[..]);
    let full_manifest = gfx::ArtifactManifestHeader {
        backend: gfx::BACKEND_SDL_GPU, device_hash: 17, compiler_hash: 19,
        record_count: 1, body_digest: body_digest, ..
    };
    assert(gfx::artifact_manifest_integrity_valid(full_manifest, records[..]));
    var tampered = body_digest; tampered.word0 ^= 1;
    assert(!gfx::artifact_manifest_integrity_valid(
        gfx::ArtifactManifestHeader { body_digest: tampered, ..full_manifest }, records[..]));
    assert(gfx::artifact_valid(valid_v2, bytes[..]));
    assert(gfx::artifact_valid_entry(valid_v2, bytes[..], "main"));
    assert(!gfx::artifact_valid_entry(valid_v2, bytes[..], "stale"));
    assert(!gfx::artifact_valid(valid_v2, [1, 2, 3, 5]));

    assert(gfx::open_headless(64, 64, 0));
    defer gfx::close();
    let fmt = gfx::shader_format_active();
    let va = gfx::ShaderArtifact {
        format: fmt, stage: gfx::VERTEX, byte_len: VS.len,
        byte_hash: gfx::artifact_hash(VS), byte_digest: gfx::artifact_digest256(VS), ..
    };
    let fa = gfx::ShaderArtifact {
        format: fmt, stage: gfx::FRAGMENT, byte_len: FS.len,
        byte_hash: gfx::artifact_hash(FS), byte_digest: gfx::artifact_digest256(FS), ..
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
        color_count: 1, color_formats: [gfx::RGBA8, 0, 0, 0], samples: 1,
        vertex_digest: gfx::artifact_digest256(VS),
        fragment_digest: gfx::artifact_digest256(FS), ..
    };
    assert(gfx::pso_artifact_valid(pso));
    let legacy_pso = gfx::PsoArtifact {
        magic: gfx::PSO_ARTIFACT_V1_MAGIC, version: gfx::PSO_ARTIFACT_V1_VERSION,
        vertex_hash: va.byte_hash, fragment_hash: fa.byte_hash,
        color_count: 1, color_formats: [gfx::RGBA8, 0, 0, 0], samples: 1, ..
    };
    assert(gfx::pso_artifact_valid(legacy_pso));
    let caps = gfx::caps();
    let fallback = gfx::native_rhi_fallback(caps);
    assert(fallback.backend == gfx::BACKEND_SDL_GPU);
    assert(gfx::backend_kind() == gfx::BACKEND_SDL_GPU);
    assert(!gfx::native_queue_available(fallback, gfx::QUEUE_COMPUTE));
    assert(!gfx::native_heap_allowed(fallback, 4096, 256));
    assert(!gfx::native_descriptor_allowed(fallback, 32));
    assert(!gfx::native_submit_allowed(fallback, gfx::QUEUE_COMPUTE, 0, 1));
    assert(!gfx::native_operation_supported(gfx::NATIVE_OP_QUEUE_SUBMIT));
    assert(gfx::native_queue_submit(fallback, gfx::QUEUE_COMPUTE, 0, 1) == gfx::RHI_UNSUPPORTED);
    assert(gfx::native_fence_wait(fallback, gfx::QUEUE_GRAPHICS, 1) == gfx::RHI_UNSUPPORTED);
    assert(gfx::native_heap_create(fallback, 4096, 256).id == 0);
    assert(gfx::native_descriptor_table_create(fallback, 32).id == 0);
    let p = gfx::pipeline_from_pso_artifact(VS, FS, va, fa, pso, pass, gfx::PipelineDesc {});
    assert(p.id != 0);
    gfx::release(target);
    gfx::release(p);
    assert(gfx::vram_bytes() == 0 && gfx::misuse_count() == 0);
    print("ok k-gfx v2.0 artifact validation and PSO warm-up");
}

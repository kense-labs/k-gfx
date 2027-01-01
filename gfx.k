// Adapted for K.
// The K standard library: `gfx` (docs/stdlib.md), graphics on SDL3's GPU
// API: a window, input, buffers, textures, pipelines, render and compute
// passes, and reading results back. The functions are C, the layer in
// src/gfx/ over SDL_GPU, declared here as extern fns against the list in
// src/gfx/gfx_api.h; the test suite checks the two agree.
//
// Text rendering (including game HUDs) is in ui: ui::label for layout,
// ui::draw_text for positioned text, built-in/TrueType fonts and ui::render
// to draw over gfx. See docs/stdlib.md's "Text rendering and game HUDs".
//
// Shaders are GLSL 450, compiled into the program by the builtin
// embed_shader when it is compiled, for every backend at once: SPIR-V for
// Vulkan, MSL for Metal, HLSL for Direct3D 12. A shader is written in the
// program after its stage, `embed_shader("frag", """ ... """)` (also "vert"
// and "comp"), or read from a file, `embed_shader("file.frag")`. It declares
// its resources where SDL_GPU expects them, which the compiler checks:
//
//   vertex    set 0: samplers, then storage textures, then storage buffers;
//             set 1: uniform blocks
//   fragment  set 2: samplers, then storage textures, then storage buffers;
//             set 3: uniform blocks
//   compute   set 0: samplers, read-only storage textures, read-only storage
//             buffers; set 1: read-write storage textures, then read-write
//             storage buffers; set 2: uniform blocks
//
// Bindings number each set from 0 in that order. The slot a bind_* call
// takes counts within one kind: the first storage buffer is slot 0 however
// many samplers come before it. Uniform blocks are laid out by std140, a
// K struct is packed: pad a struct pushed as uniforms to match (a vec3
// or vec4 member starts on a 16-byte boundary, a block's size rounds up to
// 16), which push_uniforms checks against the shader's block size.
//
// Clip space is SDL_GPU's on every backend: y up, depth from 0 to 1, and
// texture coordinates with (0, 0) at the top left. perspective() and
// look_at() below produce matrices for it.
//
// Errors: a call that can fail for reasons outside the program returns
// false or a zero handle, and error() says why. A call the program should
// not have made -- drawing with no pipeline bound, a released handle, a
// uniform block of the wrong size -- is reported as it happens and aborts
// the program at the next frame(), check() or read back.

namespace gfx;

import std;
import vec;
import math;

// --- constants: K_GFX_CONSTANTS in src/gfx/gfx_api.h -----------------------

// open() and open_headless() flags.
let WINDOW_RESIZABLE: i32 = 1;
let WINDOW_HIDDEN: i32 = 2;
let WINDOW_FULLSCREEN: i32 = 4;
let NO_VSYNC: i32 = 16;
let DEBUG: i32 = 32;            // validation layers, where installed; on in a debug build of gfx
// A frame that drew nothing isn't presented, and the next frame() waits for an
// event, up to a second: an idle program uses no GPU and next to no CPU. A
// resize leaves the screen black, so redraw when screen_size() changes.
let WAIT_WHEN_IDLE: i32 = 256;
// A window, input, events and time, and no GPU device: another renderer draws
// into native_window() and tells presented() what it showed each frame.
let WINDOW_ONLY: i32 = 64;
let HDR10: i32 = 128;
// native_kind() on Linux: what native_window() and native_display() are.
let NATIVE_WAYLAND: i32 = 1;
let NATIVE_X11: i32 = 2;

// System cursor shapes.
let CURSOR_DEFAULT: i32 = 0;
let CURSOR_TEXT: i32 = 1;
let CURSOR_WAIT: i32 = 2;
let CURSOR_CROSSHAIR: i32 = 3;
let CURSOR_PROGRESS: i32 = 4;
let CURSOR_NWSE_RESIZE: i32 = 5;
let CURSOR_NESW_RESIZE: i32 = 6;
let CURSOR_EW_RESIZE: i32 = 7;
let CURSOR_NS_RESIZE: i32 = 8;
let CURSOR_MOVE: i32 = 9;
let CURSOR_NOT_ALLOWED: i32 = 10;
let CURSOR_POINTER: i32 = 11;
let CURSOR_NW_RESIZE: i32 = 12;
let CURSOR_N_RESIZE: i32 = 13;
let CURSOR_NE_RESIZE: i32 = 14;
let CURSOR_E_RESIZE: i32 = 15;
let CURSOR_SE_RESIZE: i32 = 16;
let CURSOR_S_RESIZE: i32 = 17;
let CURSOR_SW_RESIZE: i32 = 18;
let CURSOR_W_RESIZE: i32 = 19;

// Shader stages.
let VERTEX: i32 = 0;
let FRAGMENT: i32 = 1;
let COMPUTE: i32 = 2;

// Precompiled runtime shader bytecode formats.
let SHADER_FMT_SPIRV: i32 = 1;
let SHADER_FMT_DXBC: i32 = 2;
let SHADER_FMT_DXIL: i32 = 4;
let SHADER_FMT_MSL: i32 = 8;

// Buffer usage, combined with |.
let BUFFER_VERTEX: i32 = 1;
let BUFFER_INDEX: i32 = 2;
let BUFFER_INDIRECT: i32 = 4;
let BUFFER_STORAGE: i32 = 8;          // read by vertex and fragment shaders
let BUFFER_COMPUTE_READ: i32 = 16;
let BUFFER_COMPUTE_WRITE: i32 = 32;

// Texture kinds.
let TEXTURE_2D: i32 = 0;
let TEXTURE_2D_ARRAY: i32 = 1;
let TEXTURE_3D: i32 = 2;
let TEXTURE_CUBE: i32 = 3;

// Texture usage, combined with |. A multisampled texture is a target only.
let SAMPLED: i32 = 1;
let COLOR_TARGET: i32 = 2;
let DEPTH_TARGET: i32 = 4;
let STORAGE_READ: i32 = 8;            // read as a storage texture by vertex and fragment shaders
let COMPUTE_READ: i32 = 16;
let COMPUTE_WRITE: i32 = 32;
let COMPUTE_READ_WRITE: i32 = 64;

// Texture formats. DEPTH is DEPTH32F where it can also be sampled, else
// DEPTH24.
let RGBA8: i32 = 1;
let BGRA8: i32 = 2;
let RGBA8_SRGB: i32 = 3;
let R8: i32 = 4;
let RG8: i32 = 5;
let RGBA16F: i32 = 6;
let RGBA32F: i32 = 7;
let R16F: i32 = 8;
let RG16F: i32 = 9;
let R32F: i32 = 10;
let RG32F: i32 = 11;
let R32UI: i32 = 12;
let RGBA8UI: i32 = 13;
let RGB10A2: i32 = 14;
let RG11B10F: i32 = 15;
let DEPTH16: i32 = 16;
let DEPTH24: i32 = 17;
let DEPTH32F: i32 = 18;
let DEPTH24_STENCIL8: i32 = 19;
let DEPTH: i32 = 20;
// Block-compressed, SAMPLED only, uploaded a whole mip at a time (region w 0)
// in whole blocks: BC on desktop GPUs, ASTC on mobile and Apple GPUs. Ask
// format_supported before using one.
let BC1: i32 = 21;
let BC3: i32 = 22;
let BC7: i32 = 23;
let ASTC_4x4: i32 = 24;
let ASTC_5x5: i32 = 25;
let ASTC_6x6: i32 = 26;
let ASTC_8x8: i32 = 27;

// Samplers.
let NEAREST: i32 = 0;
let LINEAR: i32 = 1;
let REPEAT: i32 = 0;
let MIRROR: i32 = 1;
let CLAMP: i32 = 2;
let COMPARE_NEVER: i32 = 1;
let COMPARE_LESS: i32 = 2;
let COMPARE_EQUAL: i32 = 3;
let COMPARE_LESS_EQUAL: i32 = 4;
let COMPARE_GREATER: i32 = 5;
let COMPARE_NOT_EQUAL: i32 = 6;
let COMPARE_GREATER_EQUAL: i32 = 7;
let COMPARE_ALWAYS: i32 = 8;

// Pipelines.
let TRIANGLES: i32 = 0;
let TRIANGLE_STRIP: i32 = 1;
let LINES: i32 = 2;
let LINE_STRIP: i32 = 3;
let POINTS: i32 = 4;
let CULL_NONE: i32 = 0;
let CULL_FRONT: i32 = 1;
let CULL_BACK: i32 = 2;
let BLEND_NONE: i32 = 0;
let BLEND_ALPHA: i32 = 1;
let BLEND_ADD: i32 = 2;
let BLEND_PREMULTIPLIED: i32 = 3;
let BLEND_MULTIPLY: i32 = 4;

// Vertex attribute formats, for PipelineDesc.formats: what a vertex buffer
// holds for a shader input when that is not the input's own type as 32-bit
// components (float for a vec, i32 for an ivec, u32 for a uvec).
let VERTEX_FLOAT: u8 = 1;
let VERTEX_FLOAT2: u8 = 2;
let VERTEX_FLOAT3: u8 = 3;
let VERTEX_FLOAT4: u8 = 4;
let VERTEX_INT: u8 = 5;
let VERTEX_INT2: u8 = 6;
let VERTEX_INT3: u8 = 7;
let VERTEX_INT4: u8 = 8;
let VERTEX_UINT: u8 = 9;
let VERTEX_UINT2: u8 = 10;
let VERTEX_UINT3: u8 = 11;
let VERTEX_UINT4: u8 = 12;
let VERTEX_UBYTE4_NORM: u8 = 13;      // four u8, read as floats from 0 to 1: colors
let VERTEX_BYTE4_NORM: u8 = 14;
let VERTEX_UBYTE4: u8 = 15;
let VERTEX_SHORT2: u8 = 16;
let VERTEX_SHORT4: u8 = 17;
let VERTEX_USHORT2_NORM: u8 = 18;
let VERTEX_USHORT4_NORM: u8 = 19;
let VERTEX_HALF2: u8 = 20;
let VERTEX_HALF4: u8 = 21;

// load_texture() flags.
let LOAD_MIPS: i32 = 1;
let LOAD_SRGB: i32 = 2;

// Mouse buttons.
let MOUSE_LEFT: i32 = 1;
let MOUSE_MIDDLE: i32 = 2;
let MOUSE_RIGHT: i32 = 3;
let MOUSE_X1: i32 = 4;
let MOUSE_X2: i32 = 5;

// Input events (Event.kind), and the modifier keys held with a key.
let EVENT_KEY: i32 = 1;
let EVENT_TEXT: i32 = 2;
let EVENT_MOUSE_MOTION: i32 = 3;
let EVENT_MOUSE_BUTTON: i32 = 4;
let EVENT_MOUSE_WHEEL: i32 = 5;
let EVENT_FOCUS_GAINED: i32 = 6;
let EVENT_FOCUS_LOST: i32 = 7;
let MOD_SHIFT: i32 = 1;
let MOD_CTRL: i32 = 2;
let MOD_ALT: i32 = 4;
let MOD_GUI: i32 = 8;

// --- handles and descriptions: the structs of src/gfx/gfx_api.h -------------

// A GPU object, by handle. A released handle is an error to use, not a
// crash; a zero handle is none.
struct Buffer { id: u32 }
struct Texture { id: u32 }
struct Sampler { id: u32 }
struct Pipeline { id: u32 }
struct ComputePipeline { id: u32 }

// Field defaults cannot name the constants above (a default may run before
// any global is initialized), so they spell the values, and say which.
struct TextureDesc {
    kind: i32 = 0,          // TEXTURE_2D
    format: i32 = 1,        // RGBA8
    usage: i32 = 1,         // SAMPLED
    width: i32,
    height: i32,
    depth: i32 = 1,         // a 3D texture's depth, or an array's layers
    mips: i32 = 1,          // 0: the full chain
    samples: i32 = 1,
}

// Part of one mip of one layer of a texture; w == 0 is the whole mip.
struct Region {
    mip: i32 = 0,
    layer: i32 = 0,         // array layer, or cube face (+x, -x, +y, -y, +z, -z)
    x: i32 = 0,
    y: i32 = 0,
    z: i32 = 0,
    w: i32 = 0,
    h: i32 = 0,
    d: i32 = 0,
}

struct SamplerDesc {
    min_filter: i32 = 1,    // LINEAR
    mag_filter: i32 = 1,
    mip_filter: i32 = 1,
    wrap_u: i32 = 0,        // REPEAT
    wrap_v: i32 = 0,
    wrap_w: i32 = 0,
    max_anisotropy: f32 = 1.0,
    compare: i32 = 0,       // a COMPARE_*, for a shadow sampler
}

// A pipeline is not tied to the formats it draws into: it is made for the
// targets of each pass it is bound in, the first time.
struct PipelineDesc {
    primitive: i32 = 0,     // TRIANGLES
    cull: i32 = 0,          // CULL_NONE
    clockwise: bool = false,        // front faces wind clockwise
    wireframe: bool = false,
    depth_test: bool = false,
    depth_write: bool = false,
    depth_compare: i32 = 2, // COMPARE_LESS
    blend: i32 = 0,         // BLEND_NONE
    // The vertex shader's inputs, in location order, read one after the
    // other from one packed element, the way a K struct lays out its
    // fields: from vertex buffer 0, and from this location on per instance
    // from vertex buffer 1. -1: nothing is per instance.
    instance_location: i32 = -1,
    depth_bias: f32 = 0.0,
    depth_bias_slope: f32 = 0.0,
    formats: u8[16] = [0; 16],      // by location, a VERTEX_* override
}

// One input event of the last frame. The fields a kind has are the ones
// that mean something for it.
struct Event {
    kind: i32,              // EVENT_*
    scancode: i32,          // key: where it is on the keyboard (key_name names it)
    keycode: i32,           // key: what it means in the keyboard's layout: a character, for most
    mods: i32,              // key: the MOD_* held down with it
    down: bool,             // key, button: pressed rather than released
    repeat: bool,           // key: repeated by being held down
    button: i32,            // button: MOUSE_*
    clicks: i32,            // button: 1, 2 for a double click, ...
    codepoint: u32,         // text: one character typed
    x: f32,                 // motion, button: where the pointer is, in pixels; wheel: how far
    y: f32,
}

struct PassDesc {
    color: Texture[4] = [Texture { 0 }; 4],     // contiguous targets, no holes
    resolve: Texture[4] = [Texture { 0 }; 4],   // where a multisampled target resolves to
    depth: Texture = Texture { 0 },
    layer: i32 = 0,                             // of the color targets: a face, a slice
    mip: i32 = 0,
    clear_color: bool = true,
    clear_depth: bool = true,
    color_value: float4 = float4 { 0.0, 0.0, 0.0, 1.0 },
    depth_value: f32 = 1.0,
}

struct ComputeTexTarget {
    tex: Texture = Texture { 0 },
    mip: i32 = 0,
    layer: i32 = 0,
    cycle: bool = false,
}

// Cumulative for one live managed graphics pipeline. Times cover only
// successful SDL pipeline creation calls on the CPU, in nanoseconds.
// warmed_bind_hits is the subset of bind_hits with a prior successful warm.
struct PipelineStats {
    warm_hits: i64 = 0,
    warm_creates: i64 = 0,
    warm_rejects: i64 = 0,
    bind_hits: i64 = 0,
    bind_creates: i64 = 0,
    bind_rejects: i64 = 0,
    warmed_bind_hits: i64 = 0,
    warm_create_ns: i64 = 0,
    bind_create_ns: i64 = 0,
}

struct FrameStats {
    draw_calls: i64 = 0,
    indirect_draws: i64 = 0,
    compute_dispatches: i64 = 0,
    render_passes: i64 = 0,
    bytes_uploaded: i64 = 0,
}

struct DeviceCaps {
    has_dxil: bool = false,
    has_hdr10: bool = false,
    has_bc7: bool = false,
    has_astc: bool = false,
    has_indirect_draw: bool = false,
    has_hw_rt: bool = false,
    max_tex_array_layers: i32 = 0,
    max_compute_workgroup_x: i32 = 0,
    // These remain false until a native backend proves the operation and
    // exposes a validated implementation. SDL_GPU itself has no portable
    // queue, heap-aliasing, descriptor-indexing, mesh, or ray-query API.
    has_async_compute: bool = false,
    has_heap_aliasing: bool = false,
    has_bindless: bool = false,
    has_mesh_shader: bool = false,
    has_ray_query: bool = false,
}

// Native RHI contract. The SDL fallback can construct the device and report
// unsupported operations without exposing a fake queue or resource alias.
let BACKEND_SDL_GPU: i32 = 0;
let BACKEND_METAL: i32 = 1;
let BACKEND_D3D12: i32 = 2;
let BACKEND_VULKAN: i32 = 3;
let QUEUE_GRAPHICS: i32 = 0;
let QUEUE_COMPUTE: i32 = 1;
let QUEUE_COPY: i32 = 2;
let RHI_UNSUPPORTED: i32 = -1;
let RHI_INVALID: i32 = -2;
let NATIVE_PASS_LIMIT: i32 = 32;
let NATIVE_PASS_RENDER: i32 = 1;
let NATIVE_PASS_COMPUTE: i32 = 2;
let NATIVE_OP_QUEUE_SUBMIT: i32 = 1;
let NATIVE_OP_FENCE_WAIT: i32 = 2;
let NATIVE_OP_HEAP_ALIAS: i32 = 3;
let NATIVE_OP_BINDLESS_TABLE: i32 = 4;
let NATIVE_OP_COMMAND_BUFFER: i32 = 5;
let NATIVE_OP_RENDER_ENCODER: i32 = 6;
let NATIVE_OP_COMPUTE_ENCODER: i32 = 7;
let NATIVE_OP_RESOURCE_OWNERSHIP: i32 = 8;
let NATIVE_OP_SWAPCHAIN: i32 = 9;
let NATIVE_OP_INDEXED_DRAW: i32 = 10;
let NATIVE_OP_TEXTURE_UPLOAD: i32 = 11;
let NATIVE_OP_POST_PROCESS: i32 = 12;
let NATIVE_OP_TEXTURE_ARRAY: i32 = 13;
let NATIVE_OP_DEPTH_ATTACHMENT: i32 = 14;
let NATIVE_OP_TEXTURE_ARRAY_IMAGE: i32 = 15;
let NATIVE_OP_SAMPLER: i32 = 16;
let NATIVE_OP_DESCRIPTOR_TABLE: i32 = 17;

let NATIVE_RESOURCE_INFO_WIDTH: i32 = 1;
let NATIVE_RESOURCE_INFO_HEIGHT: i32 = 2;
let NATIVE_RESOURCE_INFO_MIPS: i32 = 3;
let NATIVE_RESOURCE_INFO_SRGB: i32 = 4;

// Native adapter failure telemetry. A non-zero code is sticky until the
// caller clears it, so recovery tests can observe the exact rejected path.
let NATIVE_FAILURE_NONE: i32 = 0;
let NATIVE_FAILURE_INVALID: i32 = 1;
let NATIVE_FAILURE_DEVICE_LOST: i32 = 2;
let NATIVE_FAILURE_SUBMIT: i32 = 3;
let NATIVE_FAILURE_FENCE_TIMEOUT: i32 = 4;
let NATIVE_FAILURE_HEAP_ALLOC: i32 = 5;
let NATIVE_FAILURE_OWNER_CONFLICT: i32 = 6;
let NATIVE_FAILURE_ENCODER_CONFLICT: i32 = 7;
let NATIVE_FAILURE_RESOURCE_IN_USE: i32 = 8;
let NATIVE_FAILURE_SWAPCHAIN: i32 = 9;

// Native resource kinds are opaque to the portable SDL_GPU path.
let NATIVE_RESOURCE_BUFFER: i32 = 1;
let NATIVE_RESOURCE_TEXTURE: i32 = 2;
let NATIVE_RESOURCE_INDEX_BUFFER: i32 = 3;
let NATIVE_RESOURCE_MATERIAL_BUFFER: i32 = 4;
let NATIVE_RESOURCE_DEPTH_TEXTURE: i32 = 5;
let NATIVE_RESOURCE_TEXTURE_ARRAY: i32 = 6;
let NATIVE_PIPELINE_TRIANGLE: i32 = 1;
let NATIVE_PIPELINE_COMPUTE_NOOP: i32 = 2;
let NATIVE_PIPELINE_MESH_TEXTURED: i32 = 3;
let NATIVE_PIPELINE_POST: i32 = 4;
let NATIVE_PIPELINE_INTERLEAVE: i32 = 5;

struct QueueSerial {
    queue: i32 = QUEUE_GRAPHICS,
    value: i64 = 0,
}

struct NativeFence {
    id: u32 = 0,
    serial: QueueSerial = QueueSerial {},
    signaled: bool = false,
}

struct NativeHeap {
    id: u32 = 0,
    size: i64 = 0,
    alignment: i64 = 0,
    aliasing: bool = false,
}

struct NativeDescriptorTable {
    id: u32 = 0,
    capacity: i32 = 0,
    generation: i32 = 0,
    bindless: bool = false,
}

struct NativeRhiDevice {
    backend: i32 = BACKEND_SDL_GPU,
    caps: DeviceCaps = DeviceCaps {},
    graphics_serial: i64 = 0,
    compute_serial: i64 = 0,
    copy_serial: i64 = 0,
}

fn native_rhi_device(caps: DeviceCaps, backend: i32) -> NativeRhiDevice {
    NativeRhiDevice { backend: backend, caps: caps }
}

fn native_queue_available(device: const NativeRhiDevice&, queue: i32) -> bool {
    if queue == QUEUE_GRAPHICS { return true; }
    if queue == QUEUE_COMPUTE { return device.caps.has_async_compute; }
    if queue == QUEUE_COPY { return false; }
    false
}

fn native_submit_allowed(device: const NativeRhiDevice&, queue: i32,
                         wait_serial: i64, signal_serial: i64) -> bool {
    native_queue_available(device, queue) && wait_serial >= 0 && signal_serial > wait_serial
}

fn native_heap_allowed(device: const NativeRhiDevice&, size: i64, alignment: i64) -> bool {
    device.caps.has_heap_aliasing && size > 0 && alignment > 0
}

fn native_descriptor_allowed(device: const NativeRhiDevice&, capacity: i32) -> bool {
    if device.backend == BACKEND_D3D12 || device.backend == BACKEND_VULKAN { return native_table_capacity_valid(capacity); }
    device.caps.has_bindless && capacity > 0
}

fn native_table_capacity_valid(capacity: i32) -> bool
    ensures exact_capacity: result == (capacity >= 3 && capacity <= 4096)
{
    capacity >= 3 && capacity <= 4096
}

fn native_rhi_fallback(caps: DeviceCaps) -> NativeRhiDevice {
    // SDL_GPU is intentionally represented as one graphics queue. Keeping all
    // advanced bits false makes unsupported paths fail before backend calls.
    NativeRhiDevice {
        backend: BACKEND_SDL_GPU,
        caps: DeviceCaps {
            has_async_compute: false,
            has_heap_aliasing: false,
            has_bindless: false,
            has_mesh_shader: false,
            has_ray_query: false,
            ..caps
        },
    }
}

struct BytecodeDesc {
    format: i32 = 0,
    num_samplers: i32 = 0,
    num_storage_tex_ro: i32 = 0,
    num_storage_tex_rw: i32 = 0,
    num_storage_buf_ro: i32 = 0,
    num_storage_buf_rw: i32 = 0,
    num_uniform_bufs: i32 = 0,
    local_x: i32 = 1,
    local_y: i32 = 1,
    local_z: i32 = 1,
}

// Cooked Shader Artifact metadata. The bytecode remains in the compiler's
// blob or platform cache, while this bounded record is used to reject stale,
// truncated, or mismatched artifacts before a pipeline is warmed.
let ARTIFACT_MAGIC: i32 = 843597139; // 0x32484653, "SFH2"
let ARTIFACT_VERSION: i32 = 2;
let ARTIFACT_V1_MAGIC: i32 = 826820179; // 0x31484653, "SFH1"
let ARTIFACT_V1_VERSION: i32 = 1;
let PSO_ARTIFACT_MAGIC: i32 = 844059728; // 0x324F5350, "PSO2"
let PSO_ARTIFACT_VERSION: i32 = 2;
let PSO_ARTIFACT_V1_MAGIC: i32 = 827282256; // 0x314F5350, "PSO1"
let PSO_ARTIFACT_V1_VERSION: i32 = 1;

// A bounded 256-bit content identity. K keeps this value as eight u32 words so
// the artifact and PSO contract stays ABI-independent and does not require a
// third-party hashing package.
struct ArtifactDigest256 {
    word0: u32 = 0,
    word1: u32 = 0,
    word2: u32 = 0,
    word3: u32 = 0,
    word4: u32 = 0,
    word5: u32 = 0,
    word6: u32 = 0,
    word7: u32 = 0,
}

struct ShaderArtifact {
    magic: i32 = ARTIFACT_MAGIC,
    version: i32 = ARTIFACT_VERSION,
    format: i32 = 0,
    stage: i32 = COMPUTE,
    entry_hash: u64 = 0,
    byte_len: i64 = 0,
    byte_hash: u64 = 0,
    num_samplers: i32 = 0,
    num_storage_tex_ro: i32 = 0,
    num_storage_tex_rw: i32 = 0,
    num_storage_buf_ro: i32 = 0,
    num_storage_buf_rw: i32 = 0,
    num_uniform_bufs: i32 = 0,
    local_x: i32 = 1,
    local_y: i32 = 1,
    local_z: i32 = 1,
    // v2 cache identity. byte_hash remains for source compatibility with the
    // v1 slice, while v2 requires the full non-zero byte_digest.
    byte_digest: ArtifactDigest256 = ArtifactDigest256 {},
}

fn sha256_rotr(x: u32, n: u32) -> u32 {
    (x >> n) | (x << (32 - n))
}

fn sha256_compress(chunk: const u8[64], h: u32[8]&) {
    let k: u32[64] = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
        0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    ];
    var w: u32[64] = [0; 64];
    for i in 16 {
        let j = i * 4;
        w[i] = ((chunk[j] as u32) << 24) | ((chunk[j + 1] as u32) << 16) |
               ((chunk[j + 2] as u32) << 8) | chunk[j + 3];
    }
    for i in 16..64 {
        let x = w[i - 15];
        let y = w[i - 2];
        let s0 = sha256_rotr(x, 7) ^ sha256_rotr(x, 18) ^ (x >> 3);
        let s1 = sha256_rotr(y, 17) ^ sha256_rotr(y, 19) ^ (y >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    var a = h[0]; var b = h[1]; var c = h[2]; var d = h[3];
    var e = h[4]; var f = h[5]; var g = h[6]; var hh = h[7];
    for i in 64 {
        let s1 = sha256_rotr(e, 6) ^ sha256_rotr(e, 11) ^ sha256_rotr(e, 25);
        let ch = (e & f) ^ ((~e) & g);
        let temp1 = hh + s1 + ch + k[i] + w[i];
        let s0 = sha256_rotr(a, 2) ^ sha256_rotr(a, 13) ^ sha256_rotr(a, 22);
        let maj = (a & b) ^ (a & c) ^ (b & c);
        let temp2 = s0 + maj;
        hh = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

fn artifact_digest256(bytes: const u8[:]) -> ArtifactDigest256 {
    let initial: u32[8] = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    ];
    var h = initial;
    var offset: i64 = 0;
    var chunk: u8[64] = [0; 64];
    while offset + 64 <= bytes.len {
        for i in 64 { chunk[i] = bytes[offset + i]; }
        sha256_compress(chunk, h);
        offset += 64;
    }
    for i in 64 { chunk[i] = 0; }
    let remain = bytes.len - offset;
    for i in remain { chunk[i] = bytes[offset + i]; }
    chunk[remain] = 0x80;
    let bit_len = bytes.len * 8;
    if remain >= 56 {
        sha256_compress(chunk, h);
        for i in 64 { chunk[i] = 0; }
    }
    chunk[56] = ((bit_len >> 56) as u8); chunk[57] = ((bit_len >> 48) as u8);
    chunk[58] = ((bit_len >> 40) as u8); chunk[59] = ((bit_len >> 32) as u8);
    chunk[60] = ((bit_len >> 24) as u8); chunk[61] = ((bit_len >> 16) as u8);
    chunk[62] = ((bit_len >> 8) as u8); chunk[63] = (bit_len as u8);
    sha256_compress(chunk, h);
    ArtifactDigest256 {
        word0: h[0], word1: h[1], word2: h[2], word3: h[3],
        word4: h[4], word5: h[5], word6: h[6], word7: h[7],
    }
}

fn artifact_digest_equal(a: ArtifactDigest256, b: ArtifactDigest256) -> bool {
    a.word0 == b.word0 && a.word1 == b.word1 && a.word2 == b.word2 && a.word3 == b.word3 &&
    a.word4 == b.word4 && a.word5 == b.word5 && a.word6 == b.word6 && a.word7 == b.word7
}

fn artifact_digest_nonzero(d: ArtifactDigest256) -> bool {
    d.word0 != 0 || d.word1 != 0 || d.word2 != 0 || d.word3 != 0 ||
    d.word4 != 0 || d.word5 != 0 || d.word6 != 0 || d.word7 != 0
}

fn artifact_hash(bytes: const u8[:]) -> u64 {
    var h: u64 = 14695981039346656037;
    for b in bytes { h = (h ^ b) * 1099511628211; }
    return h;
}

fn artifact_valid(a: const ShaderArtifact&, bytes: const u8[:]) -> bool {
    let v2 = a.magic == ARTIFACT_MAGIC && a.version == ARTIFACT_VERSION;
    let v1 = a.magic == ARTIFACT_V1_MAGIC && a.version == ARTIFACT_V1_VERSION;
    if !v1 && !v2 { return false; }
    if a.format != SHADER_FMT_SPIRV && a.format != SHADER_FMT_DXBC &&
       a.format != SHADER_FMT_DXIL && a.format != SHADER_FMT_MSL { return false; }
    if a.stage != VERTEX && a.stage != FRAGMENT && a.stage != COMPUTE { return false; }
    if a.byte_len <= 0 || a.byte_len != bytes.len || a.byte_hash != artifact_hash(bytes) { return false; }
    let digest = artifact_digest256(bytes);
    if v2 && (!artifact_digest_nonzero(a.byte_digest) ||
              !artifact_digest_equal(a.byte_digest, digest)) { return false; }
    if a.local_x <= 0 || a.local_y <= 0 || a.local_z <= 0 { return false; }
    return a.num_samplers >= 0 && a.num_storage_tex_ro >= 0 && a.num_storage_tex_rw >= 0 &&
           a.num_storage_buf_ro >= 0 && a.num_storage_buf_rw >= 0 && a.num_uniform_bufs >= 0;
}

fn artifact_valid_entry(a: const ShaderArtifact&, bytes: const u8[:], entry: const u8[:]) -> bool {
    if !artifact_valid(a, bytes) || entry.len <= 0 || a.entry_hash == 0 { return false; }
    a.entry_hash == artifact_hash(entry)
}

struct PsoArtifact {
    magic: i32 = PSO_ARTIFACT_MAGIC,
    version: i32 = PSO_ARTIFACT_VERSION,
    vertex_hash: u64 = 0,
    fragment_hash: u64 = 0,
    color_count: i32 = 0,
    color_formats: i32[4] = [0; 4],
    depth_format: i32 = 0,
    samples: i32 = 1,
    vertex_digest: ArtifactDigest256 = ArtifactDigest256 {},
    fragment_digest: ArtifactDigest256 = ArtifactDigest256 {},
}

fn pso_artifact_valid(p: const PsoArtifact&) -> bool {
    let v2 = p.magic == PSO_ARTIFACT_MAGIC && p.version == PSO_ARTIFACT_VERSION;
    let v1 = p.magic == PSO_ARTIFACT_V1_MAGIC && p.version == PSO_ARTIFACT_V1_VERSION;
    if !v1 && !v2 { return false; }
    if p.vertex_hash == 0 || p.fragment_hash == 0 || p.color_count < 0 || p.color_count > 4 { return false; }
    if p.samples != 1 && p.samples != 2 && p.samples != 4 && p.samples != 8 { return false; }
    for i in p.color_count { if p.color_formats[i] <= 0 { return false; } }
    if v2 && (p.vertex_digest.word0 != 0 || p.vertex_digest.word1 != 0 ||
        p.vertex_digest.word2 != 0 || p.vertex_digest.word3 != 0 ||
        p.vertex_digest.word4 != 0 || p.vertex_digest.word5 != 0 ||
        p.vertex_digest.word6 != 0 || p.vertex_digest.word7 != 0) &&
       (p.vertex_digest.word0 == 0 || p.vertex_digest.word1 == 0 ||
        p.vertex_digest.word2 == 0 || p.vertex_digest.word3 == 0 ||
        p.vertex_digest.word4 == 0 || p.vertex_digest.word5 == 0 ||
        p.vertex_digest.word6 == 0 || p.vertex_digest.word7 == 0) { return false; }
    if v2 && (p.fragment_digest.word0 != 0 || p.fragment_digest.word1 != 0 ||
        p.fragment_digest.word2 != 0 || p.fragment_digest.word3 != 0 ||
        p.fragment_digest.word4 != 0 || p.fragment_digest.word5 != 0 ||
        p.fragment_digest.word6 != 0 || p.fragment_digest.word7 != 0) &&
       (p.fragment_digest.word0 == 0 || p.fragment_digest.word1 == 0 ||
        p.fragment_digest.word2 == 0 || p.fragment_digest.word3 == 0 ||
        p.fragment_digest.word4 == 0 || p.fragment_digest.word5 == 0 ||
        p.fragment_digest.word6 == 0 || p.fragment_digest.word7 == 0) { return false; }
    true
}

// Versioned manifest records are validated before a backend call. Disk I/O is
// deliberately owned by kx_cook and the application layer, while k-gfx owns
// the bounded record contract shared by Metal, D3D12, Vulkan and SDL fallback.
let ARTIFACT_MANIFEST_MAGIC: i32 = 1296126534; // "KAM2"
let ARTIFACT_MANIFEST_VERSION: i32 = 2;
struct ArtifactManifestHeader {
    magic: i32 = ARTIFACT_MANIFEST_MAGIC,
    version: i32 = ARTIFACT_MANIFEST_VERSION,
    backend: i32 = 0,
    device_hash: u64 = 0,
    compiler_hash: u64 = 0,
    record_count: i32 = 0,
    body_digest: ArtifactDigest256 = ArtifactDigest256 {},
}

struct ArtifactManifestRecord {
    kind: i32 = 0, // 1 shader, 2 PSO
    stage: i32 = COMPUTE,
    format: i32 = 0,
    byte_len: i64 = 0,
    byte_digest: ArtifactDigest256 = ArtifactDigest256 {},
    entry_hash: u64 = 0,
    resource_layout_hash: u64 = 0,
    target_hash: u64 = 0,
}

fn artifact_manifest_header_valid(h: const ArtifactManifestHeader&, max_records: i32) -> bool {
    h.magic == ARTIFACT_MANIFEST_MAGIC && h.version == ARTIFACT_MANIFEST_VERSION &&
    h.backend >= 0 && h.backend <= 3 && h.device_hash != 0 && h.compiler_hash != 0 &&
    h.record_count >= 0 && h.record_count <= max_records
}

fn artifact_manifest_record_valid(r: const ArtifactManifestRecord&) -> bool {
    if r.kind != 1 && r.kind != 2 { return false; }
    if r.stage != VERTEX && r.stage != FRAGMENT && r.stage != COMPUTE { return false; }
    if r.format != SHADER_FMT_SPIRV && r.format != SHADER_FMT_DXBC &&
       r.format != SHADER_FMT_DXIL && r.format != SHADER_FMT_MSL { return false; }
    if r.byte_len <= 0 || r.byte_digest.word0 == 0 || r.byte_digest.word1 == 0 ||
       r.byte_digest.word2 == 0 || r.byte_digest.word3 == 0 ||
       r.byte_digest.word4 == 0 || r.byte_digest.word5 == 0 ||
       r.byte_digest.word6 == 0 || r.byte_digest.word7 == 0 { return false; }
    r.entry_hash != 0 && r.resource_layout_hash != 0 && r.target_hash != 0
}

fn artifact_manifest_valid(h: const ArtifactManifestHeader,
                           records: const ArtifactManifestRecord[:]) -> bool {
    if !artifact_manifest_header_valid(h, records.len as i32) || h.record_count != records.len { return false; }
    for r in records { if !artifact_manifest_record_valid(r) { return false; } }
    h.body_digest.word0 != 0 && h.body_digest.word1 != 0 &&
    h.body_digest.word2 != 0 && h.body_digest.word3 != 0 &&
    h.body_digest.word4 != 0 && h.body_digest.word5 != 0 &&
    h.body_digest.word6 != 0 && h.body_digest.word7 != 0
}

let ARTIFACT_MANIFEST_HEADER_BYTES: i64 = 72;
let ARTIFACT_MANIFEST_RECORD_BYTES: i64 = 80;

fn manifest_push_u32(out: u8[>..]&, value: u32) {
    out.push((value >> 24) as u8); out.push((value >> 16) as u8);
    out.push((value >> 8) as u8); out.push(value as u8);
}

fn manifest_push_u64(out: u8[>..]&, value: u64) {
    out.push((value >> 56) as u8); out.push((value >> 48) as u8);
    out.push((value >> 40) as u8); out.push((value >> 32) as u8);
    out.push((value >> 24) as u8); out.push((value >> 16) as u8);
    out.push((value >> 8) as u8); out.push(value as u8);
}

fn manifest_read_u32(bytes: const u8[:], offset: i64) -> u32 {
    ((bytes[offset] as u32) << 24) | ((bytes[offset + 1] as u32) << 16) |
    ((bytes[offset + 2] as u32) << 8) | bytes[offset + 3]
}

fn manifest_read_u64(bytes: const u8[:], offset: i64) -> u64 {
    ((bytes[offset] as u64) << 56) | ((bytes[offset + 1] as u64) << 48) |
    ((bytes[offset + 2] as u64) << 40) | ((bytes[offset + 3] as u64) << 32) |
    ((bytes[offset + 4] as u64) << 24) | ((bytes[offset + 5] as u64) << 16) |
    ((bytes[offset + 6] as u64) << 8) | bytes[offset + 7]
}

fn artifact_manifest_encode_header(h: const ArtifactManifestHeader, out: u8[>..]&) -> bool {
    if !artifact_manifest_header_valid(h, 1_000_000) { return false; }
    manifest_push_u32(out, h.magic as u32); manifest_push_u32(out, h.version as u32);
    manifest_push_u32(out, h.backend as u32); manifest_push_u32(out, 0);
    manifest_push_u64(out, h.device_hash); manifest_push_u64(out, h.compiler_hash);
    manifest_push_u32(out, h.record_count as u32); manifest_push_u32(out, 0);
    manifest_push_u32(out, h.body_digest.word0); manifest_push_u32(out, h.body_digest.word1);
    manifest_push_u32(out, h.body_digest.word2); manifest_push_u32(out, h.body_digest.word3);
    manifest_push_u32(out, h.body_digest.word4); manifest_push_u32(out, h.body_digest.word5);
    manifest_push_u32(out, h.body_digest.word6); manifest_push_u32(out, h.body_digest.word7);
    out.len == ARTIFACT_MANIFEST_HEADER_BYTES
}

fn artifact_manifest_decode_header(bytes: const u8[:], out: ArtifactManifestHeader&) -> bool {
    if bytes.len < ARTIFACT_MANIFEST_HEADER_BYTES { return false; }
    out.magic = manifest_read_u32(bytes, 0) as i32;
    out.version = manifest_read_u32(bytes, 4) as i32;
    out.backend = manifest_read_u32(bytes, 8) as i32;
    out.device_hash = manifest_read_u64(bytes, 16);
    out.compiler_hash = manifest_read_u64(bytes, 24);
    out.record_count = manifest_read_u32(bytes, 32) as i32;
    out.body_digest = ArtifactDigest256 {
        word0: manifest_read_u32(bytes, 40), word1: manifest_read_u32(bytes, 44),
        word2: manifest_read_u32(bytes, 48), word3: manifest_read_u32(bytes, 52),
        word4: manifest_read_u32(bytes, 56), word5: manifest_read_u32(bytes, 60),
        word6: manifest_read_u32(bytes, 64), word7: manifest_read_u32(bytes, 68),
    };
    artifact_manifest_header_valid(out, 1_000_000)
}

fn artifact_manifest_encode_record(r: const ArtifactManifestRecord, out: u8[>..]&) -> bool {
    if !artifact_manifest_record_valid(r) { return false; }
    manifest_push_u32(out, r.kind as u32); manifest_push_u32(out, r.stage as u32);
    manifest_push_u32(out, r.format as u32); manifest_push_u32(out, 0);
    manifest_push_u64(out, r.byte_len as u64);
    manifest_push_u32(out, r.byte_digest.word0); manifest_push_u32(out, r.byte_digest.word1);
    manifest_push_u32(out, r.byte_digest.word2); manifest_push_u32(out, r.byte_digest.word3);
    manifest_push_u32(out, r.byte_digest.word4); manifest_push_u32(out, r.byte_digest.word5);
    manifest_push_u32(out, r.byte_digest.word6); manifest_push_u32(out, r.byte_digest.word7);
    manifest_push_u64(out, r.entry_hash); manifest_push_u64(out, r.resource_layout_hash);
    manifest_push_u64(out, r.target_hash);
    out.len == ARTIFACT_MANIFEST_RECORD_BYTES
}

fn artifact_manifest_decode_record(bytes: const u8[:], out: ArtifactManifestRecord&) -> bool {
    if bytes.len < ARTIFACT_MANIFEST_RECORD_BYTES { return false; }
    out.kind = manifest_read_u32(bytes, 0) as i32;
    out.stage = manifest_read_u32(bytes, 4) as i32;
    out.format = manifest_read_u32(bytes, 8) as i32;
    out.byte_len = manifest_read_u64(bytes, 16) as i64;
    out.byte_digest = ArtifactDigest256 {
        word0: manifest_read_u32(bytes, 24), word1: manifest_read_u32(bytes, 28),
        word2: manifest_read_u32(bytes, 32), word3: manifest_read_u32(bytes, 36),
        word4: manifest_read_u32(bytes, 40), word5: manifest_read_u32(bytes, 44),
        word6: manifest_read_u32(bytes, 48), word7: manifest_read_u32(bytes, 52),
    };
    out.entry_hash = manifest_read_u64(bytes, 56);
    out.resource_layout_hash = manifest_read_u64(bytes, 64);
    out.target_hash = manifest_read_u64(bytes, 72);
    artifact_manifest_record_valid(out)
}

// The footer digest covers the canonical record bytes. Callers can reject a
// reordered, truncated or edited record list before submitting it to a native
// backend.
fn artifact_manifest_body_digest(records: const ArtifactManifestRecord[:]) -> ArtifactDigest256 {
    var body: u8[>..] = [];
    for r in records {
        if !artifact_manifest_encode_record(r, body) { return ArtifactDigest256 {}; }
    }
    artifact_digest256(body[..])
}

fn artifact_manifest_integrity_valid(h: const ArtifactManifestHeader,
                                     records: const ArtifactManifestRecord[:]) -> bool {
    artifact_manifest_valid(h, records) &&
    artifact_digest_equal(h.body_digest, artifact_manifest_body_digest(records))
}

// GPU indirect command layouts matching SDL_GPU / Vulkan / Metal / D3D12.
struct IndirectDrawCmd {
    num_vertices: u32 = 0,
    num_instances: u32 = 0,
    first_vertex: u32 = 0,
    first_instance: u32 = 0,
}

struct IndexedIndirectDrawCmd {
    num_indices: u32 = 0,
    num_instances: u32 = 0,
    first_index: u32 = 0,
    vertex_offset: i32 = 0,
    first_instance: u32 = 0,
}

struct IndirectDispatchCmd {
    groupcount_x: u32 = 0,
    groupcount_y: u32 = 0,
    groupcount_z: u32 = 0,
}

// --- device, window and frames -----------------------------------------------

// Whether the gfx layer is linked in. A compiler without it refuses to run
// a gfx program in-process, so this is true wherever it runs.
extern fn available() -> bool = "k_gfx_available";

// A window of width x height in the display's own coordinates, and the GPU
// device, or false with error() set. The screen has every pixel of the
// window, which a high-density display has more of: screen_size() says how
// many.
extern fn open(title: const u8[:], width: i64, height: i64, flags: i64) -> bool = "k_gfx_open";
fn open(title: const u8[:], width: i64, height: i64) -> bool { open(title, width, height, 0) }
// The device alone, drawing into a screen of width x height that no window
// shows: for tests, and for tools that only compute or render to files.
extern fn open_headless(width: i64, height: i64, flags: i64) -> bool = "k_gfx_open_headless";
fn open_headless(width: i64, height: i64) -> bool { open_headless(width, height, 0) }
// WINDOW_ONLY: the window's native handle for the renderer that draws into
// it, as a u64: a CAMetalLayer on Apple's systems, the HWND on Windows, the
// ANativeWindow on Android (a new one each time the app comes back to the
// foreground, 0 in the background), on Linux the wl_surface on Wayland or the
// X11 window's number; 0 headless.
extern fn native_window() -> u64 = "k_gfx_native_window";
// WINDOW_ONLY on Linux: the wl_display or X11 Display* that native_window()
// belongs to; 0 elsewhere and headless.
extern fn native_display() -> u64 = "k_gfx_native_display";
// WINDOW_ONLY on Linux: NATIVE_WAYLAND or NATIVE_X11, whichever SDL opened
// (Wayland where there is one; SDL_VIDEO_DRIVER chooses); 0 elsewhere.
extern fn native_kind() -> i64 = "k_gfx_native_kind";
// WINDOW_ONLY: whether the renderer showed this frame. A frame that showed
// nothing makes the next frame() wait for an event, as gfx's own frames do.
extern fn presented(shown: bool) = "k_gfx_presented";
// WINDOW_ONLY: the window was exposed, shown or resized, so the renderer
// presents this frame though nothing changed.
extern fn needs_present() -> bool = "k_gfx_needs_present";
extern fn close_raw() = "k_gfx_close";
fn close() {
    check();
    close_raw();
}

extern fn error_into(out: u8[:]) -> i64 = "k_gfx_error";
extern fn misuse_count() -> i64 = "k_gfx_misuse_count";
// Why the last call that failed did, as text.
fn error() -> u8[>..] {
    var text: u8[>..] = [];
    text.resize(1024, 0);
    let n = error_into(text);
    text.resize(min(n, 1024));
    return text;
}
// Aborts, saying why, if the program has used gfx wrongly.
fn check() {
    if misuse_count() > 0 { abort(str("gfx: ", error())); }
}

extern fn driver_into(out: u8[:]) -> i64 = "k_gfx_driver";
// The GPU backend in use: "vulkan", "direct3d12" or "metal".
fn driver() -> u8[>..] {
    var name: u8[>..] = [];
    name.resize(64, 0);
    let n = driver_into(name);
    name.resize(min(n, 64));
    return name;
}

// Ends the frame drawn since the last call, showing the screen in the
// window, and handles the window's events: false once it has been asked to
// close, quit() was called, or the GPU device was lost. Called at the top of
// the loop, before the first frame is drawn.
extern fn frame_raw() -> bool = "k_gfx_frame";
fn frame() -> bool {
    let running = frame_raw();
    check();
    running
}
extern fn quit() = "k_gfx_quit";
// Opt in to handling OS window close and application quit requests. They
// pulse for one frame. Call quit() to accept. Device loss still ends frame().
extern fn defer_close(on: bool) = "k_gfx_defer_close";
extern fn close_requested() -> bool = "k_gfx_close_requested";
extern fn inject_close(app: bool) -> bool = "k_gfx_inject_close";
// Submits everything drawn so far and waits until the GPU has done it.
extern fn flush_raw() = "k_gfx_flush";
fn flush() {
    flush_raw();
    check();
}
extern fn set_title(title: const u8[:]) = "k_gfx_set_title";
// Borderless fullscreen at the desktop's resolution, or back to a window
// (false if the window can't change). SDL changes it asynchronously, so
// fullscreen() can lag a frame or two behind. maximize fills the desktop
// as a window.
extern fn set_fullscreen(on: bool) -> bool = "k_gfx_set_fullscreen";
extern fn fullscreen() -> bool = "k_gfx_fullscreen";
extern fn maximize() = "k_gfx_maximize";

// The screen: what a frame draws into, an RGBA8 texture of the window's
// size in pixels. Its depth texture is made on the first screen_depth(), so
// a 2D program that wants none passes Texture { 0 } to begin_pass instead
// of calling begin_screen. Both keep their handles when the window resizes.
extern fn screen() -> Texture = "k_gfx_screen";
extern fn screen_depth() -> Texture = "k_gfx_screen_depth";
extern fn screen_size_into(out: int2&) = "k_gfx_screen_size";
fn screen_size() -> int2 {
    var size = int2_0;
    screen_size_into(size);
    size
}
// The screen's pixels to each unit of the window's own coordinates: 2 on most
// high-density displays, 1 elsewhere, including Windows at any scale setting.
extern fn pixel_density() -> f32 = "k_gfx_pixel_density";
// The pixel density times the system's content scale: what the system draws
// its own text and controls at, 2 on a high-density Mac, 1.5 on Windows set to
// 150%. Reported, never applied: the window and the screen stay as they are,
// and it is up to the program whether to use it, as with ui::set_scale.
// Both change as the window moves between displays; read them each frame to
// follow it. 1 headless and with no window open.
extern fn display_scale() -> f32 = "k_gfx_display_scale";

extern fn time() -> f64 = "k_gfx_time";               // seconds since open
extern fn delta_time() -> f64 = "k_gfx_delta_time";   // seconds the last frame took
extern fn frame_count() -> i64 = "k_gfx_frame_count";
// How many times gfx has been opened in this process: handles made before it
// last changed were released by close().
extern fn open_count() -> i64 = "k_gfx_open_count";
extern fn get_stats_into(out: FrameStats&) = "k_gfx_get_stats";
fn frame_stats() -> FrameStats {
    var s = FrameStats {};
    get_stats_into(s);
    s
}
extern fn reset_stats() = "k_gfx_reset_stats";
extern fn get_caps_into(out: DeviceCaps&) = "k_gfx_get_caps";
fn caps() -> DeviceCaps {
    var c = DeviceCaps {};
    get_caps_into(c);
    c
}
// This identity reports a live native adapter and its independently probed
// swapchain. KX keeps rhi_native_frame_path disabled until native scene draw
// encoders own the complete frame as well.
extern fn backend_kind() -> i32 = "k_gfx_backend_kind";
extern fn native_next_serial_raw() -> i64 = "k_gfx_native_next_serial";
extern fn native_operation_supported_raw(operation: i32) -> bool = "k_gfx_native_operation_supported";
extern fn native_queue_submit_raw(queue: i32, wait_serial: i64, signal_serial: i64) -> i32 = "k_gfx_native_queue_submit";
extern fn native_fence_wait_raw(queue: i32, serial: i64) -> i32 = "k_gfx_native_fence_wait";
extern fn native_heap_create_raw(size: i64, alignment: i64) -> u32 = "k_gfx_native_heap_create";
extern fn native_heap_release_raw(heap: u32) -> bool = "k_gfx_native_heap_release";
extern fn native_descriptor_table_create_raw(capacity: i32) -> u32 = "k_gfx_native_descriptor_table_create";
extern fn native_descriptor_table_release_raw(table: u32) -> bool = "k_gfx_native_descriptor_table_release";
extern fn native_command_begin_raw(queue: i32, wait_serial: i64, signal_serial: i64, owner: i64) -> i32 = "k_gfx_native_command_begin";
extern fn native_render_encoder_begin_raw(resource: u32, owner: i64) -> i32 = "k_gfx_native_render_encoder_begin";
extern fn native_render_encoder_begin_depth_raw(color: u32, depth: u32, owner: i64) -> i32 = "k_gfx_native_render_encoder_begin_depth";
extern fn native_compute_encoder_begin_raw(owner: i64) -> i32 = "k_gfx_native_compute_encoder_begin";
extern fn native_encoder_end_raw() -> i32 = "k_gfx_native_encoder_end";
extern fn native_command_end_raw() -> i32 = "k_gfx_native_command_end";
extern fn native_command_abort_raw() = "k_gfx_native_command_abort";
extern fn native_owner_acquire_raw(owner: i64) -> i32 = "k_gfx_native_owner_acquire";
extern fn native_owner_release_raw(owner: i64) -> i32 = "k_gfx_native_owner_release";
extern fn native_resource_create_raw(kind: i32, size: i64, owner: i64) -> u32 = "k_gfx_native_resource_create";
extern fn native_texture_create_raw(width: i32, height: i32, owner: i64) -> u32 = "k_gfx_native_texture_create";
extern fn native_texture_array_create_raw(width: i32, height: i32, layers: i32, owner: i64) -> u32 = "k_gfx_native_texture_array_create";
extern fn native_texture_array_create_ex_raw(width: i32, height: i32, layers: i32, mips: i32, srgb: i32, owner: i64) -> u32 = "k_gfx_native_texture_array_create_ex";
extern fn native_texture_array_create_image_raw(data: const u8[:], layers: i32, mips: i32, srgb: i32, owner: i64) -> u32 = "k_gfx_native_texture_array_create_image";
extern fn native_depth_create_raw(width: i32, height: i32, owner: i64) -> u32 = "k_gfx_native_depth_create";
extern fn native_bind_interleave_raw(left: u32, right: u32, output: u32, owner: i64) -> i32 = "k_gfx_native_bind_interleave";
extern fn native_resource_readback_raw(resource: u32, data: u8[:], owner: i64) -> i32 = "k_gfx_native_resource_readback";
extern fn native_resource_upload_raw(resource: u32, offset: i64, data: const u8[:], owner: i64) -> i32 = "k_gfx_native_resource_upload";
extern fn native_texture_upload_raw(resource: u32, data: const u8[:], owner: i64) -> i32 = "k_gfx_native_texture_upload";
extern fn native_texture_array_upload_raw(resource: u32, layer: i32, data: const u8[:], owner: i64) -> i32 = "k_gfx_native_texture_array_upload";
extern fn native_texture_array_upload_image_raw(resource: u32, layer: i32, data: const u8[:], owner: i64) -> i32 = "k_gfx_native_texture_array_upload_image";
extern fn native_texture_array_upload_image_ex_raw(resource: u32, layer: i32, data: const u8[:], generate_mips: i32, owner: i64) -> i32 = "k_gfx_native_texture_array_upload_image_ex";
extern fn native_resource_info_raw(resource: u32, field: i32) -> i32 = "k_gfx_native_resource_info";
extern fn native_resource_use_raw(resource: u32, owner: i64) -> i32 = "k_gfx_native_resource_use";
extern fn native_resource_release_raw(resource: u32, owner: i64) -> bool = "k_gfx_native_resource_release";
extern fn native_sampler_create_raw(min_filter: i32, mag_filter: i32, mip_filter: i32, wrap_u: i32, wrap_v: i32, max_anisotropy: f32, owner: i64) -> u32 = "k_gfx_native_sampler_create";
extern fn native_sampler_release_raw(sampler: u32, owner: i64) -> bool = "k_gfx_native_sampler_release";
extern fn native_pipeline_create_raw(kind: i32, owner: i64) -> u32 = "k_gfx_native_pipeline_create";
extern fn native_pipeline_release_raw(pipeline: u32, owner: i64) -> bool = "k_gfx_native_pipeline_release";
extern fn native_draw_raw(pipeline: u32, vertex_buffer: u32, vertex_count: i32, instance_count: i32, owner: i64) -> i32 = "k_gfx_native_draw";
extern fn native_draw_range_raw(pipeline: u32, vertex_buffer: u32, vertex_offset: i32, vertex_count: i32, instance_count: i32, owner: i64) -> i32 = "k_gfx_native_draw_range";
// Pass a single pointer across the JIT/C boundary. The owner remains 64-bit
// even on targets that spill the trailing scalar arguments to the stack.
struct NativeIndexedDrawDesc {
    pipeline: u32,
    vertex_buffer: u32,
    index_buffer: u32,
    index_offset: i32,
    index_count: i32,
    srgb_texture: u32,
    linear_texture: u32,
    material: u32,
    sampler: u32,
    material_slot: i32,
    owner: i64,
}
extern fn native_indexed_draw_raw(draw: const NativeIndexedDrawDesc&) -> i32 = "k_gfx_native_indexed_draw";
extern fn native_draw_post_raw(pipeline: u32, texture: u32, material: u32, owner: i64) -> i32 = "k_gfx_native_draw_post";
extern fn native_dispatch_raw(pipeline: u32, x: i32, y: i32, z: i32, owner: i64) -> i32 = "k_gfx_native_dispatch";
extern fn native_swapchain_available_raw() -> bool = "k_gfx_native_swapchain_available";
extern fn native_window_resize_raw(width: i32, height: i32, owner: i64) -> bool = "k_gfx_native_window_resize";
extern fn native_swapchain_acquire_raw(width: i32, height: i32, owner: i64) -> u32 = "k_gfx_native_swapchain_acquire";
extern fn native_swapchain_present_raw(resource: u32, owner: i64) -> bool = "k_gfx_native_swapchain_present";
extern fn native_swapchain_present_capture_raw(resource: u32, owner: i64) -> bool = "k_gfx_native_swapchain_present_capture";
extern fn native_recover_raw(width: i32, height: i32) -> bool = "k_gfx_native_recover";
extern fn native_failure_code() -> i32 = "k_gfx_native_failure_code";
extern fn native_failure_count() -> i64 = "k_gfx_native_failure_count";
extern fn native_failure_clear() = "k_gfx_native_failure_clear";
fn native_operation_supported(operation: i32) -> bool {
    if operation < NATIVE_OP_QUEUE_SUBMIT || operation > NATIVE_OP_DESCRIPTOR_TABLE { return false; }
    native_operation_supported_raw(operation)
}
fn native_queue_submit(device: const NativeRhiDevice&, queue: i32,
                       wait_serial: i64, signal_serial: i64) -> i32 {
    if !native_submit_allowed(device, queue, wait_serial, signal_serial) { return RHI_UNSUPPORTED; }
    if !native_operation_supported(NATIVE_OP_QUEUE_SUBMIT) { return RHI_UNSUPPORTED; }
    native_queue_submit_raw(queue, wait_serial, signal_serial)
}
fn native_next_serial(device: const NativeRhiDevice&) -> i64 {
    if device.backend == BACKEND_SDL_GPU { return 0; }
    native_next_serial_raw()
}
fn native_fence_wait(device: const NativeRhiDevice&, queue: i32, serial: i64) -> i32 {
    if !native_queue_available(device, queue) || serial < 0 { return RHI_INVALID; }
    if !native_operation_supported(NATIVE_OP_FENCE_WAIT) { return RHI_UNSUPPORTED; }
    native_fence_wait_raw(queue, serial)
}
fn native_heap_create(device: const NativeRhiDevice&, size: i64, alignment: i64) -> NativeHeap {
    if !native_heap_allowed(device, size, alignment) || !native_operation_supported(NATIVE_OP_HEAP_ALIAS) {
        return NativeHeap {};
    }
    NativeHeap { id: native_heap_create_raw(size, alignment), size: size, alignment: alignment, aliasing: true }
}
fn native_heap_release(device: const NativeRhiDevice&, heap: NativeHeap) -> bool {
    if device.backend == BACKEND_SDL_GPU || heap.id == 0 { return false; }
    native_heap_release_raw(heap.id)
}
fn native_descriptor_table_create(device: const NativeRhiDevice&, capacity: i32) -> NativeDescriptorTable {
    if !native_descriptor_allowed(device, capacity) || !native_operation_supported(NATIVE_OP_DESCRIPTOR_TABLE) {
        return NativeDescriptorTable {};
    }
    let id = native_descriptor_table_create_raw(capacity);
    if id == 0 { return NativeDescriptorTable {}; }
    NativeDescriptorTable { id: id, capacity: capacity, generation: 1, bindless: device.caps.has_bindless }
}
fn native_descriptor_table_release(device: const NativeRhiDevice&, table: NativeDescriptorTable) -> bool {
    if device.backend == BACKEND_SDL_GPU || table.id == 0 || !native_operation_supported(NATIVE_OP_DESCRIPTOR_TABLE) {
        return false;
    }
    native_descriptor_table_release_raw(table.id)
}

// The native Metal command stream is an explicitly separate submission path.
// It never consumes SDL_GPU handles. A non-zero owner token identifies one
// native resource domain and is checked at every encoder/resource boundary.
fn native_command_begin(device: const NativeRhiDevice&, queue: i32,
                        wait_serial: i64, signal_serial: i64, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || owner <= 0 ||
       !native_submit_allowed(device, queue, wait_serial, signal_serial) ||
       !native_operation_supported(NATIVE_OP_COMMAND_BUFFER) { return RHI_UNSUPPORTED; }
    native_command_begin_raw(queue, wait_serial, signal_serial, owner)
}
// Profiles one graphics submission. A newer graphics recording supersedes
// the sample. Query after waiting for its serial and before releasing owner.
// Memory is sampled at read time: Metal device allocations and recommended
// working set, or DXGI process-local usage and budget. These are different
// accounting domains and must not be summed or compared as physical VRAM.
struct NativeGpuSample {
    serial: i64 = 0,
    gpu_ns: i64 = 0,
    memory_bytes: i64 = 0,
    budget_bytes: i64 = 0,
}
extern fn native_profiled_begin_raw(wait: i64, signal: i64, owner: i64) -> i32 = "k_gfx_native_profiled_begin";
extern fn native_gpu_sample_raw(serial: i64, owner: i64, out: NativeGpuSample&) -> i32 = "k_gfx_native_get_gpu_sample";

fn native_profiled_begin(device: const NativeRhiDevice&, wait: i64, signal: i64, owner: i64) -> i32 {
    if device.backend != backend_kind() || owner <= 0 ||
       (device.backend != BACKEND_METAL && device.backend != BACKEND_D3D12) ||
       !native_submit_allowed(device, QUEUE_GRAPHICS, wait, signal) ||
       !native_operation_supported(NATIVE_OP_COMMAND_BUFFER) { return RHI_UNSUPPORTED; }
    native_profiled_begin_raw(wait, signal, owner)
}
// 1 = complete, 0 = pending completion, negative = rejected/unavailable.
// Failures leave the caller's sample untouched.
fn native_gpu_sample(device: const NativeRhiDevice&, serial: i64, owner: i64,
                     out: NativeGpuSample&) -> i32 {
    if device.backend != backend_kind() || owner <= 0 || serial <= 0 ||
       (device.backend != BACKEND_METAL && device.backend != BACKEND_D3D12) { return RHI_INVALID; }
    native_gpu_sample_raw(serial, owner, out)
}
// Explicit per-encoder sampling on the native graphics queue. The interval
// may overlap another pass. Unavailable stage durations are -1, never zero.
struct NativeGpuPass {
    serial: i64 = 0,
    pass_index: i64 = -1,
    pass_count: i64 = 0,
    kind: i64 = 0,
    gpu_ns: i64 = -1,
    vertex_ns: i64 = -1,
    fragment_ns: i64 = -1,
}
extern fn native_pass_profile_begin_raw(wait: i64, signal: i64, owner: i64) -> i32 = "k_gfx_native_pass_profile_begin";
extern fn native_gpu_pass_raw(serial: i64, owner: i64, index: i32, out: NativeGpuPass&) -> i32 = "k_gfx_native_get_gpu_pass";

fn native_pass_profile_begin(device: const NativeRhiDevice&, wait: i64, signal: i64, owner: i64) -> i32 {
    if device.backend != backend_kind() || owner <= 0 ||
       (device.backend != BACKEND_METAL && device.backend != BACKEND_D3D12) ||
       !native_submit_allowed(device, QUEUE_GRAPHICS, wait, signal) ||
       !native_operation_supported(NATIVE_OP_COMMAND_BUFFER) { return RHI_UNSUPPORTED; }
    native_pass_profile_begin_raw(wait, signal, owner)
}

fn native_valid_pass_index(index: i32) -> bool
    ensures in_range: result == (index >= 0 && index < NATIVE_PASS_LIMIT)
{
    index >= 0 && index < NATIVE_PASS_LIMIT
}

// As for native_gpu_sample, query after the matching Fence. Only a complete
// sample changes out. Index zero is the first successful encoder begin.
fn native_gpu_pass(device: const NativeRhiDevice&, serial: i64, owner: i64,
                   index: i32, out: NativeGpuPass&) -> i32 {
    if device.backend != backend_kind() || owner <= 0 || serial <= 0 || !native_valid_pass_index(index) ||
       (device.backend != BACKEND_METAL && device.backend != BACKEND_D3D12) { return RHI_INVALID; }
    native_gpu_pass_raw(serial, owner, index, out)
}

fn native_render_encoder_begin(device: const NativeRhiDevice&, resource: u32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_RENDER_ENCODER) { return RHI_UNSUPPORTED; }
    native_render_encoder_begin_raw(resource, owner)
}
fn native_render_encoder_begin_depth(device: const NativeRhiDevice&, color: u32, depth: u32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || color == 0 || depth == 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_RENDER_ENCODER) ||
       !native_operation_supported(NATIVE_OP_DEPTH_ATTACHMENT) { return RHI_UNSUPPORTED; }
    native_render_encoder_begin_depth_raw(color, depth, owner)
}
fn native_compute_encoder_begin(device: const NativeRhiDevice&, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_COMPUTE_ENCODER) { return RHI_UNSUPPORTED; }
    native_compute_encoder_begin_raw(owner)
}
fn native_encoder_end(device: const NativeRhiDevice&) -> i32 {
    if device.backend == BACKEND_SDL_GPU { return RHI_UNSUPPORTED; }
    native_encoder_end_raw()
}
fn native_command_end(device: const NativeRhiDevice&) -> i32 {
    if device.backend == BACKEND_SDL_GPU { return RHI_UNSUPPORTED; }
    native_command_end_raw()
}
fn native_command_abort(device: const NativeRhiDevice&) {
    if device.backend != BACKEND_SDL_GPU { native_command_abort_raw(); }
}
fn native_owner_acquire(device: const NativeRhiDevice&, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || owner <= 0 { return RHI_UNSUPPORTED; }
    native_owner_acquire_raw(owner)
}
fn native_owner_release(device: const NativeRhiDevice&, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || owner <= 0 { return RHI_UNSUPPORTED; }
    native_owner_release_raw(owner)
}
fn native_resource_create(device: const NativeRhiDevice&, kind: i32, size: i64, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || owner <= 0 || size <= 0 ||
       (kind != NATIVE_RESOURCE_BUFFER && kind != NATIVE_RESOURCE_TEXTURE &&
        kind != NATIVE_RESOURCE_INDEX_BUFFER && kind != NATIVE_RESOURCE_MATERIAL_BUFFER) ||
       !native_operation_supported(NATIVE_OP_RESOURCE_OWNERSHIP) { return 0; }
    native_resource_create_raw(kind, size, owner)
}
fn native_texture_create(device: const NativeRhiDevice&, width: i32, height: i32, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || width <= 0 || height <= 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_RESOURCE_OWNERSHIP) { return 0; }
    native_texture_create_raw(width, height, owner)
}
fn native_texture_array_create(device: const NativeRhiDevice&, width: i32, height: i32,
                               layers: i32, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || width <= 0 || height <= 0 || layers <= 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_TEXTURE_ARRAY) { return 0; }
    native_texture_array_create_raw(width, height, layers, owner)
}
fn native_texture_array_create_ex(device: const NativeRhiDevice&, width: i32, height: i32,
                                  layers: i32, mips: i32, srgb: bool, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || width <= 0 || height <= 0 || layers <= 0 ||
       mips < 0 || owner <= 0 || !native_operation_supported(NATIVE_OP_TEXTURE_ARRAY) { return 0; }
    native_texture_array_create_ex_raw(width, height, layers, mips, if srgb { 1 } else { 0 }, owner)
}
fn native_texture_array_create_image(device: const NativeRhiDevice&, data: const u8[:],
                                     layers: i32, mips: i32, srgb: bool, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || data.len <= 0 || layers <= 0 || mips < 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_TEXTURE_ARRAY_IMAGE) { return 0; }
    native_texture_array_create_image_raw(data, layers, mips, if srgb { 1 } else { 0 }, owner)
}
fn native_depth_create(device: const NativeRhiDevice&, width: i32, height: i32, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || width <= 0 || height <= 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_DEPTH_ATTACHMENT) { return 0; }
    native_depth_create_raw(width, height, owner)
}
// Two equally long streams of u32 words, one interleaved output. Dispatch
// ceil(output_words / 32) groups and wait for the timeline before readback.
fn native_bind_interleave(device: const NativeRhiDevice&, left: u32, right: u32, output: u32, owner: i64) -> i32 {
    if device.backend != BACKEND_VULKAN || !native_operation_supported(NATIVE_OP_DESCRIPTOR_TABLE) {
        return RHI_UNSUPPORTED;
    }
    if owner <= 0 || left == 0 || right == 0 || output == 0 || output == left || output == right {
        return RHI_INVALID;
    }
    native_bind_interleave_raw(left, right, output, owner)
}
// Metal and D3D12 return tightly packed RGBA8 for completed offscreen
// render targets and explicitly captured drawables. Vulkan keeps its existing storage-buffer contract.
fn native_resource_readback(device: const NativeRhiDevice&, resource: u32, data: u8[:], owner: i64) -> i32 {
    if device.backend != backend_kind() ||
       (device.backend != BACKEND_VULKAN && device.backend != BACKEND_METAL && device.backend != BACKEND_D3D12) ||
       !native_operation_supported(NATIVE_OP_RESOURCE_OWNERSHIP) {
        return RHI_UNSUPPORTED;
    }
    if owner <= 0 || resource == 0 || data.len == 0 { return RHI_INVALID; }
    native_resource_readback_raw(resource, data, owner)
}
fn native_resource_use(device: const NativeRhiDevice&, resource: u32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_RESOURCE_OWNERSHIP) { return RHI_UNSUPPORTED; }
    native_resource_use_raw(resource, owner)
}
fn native_resource_upload(device: const NativeRhiDevice&, resource: u32, offset: i64,
                          data: const u8[:], owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || owner <= 0 || offset < 0 ||
       !native_operation_supported(NATIVE_OP_RESOURCE_OWNERSHIP) { return RHI_UNSUPPORTED; }
    native_resource_upload_raw(resource, offset, data, owner)
}
fn native_texture_upload(device: const NativeRhiDevice&, resource: u32,
                         data: const u8[:], owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_TEXTURE_UPLOAD) { return RHI_UNSUPPORTED; }
    native_texture_upload_raw(resource, data, owner)
}
fn native_texture_array_upload(device: const NativeRhiDevice&, resource: u32, layer: i32,
                               data: const u8[:], owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || layer < 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_TEXTURE_ARRAY) { return RHI_UNSUPPORTED; }
    native_texture_array_upload_raw(resource, layer, data, owner)
}
fn native_texture_array_upload_image(device: const NativeRhiDevice&, resource: u32, layer: i32,
                                     data: const u8[:], owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || layer < 0 || data.len <= 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_TEXTURE_ARRAY_IMAGE) { return RHI_UNSUPPORTED; }
    native_texture_array_upload_image_raw(resource, layer, data, owner)
}
fn native_texture_array_upload_image_ex(device: const NativeRhiDevice&, resource: u32, layer: i32,
                                        data: const u8[:], generate_mips: bool, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || layer < 0 || data.len <= 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_TEXTURE_ARRAY_IMAGE) { return RHI_UNSUPPORTED; }
    native_texture_array_upload_image_ex_raw(resource, layer, data, if generate_mips { 1 } else { 0 }, owner)
}
fn native_resource_info(device: const NativeRhiDevice&, resource: u32, field: i32) -> i32 {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || field < NATIVE_RESOURCE_INFO_WIDTH ||
       field > NATIVE_RESOURCE_INFO_SRGB { return 0; }
    native_resource_info_raw(resource, field)
}
fn native_resource_release(device: const NativeRhiDevice&, resource: u32, owner: i64) -> bool {
    if device.backend == BACKEND_SDL_GPU || resource == 0 || owner <= 0 ||
       !native_operation_supported(NATIVE_OP_RESOURCE_OWNERSHIP) { return false; }
    native_resource_release_raw(resource, owner)
}
fn native_sampler_create(device: const NativeRhiDevice&, desc: const SamplerDesc&, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || owner <= 0 || desc.min_filter < NEAREST ||
       desc.min_filter > LINEAR || desc.mag_filter < NEAREST || desc.mag_filter > LINEAR ||
       desc.mip_filter < NEAREST || desc.mip_filter > LINEAR || desc.wrap_u < REPEAT ||
       desc.wrap_u > CLAMP || desc.wrap_v < REPEAT || desc.wrap_v > CLAMP ||
       !native_operation_supported(NATIVE_OP_SAMPLER) { return 0; }
    native_sampler_create_raw(desc.min_filter, desc.mag_filter, desc.mip_filter,
                              desc.wrap_u, desc.wrap_v, desc.max_anisotropy, owner)
}
fn native_sampler_release(device: const NativeRhiDevice&, sampler: u32, owner: i64) -> bool {
    if device.backend == BACKEND_SDL_GPU || sampler == 0 || owner <= 0 { return false; }
    native_sampler_release_raw(sampler, owner)
}
fn native_pipeline_operation(kind: i32) -> i32
    requires valid_kind: kind == NATIVE_PIPELINE_INTERLEAVE || kind == NATIVE_PIPELINE_TRIANGLE || kind == NATIVE_PIPELINE_COMPUTE_NOOP ||
                         kind == NATIVE_PIPELINE_MESH_TEXTURED || kind == NATIVE_PIPELINE_POST
    ensures render_mapping: (kind == NATIVE_PIPELINE_TRIANGLE || kind == NATIVE_PIPELINE_MESH_TEXTURED || kind == NATIVE_PIPELINE_POST) == (result == NATIVE_OP_RENDER_ENCODER)
    ensures compute_mapping: (kind == NATIVE_PIPELINE_COMPUTE_NOOP || kind == NATIVE_PIPELINE_INTERLEAVE) == (result == NATIVE_OP_COMPUTE_ENCODER)
{
    if kind == NATIVE_PIPELINE_TRIANGLE || kind == NATIVE_PIPELINE_MESH_TEXTURED || kind == NATIVE_PIPELINE_POST {
        return NATIVE_OP_RENDER_ENCODER;
    }
    return NATIVE_OP_COMPUTE_ENCODER;
}

fn native_pipeline_create(device: const NativeRhiDevice&, kind: i32, owner: i64) -> u32 {
    if device.backend == BACKEND_SDL_GPU || owner <= 0 ||
       (kind != NATIVE_PIPELINE_TRIANGLE && kind != NATIVE_PIPELINE_COMPUTE_NOOP &&
        kind != NATIVE_PIPELINE_MESH_TEXTURED && kind != NATIVE_PIPELINE_POST && kind != NATIVE_PIPELINE_INTERLEAVE) { return 0; }
    if kind == NATIVE_PIPELINE_INTERLEAVE && device.backend != BACKEND_VULKAN { return 0; }
    if device.backend == BACKEND_VULKAN && kind != NATIVE_PIPELINE_INTERLEAVE &&
       !native_operation_supported(NATIVE_OP_RENDER_ENCODER) { return 0; }
    let operation = native_pipeline_operation(kind);
    if !native_operation_supported(operation) { return 0; }
    native_pipeline_create_raw(kind, owner)
}
fn native_pipeline_release(device: const NativeRhiDevice&, pipeline: u32, owner: i64) -> bool {
    if device.backend == BACKEND_SDL_GPU || pipeline == 0 || owner <= 0 { return false; }
    native_pipeline_release_raw(pipeline, owner)
}
fn native_draw(device: const NativeRhiDevice&, pipeline: u32, vertex_buffer: u32,
               vertex_count: i32, instance_count: i32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || pipeline == 0 || vertex_buffer == 0 ||
       vertex_count <= 0 || instance_count <= 0 || owner <= 0 { return RHI_UNSUPPORTED; }
    native_draw_raw(pipeline, vertex_buffer, vertex_count, instance_count, owner)
}
fn native_draw_range(device: const NativeRhiDevice&, pipeline: u32, vertex_buffer: u32,
                     vertex_offset: i32, vertex_count: i32, instance_count: i32,
                     owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || pipeline == 0 || vertex_buffer == 0 ||
       vertex_offset < 0 || vertex_count <= 0 || instance_count <= 0 || owner <= 0 {
        return RHI_UNSUPPORTED;
    }
    native_draw_range_raw(pipeline, vertex_buffer, vertex_offset, vertex_count, instance_count, owner)
}
fn native_draw_indexed(device: const NativeRhiDevice&, pipeline: u32, vertex_buffer: u32,
                       index_buffer: u32, index_offset: i32, index_count: i32,
                       texture: u32, material: u32, material_slot: i32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || pipeline == 0 || vertex_buffer == 0 ||
       index_buffer == 0 || texture == 0 || material == 0 || index_offset < 0 ||
       index_count <= 0 || material_slot < 0 || owner <= 0 || !native_operation_supported(NATIVE_OP_INDEXED_DRAW) {
        return RHI_UNSUPPORTED;
    }
    let draw = NativeIndexedDrawDesc {
        pipeline: pipeline, vertex_buffer: vertex_buffer, index_buffer: index_buffer,
        index_offset: index_offset, index_count: index_count, srgb_texture: texture,
        linear_texture: texture, material: material, sampler: 0,
        material_slot: material_slot, owner: owner,
    };
    native_indexed_draw_raw(draw)
}
fn native_draw_indexed_textures(device: const NativeRhiDevice&, pipeline: u32, vertex_buffer: u32,
                                index_buffer: u32, index_offset: i32, index_count: i32,
                                srgb_texture: u32, linear_texture: u32, material: u32,
                                sampler: u32, material_slot: i32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || pipeline == 0 || vertex_buffer == 0 || index_buffer == 0 ||
       srgb_texture == 0 || linear_texture == 0 || material == 0 || sampler == 0 || index_offset < 0 ||
       index_count <= 0 || material_slot < 0 || owner <= 0 || !native_operation_supported(NATIVE_OP_INDEXED_DRAW) {
        return RHI_UNSUPPORTED;
    }
    let draw = NativeIndexedDrawDesc {
        pipeline: pipeline, vertex_buffer: vertex_buffer, index_buffer: index_buffer,
        index_offset: index_offset, index_count: index_count, srgb_texture: srgb_texture,
        linear_texture: linear_texture, material: material, sampler: sampler,
        material_slot: material_slot, owner: owner,
    };
    native_indexed_draw_raw(draw)
}
fn native_draw_post(device: const NativeRhiDevice&, pipeline: u32, texture: u32,
                    material: u32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || pipeline == 0 || texture == 0 ||
       material == 0 || owner <= 0 || !native_operation_supported(NATIVE_OP_POST_PROCESS) {
        return RHI_UNSUPPORTED;
    }
    native_draw_post_raw(pipeline, texture, material, owner)
}
fn native_dispatch(device: const NativeRhiDevice&, pipeline: u32,
                   x: i32, y: i32, z: i32, owner: i64) -> i32 {
    if device.backend == BACKEND_SDL_GPU || pipeline == 0 || x <= 0 || y <= 0 || z <= 0 || owner <= 0 {
        return RHI_UNSUPPORTED;
    }
    native_dispatch_raw(pipeline, x, y, z, owner)
}
fn native_swapchain_available(device: const NativeRhiDevice&) -> bool {
    device.backend != BACKEND_SDL_GPU &&
    native_operation_supported(NATIVE_OP_SWAPCHAIN) && native_swapchain_available_raw()
}
// WINDOW_ONLY. Request window units, then use screen_size() in physical
// pixels for the next acquire and matching depth attachment.
fn native_window_resize(device: const NativeRhiDevice&, width: i32, height: i32, owner: i64) -> bool {
    if width <= 0 || height <= 0 || owner <= 0 || device.backend != backend_kind() ||
       (device.backend != BACKEND_METAL && device.backend != BACKEND_D3D12) ||
       !native_swapchain_available(device) { return false; }
    native_window_resize_raw(width, height, owner)
}
fn native_swapchain_acquire(device: const NativeRhiDevice&, width: i32, height: i32, owner: i64) -> u32 {
    if !native_swapchain_available(device) || width < 1 || height < 1 || owner <= 0 { return 0; }
    native_swapchain_acquire_raw(width, height, owner)
}
fn native_swapchain_present(device: const NativeRhiDevice&, resource: u32, owner: i64) -> bool {
    if !native_swapchain_available(device) || resource == 0 || owner <= 0 { return false; }
    native_swapchain_present_raw(resource, owner)
}
// Copy the final rendered drawable on its own graphics queue before present.
// Read the same token only after its fence, before releasing the drawable.
fn native_swapchain_present_capture(device: const NativeRhiDevice&, resource: u32, owner: i64) -> bool {
    if device.backend != backend_kind() ||
       (device.backend != BACKEND_METAL && device.backend != BACKEND_D3D12) ||
       !native_swapchain_available(device) || resource == 0 || owner <= 0 { return false; }
    native_swapchain_present_capture_raw(resource, owner)
}
fn native_recover(device: const NativeRhiDevice&, width: i32, height: i32) -> bool {
    if device.backend == BACKEND_SDL_GPU || width < 1 || height < 1 { return false; }
    native_recover_raw(width, height)
}
extern fn swapchain_is_hdr() -> bool = "k_gfx_swapchain_is_hdr";
extern fn begin_copy_batch() -> bool = "k_gfx_begin_copy_batch";
extern fn end_copy_batch() = "k_gfx_end_copy_batch";
extern fn copy_pass_count() -> i64 = "k_gfx_copy_pass_count";
extern fn vram_bytes() -> i64 = "k_gfx_vram_bytes";
extern fn vram_budget() -> i64 = "k_gfx_vram_budget";
extern fn shader_format_active() -> i32 = "k_gfx_shader_format_active";
extern fn gpu_finish_us() -> i64 = "k_gfx_gpu_finish_us";
extern fn ticks_us() -> i64 = "k_gfx_ticks_us";
extern fn push_debug_group(name: const u8[:]) = "k_gfx_push_debug_group";
extern fn pop_debug_group() = "k_gfx_pop_debug_group";

// --- input -------------------------------------------------------------------

// Keys by SDL's scancode names: "A", "1", "Space", "Return", "Escape",
// "Left", "Left Shift", "F1". The ones SDL names after a platform's labels
// go by any of them everywhere: "Left Alt" or "Left Option", "Left GUI",
// "Left Command" or "Left Windows", "Application". Down now; pressed or
// released by the events the latest frame() collected. A press and release
// between frames makes both true, even though down is false. Repeated events
// that leave the held state unchanged do not count as presses or releases.
// These queries do not consume input; the next frame() clears the edges.
// The mouse is in the screen's pixels, which on a high-density display
// outnumber the window's own coordinates.
extern fn key_down(name: const u8[:]) -> bool = "k_gfx_key_down";
extern fn key_pressed(name: const u8[:]) -> bool = "k_gfx_key_pressed";
extern fn key_released(name: const u8[:]) -> bool = "k_gfx_key_released";
extern fn mouse_down(button: i64) -> bool = "k_gfx_mouse_down";
extern fn mouse_pressed(button: i64) -> bool = "k_gfx_mouse_pressed";
extern fn mouse_released(button: i64) -> bool = "k_gfx_mouse_released";
extern fn mouse_pos_into(out: float2&) = "k_gfx_mouse_pos";
extern fn mouse_delta_into(out: float2&) = "k_gfx_mouse_delta";
extern fn mouse_wheel() -> f32 = "k_gfx_mouse_wheel";
// Whether the mouse is over the window, or holds a button pressed in it,
// as SDL's mouse focus says: for a window opened under the mouse, from its
// first move at the latest. mouse_pos is the mouse's place from open on,
// and where it left the window while it is outside. Headless, whether the last
// position injected is on the screen; an injected move decides it in a
// window too.
extern fn mouse_in_window() -> bool = "k_gfx_mouse_in_window";

// Gamepads, in slots 0..MAX_GAMEPADS-1, filled as pads connect (SDL's
// standard layout: GAMEPAD_SOUTH is A on Xbox, Cross on PlayStation). A
// slot frees when its pad disconnects; gamepad_changes counts connects and
// disconnects, so a program can notice either. Buttons are held state plus
// the latest frame()'s edges, like keys. Sticks are -1..1, triggers 0..1,
// with no deadzone applied. gamepad_type is SDL's SDL_GamepadType (0 when
// the slot is empty). Rumble strengths are 0..1; it returns false when
// the pad cannot rumble.
let MAX_GAMEPADS = 4;
let GAMEPAD_SOUTH = 0;
let GAMEPAD_EAST = 1;
let GAMEPAD_WEST = 2;
let GAMEPAD_NORTH = 3;
let GAMEPAD_BACK = 4;
let GAMEPAD_GUIDE = 5;
let GAMEPAD_START = 6;
let GAMEPAD_LEFT_STICK = 7;
let GAMEPAD_RIGHT_STICK = 8;
let GAMEPAD_LEFT_SHOULDER = 9;
let GAMEPAD_RIGHT_SHOULDER = 10;
let GAMEPAD_DPAD_UP = 11;
let GAMEPAD_DPAD_DOWN = 12;
let GAMEPAD_DPAD_LEFT = 13;
let GAMEPAD_DPAD_RIGHT = 14;
let AXIS_LEFT_X = 0;
let AXIS_LEFT_Y = 1;
let AXIS_RIGHT_X = 2;
let AXIS_RIGHT_Y = 3;
let AXIS_LEFT_TRIGGER = 4;
let AXIS_RIGHT_TRIGGER = 5;
extern fn gamepad_connected(slot: i64) -> bool = "k_gfx_gamepad_connected";
extern fn gamepad_changes() -> i64 = "k_gfx_gamepad_changes";
extern fn gamepad_type(slot: i64) -> i64 = "k_gfx_gamepad_type";
extern fn gamepad_axis(slot: i64, axis: i64) -> f32 = "k_gfx_gamepad_axis";
extern fn gamepad_down(slot: i64, button: i64) -> bool = "k_gfx_gamepad_down";
extern fn gamepad_pressed(slot: i64, button: i64) -> bool = "k_gfx_gamepad_pressed";
extern fn gamepad_released(slot: i64, button: i64) -> bool = "k_gfx_gamepad_released";
extern fn gamepad_rumble(slot: i64, low: f32, high: f32, ms: i64) -> bool = "k_gfx_gamepad_rumble";
fn mouse_pos() -> float2 {
    var p = float2_0;
    mouse_pos_into(p);
    p
}
fn mouse_delta() -> float2 {
    var d = float2_0;
    mouse_delta_into(d);
    d
}

// Keyboard focus, updated at frame(). Losing focus clears held keys and
// buttons and motion/wheel deltas, releases relative mode, and restores a
// visible cursor. Input while unfocused is ignored. Focus changes are also
// EVENT_FOCUS_GAINED / EVENT_FOCUS_LOST in events(), with no payload fields.
// Held keys/buttons get released edges and up events before EVENT_FOCUS_LOST.
// Headless, focus starts true and inject_focus can change it for tests.
extern fn focused() -> bool = "k_gfx_focused";

// First-person mouse look: hide the cursor, confine it to the window, and
// keep mouse_delta() moving past the window edges. Use deltas, not mouse_pos,
// for turning. False on failure (including no focus); error() says why.
// Changing modes discards pending motion and this frame's delta, to avoid
// a camera jump. Setting the current mode again leaves motion alone.
// Focus gain does not recapture: call again when the player resumes.
// Headless, these keep the same state without touching the system mouse.
extern fn set_mouse_relative(on: bool) -> bool = "k_gfx_set_mouse_relative";
extern fn mouse_relative() -> bool = "k_gfx_mouse_relative";

// Select a system cursor shape, for example set_cursor(CURSOR_POINTER).
// False on failure, with details in error(). Visibility is unchanged.
// Headless calls validate the shape without changing the desktop cursor.
// close() restores the default cursor and frees cached shapes.
extern fn set_cursor(shape: i64) -> bool = "k_gfx_set_cursor";

// Visibility outside relative mode; useful when drawing your own cursor.
// Relative mode always hides it, then restores this preference when disabled.
// Focus loss resets the preference to visible. Hiding without focus fails.
// cursor_visible reports the effective visibility within the gfx window;
// headless it reports the simulated state. close() restores the system cursor.
extern fn set_cursor_visible(visible: bool) -> bool = "k_gfx_set_cursor_visible";
extern fn cursor_visible() -> bool = "k_gfx_cursor_visible";

// Input as if from the keyboard or mouse, seen at the next frame(): what a
// test drives a program with. The mouse goes to pixel x, y; a button of 0
// only moves it.
extern fn inject_key(name: const u8[:], down: bool) -> bool = "k_gfx_inject_key";
extern fn inject_mouse(x: f32, y: f32, button: i64, down: bool) = "k_gfx_inject_mouse";
// Text as if typed: an EVENT_TEXT per character at the next frame().
extern fn inject_text(text: const u8[:]) -> bool = "k_gfx_inject_text";
// A focus change at the next frame(), in order with other injected input.
// Does not move operating-system focus; intended for headless tests.
extern fn inject_focus(focused: bool) -> bool = "k_gfx_inject_focus";

// The last frame's input in the order it came, key repeats and typed text
// included: what text editing needs, where the state above loses what
// happened between two frames.
extern fn events_into(out: Event[:]) -> i64 = "k_gfx_events";
fn events() -> Event[>..] {
    var out: Event[>..] = [];
    let n = events_into(out);
    out.resize(n, default<Event>());
    events_into(out);
    return out;
}
// Typed text comes as EVENT_TEXT only while text input is on: off by
// default, since on some platforms it shows an on-screen keyboard.
extern fn text_input(on: bool) = "k_gfx_text_input";
// Position the platform IME candidate window relative to the active text field
// in window coordinates (x, y, w, h) and horizontal cursor offset.
extern fn set_text_input_area(x: i64, y: i64, w: i64, h: i64, cursor: i64) -> bool = "k_gfx_set_text_input_area";
extern fn text_editing_into(out: u8[:]) -> i64 = "k_gfx_text_editing";
// Active IME preedit composition string (empty when not composing).
fn text_editing() -> u8[>..] {
    var out: u8[>..] = [];
    let n = text_editing_into(out);
    if n <= 0 { return out; }
    out.resize(n, 0);
    let _ = text_editing_into(out);
    out
}
// The scancode of the key of that name, as key_down takes it, 0 for none;
// and the name the platform has for a key, as a label to show.
extern fn scancode(name: const u8[:]) -> i64 = "k_gfx_scancode";
extern fn key_name_into(scancode: i64, out: u8[:]) -> i64 = "k_gfx_key_name";
fn key_name(scancode: i64) -> u8[>..] {
    var name: u8[>..] = [];
    let n = key_name_into(scancode, name);
    name.resize(n, 0);
    key_name_into(scancode, name);
    return name;
}

// The system clipboard's text; headless, gfx's own.
extern fn clipboard_into(out: u8[:]) -> i64 = "k_gfx_clipboard";
fn clipboard() -> u8[>..] {
    var text: u8[>..] = [];
    let n = clipboard_into(text);
    text.resize(n, 0);
    clipboard_into(text);
    return text;
}
extern fn set_clipboard(text: const u8[:]) -> bool = "k_gfx_set_clipboard";

// --- buffers -----------------------------------------------------------------

// A buffer of `size` bytes, holding `data` and zeros after it. Data comes
// from bytes_of: gfx::vertex_buffer(bytes_of(vertices)).
extern fn buffer(usage: i64, size: i64, data: const u8[:]) -> Buffer = "k_gfx_create_buffer";
fn buffer(usage: i64, data: const u8[:]) -> Buffer { buffer(usage, data.len, data) }
fn vertex_buffer(data: const u8[:]) -> Buffer { buffer(BUFFER_VERTEX, data.len, data) }
fn index_buffer(data: const u8[:]) -> Buffer { buffer(BUFFER_INDEX, data.len, data) }
extern fn update_buffer(b: Buffer, offset: i64, data: const u8[:]) -> bool = "k_gfx_update_buffer";
fn update_buffer(b: Buffer, data: const u8[:]) -> bool { update_buffer(b, 0, data) }
extern fn read_buffer_into(b: Buffer, offset: i64, out: u8[:]) -> bool = "k_gfx_read_buffer";
extern fn copy_buffer(src: Buffer, src_offset: i64, dst: Buffer,
                      dst_offset: i64, size: i64) -> bool = "k_gfx_copy_buffer";
extern fn buffer_size(b: Buffer) -> i64 = "k_gfx_buffer_size";
extern fn release(b: Buffer) = "k_gfx_release_buffer";

// Reads back `out.len` bytes from `offset`, once the GPU has done
// everything submitted before. Not inside a pass.
fn read_buffer(b: Buffer, offset: i64, out: u8[:]) -> bool {
    let ok = read_buffer_into(b, offset, out);
    check();
    ok
}
// Appends the buffer's first `count` elements to `out`, as the elements of
// out's type: gfx::read_buffer(results, floats, 256) into an f32[>..].
fn read_buffer<T>(b: Buffer, out: T[>..]&, count: i64) -> bool {
    var raw: u8[>..] = [];
    raw.resize(count * elem_size(out), 0);
    let ok = read_buffer(b, 0, raw);
    append_as(raw, out);
    ok
}

// --- textures and samplers -----------------------------------------------------

// The extern fns taking a description by reference are wrapped by ones
// taking it by value, which a struct literal can be passed to.
extern fn create_texture(desc: const TextureDesc&) -> Texture = "k_gfx_create_texture";
fn texture(desc: TextureDesc) -> Texture { create_texture(desc) }
fn texture2d(width: i64, height: i64, format: i32, usage: i32) -> Texture {
    texture(TextureDesc { format: format, usage: usage, width: width as i32,
                          height: height as i32 })
}
fn texture2d(width: i64, height: i64) -> Texture { texture2d(width, height, RGBA8, SAMPLED) }
// A texture to draw into and then sample.
fn render_target(width: i64, height: i64, format: i32) -> Texture {
    texture2d(width, height, format, COLOR_TARGET | SAMPLED)
}
// A depth buffer that can also be sampled, as a shadow map is.
fn depth_target(width: i64, height: i64) -> Texture {
    texture2d(width, height, DEPTH, DEPTH_TARGET | SAMPLED)
}
fn texture3d(width: i64, height: i64, depth: i64, format: i32, usage: i32) -> Texture {
    texture(TextureDesc { kind: TEXTURE_3D, format: format, usage: usage, width: width as i32,
                          height: height as i32, depth: depth as i32 })
}
fn texture_cube(size: i64, format: i32, usage: i32) -> Texture {
    texture(TextureDesc { kind: TEXTURE_CUBE, format: format, usage: usage, width: size as i32,
                          height: size as i32 })
}
fn texture_array(width: i64, height: i64, layers: i64, format: i32, usage: i32) -> Texture {
    texture(TextureDesc { kind: TEXTURE_2D_ARRAY, format: format, usage: usage,
                          width: width as i32, height: height as i32, depth: layers as i32 })
}
// A PNG (or .bmp) as an RGBA8 texture, with its mips when flags has
// LOAD_MIPS.
extern fn load_texture(path: const u8[:], flags: i64) -> Texture = "k_gfx_load_texture";

extern fn update_texture_region(t: Texture, region: const Region&,
                                data: const u8[:]) -> bool = "k_gfx_update_texture";
fn update_texture(t: Texture, region: Region, data: const u8[:]) -> bool {
    update_texture_region(t, region, data)
}
// The whole of mip 0 of layer 0: a 2D texture, or all of a 3D one.
fn update_texture(t: Texture, data: const u8[:]) -> bool { update_texture(t, Region {}, data) }
extern fn read_texture_into(t: Texture, region: const Region&,
                            out: u8[:]) -> bool = "k_gfx_read_texture";
fn read_texture(t: Texture, region: Region, out: u8[:]) -> bool {
    let ok = read_texture_into(t, region, out);
    check();
    ok
}
// Appends the whole of mip 0 of layer 0 to `out`, as the elements of out's
// type: u8 for the bytes of an RGBA8 texture, float4 for RGBA32F texels.
fn read_texture<T>(t: Texture, out: T[>..]&) -> bool {
    let info = texture_info(t);
    var raw: u8[>..] = [];
    raw.resize(texel_size(info.format) * info.width * info.height *
               (if info.kind == TEXTURE_3D { info.depth } else { 1 }), 0);
    let ok = read_texture(t, Region {}, raw);
    append_as(raw, out);
    ok
}
// The bytes of mip 0 of layer 0, fresh: an RGBA8 texture's pixels, four
// bytes each, from the top left.
fn read_pixels(t: Texture) -> u8[>..] {
    var px: u8[>..] = [];
    read_texture(t, px);
    return px;
}
// An RGBA8 or BGRA8 texture's mip 0 as a PNG file; the screen as it is
// shown, opaque.
extern fn save_png_raw(t: Texture, path: const u8[:]) -> bool = "k_gfx_save_png";
fn save_png(t: Texture, path: const u8[:]) -> bool {
    let ok = save_png_raw(t, path);
    check();
    ok
}
fn screenshot(path: const u8[:]) -> bool { save_png(screen(), path) }
// Hardware GPU texture blit (between passes).
extern fn blit_texture(src: Texture, src_region: const Region&,
                       dst: Texture, dst_region: const Region&,
                       filter: i64) -> bool = "k_gfx_blit_texture";
fn blit(src: Texture, dst: Texture, filter: i64 = 1) -> bool {
    let whole = Region {};
    blit_texture(src, whole, dst, whole, filter)
}
// Hardware GPU-to-GPU sub-region texture copy (same format; supports 2D/Array/3D/Cube/BC7/ASTC).
extern fn copy_texture(src: Texture, src_region: const Region&,
                       dst: Texture, dst_region: const Region&) -> bool = "k_gfx_copy_texture";
// Fills mips 1 and up from mip 0. Not inside a pass.
extern fn generate_mips(t: Texture) = "k_gfx_generate_mips";
// Whether this device can make a 2D texture of `format` with `usage`. Ask
// before using a compressed format, and fall back to another if not.
extern fn format_supported(format: i32, usage: i32) -> bool = "k_gfx_format_supported";
extern fn texture_info_into(t: Texture, out: TextureDesc&) -> bool = "k_gfx_texture_info";
fn texture_info(t: Texture) -> TextureDesc {
    var d = TextureDesc { width: 0, height: 0 };
    texture_info_into(t, d);
    d
}
extern fn release(t: Texture) = "k_gfx_release_texture";

// The bytes one texel of `format` takes.
fn texel_size(format: i32) -> i64 {
    if format == R8 { return 1; }
    if format == RG8 || format == R16F || format == DEPTH16 { return 2; }
    if format == RGBA16F || format == RG32F { return 8; }
    if format == RGBA32F { return 16; }
    return 4;
}

extern fn create_sampler(desc: const SamplerDesc&) -> Sampler = "k_gfx_create_sampler";
fn sampler(desc: SamplerDesc) -> Sampler { create_sampler(desc) }
fn sampler(filter: i32, wrap: i32) -> Sampler {
    sampler(SamplerDesc { min_filter: filter, mag_filter: filter, mip_filter: filter,
                          wrap_u: wrap, wrap_v: wrap, wrap_w: wrap })
}
// For sampler2DShadow: a hardware depth comparison, filtered.
fn shadow_sampler() -> Sampler {
    sampler(SamplerDesc { wrap_u: CLAMP, wrap_v: CLAMP, wrap_w: CLAMP,
                          compare: COMPARE_LESS_EQUAL })
}
extern fn release(s: Sampler) = "k_gfx_release_sampler";

// --- pipelines ---------------------------------------------------------------

// vs and fs are embed_shader() results.
extern fn create_pipeline(vs: const u8[:], fs: const u8[:],
                          desc: const PipelineDesc&) -> Pipeline = "k_gfx_create_pipeline";
fn pipeline(vs: const u8[:], fs: const u8[:], desc: PipelineDesc) -> Pipeline {
    create_pipeline(vs, fs, desc)
}
fn pipeline(vs: const u8[:], fs: const u8[:]) -> Pipeline { pipeline(vs, fs, PipelineDesc {}) }
// The cooked graphics artifact is the same embed_shader blob consumed by the
// live pipeline table. Validation happens before the call so stale metadata
// cannot reach the backend. The active backend still controls how its blob
// format is materialized.
fn pipeline_from_artifacts(vs: const u8[:], fs: const u8[:],
                           vs_artifact: ShaderArtifact, fs_artifact: ShaderArtifact,
                           desc: PipelineDesc) -> Pipeline {
    if vs_artifact.stage != VERTEX || fs_artifact.stage != FRAGMENT ||
       !artifact_valid(vs_artifact, vs) || !artifact_valid(fs_artifact, fs) ||
       vs_artifact.format != shader_format_active() || fs_artifact.format != shader_format_active() {
        return Pipeline { id: 0 }
    }
    create_pipeline(vs, fs, desc)
}
extern fn release(p: Pipeline) = "k_gfx_release_pipeline";
// Returns false and zeros out the snapshot for a stale or missing handle.
extern fn pipeline_stats(p: Pipeline, out: PipelineStats&) -> bool = "k_gfx_pipeline_stats_read";
// Materializes the target-format variant before the first render pass. This
// calls the live pipeline table and keeps the normal lazy bind path intact.
extern fn warm_pipeline_into(p: Pipeline, desc: const PassDesc&) -> bool = "k_gfx_warm_pipeline";
fn warm_pipeline(p: Pipeline, desc: PassDesc) -> bool { warm_pipeline_into(p, desc) }
// Builds and warms one cooked PSO record against the concrete render targets.
// A failed warm releases the newly allocated live pipeline handle.
fn pipeline_from_pso_artifact(vs: const u8[:], fs: const u8[:],
                              vs_artifact: ShaderArtifact, fs_artifact: ShaderArtifact,
                              pso: PsoArtifact, pass: PassDesc,
                              desc: PipelineDesc) -> Pipeline {
    if !pso_artifact_valid(pso) || pso.vertex_hash != vs_artifact.byte_hash ||
       pso.fragment_hash != fs_artifact.byte_hash ||
       ((pso.vertex_digest.word0 != 0 || pso.vertex_digest.word1 != 0 ||
         pso.vertex_digest.word2 != 0 || pso.vertex_digest.word3 != 0) &&
        !artifact_digest_equal(pso.vertex_digest, artifact_digest256(vs))) ||
       ((pso.fragment_digest.word0 != 0 || pso.fragment_digest.word1 != 0 ||
         pso.fragment_digest.word2 != 0 || pso.fragment_digest.word3 != 0) &&
        !artifact_digest_equal(pso.fragment_digest, artifact_digest256(fs))) {
        return Pipeline { id: 0 }
    }
    var ncolor = 0;
    for i in 4 {
        if pass.color[i].id == 0 { break; }
        let target = texture_info(pass.color[i]);
        if target.format != pso.color_formats[i] || target.samples != pso.samples {
            return Pipeline { id: 0 }
        }
        ncolor += 1;
    }
    if ncolor != pso.color_count { return Pipeline { id: 0 }; }
    if pass.depth.id != 0 {
        let depth = texture_info(pass.depth);
        if pso.depth_format == 0 || depth.format != pso.depth_format || depth.samples != pso.samples {
            return Pipeline { id: 0 }
        }
    } else if pso.depth_format != 0 {
        return Pipeline { id: 0 }
    }
    let p = pipeline_from_artifacts(vs, fs, vs_artifact, fs_artifact, desc);
    if p.id == 0 || !warm_pipeline(p, pass) {
        if p.id != 0 { release(p); }
        return Pipeline { id: 0 }
    }
    p
}
extern fn compute_pipeline(cs: const u8[:]) -> ComputePipeline = "k_gfx_create_compute_pipeline";
extern fn create_compute_from_bytecode(code: const u8[:], entry: const u8[:],
                                       desc: const BytecodeDesc&) -> ComputePipeline = "k_gfx_compute_from_bytecode";
fn compute_from_bytecode(code: const u8[:], entry: const u8[:], desc: BytecodeDesc) -> ComputePipeline {
    create_compute_from_bytecode(code, entry, desc)
}
// Validates a cooked compute artifact and forwards its reflected bindings to
// the same runtime constructor used by the regular compute path.
fn compute_from_artifact(code: const u8[:], entry: const u8[:], artifact: ShaderArtifact) -> ComputePipeline {
    if artifact.stage != COMPUTE || !artifact_valid_entry(artifact, code, entry) {
        return ComputePipeline { id: 0 }
    }
    compute_from_bytecode(code, entry, BytecodeDesc {
        format: artifact.format,
        num_samplers: artifact.num_samplers,
        num_storage_tex_ro: artifact.num_storage_tex_ro,
        num_storage_tex_rw: artifact.num_storage_tex_rw,
        num_storage_buf_ro: artifact.num_storage_buf_ro,
        num_storage_buf_rw: artifact.num_storage_buf_rw,
        num_uniform_bufs: artifact.num_uniform_bufs,
        local_x: artifact.local_x,
        local_y: artifact.local_y,
        local_z: artifact.local_z,
    })
}
extern fn release(p: ComputePipeline) = "k_gfx_release_compute_pipeline";

// --- render passes and drawing -------------------------------------------------

// Draws go between begin_pass and end_pass, into the targets the pass
// names; binds last until the pass ends.
extern fn begin_pass_desc(desc: const PassDesc&) -> bool = "k_gfx_begin_pass";
fn begin_pass(desc: PassDesc) -> bool { begin_pass_desc(desc) }
extern fn end_pass() = "k_gfx_end_pass";
// Into one target, with a depth target or Texture { 0 }, cleared.
fn begin_pass(target: Texture, depth: Texture, clear: float4) -> bool {
    var d = PassDesc { depth: depth, color_value: clear };
    d.color[0] = target;
    begin_pass_desc(d)
}
// Into the screen and its depth, cleared to `clear`.
fn begin_screen(clear: float4) -> bool { begin_pass(screen(), screen_depth(), clear) }

extern fn bind(p: Pipeline) = "k_gfx_bind_pipeline";
// Vertex buffer 0 per vertex, 1 per instance (PipelineDesc.instance_location).
extern fn bind_vertex_buffer(slot: i64, b: Buffer, offset: i64) = "k_gfx_bind_vertex_buffer";
fn bind_vertex_buffer(b: Buffer) { bind_vertex_buffer(0, b, 0) }
// Indices of index_size bytes: 2 for u16, 4 for u32.
extern fn bind_index_buffer(b: Buffer, index_size: i64, offset: i64) = "k_gfx_bind_index_buffer";
fn bind_index_buffer(b: Buffer, index_size: i64) { bind_index_buffer(b, index_size, 0) }
// A sampler binding of `stage`, in a render pass, or a compute pass for
// COMPUTE.
extern fn bind_texture(stage: i64, slot: i64, t: Texture, s: Sampler) = "k_gfx_bind_texture";
// Read-only storage resources of `stage`. A compute shader's read-write
// ones are given to begin_compute.
extern fn bind_storage_texture(stage: i64, slot: i64, t: Texture) = "k_gfx_bind_storage_texture";
extern fn bind_storage_buffer(stage: i64, slot: i64, b: Buffer) = "k_gfx_bind_storage_buffer";
// A uniform block's contents, for the draws or dispatches that follow, in
// or out of a pass.
extern fn push_uniforms(stage: i64, slot: i64, data: const u8[:]) = "k_gfx_push_uniforms";
// Any flat struct as the contents of a uniform block.
fn uniforms<T>(stage: i64, slot: i64, u: T) {
    let one: T[1] = [u];
    push_uniforms(stage, slot, bytes_of(one));
}
extern fn viewport(x: f32, y: f32, w: f32, h: f32) = "k_gfx_viewport";
// w == 0: the whole target.
extern fn scissor(x: i64, y: i64, w: i64, h: i64) = "k_gfx_scissor";

extern fn draw(vertices: i64, instances: i64, first_vertex: i64,
               first_instance: i64) = "k_gfx_draw";
fn draw(vertices: i64) { draw(vertices, 1, 0, 0) }
fn draw_instanced(vertices: i64, instances: i64) { draw(vertices, instances, 0, 0) }
extern fn draw_indexed(indices: i64, instances: i64, first_index: i64,
                       vertex_offset: i64, first_instance: i64) = "k_gfx_draw_indexed";
fn draw_indexed(indices: i64) { draw_indexed(indices, 1, 0, 0, 0) }
fn draw_indexed_instanced(indices: i64, instances: i64) { draw_indexed(indices, instances, 0, 0, 0) }
// GPU-Driven indirect drawing (buffer created with BUFFER_INDIRECT; 16B / 20B commands).
extern fn draw_indirect(b: Buffer, offset: i64, draw_count: i64) = "k_gfx_draw_indirect";
extern fn draw_indexed_indirect(b: Buffer, offset: i64, draw_count: i64) = "k_gfx_draw_indexed_indirect";

// --- compute -------------------------------------------------------------------

// A compute pass writing these buffers and textures: the shader's
// read-write storage resources, in binding order.
extern fn begin_compute(rw_buffers: const Buffer[:],
                        rw_textures: const Texture[:]) -> bool = "k_gfx_begin_compute";
extern fn begin_compute_targets(rw_buffers: const Buffer[:],
                                rw_textures: const ComputeTexTarget[:]) -> bool = "k_gfx_begin_compute_targets";
fn begin_compute(rw_buffers: const Buffer[:]) -> bool {
    let none: Texture[>..] = [];
    begin_compute(rw_buffers, none)
}
extern fn end_compute() = "k_gfx_end_compute";
extern fn bind(p: ComputePipeline) = "k_gfx_bind_compute_pipeline";
// Runs x * y * z workgroups of the shader's local size.
extern fn dispatch(x: i64, y: i64, z: i64) = "k_gfx_dispatch";
extern fn dispatch_indirect(b: Buffer, offset: i64) = "k_gfx_dispatch_indirect";

// --- matrices ------------------------------------------------------------------

// A column-major 4x4 matrix, as GLSL's mat4 is laid out in a uniform block.
struct mat4 { c0: float4, c1: float4, c2: float4, c3: float4 }

let mat4_identity = mat4 { c0: float4 { 1.0, 0.0, 0.0, 0.0 }, c1: float4 { 0.0, 1.0, 0.0, 0.0 },
                           c2: float4 { 0.0, 0.0, 1.0, 0.0 }, c3: float4 { 0.0, 0.0, 0.0, 1.0 } };

fn row(m: mat4, i: i64) -> float4 {
    match i {
        0 => float4 { m.c0.x, m.c1.x, m.c2.x, m.c3.x },
        1 => float4 { m.c0.y, m.c1.y, m.c2.y, m.c3.y },
        2 => float4 { m.c0.z, m.c1.z, m.c2.z, m.c3.z },
        _ => float4 { m.c0.w, m.c1.w, m.c2.w, m.c3.w },
    }
}

fn mul(m: mat4, v: float4) -> float4 {
    float4 { dot(row(m, 0), v), dot(row(m, 1), v), dot(row(m, 2), v), dot(row(m, 3), v) }
}

fn mul(a: mat4, b: mat4) -> mat4 {
    mat4 { c0: mul(a, b.c0), c1: mul(a, b.c1), c2: mul(a, b.c2), c3: mul(a, b.c3) }
}

fn translate(t: float3) -> mat4 {
    var m = mat4_identity;
    m.c3 = float4 { t.x, t.y, t.z, 1.0 };
    m
}

fn scale(s: float3) -> mat4 {
    mat4 { c0: float4 { s.x, 0.0, 0.0, 0.0 }, c1: float4 { 0.0, s.y, 0.0, 0.0 },
           c2: float4 { 0.0, 0.0, s.z, 0.0 }, c3: float4 { 0.0, 0.0, 0.0, 1.0 } }
}

// A rotation of `angle` radians about `axis`, counterclockwise looking down
// the axis.
fn rotate(axis: float3, angle: f32) -> mat4 {
    let a = normalize(axis);
    let c = cos(angle);
    let s = sin(angle);
    let k = 1.0 - c;
    mat4 { c0: float4 { c + a.x * a.x * k, a.y * a.x * k + a.z * s, a.z * a.x * k - a.y * s, 0.0 },
           c1: float4 { a.x * a.y * k - a.z * s, c + a.y * a.y * k, a.z * a.y * k + a.x * s, 0.0 },
           c2: float4 { a.x * a.z * k + a.y * s, a.y * a.z * k - a.x * s, c + a.z * a.z * k, 0.0 },
           c3: float4 { 0.0, 0.0, 0.0, 1.0 } }
}

// Right-handed, looking down -z, to SDL_GPU's clip space with depth 0 at
// `near` and 1 at `far`.
fn perspective(fovy: f32, aspect: f32, near: f32, far: f32) -> mat4 {
    let f = 1.0 / tan(fovy * 0.5);
    mat4 { c0: float4 { f / aspect, 0.0, 0.0, 0.0 }, c1: float4 { 0.0, f, 0.0, 0.0 },
           c2: float4 { 0.0, 0.0, far / (near - far), -1.0 },
           c3: float4 { 0.0, 0.0, near * far / (near - far), 0.0 } }
}

fn ortho(left: f32, right: f32, bottom: f32, top: f32, near: f32, far: f32) -> mat4 {
    mat4 { c0: float4 { 2.0 / (right - left), 0.0, 0.0, 0.0 },
           c1: float4 { 0.0, 2.0 / (top - bottom), 0.0, 0.0 },
           c2: float4 { 0.0, 0.0, 1.0 / (near - far), 0.0 },
           c3: float4 { (left + right) / (left - right), (top + bottom) / (bottom - top),
                        near / (near - far), 1.0 } }
}

fn look_at(eye: float3, target: float3, up: float3) -> mat4 {
    let f = normalize(target - eye);
    let s = normalize(cross(f, up));
    let u = cross(s, f);
    mat4 { c0: float4 { s.x, u.x, -f.x, 0.0 }, c1: float4 { s.y, u.y, -f.y, 0.0 },
           c2: float4 { s.z, u.z, -f.z, 0.0 },
           c3: float4 { -dot(s, eye), -dot(u, eye), dot(f, eye), 1.0 } }
}

// --- helpers -------------------------------------------------------------------

// The bytes an element of `xs` takes: what bytes_of gives for one.
fn elem_size<T>(xs: T[>..]&) -> i64 {
    let one: T[1] = [default<T>()];
    bytes_of(one).len
}

// Appends bytes read back from the GPU to `out` as elements of its flat T,
// through from_bytes' image format: a LEB128 byte count, then the elements.
fn append_as<T>(raw: const u8[:], out: T[>..]&) {
    var image: u8[>..] = [];
    var n = raw.len as u64;
    loop {
        let low = (n & 127) as u8;
        n >>= 7;
        if n == 0 {
            image.push(low);
            break;
        }
        image.push(low | 128);
    }
    image.append(raw);
    var elems, ok = from_bytes<T[>..]>(image);
    assert(ok);
    out.append(elems);
}

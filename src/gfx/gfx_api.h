// Adapted for K.
/* The gfx layer's C API: every function stdlib/gfx.k reaches through an
   `extern "k_gfx_..." fn`, listed once in K_GFX_API. That list expands into
   the prototypes below, into the symbol table a JIT run registers
   (src/jit.h), and the test suite checks stdlib/gfx.k against it.

   What crosses is what `extern fn` can pass (spec 7.10): scalars, `u8[:]`
   and slices of flat structs as { data, len }, flat structs by value, and T&
   as a pointer. A bool is a uint8_t. K structs are packed, so every
   struct here is packed too, and each is declared again in stdlib/gfx.k
   with the same fields in the same order: the K struct `TextureDesc` is
   `k_gfx_texture_desc` here, a slice of `Buffer` is `k_gfx_buffer_slice`.

   Handles are one u32: a slot index in the low 20 bits and a generation
   above it, so a released or stale handle is an error, not a crash. 0 is
   never a valid handle.

   Errors: a function that can fail for reasons outside the program (no GPU,
   a file that is not there) returns false or a zero handle, with the reason
   in k_gfx_error. A call the program should not have made (drawing with no
   pipeline bound, a stale handle) is also counted by k_gfx_misuse_count,
   which the K side checks every frame and turns into an abort. */

#ifndef K_GFX_API_H
#define K_GFX_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { K_GFX_MAX_GAMEPADS = 4 };

#pragma pack(push, 1)

typedef struct { uint8_t *data; int64_t len; } k_gfx_bytes;   /* u8[:], the generated sl_u8 */

typedef struct {
    uint32_t pipeline, vertex_buffer, index_buffer;
    int32_t index_offset, index_count;
    uint32_t srgb_texture, linear_texture, material, sampler;
    int32_t material_slot;
    int64_t owner;
} k_gfx_native_indexed_draw_desc;

typedef struct {
    int64_t serial, gpu_ns, memory_bytes, budget_bytes;
} k_gfx_native_gpu_sample;

typedef struct {
    int64_t serial, pass_index, pass_count, kind;
    int64_t gpu_ns, vertex_ns, fragment_ns;
} k_gfx_native_gpu_pass;

typedef struct { uint32_t id; } k_gfx_buffer;
typedef struct { uint32_t id; } k_gfx_texture;
typedef struct { uint32_t id; } k_gfx_sampler;
typedef struct { uint32_t id; } k_gfx_pipeline;
typedef struct { uint32_t id; } k_gfx_compute_pipeline;

/* One input event of a frame, in the order they came: the fields a kind has
   are the ones that mean something for it. */
typedef struct {
    int32_t kind;               /* EVENT_* */
    int32_t scancode;           /* key: where it is on the keyboard, as key names name it */
    int32_t keycode;            /* key: what it means in the keyboard's layout (SDL_Keycode) */
    int32_t mods;               /* key: the MOD_* held down with it */
    uint8_t down;               /* key, button: pressed rather than released */
    uint8_t repeat;             /* key: repeated by being held down */
    int32_t button;             /* button: MOUSE_* */
    int32_t clicks;             /* button: 1, 2 for a double click, ... */
    uint32_t codepoint;         /* text: one character typed */
    float x, y;                 /* motion, button: where the pointer is; wheel: how far */
} k_gfx_event;

typedef struct { k_gfx_buffer *data; int64_t len; } k_gfx_buffer_slice;
typedef struct { k_gfx_event *data; int64_t len; } k_gfx_event_slice;
typedef struct { k_gfx_texture *data; int64_t len; } k_gfx_texture_slice;

typedef struct { int32_t x, y; } k_gfx_int2;
typedef struct { float x, y; } k_gfx_float2;
typedef struct { float x, y, z, w; } k_gfx_float4;

typedef struct {
    int32_t kind, format, usage;
    int32_t width, height;
    int32_t depth;              /* a 3D texture's depth, or an array's layers */
    int32_t mips;               /* 0: the full chain */
    int32_t samples;
} k_gfx_texture_desc;

/* Part of one mip of one layer. w == 0 means the whole mip. */
typedef struct {
    int32_t mip, layer;
    int32_t x, y, z;
    int32_t w, h, d;
} k_gfx_region;

typedef struct {
    int32_t min_filter, mag_filter, mip_filter;
    int32_t wrap_u, wrap_v, wrap_w;
    float max_anisotropy;       /* 1 or less: off */
    int32_t compare;            /* a COMPARE_*, for a shadow sampler; 0: none */
} k_gfx_sampler_desc;

typedef struct {
    int32_t primitive, cull;
    uint8_t clockwise;          /* front faces wind clockwise */
    uint8_t wireframe, depth_test, depth_write;
    int32_t depth_compare, blend;
    /* Vertex inputs at this location and above come from vertex buffer 1,
       per instance; -1: none do. */
    int32_t instance_location;
    float depth_bias, depth_bias_slope;
    /* Per location, the attribute format a vertex buffer supplies; 0: the
       shader input's own type, as f32/i32/u32 components. */
    uint8_t formats[16];
} k_gfx_pipeline_desc;

typedef struct {
    k_gfx_texture color[4];    /* contiguous targets, no holes */
    k_gfx_texture resolve[4];  /* for a multisampled target, where it resolves to */
    k_gfx_texture depth;       /* 0: none */
    int32_t layer, mip;         /* of the color targets */
    uint8_t clear_color, clear_depth;
    k_gfx_float4 color_value;
    float depth_value;
} k_gfx_pass_desc;

typedef struct {
    k_gfx_texture tex;
    int32_t mip, layer;
    uint8_t cycle;
} k_gfx_compute_tex_target;

typedef struct { k_gfx_compute_tex_target *data; int64_t len; } k_gfx_compute_tex_target_slice;

typedef struct {
    int64_t draw_calls;
    int64_t indirect_draws;
    int64_t compute_dispatches;
    int64_t render_passes;
    int64_t bytes_uploaded;
} k_gfx_frame_stats;

typedef struct {
    int64_t warm_hits, warm_creates, warm_rejects;
    int64_t bind_hits, bind_creates, bind_rejects;
    int64_t warmed_bind_hits;
    int64_t warm_create_ns, bind_create_ns;
} k_gfx_pipeline_stats;

typedef struct {
    uint8_t has_dxil;
    uint8_t has_hdr10;
    uint8_t has_bc7;
    uint8_t has_astc;
    uint8_t has_indirect_draw;
    uint8_t has_hw_rt;
    int32_t max_tex_array_layers;
    int32_t max_compute_workgroup_x;
    /* Native RHI capabilities. SDL_GPU v1 does not expose these operations,
       so the portable layer reports zero until a backend implements and
       validates the corresponding native operation. */
    uint8_t has_async_compute;
    uint8_t has_heap_aliasing;
    uint8_t has_bindless;
    uint8_t has_mesh_shader;
    uint8_t has_ray_query;
} k_gfx_device_caps;

typedef struct {
    int32_t format;          /* SHADER_FMT_* */
    int32_t num_samplers;
    int32_t num_storage_tex_ro;
    int32_t num_storage_tex_rw;
    int32_t num_storage_buf_ro;
    int32_t num_storage_buf_rw;
    int32_t num_uniform_bufs;
    int32_t local_x, local_y, local_z;
} k_gfx_bytecode_desc;

#pragma pack(pop)

#define K_GFX_API(X) \
    /* Device, window and frames. */ \
    X(uint8_t, k_gfx_available, (void)) \
    X(uint8_t, k_gfx_open, (k_gfx_bytes title, int64_t width, int64_t height, int64_t flags)) \
    X(uint8_t, k_gfx_open_headless, (int64_t width, int64_t height, int64_t flags)) \
    X(uint64_t, k_gfx_native_window, (void)) \
    X(uint64_t, k_gfx_native_display, (void)) \
    X(int64_t, k_gfx_native_kind, (void)) \
    X(void, k_gfx_presented, (uint8_t shown)) \
    X(uint8_t, k_gfx_needs_present, (void)) \
    X(void, k_gfx_close, (void)) \
    X(int64_t, k_gfx_error, (k_gfx_bytes out)) \
    X(int64_t, k_gfx_misuse_count, (void)) \
    X(int64_t, k_gfx_driver, (k_gfx_bytes out)) \
    X(uint8_t, k_gfx_frame, (void)) \
    X(void, k_gfx_quit, (void)) \
    X(void, k_gfx_defer_close, (uint8_t on)) \
    X(uint8_t, k_gfx_close_requested, (void)) \
    X(uint8_t, k_gfx_inject_close, (uint8_t app)) \
    X(void, k_gfx_flush, (void)) \
    X(void, k_gfx_set_title, (k_gfx_bytes title)) \
    X(uint8_t, k_gfx_set_fullscreen, (uint8_t on)) \
    X(uint8_t, k_gfx_fullscreen, (void)) \
    X(void, k_gfx_maximize, (void)) \
    X(void, k_gfx_screen_size, (k_gfx_int2 *out)) \
    X(float, k_gfx_pixel_density, (void)) \
    X(float, k_gfx_display_scale, (void)) \
    X(k_gfx_texture, k_gfx_screen, (void)) \
    X(k_gfx_texture, k_gfx_screen_depth, (void)) \
    X(double, k_gfx_time, (void)) \
    X(double, k_gfx_delta_time, (void)) \
    X(int64_t, k_gfx_frame_count, (void)) \
    X(int64_t, k_gfx_open_count, (void)) \
    X(void, k_gfx_get_stats, (k_gfx_frame_stats *out)) \
    X(uint8_t, k_gfx_pipeline_stats_read, (k_gfx_pipeline p, k_gfx_pipeline_stats *out)) \
    X(void, k_gfx_reset_stats, (void)) \
    X(void, k_gfx_get_caps, (k_gfx_device_caps *out)) \
    X(int32_t, k_gfx_backend_kind, (void)) \
    X(int32_t, k_gfx_native_pass_profile_begin, (int64_t wait, int64_t signal, int64_t owner)) \
    X(int32_t, k_gfx_native_get_gpu_pass, (int64_t serial, int64_t owner, int32_t index, k_gfx_native_gpu_pass *out)) \
    X(int32_t, k_gfx_native_profiled_begin, (int64_t wait, int64_t signal, int64_t owner)) \
    X(int32_t, k_gfx_native_get_gpu_sample, (int64_t serial, int64_t owner, k_gfx_native_gpu_sample *out)) \
    X(int64_t, k_gfx_native_next_serial, (void)) \
    X(uint8_t, k_gfx_native_operation_supported, (int32_t operation)) \
    X(int32_t, k_gfx_native_queue_submit, (int32_t queue, int64_t wait_serial, int64_t signal_serial)) \
    X(int32_t, k_gfx_native_fence_wait, (int32_t queue, int64_t serial)) \
    X(uint32_t, k_gfx_native_heap_create, (int64_t size, int64_t alignment)) \
    X(uint8_t, k_gfx_native_heap_release, (uint32_t heap)) \
    X(uint32_t, k_gfx_native_descriptor_table_create, (int32_t capacity)) \
    X(uint8_t, k_gfx_native_descriptor_table_release, (uint32_t table)) \
    X(int32_t, k_gfx_native_command_begin, (int32_t queue, int64_t wait_serial, int64_t signal_serial, int64_t owner)) \
    X(int32_t, k_gfx_native_render_encoder_begin, (uint32_t resource, int64_t owner)) \
    X(int32_t, k_gfx_native_render_encoder_begin_depth, (uint32_t color, uint32_t depth, int64_t owner)) \
    X(int32_t, k_gfx_native_compute_encoder_begin, (int64_t owner)) \
    X(int32_t, k_gfx_native_encoder_end, (void)) \
    X(int32_t, k_gfx_native_command_end, (void)) \
    X(void, k_gfx_native_command_abort, (void)) \
    X(int32_t, k_gfx_native_owner_acquire, (int64_t owner)) \
    X(int32_t, k_gfx_native_owner_release, (int64_t owner)) \
    X(uint32_t, k_gfx_native_resource_create, (int32_t kind, int64_t size, int64_t owner)) \
    X(uint32_t, k_gfx_native_texture_create, (int32_t width, int32_t height, int64_t owner)) \
    X(uint32_t, k_gfx_native_texture_array_create, (int32_t width, int32_t height, int32_t layers, int64_t owner)) \
    X(uint32_t, k_gfx_native_texture_array_create_ex, (int32_t width, int32_t height, int32_t layers, int32_t mips, int32_t srgb, int64_t owner)) \
    X(uint32_t, k_gfx_native_texture_array_create_image, (k_gfx_bytes data, int32_t layers, int32_t mips, int32_t srgb, int64_t owner)) \
    X(uint32_t, k_gfx_native_depth_create, (int32_t width, int32_t height, int64_t owner)) \
    X(int32_t, k_gfx_native_bind_interleave, (uint32_t left, uint32_t right, uint32_t output, int64_t owner)) \
    X(int32_t, k_gfx_native_resource_readback, (uint32_t resource, k_gfx_bytes data, int64_t owner)) \
    X(int32_t, k_gfx_native_resource_upload, (uint32_t resource, int64_t offset, k_gfx_bytes data, int64_t owner)) \
    X(int32_t, k_gfx_native_texture_upload, (uint32_t resource, k_gfx_bytes data, int64_t owner)) \
    X(int32_t, k_gfx_native_texture_array_upload, (uint32_t resource, int32_t layer, k_gfx_bytes data, int64_t owner)) \
    X(int32_t, k_gfx_native_texture_array_upload_image, (uint32_t resource, int32_t layer, k_gfx_bytes data, int64_t owner)) \
    X(int32_t, k_gfx_native_texture_array_upload_image_ex, (uint32_t resource, int32_t layer, k_gfx_bytes data, int32_t generate_mips, int64_t owner)) \
    X(int32_t, k_gfx_native_resource_info, (uint32_t resource, int32_t field)) \
    X(int32_t, k_gfx_native_resource_use, (uint32_t resource, int64_t owner)) \
    X(uint8_t, k_gfx_native_resource_release, (uint32_t resource, int64_t owner)) \
    X(uint32_t, k_gfx_native_sampler_create, (int32_t min_filter, int32_t mag_filter, int32_t mip_filter, int32_t wrap_u, int32_t wrap_v, float max_anisotropy, int64_t owner)) \
    X(uint8_t, k_gfx_native_sampler_release, (uint32_t sampler, int64_t owner)) \
    X(uint32_t, k_gfx_native_pipeline_create, (int32_t kind, int64_t owner)) \
    X(uint8_t, k_gfx_native_pipeline_release, (uint32_t pipeline, int64_t owner)) \
    X(int32_t, k_gfx_native_draw, (uint32_t pipeline, uint32_t vertex_buffer, int32_t vertex_count, int32_t instance_count, int64_t owner)) \
    X(int32_t, k_gfx_native_draw_range, (uint32_t pipeline, uint32_t vertex_buffer, int32_t vertex_offset, int32_t vertex_count, int32_t instance_count, int64_t owner)) \
    X(int32_t, k_gfx_native_indexed_draw, (const k_gfx_native_indexed_draw_desc *draw)) \
    X(int32_t, k_gfx_native_draw_post, (uint32_t pipeline, uint32_t texture, uint32_t material, int64_t owner)) \
    X(int32_t, k_gfx_native_dispatch, (uint32_t pipeline, int32_t x, int32_t y, int32_t z, int64_t owner)) \
    X(uint8_t, k_gfx_native_swapchain_available, (void)) \
    X(uint8_t, k_gfx_native_window_resize, (int32_t width, int32_t height, int64_t owner)) \
    X(uint32_t, k_gfx_native_swapchain_acquire, (int32_t width, int32_t height, int64_t owner)) \
    X(uint8_t, k_gfx_native_swapchain_present, (uint32_t resource, int64_t owner)) \
    X(uint8_t, k_gfx_native_swapchain_present_capture, (uint32_t resource, int64_t owner)) \
    X(uint8_t, k_gfx_native_recover, (int32_t width, int32_t height)) \
    X(int32_t, k_gfx_native_failure_code, (void)) \
    X(int64_t, k_gfx_native_failure_count, (void)) \
    X(void, k_gfx_native_failure_clear, (void)) \
    X(uint8_t, k_gfx_swapchain_is_hdr, (void)) \
    X(uint8_t, k_gfx_begin_copy_batch, (void)) \
    X(void, k_gfx_end_copy_batch, (void)) \
    X(int64_t, k_gfx_copy_pass_count, (void)) \
    X(int64_t, k_gfx_vram_bytes, (void)) \
    X(int64_t, k_gfx_vram_budget, (void)) \
    X(int32_t, k_gfx_shader_format_active, (void)) \
    X(int64_t, k_gfx_gpu_finish_us, (void)) \
    X(int64_t, k_gfx_ticks_us, (void)) \
    X(void, k_gfx_push_debug_group, (k_gfx_bytes name)) \
    X(void, k_gfx_pop_debug_group, (void)) \
    /* Input. */ \
    X(uint8_t, k_gfx_key_down, (k_gfx_bytes name)) \
    X(uint8_t, k_gfx_key_pressed, (k_gfx_bytes name)) \
    X(uint8_t, k_gfx_key_released, (k_gfx_bytes name)) \
    X(uint8_t, k_gfx_mouse_down, (int64_t button)) \
    X(uint8_t, k_gfx_mouse_pressed, (int64_t button)) \
    X(uint8_t, k_gfx_mouse_released, (int64_t button)) \
    X(void, k_gfx_mouse_pos, (k_gfx_float2 *out)) \
    X(void, k_gfx_mouse_delta, (k_gfx_float2 *out)) \
    X(float, k_gfx_mouse_wheel, (void)) \
    X(uint8_t, k_gfx_mouse_in_window, (void)) \
    X(uint8_t, k_gfx_focused, (void)) \
    X(uint8_t, k_gfx_set_mouse_relative, (uint8_t on)) \
    X(uint8_t, k_gfx_mouse_relative, (void)) \
    X(uint8_t, k_gfx_set_cursor, (int64_t shape)) \
    X(uint8_t, k_gfx_set_cursor_visible, (uint8_t visible)) \
    X(uint8_t, k_gfx_cursor_visible, (void)) \
    X(uint8_t, k_gfx_inject_focus, (uint8_t focused)) \
    X(uint8_t, k_gfx_inject_key, (k_gfx_bytes name, uint8_t down)) \
    /* Gamepads. */ \
    X(uint8_t, k_gfx_gamepad_connected, (int64_t slot)) \
    X(int64_t, k_gfx_gamepad_changes, (void)) \
    X(int64_t, k_gfx_gamepad_type, (int64_t slot)) \
    X(float, k_gfx_gamepad_axis, (int64_t slot, int64_t axis)) \
    X(uint8_t, k_gfx_gamepad_down, (int64_t slot, int64_t button)) \
    X(uint8_t, k_gfx_gamepad_pressed, (int64_t slot, int64_t button)) \
    X(uint8_t, k_gfx_gamepad_released, (int64_t slot, int64_t button)) \
    X(uint8_t, k_gfx_gamepad_rumble, (int64_t slot, float low, float high, int64_t ms)) \
    X(void, k_gfx_inject_mouse, (float x, float y, int64_t button, uint8_t down)) \
    X(int64_t, k_gfx_events, (k_gfx_event_slice out)) \
    X(void, k_gfx_text_input, (uint8_t on)) \
    X(uint8_t, k_gfx_set_text_input_area, (int64_t x, int64_t y, int64_t w, int64_t h, int64_t cursor)) \
    X(int64_t, k_gfx_text_editing, (k_gfx_bytes out)) \
    X(uint8_t, k_gfx_inject_text, (k_gfx_bytes text)) \
    X(int64_t, k_gfx_scancode, (k_gfx_bytes name)) \
    X(int64_t, k_gfx_key_name, (int64_t scancode, k_gfx_bytes out)) \
    X(int64_t, k_gfx_clipboard, (k_gfx_bytes out)) \
    X(uint8_t, k_gfx_set_clipboard, (k_gfx_bytes text)) \
    /* Buffers. */ \
    X(k_gfx_buffer, k_gfx_create_buffer, (int64_t usage, int64_t size, k_gfx_bytes data)) \
    X(uint8_t, k_gfx_update_buffer, (k_gfx_buffer b, int64_t offset, k_gfx_bytes data)) \
    X(uint8_t, k_gfx_read_buffer, (k_gfx_buffer b, int64_t offset, k_gfx_bytes out)) \
    X(uint8_t, k_gfx_copy_buffer, (k_gfx_buffer src, int64_t src_offset, k_gfx_buffer dst, int64_t dst_offset, int64_t size)) \
    X(int64_t, k_gfx_buffer_size, (k_gfx_buffer b)) \
    X(void, k_gfx_release_buffer, (k_gfx_buffer b)) \
    /* Textures and samplers. */ \
    X(k_gfx_texture, k_gfx_create_texture, (const k_gfx_texture_desc *desc)) \
    X(k_gfx_texture, k_gfx_load_texture, (k_gfx_bytes path, int64_t flags)) \
    X(uint8_t, k_gfx_update_texture, (k_gfx_texture t, const k_gfx_region *region, k_gfx_bytes data)) \
    X(uint8_t, k_gfx_read_texture, (k_gfx_texture t, const k_gfx_region *region, k_gfx_bytes out)) \
    X(uint8_t, k_gfx_save_png, (k_gfx_texture t, k_gfx_bytes path)) \
    X(uint8_t, k_gfx_blit_texture, (k_gfx_texture src, const k_gfx_region *src_region, k_gfx_texture dst, const k_gfx_region *dst_region, int64_t filter)) \
    X(uint8_t, k_gfx_copy_texture, (k_gfx_texture src, const k_gfx_region *src_region, k_gfx_texture dst, const k_gfx_region *dst_region)) \
    X(void, k_gfx_generate_mips, (k_gfx_texture t)) \
    X(uint8_t, k_gfx_texture_info, (k_gfx_texture t, k_gfx_texture_desc *out)) \
    X(void, k_gfx_release_texture, (k_gfx_texture t)) \
    X(uint8_t, k_gfx_format_supported, (int32_t format, int32_t usage)) \
    X(k_gfx_sampler, k_gfx_create_sampler, (const k_gfx_sampler_desc *desc)) \
    X(void, k_gfx_release_sampler, (k_gfx_sampler s)) \
    /* Pipelines. */ \
    X(k_gfx_pipeline, k_gfx_create_pipeline, (k_gfx_bytes vs, k_gfx_bytes fs, const k_gfx_pipeline_desc *desc)) \
    X(void, k_gfx_release_pipeline, (k_gfx_pipeline p)) \
    X(uint8_t, k_gfx_warm_pipeline, (k_gfx_pipeline p, const k_gfx_pass_desc *desc)) \
    X(k_gfx_compute_pipeline, k_gfx_create_compute_pipeline, (k_gfx_bytes cs)) \
    X(k_gfx_compute_pipeline, k_gfx_compute_from_bytecode, (k_gfx_bytes code, k_gfx_bytes entry, const k_gfx_bytecode_desc *desc)) \
    X(void, k_gfx_release_compute_pipeline, (k_gfx_compute_pipeline p)) \
    /* Render passes and drawing. */ \
    X(uint8_t, k_gfx_begin_pass, (const k_gfx_pass_desc *desc)) \
    X(void, k_gfx_end_pass, (void)) \
    X(void, k_gfx_bind_pipeline, (k_gfx_pipeline p)) \
    X(void, k_gfx_bind_vertex_buffer, (int64_t slot, k_gfx_buffer b, int64_t offset)) \
    X(void, k_gfx_bind_index_buffer, (k_gfx_buffer b, int64_t index_size, int64_t offset)) \
    X(void, k_gfx_bind_texture, (int64_t stage, int64_t slot, k_gfx_texture t, k_gfx_sampler s)) \
    X(void, k_gfx_bind_storage_texture, (int64_t stage, int64_t slot, k_gfx_texture t)) \
    X(void, k_gfx_bind_storage_buffer, (int64_t stage, int64_t slot, k_gfx_buffer b)) \
    X(void, k_gfx_push_uniforms, (int64_t stage, int64_t slot, k_gfx_bytes data)) \
    X(void, k_gfx_viewport, (float x, float y, float w, float h)) \
    X(void, k_gfx_scissor, (int64_t x, int64_t y, int64_t w, int64_t h)) \
    X(void, k_gfx_draw, (int64_t vertices, int64_t instances, int64_t first_vertex, int64_t first_instance)) \
    X(void, k_gfx_draw_indexed, (int64_t indices, int64_t instances, int64_t first_index, int64_t vertex_offset, int64_t first_instance)) \
    X(void, k_gfx_draw_indirect, (k_gfx_buffer b, int64_t offset, int64_t draw_count)) \
    X(void, k_gfx_draw_indexed_indirect, (k_gfx_buffer b, int64_t offset, int64_t draw_count)) \
    /* Compute. */ \
    X(uint8_t, k_gfx_begin_compute, (k_gfx_buffer_slice rw_buffers, k_gfx_texture_slice rw_textures)) \
    X(uint8_t, k_gfx_begin_compute_targets, (k_gfx_buffer_slice rw_buffers, k_gfx_compute_tex_target_slice rw_textures)) \
    X(void, k_gfx_end_compute, (void)) \
    X(void, k_gfx_bind_compute_pipeline, (k_gfx_compute_pipeline p)) \
    X(void, k_gfx_dispatch, (int64_t x, int64_t y, int64_t z)) \
    X(void, k_gfx_dispatch_indirect, (k_gfx_buffer b, int64_t offset))

#define K_GFX_PROTO(ret, name, params) ret name params;
K_GFX_API(K_GFX_PROTO)
#undef K_GFX_PROTO

/* The constants stdlib/gfx.k declares, with their K types; here they
   are K_GFX_<name>. Where the layer passes one straight through to SDL, it
   has SDL's value, which SDL keeps stable. */
#define K_GFX_CONSTANTS(X) \
    /* open() and open_headless() flags. */ \
    X(i32, WINDOW_RESIZABLE, 1) \
    X(i32, WINDOW_HIDDEN, 2) \
    X(i32, WINDOW_FULLSCREEN, 4) \
    X(i32, NO_VSYNC, 16) \
    X(i32, DEBUG, 32) \
    X(i32, WAIT_WHEN_IDLE, 256) \
    X(i32, WINDOW_ONLY, 64) \
    X(i32, HDR10, 128) \
    /* native_kind() on Linux. */ \
    X(i32, NATIVE_WAYLAND, 1) \
    X(i32, NATIVE_X11, 2) \
    /* System cursor shapes, SDL_SystemCursor. */ \
    X(i32, CURSOR_DEFAULT, 0) \
    X(i32, CURSOR_TEXT, 1) \
    X(i32, CURSOR_WAIT, 2) \
    X(i32, CURSOR_CROSSHAIR, 3) \
    X(i32, CURSOR_PROGRESS, 4) \
    X(i32, CURSOR_NWSE_RESIZE, 5) \
    X(i32, CURSOR_NESW_RESIZE, 6) \
    X(i32, CURSOR_EW_RESIZE, 7) \
    X(i32, CURSOR_NS_RESIZE, 8) \
    X(i32, CURSOR_MOVE, 9) \
    X(i32, CURSOR_NOT_ALLOWED, 10) \
    X(i32, CURSOR_POINTER, 11) \
    X(i32, CURSOR_NW_RESIZE, 12) \
    X(i32, CURSOR_N_RESIZE, 13) \
    X(i32, CURSOR_NE_RESIZE, 14) \
    X(i32, CURSOR_E_RESIZE, 15) \
    X(i32, CURSOR_SE_RESIZE, 16) \
    X(i32, CURSOR_S_RESIZE, 17) \
    X(i32, CURSOR_SW_RESIZE, 18) \
    X(i32, CURSOR_W_RESIZE, 19) \
    /* Shader stages. */ \
    X(i32, VERTEX, 0) \
    X(i32, FRAGMENT, 1) \
    X(i32, COMPUTE, 2) \
    /* Precompiled runtime shader bytecode formats. */ \
    X(i32, SHADER_FMT_SPIRV, 1) \
    X(i32, SHADER_FMT_DXBC, 2) \
    X(i32, SHADER_FMT_DXIL, 4) \
    X(i32, SHADER_FMT_MSL, 8) \
    X(i32, ARTIFACT_MAGIC, 843597139) \
    X(i32, ARTIFACT_VERSION, 2) \
    X(i32, ARTIFACT_V1_MAGIC, 826820179) \
    X(i32, ARTIFACT_V1_VERSION, 1) \
    X(i32, PSO_ARTIFACT_MAGIC, 844059728) \
    X(i32, PSO_ARTIFACT_VERSION, 2) \
    X(i32, PSO_ARTIFACT_V1_MAGIC, 827282256) \
    X(i32, PSO_ARTIFACT_V1_VERSION, 1) \
    X(i32, ARTIFACT_MANIFEST_MAGIC, 1296126534) \
    X(i32, ARTIFACT_MANIFEST_VERSION, 2) \
    X(i32, BACKEND_SDL_GPU, 0) \
    X(i32, BACKEND_METAL, 1) \
    X(i32, BACKEND_D3D12, 2) \
    X(i32, BACKEND_VULKAN, 3) \
    X(i32, QUEUE_GRAPHICS, 0) \
    X(i32, QUEUE_COMPUTE, 1) \
    X(i32, QUEUE_COPY, 2) \
    X(i32, RHI_UNSUPPORTED, -1) \
    X(i32, RHI_INVALID, -2) \
    X(i32, NATIVE_PASS_LIMIT, 32) \
    X(i32, NATIVE_PASS_RENDER, 1) \
    X(i32, NATIVE_PASS_COMPUTE, 2) \
    X(i32, NATIVE_OP_QUEUE_SUBMIT, 1) \
    X(i32, NATIVE_OP_FENCE_WAIT, 2) \
    X(i32, NATIVE_OP_HEAP_ALIAS, 3) \
    X(i32, NATIVE_OP_BINDLESS_TABLE, 4) \
    X(i32, NATIVE_OP_COMMAND_BUFFER, 5) \
    X(i32, NATIVE_OP_RENDER_ENCODER, 6) \
    X(i32, NATIVE_OP_COMPUTE_ENCODER, 7) \
    X(i32, NATIVE_OP_RESOURCE_OWNERSHIP, 8) \
    X(i32, NATIVE_OP_SWAPCHAIN, 9) \
    X(i32, NATIVE_OP_INDEXED_DRAW, 10) \
    X(i32, NATIVE_OP_TEXTURE_UPLOAD, 11) \
    X(i32, NATIVE_OP_POST_PROCESS, 12) \
    X(i32, NATIVE_OP_TEXTURE_ARRAY, 13) \
    X(i32, NATIVE_OP_DEPTH_ATTACHMENT, 14) \
    X(i32, NATIVE_OP_TEXTURE_ARRAY_IMAGE, 15) \
    X(i32, NATIVE_OP_SAMPLER, 16) \
    X(i32, NATIVE_OP_DESCRIPTOR_TABLE, 17) \
    X(i32, NATIVE_FAILURE_NONE, 0) \
    X(i32, NATIVE_FAILURE_INVALID, 1) \
    X(i32, NATIVE_FAILURE_DEVICE_LOST, 2) \
    X(i32, NATIVE_FAILURE_SUBMIT, 3) \
    X(i32, NATIVE_FAILURE_FENCE_TIMEOUT, 4) \
    X(i32, NATIVE_FAILURE_HEAP_ALLOC, 5) \
    X(i32, NATIVE_FAILURE_OWNER_CONFLICT, 6) \
    X(i32, NATIVE_FAILURE_ENCODER_CONFLICT, 7) \
    X(i32, NATIVE_FAILURE_RESOURCE_IN_USE, 8) \
    X(i32, NATIVE_FAILURE_SWAPCHAIN, 9) \
    X(i32, NATIVE_RESOURCE_INFO_WIDTH, 1) \
    X(i32, NATIVE_RESOURCE_INFO_HEIGHT, 2) \
    X(i32, NATIVE_RESOURCE_INFO_MIPS, 3) \
    X(i32, NATIVE_RESOURCE_INFO_SRGB, 4) \
    X(i32, NATIVE_RESOURCE_BUFFER, 1) \
    X(i32, NATIVE_RESOURCE_TEXTURE, 2) \
    X(i32, NATIVE_RESOURCE_INDEX_BUFFER, 3) \
    X(i32, NATIVE_RESOURCE_MATERIAL_BUFFER, 4) \
    X(i32, NATIVE_RESOURCE_DEPTH_TEXTURE, 5) \
    X(i32, NATIVE_RESOURCE_TEXTURE_ARRAY, 6) \
    X(i32, NATIVE_PIPELINE_TRIANGLE, 1) \
    X(i32, NATIVE_PIPELINE_COMPUTE_NOOP, 2) \
    X(i32, NATIVE_PIPELINE_MESH_TEXTURED, 3) \
    X(i32, NATIVE_PIPELINE_INTERLEAVE, 5) \
    X(i32, NATIVE_PIPELINE_POST, 4) \
    /* Buffer usage, SDL_GPUBufferUsageFlags. */ \
    X(i32, BUFFER_VERTEX, 1) \
    X(i32, BUFFER_INDEX, 2) \
    X(i32, BUFFER_INDIRECT, 4) \
    X(i32, BUFFER_STORAGE, 8) \
    X(i32, BUFFER_COMPUTE_READ, 16) \
    X(i32, BUFFER_COMPUTE_WRITE, 32) \
    /* Texture kinds, SDL_GPUTextureType. */ \
    X(i32, TEXTURE_2D, 0) \
    X(i32, TEXTURE_2D_ARRAY, 1) \
    X(i32, TEXTURE_3D, 2) \
    X(i32, TEXTURE_CUBE, 3) \
    /* Texture usage, SDL_GPUTextureUsageFlags. */ \
    X(i32, SAMPLED, 1) \
    X(i32, COLOR_TARGET, 2) \
    X(i32, DEPTH_TARGET, 4) \
    X(i32, STORAGE_READ, 8) \
    X(i32, COMPUTE_READ, 16) \
    X(i32, COMPUTE_WRITE, 32) \
    X(i32, COMPUTE_READ_WRITE, 64) \
    /* Texture formats. DEPTH is the best supported of DEPTH32F and DEPTH24. */ \
    X(i32, RGBA8, 1) \
    X(i32, BGRA8, 2) \
    X(i32, RGBA8_SRGB, 3) \
    X(i32, R8, 4) \
    X(i32, RG8, 5) \
    X(i32, RGBA16F, 6) \
    X(i32, RGBA32F, 7) \
    X(i32, R16F, 8) \
    X(i32, RG16F, 9) \
    X(i32, R32F, 10) \
    X(i32, RG32F, 11) \
    X(i32, R32UI, 12) \
    X(i32, RGBA8UI, 13) \
    X(i32, RGB10A2, 14) \
    X(i32, RG11B10F, 15) \
    X(i32, DEPTH16, 16) \
    X(i32, DEPTH24, 17) \
    X(i32, DEPTH32F, 18) \
    X(i32, DEPTH24_STENCIL8, 19) \
    X(i32, DEPTH, 20) \
    /* Block-compressed texture formats. */ \
    X(i32, BC1, 21) \
    X(i32, BC3, 22) \
    X(i32, BC7, 23) \
    X(i32, ASTC_4x4, 24) \
    X(i32, ASTC_5x5, 25) \
    X(i32, ASTC_6x6, 26) \
    X(i32, ASTC_8x8, 27) \
    /* Samplers: SDL_GPUFilter, SDL_GPUSamplerAddressMode, SDL_GPUCompareOp. */ \
    X(i32, NEAREST, 0) \
    X(i32, LINEAR, 1) \
    X(i32, REPEAT, 0) \
    X(i32, MIRROR, 1) \
    X(i32, CLAMP, 2) \
    X(i32, COMPARE_NEVER, 1) \
    X(i32, COMPARE_LESS, 2) \
    X(i32, COMPARE_EQUAL, 3) \
    X(i32, COMPARE_LESS_EQUAL, 4) \
    X(i32, COMPARE_GREATER, 5) \
    X(i32, COMPARE_NOT_EQUAL, 6) \
    X(i32, COMPARE_GREATER_EQUAL, 7) \
    X(i32, COMPARE_ALWAYS, 8) \
    /* Pipelines: SDL_GPUPrimitiveType, SDL_GPUCullMode, then blend modes. */ \
    X(i32, TRIANGLES, 0) \
    X(i32, TRIANGLE_STRIP, 1) \
    X(i32, LINES, 2) \
    X(i32, LINE_STRIP, 3) \
    X(i32, POINTS, 4) \
    X(i32, CULL_NONE, 0) \
    X(i32, CULL_FRONT, 1) \
    X(i32, CULL_BACK, 2) \
    X(i32, BLEND_NONE, 0) \
    X(i32, BLEND_ALPHA, 1) \
    X(i32, BLEND_ADD, 2) \
    X(i32, BLEND_PREMULTIPLIED, 3) \
    X(i32, BLEND_MULTIPLY, 4) \
    /* Vertex attribute formats, for PipelineDesc.formats. */ \
    X(u8, VERTEX_FLOAT, 1) \
    X(u8, VERTEX_FLOAT2, 2) \
    X(u8, VERTEX_FLOAT3, 3) \
    X(u8, VERTEX_FLOAT4, 4) \
    X(u8, VERTEX_INT, 5) \
    X(u8, VERTEX_INT2, 6) \
    X(u8, VERTEX_INT3, 7) \
    X(u8, VERTEX_INT4, 8) \
    X(u8, VERTEX_UINT, 9) \
    X(u8, VERTEX_UINT2, 10) \
    X(u8, VERTEX_UINT3, 11) \
    X(u8, VERTEX_UINT4, 12) \
    X(u8, VERTEX_UBYTE4_NORM, 13) \
    X(u8, VERTEX_BYTE4_NORM, 14) \
    X(u8, VERTEX_UBYTE4, 15) \
    X(u8, VERTEX_SHORT2, 16) \
    X(u8, VERTEX_SHORT4, 17) \
    X(u8, VERTEX_USHORT2_NORM, 18) \
    X(u8, VERTEX_USHORT4_NORM, 19) \
    X(u8, VERTEX_HALF2, 20) \
    X(u8, VERTEX_HALF4, 21) \
    /* load_texture() flags. */ \
    X(i32, LOAD_MIPS, 1) \
    X(i32, LOAD_SRGB, 2) \
    /* Mouse buttons. */ \
    X(i32, MOUSE_LEFT, 1) \
    X(i32, MOUSE_MIDDLE, 2) \
    X(i32, MOUSE_RIGHT, 3) \
    X(i32, MOUSE_X1, 4) \
    X(i32, MOUSE_X2, 5) \
    /* Input events, and the modifier keys held with a key. */ \
    X(i32, EVENT_KEY, 1) \
    X(i32, EVENT_TEXT, 2) \
    X(i32, EVENT_MOUSE_MOTION, 3) \
    X(i32, EVENT_MOUSE_BUTTON, 4) \
    X(i32, EVENT_MOUSE_WHEEL, 5) \
    X(i32, EVENT_FOCUS_GAINED, 6) \
    X(i32, EVENT_FOCUS_LOST, 7) \
    X(i32, MOD_SHIFT, 1) \
    X(i32, MOD_CTRL, 2) \
    X(i32, MOD_ALT, 4) \
    X(i32, MOD_GUI, 8)

#define K_GFX_ENUM(type, name, value) K_GFX_##name = value,
enum { K_GFX_CONSTANTS(K_GFX_ENUM) };
#undef K_GFX_ENUM

#ifdef __cplusplus
}
#endif

#endif

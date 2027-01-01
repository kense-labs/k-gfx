// Adapted for K.
/* Shared by the gfx layer's own C files in src/gfx/, never by a program. The
   layer keeps one device, one optional window and one command buffer being
   recorded; everything is main-thread only, as SDL_GPU and windowing are. */

#ifndef K_GFX_INTERNAL_H
#define K_GFX_INTERNAL_H

#include <SDL3/SDL.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "gfx_api.h"
#include "gfx_blob.h"
#ifdef SDL_PLATFORM_APPLE
#include "gfx_native_metal.h"
#endif
#ifdef _WIN32
#include "gfx_native_d3d12.h"
/* The native facade has one operation table.  These aliases keep the facade
   identical across backends while the Windows implementation remains a
   separate translation unit with its own resource ownership. */
#define gfx_metal_init gfx_d3d12_init
#define gfx_metal_shutdown gfx_d3d12_shutdown
#define gfx_metal_active gfx_d3d12_active
#define gfx_metal_command_active gfx_d3d12_command_active
#define gfx_metal_next_serial gfx_d3d12_next_serial
#define gfx_metal_attach_layer gfx_d3d12_attach_layer
#define gfx_metal_swapchain_available gfx_d3d12_swapchain_available
#define gfx_metal_swapchain_acquire gfx_d3d12_swapchain_acquire
#define gfx_metal_swapchain_present gfx_d3d12_swapchain_present
#define gfx_metal_recover gfx_d3d12_recover
#define gfx_metal_supports gfx_d3d12_supports
#define gfx_metal_queue_submit gfx_d3d12_queue_submit
#define gfx_metal_fence_wait gfx_d3d12_fence_wait
#define gfx_metal_heap_create gfx_d3d12_heap_create
#define gfx_metal_heap_release gfx_d3d12_heap_release
#define gfx_metal_descriptor_table_create gfx_d3d12_descriptor_table_create
#define gfx_metal_descriptor_table_release gfx_d3d12_descriptor_table_release
#define gfx_metal_command_begin gfx_d3d12_command_begin
#define gfx_metal_render_encoder_begin gfx_d3d12_render_encoder_begin
#define gfx_metal_render_encoder_begin_depth gfx_d3d12_render_encoder_begin_depth
#define gfx_metal_compute_encoder_begin gfx_d3d12_compute_encoder_begin
#define gfx_metal_encoder_end gfx_d3d12_encoder_end
#define gfx_metal_command_end gfx_d3d12_command_end
#define gfx_metal_command_abort gfx_d3d12_command_abort
#define gfx_metal_owner_acquire gfx_d3d12_owner_acquire
#define gfx_metal_owner_release gfx_d3d12_owner_release
#define gfx_metal_resource_create gfx_d3d12_resource_create
#define gfx_metal_texture_create gfx_d3d12_texture_create
#define gfx_metal_texture_array_create gfx_d3d12_texture_array_create
#define gfx_metal_texture_array_create_ex gfx_d3d12_texture_array_create_ex
#define gfx_metal_texture_array_create_image gfx_d3d12_texture_array_create_image
#define gfx_metal_depth_create gfx_d3d12_depth_create
#define gfx_metal_resource_upload gfx_d3d12_resource_upload
#define gfx_metal_texture_upload gfx_d3d12_texture_upload
#define gfx_metal_texture_array_upload gfx_d3d12_texture_array_upload
#define gfx_metal_texture_array_upload_image gfx_d3d12_texture_array_upload_image
#define gfx_metal_texture_array_upload_image_ex gfx_d3d12_texture_array_upload_image_ex
#define gfx_metal_resource_info gfx_d3d12_resource_info
#define gfx_metal_resource_use gfx_d3d12_resource_use
#define gfx_metal_resource_release gfx_d3d12_resource_release
#define gfx_metal_sampler_create gfx_d3d12_sampler_create
#define gfx_metal_sampler_release gfx_d3d12_sampler_release
#define gfx_metal_pipeline_create gfx_d3d12_pipeline_create
#define gfx_metal_pipeline_release gfx_d3d12_pipeline_release
#define gfx_metal_draw gfx_d3d12_draw
#define gfx_metal_draw_range gfx_d3d12_draw_range
#define gfx_metal_draw_indexed gfx_d3d12_draw_indexed
#define gfx_metal_draw_indexed_textures gfx_d3d12_draw_indexed_textures
#define gfx_metal_draw_post gfx_d3d12_draw_post
#define gfx_metal_dispatch gfx_d3d12_dispatch
#define gfx_metal_failure_code gfx_d3d12_failure_code
#define gfx_metal_failure_count gfx_d3d12_failure_count
#define gfx_metal_failure_clear gfx_d3d12_failure_clear
#define gfx_metal_record_failure gfx_d3d12_record_failure
#endif

#ifdef K_COVERAGE_BUILD
int gfx_cov_fi(const char *tag);
#else
#define gfx_cov_fi(tag) 0
#endif

/* --- handles ---------------------------------------------------------------
   A table of slots of one kind. A handle is (generation << 20) | index; a
   slot's generation moves on when it is freed, so an old handle to it no
   longer matches. */

#define GFX_INDEX_BITS 20
#define GFX_INDEX_MASK ((1u << GFX_INDEX_BITS) - 1)

typedef struct {
    const char *what;           /* for messages: "buffer", "texture", ... */
    unsigned char *items;
    uint16_t *gens;
    uint8_t *live;
    uint32_t *freelist;
    uint32_t count, cap, nfree, item_size;
} gfx_table;

void *gfx_table_add(gfx_table *t, uint32_t *id);   /* zeroed */
void *gfx_table_find(gfx_table *t, uint32_t id);   /* NULL for 0 or a stale id */
void *gfx_table_get(gfx_table *t, uint32_t id);    /* as find, a misuse if NULL */
void gfx_table_remove(gfx_table *t, uint32_t id);
/* Calls f on every live item, for teardown. */
void gfx_table_each(gfx_table *t, void (*f)(void *item));
void gfx_table_clear(gfx_table *t);

/* --- resources ------------------------------------------------------------ */

typedef struct {
    SDL_GPUBuffer *buf;
    uint32_t size, usage;
} gfx_buffer_slot;

typedef struct {
    SDL_GPUTexture *tex;
    k_gfx_texture_desc desc;   /* as created: mips resolved, formats K's */
    SDL_GPUTextureFormat format;
    uint32_t usage;             /* SDL usage flags */
    int64_t byte_size;          /* estimated VRAM allocation in bytes */
    bool discarded;             /* multisampled, and a resolving pass dropped its samples */
} gfx_texture_slot;

typedef struct {
    SDL_GPUSampler *smp;
} gfx_sampler_slot;

/* What a shader blob says about its stage (src/gfx/gfx_blob.h). */
typedef struct {
    uint8_t stage;
    uint16_t num_samplers, num_storage_textures_ro, num_storage_textures_rw;
    uint16_t num_storage_buffers_ro, num_storage_buffers_rw, num_uniform_buffers;
    uint32_t uniform_sizes[4];
    uint32_t local_size[3];
    int num_inputs;
    k_gfx_blob_input inputs[16];
} gfx_shader_info;

/* A compiled SDL shader, shared by every pipeline made from the same blob
   and kept until close(). */
typedef struct {
    uint64_t hash;
    uint32_t size;
    SDL_GPUShader *shader;
    gfx_shader_info info;
} gfx_shader;

/* A pipeline is created for the targets of the pass it is used in, which
   its description does not name: one variant per combination seen. */
typedef struct {
    int ncolor;
    SDL_GPUTextureFormat color[4], depth;
    bool has_depth;
    SDL_GPUSampleCount samples;
} gfx_targets;

typedef struct {
    gfx_targets targets;
    gfx_texture_slot *color[4], *resolve[4], *depth;
    uint32_t width, height;
    bool resolving;
} gfx_pass_layout;

bool gfx_describe_pass(const k_gfx_pass_desc *d, gfx_pass_layout *layout, bool warm);

typedef struct {
    gfx_targets targets;
    SDL_GPUGraphicsPipeline *p;
    bool warmed;
} gfx_variant;

#define GFX_MAX_VARIANTS 16

typedef struct {
    gfx_shader *vs, *fs;
    k_gfx_pipeline_desc desc;
    SDL_GPUVertexAttribute attrs[16];
    int nattrs;
    SDL_GPUVertexBufferDescription vbufs[2];
    int nvbufs;
    uint32_t vbuf_mask;         /* which vertex buffer slots a draw needs */
    gfx_variant variants[GFX_MAX_VARIANTS];
    int nvariants;
    k_gfx_pipeline_stats stats;
} gfx_pipeline_slot;

typedef struct {
    SDL_GPUComputePipeline *p;
    gfx_shader_info info;
} gfx_compute_slot;

/* --- the one state -------------------------------------------------------- */

enum { GFX_STAGES = 3 };

typedef struct {
    SDL_GPUDevice *dev;
    SDL_Window *window;
    bool video_inited;
    bool gamepad_inited;
    /* WINDOW_ONLY: open with a window and no device; another renderer draws
       into the native window (native), and says when it presented. */
    bool window_only;
    void *native;
    void *native_display;               /* Linux: the wl_display or X11 Display* of native */
    int native_kind;                    /* Linux: K_GFX_NATIVE_WAYLAND or K_GFX_NATIVE_X11 */
    SDL_MetalView metal_view;
    bool presented;
    SDL_GPUShaderFormat format;         /* what shaders are handed over as */
    int64_t flags;

    /* The screen: what a frame draws into, blitted to the window when it
       ends. Its handles stay the same when a resize replaces the textures. */
    k_gfx_texture screen, screen_depth;
    int width, height;

    /* Recording. Uploads and readbacks use command buffers of their own. */
    SDL_GPUCommandBuffer *cmd;
    SDL_GPURenderPass *pass;
    SDL_GPUComputePass *cpass;
    SDL_GPUCopyPass *copy_pass;
    bool copy_batch_active;
    bool hdr10;
    int64_t copy_passes;
    int64_t vram_bytes;
    gfx_targets targets;                /* of the render pass */
    /* Slot arrays can grow during a pass. Retain generation-checked IDs. */
    k_gfx_pipeline pipeline;
    k_gfx_compute_pipeline compute;
    /* Bound slots, by stage, since the pass began; checked at a draw. */
    uint32_t samplers_bound[GFX_STAGES], textures_bound[GFX_STAGES], buffers_bound[GFX_STAGES];
    uint32_t vbufs_bound;
    bool index_bound;
    int compute_rw_textures, compute_rw_buffers;
    /* Uniform slots pushed, by stage, in this command buffer. */
    uint32_t uniforms_pushed[GFX_STAGES];

    /* Input: held state plus every transition seen in this frame. A tap
       between frames sets both pressed and released, even though it ends released. */
    bool quit;
    bool defer_close, close_requested;
    uint8_t keys[SDL_SCANCODE_COUNT];
    uint8_t pressed_keys[SDL_SCANCODE_COUNT], released_keys[SDL_SCANCODE_COUNT];
    uint32_t buttons, pressed_buttons, released_buttons;
    float mouse_x, mouse_y, mouse_dx, mouse_dy, wheel;
    bool mouse_in;                      /* over the window, as SDL's mouse focus says */
    bool focused;                       /* keyboard focus; true initially headless */
    bool mouse_relative;                /* explicitly released on focus loss */
    SDL_Cursor *cursors[SDL_SYSTEM_CURSOR_COUNT];
    bool cursor_visible;                /* preference outside relative mouse mode */
    uint8_t button_clicks[32];           /* click count to preserve on focus-loss releases */
    /* The window's size in its own coordinates, which SDL gives the mouse
       in, and in pixels: a high-density display has more of the second. */
    int window_w, window_h, window_pw, window_ph;
    /* Gamepads, by slot: opened as SDL reports them, a slot freed when its
       pad goes away. Buttons are held state plus this frame's edges, like
       the keys. */
    struct {
        SDL_Gamepad *pad;
        SDL_JoystickID id;
        uint32_t buttons, pressed, released;
    } gamepads[K_GFX_MAX_GAMEPADS];
    int64_t gamepad_changes;            /* connects plus disconnects since open */
    /* This frame's events in order, for k_gfx_events. */
    k_gfx_event *events;
    int64_t nevents, events_cap;
    /* Text injected and not yet seen: a user event of type inject_event
       carries its index, so it comes in order with injected keys. */
    char **injected;
    int ninjected, injected_cap;
    uint32_t inject_event;
    /* The clipboard without a window: no one else is at it. */
    char *clipboard;
    /* Active IME composition (preedit) text from SDL_EVENT_TEXT_EDITING. */
    char ime_text[256];
    int64_t ime_len;

    uint64_t start_ns, last_ns;
    double delta;
    int64_t frames;
    k_gfx_frame_stats cur_stats, last_stats;
    /* WAIT_WHEN_IDLE: frame() presents only after GPU work since the last one,
       or while expose counts down (the window was exposed, restored or resized,
       or a drawn frame got no image); otherwise it waits for an event. While
       a drawn frame is unshown, each wakeup from the wait tries again. */
    bool gpu_work;
    int expose;
    bool unshown;
    bool lost;                          /* an SDL call failed with DEVICE_LOST */

    char error[1024];
    int64_t misuse;

    gfx_table buffers, textures, samplers, pipelines, computes;
    gfx_shader **shaders;
    int nshaders, shaders_cap;

    /* D3DCompile (d3dcompiler_47.dll) for DXBC, and DXC (dxcompiler.dll) for SM 6.x DXIL. */
    void *d3dcompiler;
    void *d3dcompile;
    void *dxcompiler_dll;
    void *dxc_create_instance;
} gfx_state;

extern gfx_state gfx;

/* --- errors --------------------------------------------------------------- */

/* Something outside the program's control failed: the reason is kept for
   k_gfx_error. Returns false, for `return gfx_fail(...)`. */
bool gfx_fail(const char *fmt, ...);
/* The program used the API wrongly: kept, counted and printed, and the
   K side aborts on it at the next frame. Returns false. */
bool gfx_misuse(const char *fmt, ...);
/* A copy of SDL's reason for the failure of `what`. */
bool gfx_sdl_fail(const char *what);

/* True inside open() .. close() with a device; a misuse to call `what`
   otherwise. */
bool gfx_need_device(const char *what);
/* The same, but WINDOW_ONLY passes too. */
bool gfx_need_open(const char *what);

/* --- shared helpers ------------------------------------------------------- */

/* The command buffer being recorded, acquired on first use. */
SDL_GPUCommandBuffer *gfx_cmd(void);
/* Submits what has been recorded, if anything, without waiting. */
bool gfx_submit(void);
/* Submits what has been recorded and waits until the GPU has done it all. */
bool gfx_finish(void);
void gfx_staging_retire(void);
void gfx_staging_close(void);
void gfx_end_copy_batch_internal(void);

/* The K format constants, mapped. */
bool gfx_texture_format(int32_t format, SDL_GPUTextureFormat *out);
const char *gfx_stage_name(int64_t stage);

gfx_texture_slot *gfx_texture_slot_of(k_gfx_texture t);
gfx_buffer_slot *gfx_buffer_slot_of(k_gfx_buffer b);
bool gfx_create_screen(int w, int h);

/* Whether HLSL can be turned into DXBC (FXC) or SM 6.0+ DXIL (DXC). */
bool gfx_have_dxbc(void);
bool gfx_have_dxil(void);
/* The SDL pipeline for drawing `p` into targets `t`, created on first use. */
SDL_GPUGraphicsPipeline *gfx_pipeline_for(gfx_pipeline_slot *p, const gfx_targets *t, bool warm);

/* Reads a blob's header and reflection; a misuse if it is not one. */
bool gfx_read_blob(k_gfx_bytes blob, k_gfx_blob_header *h, gfx_shader_info *info);
/* The SDL shader for a graphics stage's blob, created once per blob. */
gfx_shader *gfx_get_shader(k_gfx_bytes blob, int stage);
/* The shader code for the device's format: SPIR-V words, MSL text or DXBC. */
bool gfx_shader_code(k_gfx_bytes blob, const k_gfx_blob_header *h, void **code, size_t *size,
                     const char **entry);

void gfx_release_resources(void);
void gfx_release_pipelines(void);

#endif

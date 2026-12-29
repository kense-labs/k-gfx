/* Native Direct3D 12 operations used by the C gfx device facade. */

#ifndef K_GFX_NATIVE_D3D12_H
#define K_GFX_NATIVE_D3D12_H

#include <stdint.h>

#include "gfx_api.h"

#ifdef __cplusplus
extern "C" {
#endif

int gfx_d3d12_init(void);
void gfx_d3d12_shutdown(void);
int gfx_d3d12_active(void);
int gfx_d3d12_command_active(void);
int32_t gfx_d3d12_pass_profile_begin(int64_t wait, int64_t signal, int64_t owner);
int32_t gfx_d3d12_get_gpu_pass(int64_t serial, int64_t owner, int32_t index, k_gfx_native_gpu_pass *out);
int32_t gfx_d3d12_profiled_begin(int64_t wait, int64_t signal, int64_t owner);
int32_t gfx_d3d12_get_gpu_sample(int64_t serial, int64_t owner, k_gfx_native_gpu_sample *out);
int64_t gfx_d3d12_next_serial(void);
int gfx_d3d12_attach_layer(void *hwnd, int32_t width, int32_t height);
int gfx_d3d12_swapchain_available(void);
int gfx_d3d12_resize_ready(int64_t owner);
uint32_t gfx_d3d12_swapchain_acquire(int32_t width, int32_t height, int64_t owner);
uint8_t gfx_d3d12_swapchain_present(uint32_t resource, int64_t owner);
uint8_t gfx_d3d12_swapchain_present_capture(uint32_t resource, int64_t owner);
uint8_t gfx_d3d12_recover(int32_t width, int32_t height);
int gfx_d3d12_supports(int32_t operation);
int gfx_d3d12_queue_submit(int32_t queue, int64_t wait_serial, int64_t signal_serial);
int gfx_d3d12_fence_wait(int32_t queue, int64_t serial);
uint32_t gfx_d3d12_heap_create(int64_t size, int64_t alignment);
uint8_t gfx_d3d12_heap_release(uint32_t heap);
uint32_t gfx_d3d12_descriptor_table_create(int32_t capacity);
uint8_t gfx_d3d12_descriptor_table_release(uint32_t table);
int32_t gfx_d3d12_command_begin(int32_t queue, int64_t wait_serial,
                                int64_t signal_serial, int64_t owner);
int32_t gfx_d3d12_render_encoder_begin(uint32_t resource, int64_t owner);
int32_t gfx_d3d12_render_encoder_begin_depth(uint32_t color, uint32_t depth, int64_t owner);
int32_t gfx_d3d12_compute_encoder_begin(int64_t owner);
int32_t gfx_d3d12_encoder_end(void);
int32_t gfx_d3d12_command_end(void);
void gfx_d3d12_command_abort(void);
int32_t gfx_d3d12_owner_acquire(int64_t owner);
int32_t gfx_d3d12_owner_release(int64_t owner);
uint32_t gfx_d3d12_resource_create(int32_t kind, int64_t size, int64_t owner);
uint32_t gfx_d3d12_texture_create(int32_t width, int32_t height, int64_t owner);
uint32_t gfx_d3d12_texture_array_create(int32_t width, int32_t height, int32_t layers, int64_t owner);
uint32_t gfx_d3d12_texture_array_create_ex(int32_t width, int32_t height, int32_t layers,
                                           int32_t mips, int32_t srgb, int64_t owner);
uint32_t gfx_d3d12_texture_array_create_image(k_gfx_bytes data, int32_t layers,
                                              int32_t mips, int32_t srgb, int64_t owner);
uint32_t gfx_d3d12_depth_create(int32_t width, int32_t height, int64_t owner);
int32_t gfx_d3d12_resource_readback(uint32_t resource, k_gfx_bytes data, int64_t owner);
int32_t gfx_d3d12_resource_upload(uint32_t resource, int64_t offset, k_gfx_bytes data, int64_t owner);
int32_t gfx_d3d12_texture_upload(uint32_t resource, k_gfx_bytes data, int64_t owner);
int32_t gfx_d3d12_texture_array_upload(uint32_t resource, int32_t layer, k_gfx_bytes data, int64_t owner);
int32_t gfx_d3d12_texture_array_upload_image(uint32_t resource, int32_t layer, k_gfx_bytes data, int64_t owner);
int32_t gfx_d3d12_texture_array_upload_image_ex(uint32_t resource, int32_t layer,
                                                k_gfx_bytes data, int32_t generate_mips,
                                                int64_t owner);
int32_t gfx_d3d12_resource_info(uint32_t resource, int32_t field);
int32_t gfx_d3d12_resource_use(uint32_t resource, int64_t owner);
uint8_t gfx_d3d12_resource_release(uint32_t resource, int64_t owner);
uint32_t gfx_d3d12_sampler_create(int32_t min_filter, int32_t mag_filter,
                                  int32_t mip_filter, int32_t wrap_u, int32_t wrap_v,
                                  float max_anisotropy, int64_t owner);
uint8_t gfx_d3d12_sampler_release(uint32_t sampler, int64_t owner);
uint32_t gfx_d3d12_pipeline_create(int32_t kind, int64_t owner);
uint8_t gfx_d3d12_pipeline_release(uint32_t pipeline, int64_t owner);
int32_t gfx_d3d12_draw(uint32_t pipeline, uint32_t vertex_buffer, int32_t vertex_count,
                       int32_t instance_count, int64_t owner);
int32_t gfx_d3d12_draw_range(uint32_t pipeline, uint32_t vertex_buffer, int32_t vertex_offset,
                             int32_t vertex_count, int32_t instance_count, int64_t owner);
int32_t gfx_d3d12_draw_indexed(uint32_t pipeline, uint32_t vertex_buffer, uint32_t index_buffer,
                               int32_t index_offset, int32_t index_count, uint32_t texture,
                               uint32_t material, int32_t material_slot, int64_t owner);
int32_t gfx_d3d12_draw_indexed_textures(uint32_t pipeline, uint32_t vertex_buffer,
                                        uint32_t index_buffer, int32_t index_offset,
                                        int32_t index_count, uint32_t srgb_texture,
                                        uint32_t linear_texture, uint32_t material,
                                        uint32_t sampler, int32_t material_slot,
                                        int64_t owner);
int32_t gfx_d3d12_draw_post(uint32_t pipeline, uint32_t texture, uint32_t material, int64_t owner);
int32_t gfx_d3d12_dispatch(uint32_t pipeline, int32_t x, int32_t y, int32_t z, int64_t owner);
int32_t gfx_d3d12_failure_code(void);
int64_t gfx_d3d12_failure_count(void);
void gfx_d3d12_failure_clear(void);
void gfx_d3d12_record_failure(int32_t code);

#ifdef __cplusplus
}
#endif

#endif

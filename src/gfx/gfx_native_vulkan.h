#ifndef K_GFX_NATIVE_VULKAN_H
#define K_GFX_NATIVE_VULKAN_H
#include "gfx_api.h"

int gfx_vk_init(void);
void gfx_vk_shutdown(void);
int gfx_vk_active(void);
int gfx_vk_async(void);
int gfx_vk_supports(int op);
int64_t gfx_vk_next_serial(void);
int32_t gfx_vk_queue_submit(int queue, int64_t wait, int64_t signal);
int32_t gfx_vk_fence_wait(int queue, int64_t serial);
int32_t gfx_vk_owner_acquire(int64_t owner);
int32_t gfx_vk_owner_release(int64_t owner);
uint32_t gfx_vk_heap_create(int64_t size, int64_t alignment);
uint8_t gfx_vk_heap_release(uint32_t id);
uint32_t gfx_vk_descriptor_table_create(int capacity);
uint8_t gfx_vk_descriptor_table_release(uint32_t id);
uint32_t gfx_vk_resource_create(int kind, int64_t size, int64_t owner);
uint8_t gfx_vk_resource_release(uint32_t id, int64_t owner);
int32_t gfx_vk_resource_upload(uint32_t id, int64_t offset, k_gfx_bytes data, int64_t owner);
int32_t gfx_vk_resource_readback(uint32_t id, k_gfx_bytes data, int64_t owner);
int32_t gfx_vk_resource_use(uint32_t id, int64_t owner);
uint32_t gfx_vk_pipeline_create(int kind, int64_t owner);
uint8_t gfx_vk_pipeline_release(uint32_t id, int64_t owner);
int gfx_vk_command_active(void);
int32_t gfx_vk_command_begin(int queue, int64_t wait, int64_t signal, int64_t owner);
int32_t gfx_vk_compute_encoder_begin(int64_t owner);
int32_t gfx_vk_bind_interleave(uint32_t left, uint32_t right, uint32_t output, int64_t owner);
int32_t gfx_vk_dispatch(uint32_t pipeline, int x, int y, int z, int64_t owner);
int32_t gfx_vk_encoder_end(void);
int32_t gfx_vk_command_end(void);
void gfx_vk_command_abort(void);
uint8_t gfx_vk_recover(int width, int height);
int32_t gfx_vk_failure_code(void);
int64_t gfx_vk_failure_count(void);
void gfx_vk_failure_clear(void);
void gfx_vk_record_failure(int code);
#ifdef K_GFX_VULKAN_FRAME
int gfx_vk_init_window(void *window);
int32_t gfx_vk_render_encoder_begin(uint32_t resource, int64_t owner);
int32_t gfx_vk_render_encoder_begin_depth(uint32_t color, uint32_t depth, int64_t owner);
uint32_t gfx_vk_texture_create(int32_t width, int32_t height, int64_t owner);
uint32_t gfx_vk_texture_array_create(int32_t width, int32_t height, int32_t layers, int64_t owner);
uint32_t gfx_vk_texture_array_create_ex(int32_t width, int32_t height, int32_t layers, int32_t mips,
                                        int32_t srgb, int64_t owner);
uint32_t gfx_vk_texture_array_create_image(k_gfx_bytes data, int32_t layers, int32_t mips, int32_t srgb,
                                           int64_t owner);
uint32_t gfx_vk_depth_create(int32_t width, int32_t height, int64_t owner);
int32_t gfx_vk_texture_upload(uint32_t resource, k_gfx_bytes data, int64_t owner);
int32_t gfx_vk_texture_array_upload(uint32_t resource, int32_t layer, k_gfx_bytes data, int64_t owner);
int32_t gfx_vk_texture_array_upload_image(uint32_t resource, int32_t layer, k_gfx_bytes data, int64_t owner);
int32_t gfx_vk_texture_array_upload_image_ex(uint32_t resource, int32_t layer, k_gfx_bytes data,
                                             int32_t generate_mips, int64_t owner);
int32_t gfx_vk_resource_info(uint32_t resource, int32_t field);
uint32_t gfx_vk_sampler_create(int32_t min_filter, int32_t mag_filter, int32_t mip_filter, int32_t wrap_u,
                               int32_t wrap_v, float max_anisotropy, int64_t owner);
uint8_t gfx_vk_sampler_release(uint32_t sampler, int64_t owner);
int32_t gfx_vk_draw(uint32_t pipeline, uint32_t vertex_buffer, int32_t vertex_count, int32_t instance_count,
                    int64_t owner);
int32_t gfx_vk_draw_range(uint32_t pipeline, uint32_t vertex_buffer, int32_t vertex_offset,
                          int32_t vertex_count, int32_t instance_count, int64_t owner);
int32_t gfx_vk_indexed_draw(const k_gfx_native_indexed_draw_desc *draw);
int32_t gfx_vk_draw_post(uint32_t pipeline, uint32_t texture, uint32_t material, int64_t owner);
uint8_t gfx_vk_swapchain_available(void);
uint32_t gfx_vk_swapchain_acquire(int32_t width, int32_t height, int64_t owner);
uint8_t gfx_vk_swapchain_present(uint32_t resource, int64_t owner);
#endif
#endif

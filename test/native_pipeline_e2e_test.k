// Native Metal/D3D12 resource, pipeline, draw and dispatch E2E.
import std;
import gfx from "..";

fn main() {
    assert(gfx::open("K native pipeline E2E", 64, 64, gfx::WINDOW_ONLY | gfx::WINDOW_HIDDEN));
    defer gfx::close();
    let backend = gfx::backend_kind();
    let native = gfx::native_rhi_device(gfx::caps(), backend);
    if backend == gfx::BACKEND_VULKAN && !gfx::native_swapchain_available(native) {
        assert(gfx::native_operation_supported(gfx::NATIVE_OP_COMPUTE_ENCODER));
        assert(!gfx::native_swapchain_available(native));
        assert(!gfx::native_operation_supported(gfx::NATIVE_OP_RENDER_ENCODER));
        assert(gfx::native_swapchain_acquire(native, 64, 64, 1) == 0);
        return;
    }
    if !gfx::native_swapchain_available(native) {
        assert(backend == gfx::BACKEND_SDL_GPU);
        return;
    }

    let owner: i64 = 0x4B585F50495045;
    assert(gfx::native_owner_acquire(native, owner) == 1);
    let descriptor_table = if gfx::native_operation_supported(gfx::NATIVE_OP_DESCRIPTOR_TABLE) {
        let table = gfx::native_descriptor_table_create(native, 32);
        assert(table.id != 0);
        table
    } else { gfx::NativeDescriptorTable {} };
    let render_pipeline = gfx::native_pipeline_create(native, gfx::NATIVE_PIPELINE_TRIANGLE, owner);
    let compute_pipeline = gfx::native_pipeline_create(native, gfx::NATIVE_PIPELINE_COMPUTE_NOOP, owner);
    let mesh_pipeline = gfx::native_pipeline_create(native, gfx::NATIVE_PIPELINE_MESH_TEXTURED, owner);
    let post_pipeline = gfx::native_pipeline_create(native, gfx::NATIVE_PIPELINE_POST, owner);
    assert(render_pipeline != 0 && compute_pipeline != 0 && mesh_pipeline != 0 && post_pipeline != 0);
    let vertices: f32[48] = [
        -0.8, -0.8, 0.0, 1.0,  1.0, 0.1, 0.1, 1.0,
         0.8, -0.8, 0.0, 1.0,  0.1, 1.0, 0.1, 1.0,
         0.0,  0.8, 0.0, 1.0,  0.1, 0.4, 1.0, 1.0,
        -0.6, -0.6, 0.0, 1.0,  0.2, 0.2, 1.0, 1.0,
         0.6, -0.6, 0.0, 1.0,  0.2, 1.0, 1.0, 1.0,
         0.0,  0.6, 0.0, 1.0,  1.0, 0.2, 1.0, 1.0,
    ];
    let vertex_buffer = gfx::native_resource_create(native, gfx::NATIVE_RESOURCE_BUFFER,
                                                     bytes_of(vertices).len, owner);
    assert(vertex_buffer != 0);
    assert(gfx::native_resource_upload(native, vertex_buffer, 0, bytes_of(vertices), owner) == 1);
    let mesh_vertices: f32[36] = [
        -0.7, -0.7, 0.0, 1.0,  1.0, 0.5, 0.2, 1.0,  0.0, 0.0, 0.0, 0.0,
         0.7, -0.7, 0.0, 1.0,  0.2, 1.0, 0.5, 1.0,  1.0, 0.0, 0.0, 0.0,
         0.0,  0.7, 0.0, 1.0,  0.2, 0.5, 1.0, 1.0,  0.5, 1.0, 0.0, 0.0,
    ];
    let mesh_buffer = gfx::native_resource_create(native, gfx::NATIVE_RESOURCE_BUFFER,
                                                   bytes_of(mesh_vertices).len, owner);
    let index_data: u32[3] = [0, 1, 2];
    let index_buffer = gfx::native_resource_create(native, gfx::NATIVE_RESOURCE_INDEX_BUFFER,
                                                   bytes_of(index_data).len, owner);
    let material_data: f32[16] = [1.0, 1.0, 1.0, 1.0,  0.0, 0.0, 0.5, 0.0,
                                  1.0, 1.0, 1.0, 1.0,  -1.0, 0.0, 0.0, 0.0];
    let material_buffer = gfx::native_resource_create(native, gfx::NATIVE_RESOURCE_MATERIAL_BUFFER,
                                                      bytes_of(material_data).len, owner);
    let albedo = gfx::native_texture_array_create(native, 2, 2, 4, owner);
    let post_texture = gfx::native_texture_create(native, 2, 2, owner);
    assert(mesh_buffer != 0 && index_buffer != 0 && material_buffer != 0 && albedo != 0 && post_texture != 0);
    assert(gfx::native_resource_upload(native, mesh_buffer, 0, bytes_of(mesh_vertices), owner) == 1);
    assert(gfx::native_resource_upload(native, index_buffer, 0, bytes_of(index_data), owner) == 1);
    assert(gfx::native_resource_upload(native, material_buffer, 0, bytes_of(material_data), owner) == 1);
    let texels: u8[16] = [255, 255, 255, 255, 128, 160, 255, 255, 128, 160, 255, 255, 255, 255, 255, 255];
    assert(gfx::native_texture_array_upload(native, albedo, 0, texels[..], owner) == 1);
    assert(gfx::native_texture_array_upload(native, albedo, 1, texels[..], owner) == 1);
    assert(gfx::native_texture_array_upload(native, albedo, 4, texels[..], owner) != 1);
    assert(gfx::native_texture_array_upload(native, albedo, 0, texels[..5], owner) != 1);
    let png_payload: u8[70] = [137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82,
                               0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0, 31, 21, 196, 137,
                               0, 0, 0, 13, 73, 68, 65, 84, 120, 156, 99, 248, 175, 224,
                               240, 31, 0, 5, 224, 2, 95, 120, 149, 254, 100, 0, 0, 0, 0,
                               73, 69, 78, 68, 174, 66, 96, 130];
    let image_albedo = gfx::native_texture_array_create_image(native, png_payload[..], 4, 0, true, owner);
    assert(image_albedo != 0);
    assert(gfx::native_resource_info(native, image_albedo, gfx::NATIVE_RESOURCE_INFO_WIDTH) == 1);
    assert(gfx::native_resource_info(native, image_albedo, gfx::NATIVE_RESOURCE_INFO_HEIGHT) == 1);
    assert(gfx::native_resource_info(native, image_albedo, gfx::NATIVE_RESOURCE_INFO_MIPS) == 1);
    assert(gfx::native_resource_info(native, image_albedo, gfx::NATIVE_RESOURCE_INFO_SRGB) == 1);
    assert(gfx::native_texture_array_upload_image(native, image_albedo, 1, png_payload[..], owner) == 1);
    assert(gfx::native_texture_array_upload_image(native, image_albedo, 2, png_payload[..], owner) == 1);
    assert(gfx::native_texture_array_upload_image(native, image_albedo, 4, png_payload[..], owner) != 1);
    assert(gfx::native_texture_array_upload_image(native, image_albedo, 3, png_payload[..7], owner) != 1);
    let sampler_desc = gfx::SamplerDesc { min_filter: gfx::LINEAR, mag_filter: gfx::LINEAR,
                                           mip_filter: gfx::LINEAR, wrap_u: gfx::REPEAT,
                                           wrap_v: gfx::REPEAT, max_anisotropy: 4.0, .. };
    let native_sampler = gfx::native_sampler_create(native, sampler_desc, owner);
    assert(native_sampler != 0);
    assert(gfx::native_texture_upload(native, post_texture, texels[..], owner) == 1);

    let target = gfx::native_swapchain_acquire(native, 64, 64, owner);
    assert(target != 0);
    assert(gfx::native_command_begin(native, gfx::QUEUE_GRAPHICS, 0, 1, owner) == 1);
    // Illegal operations fail closed while the command owns the drawable.
    assert(gfx::native_draw(native, render_pipeline, vertex_buffer, 3, 1, owner) != 1);
    assert(gfx::native_resource_upload(native, target, 0, bytes_of(vertices), owner) != 1);
    assert(!gfx::native_resource_release(native, target, owner));
    assert(!gfx::native_pipeline_release(native, render_pipeline, owner));
    assert(gfx::native_render_encoder_begin(native, target, owner) == 1);
    assert(gfx::native_draw(native, render_pipeline, vertex_buffer, 3, 1, owner) == 1);
    assert(gfx::native_draw_range(native, render_pipeline, vertex_buffer, 3, 3, 1, owner) == 1);
    assert(gfx::native_draw_range(native, render_pipeline, vertex_buffer, -1, 3, 1, owner) != 1);
    assert(gfx::native_draw_range(native, render_pipeline, vertex_buffer, 4, 3, 1, owner) != 1);
    assert(gfx::native_draw_indexed(native, mesh_pipeline, mesh_buffer, index_buffer, 0, 3,
                                    albedo, material_buffer, 0, owner) == 1);
    assert(gfx::native_draw_indexed_textures(native, mesh_pipeline, mesh_buffer, index_buffer, 0, 3,
                                             albedo, image_albedo, material_buffer, native_sampler, 0, owner) == 1);
    if backend == gfx::BACKEND_D3D12 || backend == gfx::BACKEND_VULKAN {
        assert(!gfx::native_descriptor_table_release(native, descriptor_table));
        assert(gfx::native_draw_indexed_textures(native, mesh_pipeline, mesh_buffer, index_buffer, 0, 3,
            albedo, image_albedo, material_buffer, native_sampler, 1, owner) != 1);
        assert(gfx::native_draw_indexed_textures(native, mesh_pipeline, mesh_buffer, index_buffer, 0, 3,
            albedo, image_albedo, index_buffer, native_sampler, 0, owner) != 1);
        assert(gfx::native_draw_indexed_textures(native, mesh_pipeline, mesh_buffer, index_buffer, 0, 3,
            albedo, post_texture, material_buffer, native_sampler, 0, owner) != 1);
    }
    assert(!gfx::native_sampler_release(native, native_sampler, owner + 1));
    assert(!gfx::native_sampler_release(native, native_sampler, owner));
    assert(gfx::native_draw_indexed(native, mesh_pipeline, mesh_buffer, index_buffer, 0, 4,
                                    albedo, material_buffer, 0, owner) != 1);
    assert(gfx::native_draw_post(native, post_pipeline, post_texture, material_buffer, owner) == 1);
    assert(gfx::native_encoder_end(native) == 1);
    assert(gfx::native_swapchain_present(native, target, owner));
    assert(gfx::native_command_end(native) == 1);
    if backend == gfx::BACKEND_D3D12 || backend == gfx::BACKEND_VULKAN {
        assert(!gfx::native_descriptor_table_release(native, descriptor_table));
        assert(!gfx::native_resource_release(native, material_buffer, owner));
        assert(!gfx::native_sampler_release(native, native_sampler, owner));
    }
    assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 1) == 1);
    assert(gfx::native_resource_release(native, target, owner));

    assert(gfx::native_dispatch(native, compute_pipeline, 1, 1, 1, owner) != 1);
    assert(gfx::native_command_begin(native, gfx::QUEUE_GRAPHICS, 1, 2, owner) == 1);
    assert(gfx::native_compute_encoder_begin(native, owner) == 1);
    assert(gfx::native_dispatch(native, compute_pipeline, 2, 2, 1, owner) == 1);
    assert(gfx::native_encoder_end(native) == 1);
    assert(gfx::native_command_end(native) == 1);
    assert(gfx::native_fence_wait(native, gfx::QUEUE_GRAPHICS, 2) == 1);
    assert(gfx::native_sampler_release(native, native_sampler, owner));
    assert(gfx::native_resource_release(native, image_albedo, owner));
    assert(gfx::native_pipeline_release(native, render_pipeline, owner));
    assert(gfx::native_pipeline_release(native, compute_pipeline, owner));
    assert(gfx::native_pipeline_release(native, mesh_pipeline, owner));
    assert(gfx::native_pipeline_release(native, post_pipeline, owner));
    if descriptor_table.id != 0 { assert(gfx::native_descriptor_table_release(native, descriptor_table)); }
    assert(gfx::native_resource_release(native, vertex_buffer, owner));
    assert(gfx::native_resource_release(native, mesh_buffer, owner));
    assert(gfx::native_resource_release(native, index_buffer, owner));
    assert(gfx::native_resource_release(native, material_buffer, owner));
    assert(gfx::native_resource_release(native, albedo, owner));
    assert(gfx::native_resource_release(native, post_texture, owner));
    assert(gfx::native_owner_release(native, owner) == 1);
    print("ok native buffer texture pipeline draw dispatch E2E");
}

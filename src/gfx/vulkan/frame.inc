// Included by gfx_native_vulkan.c so graphics and compute share one owner,
// command pool, handle sequence and retirement timeline.
#include "images.inc"
#include "pipelines.inc"

static int wsi_error(VkResult r) {
    if (r == VK_ERROR_DEVICE_LOST)
        v.lost = 1;
    if (r == VK_ERROR_SURFACE_LOST_KHR || r == VK_ERROR_DEVICE_LOST)
        frame.verified = 0;
    fprintf(stderr, "Vulkan WSI failed VkResult=%d\n", r);
    return fail(v.lost ? K_GFX_NATIVE_FAILURE_DEVICE_LOST : K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
}
static void drop_chain(void) {
    Chain *c = &frame.chain;
    if (c->swap)
        vkQueueWaitIdle(v.streams[0].queue);
    for (int i = 0; i < 16; i++) {
        vkDestroyImageView(v.device, c->images[i].view, NULL);
        vkDestroySemaphore(v.device, c->rendered[i], NULL);
    }
    vkDestroySemaphore(v.device, c->acquired, NULL);
    if (c->swap)
        vkDestroySwapchainKHR(v.device, c->swap, NULL);
    *c = (Chain){0};
    frame.drawable = NULL;
    frame.submitted = frame.present = frame.drawn = 0;
}
static uint32_t bound_extent(uint32_t n, uint32_t lo, uint32_t hi) { return n < lo ? lo : n > hi ? hi : n; }
static int rebuild(int w, int h) {
    VkSurfaceCapabilitiesKHR caps;
    VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(v.gpu, frame.surface, &caps);
    if (r != VK_SUCCESS)
        return wsi_error(r);
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = bound_extent(w, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = bound_extent(h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (!extent.width || !extent.height)
        return wsi_error(VK_ERROR_OUT_OF_DATE_KHR);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if ((caps.supportedUsageFlags & usage) != usage)
        return wsi_error(VK_ERROR_FORMAT_NOT_SUPPORTED);
    uint32_t count = caps.minImageCount + 1;
    if (caps.maxImageCount && count > caps.maxImageCount)
        count = caps.maxImageCount;
    if (count > 16)
        return wsi_error(VK_ERROR_INITIALIZATION_FAILED);
    drop_chain();
    Chain *c = &frame.chain;
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                   .surface = frame.surface,
                                   .minImageCount = count,
                                   .imageFormat = frame.format,
                                   .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
                                   .imageExtent = extent,
                                   .imageArrayLayers = 1,
                                   .imageUsage = usage,
                                   .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                   .preTransform = caps.currentTransform,
                                   .compositeAlpha =
                                       caps.supportedCompositeAlpha & (0u - caps.supportedCompositeAlpha),
                                   .presentMode = VK_PRESENT_MODE_FIFO_KHR,
                                   .clipped = VK_TRUE};
    if ((r = vkCreateSwapchainKHR(v.device, &ci, NULL, &c->swap)) != VK_SUCCESS)
        return wsi_error(r);
    VkImage images[16];
    c->count = 16;
    VkSemaphoreCreateInfo sem = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if ((r = vkGetSwapchainImagesKHR(v.device, c->swap, &c->count, images)) != VK_SUCCESS ||
        (r = vkCreateSemaphore(v.device, &sem, NULL, &c->acquired)) != VK_SUCCESS)
        goto error;
    for (uint32_t i = 0; i < c->count; i++) {
        FrameImage *img = &c->images[i];
        *img = (FrameImage){
            .image = images[i], .extent = extent, .format = frame.format, .layers = 1, .mips = 1};
        if ((r = make_view(img)) != VK_SUCCESS ||
            (r = vkCreateSemaphore(v.device, &sem, NULL, &c->rendered[i])) != VK_SUCCESS)
            goto error;
    }
    c->requested_w = w;
    c->requested_h = h;
    return 1;
error:
    drop_chain();
    return wsi_error(r);
}
uint8_t gfx_vk_swapchain_available(void) { return gfx_vk_active() && frame.verified; }
uint32_t gfx_vk_swapchain_acquire(int w, int h, int64_t owner) {
    if (!owns(owner) || !idle() || frame.drawable || (!frame.verified && !frame.probing) || w <= 0 ||
        h <= 0 || counter == UINT32_MAX)
        return 0;
    if (inject("swapchain_once"))
        return fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
    Chain *c = &frame.chain;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!c->swap || c->dirty || c->requested_w != w || c->requested_h != h)
            if (!rebuild(w, h))
                return 0;
        VkResult r = inject("outdated_once") ? VK_ERROR_OUT_OF_DATE_KHR
                                             : vkAcquireNextImageKHR(v.device, c->swap, 2000000000ull,
                                                                     c->acquired, VK_NULL_HANDLE, &c->index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            c->dirty = 1;
            continue;
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            return wsi_error(r);
        c->dirty = r == VK_SUBOPTIMAL_KHR;
        frame.drawable = &c->images[c->index];
        frame.drawable->id = ++counter;
        return frame.drawable->id;
    }
    return wsi_error(VK_ERROR_OUT_OF_DATE_KHR);
}
uint8_t gfx_vk_swapchain_present(uint32_t id, int64_t owner) {
    if (!owns(owner) || !frame.drawable || id != frame.drawable->id || v.recording != v.streams ||
        v.encoder || !frame.drawn || frame.present)
        return 0;
    VkCommandBuffer cmd = v.recording->cmd;
    VkImageLayout layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    if (frame.probing) {
        image_barrier(cmd, frame.drawable, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 1, 0, 1);
        layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkBufferImageCopy copy = {
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageOffset = {(int)frame.drawable->extent.width / 2, (int)frame.drawable->extent.height / 2, 0},
            .imageExtent = {1, 1, 1}};
        vkCmdCopyImageToBuffer(cmd, frame.drawable->image, layout, frame.readback.buffer, 1, &copy);
        barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    }
    image_barrier(cmd, frame.drawable, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 1, 0, 1);
    frame.present = 1;
    return 1;
}
static int frame_submit(Stream *s, VkSubmitInfo *submit) {
    if (!frame.present || s != v.streams)
        return fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
    Chain *c = &frame.chain;
    VkSemaphore waits[] = {s->timeline, c->acquired}, signals[] = {s->timeline, c->rendered[c->index]};
    VkPipelineStageFlags stages[] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    uint64_t before[] = {v.wait, 0}, after[] = {v.signal, 0};
    VkTimelineSemaphoreSubmitInfo timeline = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                              .waitSemaphoreValueCount = 2,
                                              .pWaitSemaphoreValues = before,
                                              .signalSemaphoreValueCount = 2,
                                              .pSignalSemaphoreValues = after};
    submit->pNext = &timeline;
    submit->pWaitSemaphores = waits;
    submit->waitSemaphoreCount = 2;
    submit->pWaitDstStageMask = stages;
    submit->pSignalSemaphores = signals;
    submit->signalSemaphoreCount = 2;
    if (!OK(vkQueueSubmit(s->queue, 1, submit, VK_NULL_HANDLE)))
        return 0;
    frame.submitted = 1;
    VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                           .swapchainCount = 1,
                           .pSwapchains = &c->swap,
                           .pImageIndices = &c->index,
                           .waitSemaphoreCount = 1,
                           .pWaitSemaphores = &signals[1]};
    VkResult r = vkQueuePresentKHR(s->queue, &pi);
    if (inject("present_once"))
        r = VK_ERROR_OUT_OF_DATE_KHR;
    if (r == VK_SUBOPTIMAL_KHR)
        c->dirty = 1;
    else if (r != VK_SUCCESS) {
        s->submitted = v.signal;
        frame.verified = 0;
        return wsi_error(r);
    }
    return 1;
}
static void frame_cancel(void) {
    for (int i = 0; i < 32; i++)
        if (frame.resources[i].sampled == 2)
            frame.resources[i].sampled = 0;
    // An acquired binary semaphore cannot be reused after an aborted recording.
    if (frame.drawable && !frame.submitted)
        drop_chain();
    frame.target = NULL;
    frame.present = frame.drawn = frame.depth = 0;
}
static int frame_prepare(void) {
    return !frame.descriptors || OK(vkResetDescriptorPool(v.device, frame.descriptors, 0));
}
static int frame_release(uint32_t id, int64_t owner) {
    if (!owns(owner) || !id)
        return 0;
    if (!idle())
        return busy();
    if (frame.drawable && id == frame.drawable->id) {
        if (!frame.submitted)
            return busy();
        frame.drawable->id = 0;
        frame.drawable = NULL;
        frame.submitted = 0;
        return 1;
    }
    FrameImage *img = lookup_image(id);
    if (!img)
        return 0;
    free_image(img);
    return 1;
}
static int frame_busy(void) {
    if (frame.drawable)
        return 1;
    for (int i = 0; i < 32; i++)
        if (frame.resources[i].id)
            return 1;
    for (int i = 0; i < 8; i++)
        if (frame.sampler_ids[i])
            return 1;
    for (int i = 1; i <= 4; i++)
        if (frame.leases[i])
            return 1;
    return 0;
}
int32_t gfx_vk_render_encoder_begin_depth(uint32_t color, uint32_t depth, int64_t owner) {
    if (!owns(owner) || v.recording != v.streams || v.encoder || frame.present || !color)
        return invalid();
    FrameImage *t = frame.drawable && frame.drawable->id == color ? frame.drawable : lookup_image(color);
    FrameImage *d = lookup_image(depth);
    if (!t || (t != frame.drawable && t->kind != 2) ||
        (depth &&
         (!d || d->kind != 5 || d->extent.width != t->extent.width || d->extent.height != t->extent.height)))
        return invalid();
    VkCommandBuffer cmd = v.recording->cmd;
    image_barrier(cmd, t, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, 1, 0, 1);
    VkRenderingAttachmentInfo attachment = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                            .imageView = t->view,
                                            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                            .clearValue.color.float32 = {0, 0, 0, 1}};
    VkRenderingAttachmentInfo z = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                   .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                   .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                   .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                   .clearValue.depthStencil = {1, 0}};
    if (d) {
        image_barrier(cmd, d, VK_IMAGE_LAYOUT_UNDEFINED, z.imageLayout, 0, 1, 0, 1);
        z.imageView = d->view;
    }
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea.extent = t->extent,
                          .layerCount = 1,
                          .colorAttachmentCount = 1,
                          .pColorAttachments = &attachment,
                          .pDepthAttachment = d ? &z : NULL};
    vkCmdBeginRendering(cmd, &ri);
    VkViewport viewport = {0, (float)t->extent.height, (float)t->extent.width, -(float)t->extent.height, 0,
                           1};
    VkRect2D scissor = {{0, 0}, t->extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    frame.target = t;
    frame.depth = d != NULL;
    v.encoder = 2;
    return 1;
}
int32_t gfx_vk_render_encoder_begin(uint32_t color, int64_t owner) {
    return gfx_vk_render_encoder_begin_depth(color, 0, owner);
}
static int frame_end_render(void) {
    VkCommandBuffer cmd = v.recording->cmd;
    vkCmdEndRendering(cmd);
    if (frame.target == frame.drawable)
        frame.drawn = 1;
    else {
        image_barrier(cmd, frame.target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, 1, 0, 1);
        frame.target->sampled = 2;
    }
    frame.target = NULL;
    v.encoder = 0;
    return 1;
}
static void frame_destroy(void) {
    drop_chain();
    vkDestroyDescriptorPool(v.device, frame.descriptors, NULL);
    for (int i = 0; i < 32; i++)
        free_image(frame.resources + i);
    for (int i = 0; i < 8; i++)
        vkDestroySampler(v.device, frame.samplers[i], NULL);
    for (int i = 1; i <= 4; i++)
        for (int d = 0; d <= 1; d++)
            vkDestroyPipeline(v.device, frame.pipelines[i][d], NULL);
    vkDestroyPipelineLayout(v.device, frame.pipeline_layout, NULL);
    vkDestroyDescriptorSetLayout(v.device, frame.layout, NULL);
    destroy_buffer(&frame.readback);
}
#define BYTES(x)                                                                                             \
    (k_gfx_bytes) { (uint8_t *)(x), sizeof(x) }
static int frame_probe(void) {
    int w, h;
    const int64_t o = 0x564b4652;
    if (!SDL_GetWindowSizeInPixels(frame.window, &w, &h) || gfx_vk_owner_acquire(o) != 1)
        return 0;
    uint8_t red[] = {137, 80,  78, 71, 13, 10,  26,  10, 0,   0,   0,   13,  73,  72,  68,  82, 0, 0,
                     0,   1,   0,  0,  0,  1,   8,   6,  0,   0,   0,   31,  21,  196, 137, 0,  0, 0,
                     13,  73,  68, 65, 84, 120, 156, 99, 248, 207, 192, 240, 31,  0,   5,   0,  1, 255,
                     137, 153, 61, 29, 0,  0,   0,   0,  73,  69,  78,  68,  174, 66,  96,  130},
            normal[] = {255, 0, 255, 255};
    float vertices[][12] = {
        {-1, -1, .5, 1, 1, 1, 1, 1}, {3, -1, .5, 1, 1, 1, 1, 1}, {-1, 3, .5, 1, 1, 1, 1, 1}};
    uint32_t indices[] = {0, 1, 2};
    float material[] = {.5, 1, 1, 1, 0, 0, 0, 0, 0, 0, -1, 0, -1, 0, 0, 0};
    if (inject("pixel_once"))
        material[0] = 0;
    uint32_t vb = gfx_vk_resource_create(1, sizeof vertices, o),
             ib = gfx_vk_resource_create(3, sizeof indices, o),
             mat = gfx_vk_resource_create(4, sizeof material, o), color = gfx_vk_texture_create(8, 8, o),
             z = gfx_vk_depth_create(8, 8, o), a = gfx_vk_texture_array_create_image(BYTES(red), 1, 1, 1, o),
             b = gfx_vk_texture_array_create(1, 1, 1, o),
             sampler = gfx_vk_sampler_create(1, 1, 1, 0, 0, 1, o);
    if (!vb || !ib || !mat || !color || !z || !a || !b || !sampler || !allocate(&frame.readback, 4, 4, 0) ||
        gfx_vk_resource_upload(vb, 0, BYTES(vertices), o) != 1 ||
        gfx_vk_resource_upload(ib, 0, BYTES(indices), o) != 1 ||
        gfx_vk_resource_upload(mat, 0, BYTES(material), o) != 1 ||
        gfx_vk_texture_array_upload_image(a, 0, BYTES(red), o) != 1 ||
        gfx_vk_texture_array_upload(b, 0, BYTES(normal), o) != 1)
        return 0;
    for (int i = 1; i <= 4; i++)
        if (!gfx_vk_pipeline_create(i, o))
            return 0;
    k_gfx_native_indexed_draw_desc draw = {frame.leases[3], vb, ib, 0, 3, a, b, mat, sampler, 0, o};
    uint32_t dst = gfx_vk_swapchain_acquire(w, h, o);
    if (!dst || gfx_vk_command_begin(0, 1, 2, o) != 1 || gfx_vk_compute_encoder_begin(o) != 1 ||
        gfx_vk_dispatch(frame.leases[2], 1, 1, 1, o) != 1 || gfx_vk_encoder_end() != 1 ||
        gfx_vk_render_encoder_begin_depth(color, z, o) != 1 || gfx_vk_indexed_draw(&draw) != 1 ||
        gfx_vk_encoder_end() != 1 || gfx_vk_render_encoder_begin(dst, o) != 1 ||
        gfx_vk_draw_post(frame.leases[4], color, mat, o) != 1 || gfx_vk_encoder_end() != 1 ||
        !gfx_vk_swapchain_present(dst, o) || gfx_vk_command_end() != 1 || gfx_vk_fence_wait(0, 2) != 1)
        return 0;
    uint8_t *p = frame.readback.mapped;
    int r = frame.format == VK_FORMAT_B8G8R8A8_UNORM ? 2 : 0;
#ifdef K_GFX_VULKAN_E2E
    printf("Vulkan WSI %dx%d images=%u indexed=3 fence=2 rgba=%u,%u,%u,%u\n", w, h, frame.chain.count, p[r],
           p[1], p[2 - r], p[3]);
#endif
    if (p[r] < 127 || p[r] > 128 || p[1] || p[2 - r] || p[3] != 255)
        return 0;
    destroy_buffer(&frame.readback);
    uint32_t ids[] = {dst, vb, ib, mat, color, z, a, b};
    for (int i = 0; i < 8; i++)
        if (!gfx_vk_resource_release(ids[i], o))
            return 0;
    for (int i = 1; i <= 4; i++)
        if (!gfx_vk_pipeline_release(frame.leases[i], o))
            return 0;
    return gfx_vk_sampler_release(sampler, o) && gfx_vk_owner_release(o) == 1;
}
#undef BYTES
static int frame_start(void) {
    VkSurfaceFormatKHR formats[128];
    uint32_t count = 128;
    if (!OK(vkGetPhysicalDeviceSurfaceFormatsKHR(v.gpu, frame.surface, &count, formats)))
        return 0;
    for (uint32_t i = 0; i < count; i++)
        if (formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
            (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM ||
             formats[i].format == VK_FORMAT_R8G8B8A8_UNORM)) {
            frame.format = formats[i].format;
            break;
        }
    frame.probing = 1;
    if (!frame.format || !frame_pipelines() || !frame_probe() || !OK(vkDeviceWaitIdle(v.device)))
        return 0;
    frame.probing = 0;
    // Probe serials and handles must not become user-visible frame dependencies.
    for (int i = 0; i <= v.async; i++) {
        Stream *s = &v.streams[i];
        VkSemaphoreTypeCreateInfo type = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                          .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
        VkSemaphoreCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
        vkDestroySemaphore(v.device, s->timeline, NULL);
        s->timeline = VK_NULL_HANDLE;
        if (!OK(vkCreateSemaphore(v.device, &ci, NULL, &s->timeline)))
            return 0;
        s->submitted = s->retired = 0;
    }
    return 1;
}
int gfx_vk_init_window(void *window) {
    gfx_vk_shutdown();
    frame.window = window;
    last_error = 0;
    if (!window || !create_device() || !probe() || !frame_start()) {
        if (!last_error)
            fail(K_GFX_NATIVE_FAILURE_SWAPCHAIN, 0);
        fprintf(stderr,
                "backend=Vulkan operation=frame_probe code=%d location=gfx_vk_init_window "
                "quality=unavailable performance=unavailable resource_correctness=protected\n",
                last_error);
        gfx_vk_shutdown();
        return 0;
    }
    frame.verified = v.published = 1;
    return 1;
}

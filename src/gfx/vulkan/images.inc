static FrameImage *lookup_image(uint32_t id) {
    if (id)
        for (int i = 0; i < 32; i++)
            if (frame.resources[i].id == id)
                return &frame.resources[i];
    return NULL;
}
static VkImageAspectFlags aspect(FrameImage *t) {
    return t->kind == 5 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}
static VkResult make_view(FrameImage *img) {
    VkImageViewCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = img->image,
                                .viewType =
                                    img->kind == 6 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                                .format = img->format,
                                .subresourceRange = {aspect(img), 0, img->mips, 0, img->layers}};
    return vkCreateImageView(v.device, &ci, NULL, &img->view);
}
static void free_image(FrameImage *img) {
    vkDestroyImageView(v.device, img->view, NULL);
    vkDestroyImage(v.device, img->image, NULL);
    vkFreeMemory(v.device, img->memory, NULL);
    *img = (FrameImage){0};
}
static void image_barrier(VkCommandBuffer cmd, FrameImage *t, VkImageLayout before, VkImageLayout after,
                          uint32_t mip, uint32_t levels, uint32_t layer, uint32_t layers) {
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = before == VK_IMAGE_LAYOUT_UNDEFINED
                                                   ? 0
                                                   : VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
                              .dstAccessMask = after == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
                                                   ? 0
                                                   : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              .oldLayout = before,
                              .newLayout = after,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = t->image,
                              .subresourceRange = {aspect(t), mip, levels, layer, layers}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                         NULL, 0, NULL, 1, &b);
}
static uint32_t image_create(int kind, int w, int h, int layers, int mips, int srgb, int64_t owner) {
    if (!owns(owner) || !idle() || !frame.surface || counter == UINT32_MAX || w <= 0 || h <= 0 || w > 16384 ||
        h > 16384 || layers <= 0 || layers > 64 || mips < 0)
        return 0;
    int max = 1;
    for (int n = w > h ? w : h; n > 1; n /= 2)
        max++;
    if (mips > max)
        return 0;
    if (!mips)
        mips = max;
    FrameImage *img = NULL;
    for (int i = 0; i < 32; i++)
        if (!frame.resources[i].id) {
            img = &frame.resources[i];
            break;
        }
    if (!img || inject("target_once"))
        return fail(K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
    VkFormat format = kind == 5   ? VK_FORMAT_D32_SFLOAT
                      : kind == 2 ? frame.format
                      : srgb      ? VK_FORMAT_R8G8B8A8_SRGB
                                  : VK_FORMAT_R8G8B8A8_UNORM;
    VkImageUsageFlags usage = kind == 5 ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                        : VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                              VK_IMAGE_USAGE_SAMPLED_BIT;
    if (kind == 2)
        usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImageFormatProperties limits;
    if (!OK(vkGetPhysicalDeviceImageFormatProperties(v.gpu, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                                                     usage, 0, &limits)) ||
        (uint32_t)w > limits.maxExtent.width || (uint32_t)h > limits.maxExtent.height ||
        (uint32_t)layers > limits.maxArrayLayers || (uint32_t)mips > limits.maxMipLevels)
        return 0;
    if (mips > 1) {
        VkFormatProperties properties;
        vkGetPhysicalDeviceFormatProperties(v.gpu, format, &properties);
        VkFormatFeatureFlags required = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((properties.optimalTilingFeatures & required) != required)
            return 0;
    }
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = format,
                            .extent = {w, h, 1},
                            .mipLevels = mips,
                            .arrayLayers = layers,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .usage = usage};
    VkImageFormatProperties support;
    if (vkGetPhysicalDeviceImageFormatProperties(v.gpu, format, ci.imageType, ci.tiling, usage, 0,
                                                 &support) != VK_SUCCESS ||
        ci.extent.width > support.maxExtent.width || ci.extent.height > support.maxExtent.height ||
        ci.arrayLayers > support.maxArrayLayers)
        return 0;
    if (mips > 1) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(v.gpu, format, &props);
        VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((props.optimalTilingFeatures & needed) != needed)
            return 0;
    }
    *img = (FrameImage){.kind = kind, .extent = {w, h}, .format = format, .mips = mips, .layers = layers};
    if (!OK(vkCreateImage(v.device, &ci, NULL, &img->image)))
        goto bad;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(v.device, img->image, &req);
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(v.gpu, &mem);
    uint32_t i = 0;
    for (; i < mem.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            break;
    VkMemoryAllocateInfo ai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = i};
    if (i == mem.memoryTypeCount || !OK(vkAllocateMemory(v.device, &ai, NULL, &img->memory)) ||
        !OK(vkBindImageMemory(v.device, img->image, img->memory, 0)) || !OK(make_view(img)))
        goto bad;
    return img->id = ++counter;
bad:
    free_image(img);
    return fail(v.lost ? K_GFX_NATIVE_FAILURE_DEVICE_LOST : K_GFX_NATIVE_FAILURE_HEAP_ALLOC, 0);
}
uint32_t gfx_vk_texture_create(int w, int h, int64_t owner) { return image_create(2, w, h, 1, 1, 0, owner); }
uint32_t gfx_vk_depth_create(int w, int h, int64_t owner) { return image_create(5, w, h, 1, 1, 0, owner); }
uint32_t gfx_vk_texture_array_create(int w, int h, int layers, int64_t owner) {
    return image_create(6, w, h, layers, 1, 0, owner);
}
uint32_t gfx_vk_texture_array_create_ex(int w, int h, int layers, int mips, int srgb, int64_t owner) {
    return image_create(6, w, h, layers, mips, srgb, owner);
}
static SDL_Surface *decode_png(k_gfx_bytes data) {
    if (!data.data || data.len < 33 || data.len > INT_MAX || memcmp(data.data, "\211PNG\r\n\032\n", 8))
        return NULL;
    uint32_t w = 0, h = 0;
    for (int i = 0; i < 4; i++) {
        w = w * 256 + data.data[16 + i];
        h = h * 256 + data.data[20 + i];
    }
    if (!w || !h || w > 16384 || h > 16384 || (uint64_t)w * h > 67108864)
        return NULL;
    SDL_IOStream *stream = SDL_IOFromConstMem(data.data, data.len);
    SDL_Surface *raw = stream ? SDL_LoadPNG_IO(stream, true) : NULL;
    if (!raw)
        return NULL;
    SDL_Surface *rgba = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(raw);
    return rgba;
}
uint32_t gfx_vk_texture_array_create_image(k_gfx_bytes data, int layers, int mips, int srgb, int64_t owner) {
    if (!owns(owner))
        return 0;
    SDL_Surface *s = decode_png(data);
    if (!s)
        return 0;
    uint32_t id = image_create(6, s->w, s->h, layers, mips, srgb, owner);
    SDL_DestroySurface(s);
    return id;
}
int32_t gfx_vk_resource_info(uint32_t id, int field) {
    FrameImage *img = lookup_image(id);
    if (!ready() || !img)
        return 0;
    switch (field) {
    case K_GFX_NATIVE_RESOURCE_INFO_WIDTH:
        return img->extent.width;
    case K_GFX_NATIVE_RESOURCE_INFO_HEIGHT:
        return img->extent.height;
    case K_GFX_NATIVE_RESOURCE_INFO_MIPS:
        return img->mips;
    case K_GFX_NATIVE_RESOURCE_INFO_SRGB:
        return img->format == VK_FORMAT_R8G8B8A8_SRGB;
    default:
        return 0;
    }
}
// Synchronous uploads use a private command buffer and never advance the public timeline.
static int upload_pixels(FrameImage *t, int layer, k_gfx_bytes bytes, int64_t owner) {
    if (!owns(owner) || !idle() || frame.drawable || !t || !bytes.data || layer < 0 ||
        (uint32_t)layer >= t->layers || bytes.len != (int64_t)t->extent.width * t->extent.height * 4)
        return invalid();
    Buffer staging = {0};
    if (!allocate(&staging, bytes.len, 4, 0))
        return -3;
    memcpy(staging.mapped, bytes.data, bytes.len);
    if (t->format == VK_FORMAT_B8G8R8A8_UNORM) {
        uint8_t *p = staging.mapped;
        for (int64_t i = 0; i < bytes.len; i += 4) {
            uint8_t tmp = p[i];
            p[i] = p[i + 2];
            p[i + 2] = tmp;
        }
    }
    Stream *s = v.streams;
    VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                      .commandPool = s->pool,
                                      .commandBufferCount = 1};
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (!OK(vkAllocateCommandBuffers(v.device, &ai, &cmd)) || !OK(vkBeginCommandBuffer(cmd, &bi)))
        goto bad;
    const VkImageLayout dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (!t->uploaded)
        image_barrier(cmd, t, VK_IMAGE_LAYOUT_UNDEFINED, read, 0, t->mips, 0, t->layers);
    image_barrier(cmd, t, read, dst, 0, t->mips, layer, 1);
    int w = t->extent.width, h = t->extent.height;
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1},
                              .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(cmd, staging.buffer, t->image, dst, 1, &copy);
    for (uint32_t level = 1; level < t->mips; level++) {
        int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
        image_barrier(cmd, t, dst, src, level - 1, 1, layer, 1);
        VkImageBlit blit = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, layer, 1},
                            .srcOffsets[1] = {w, h, 1},
                            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1},
                            .dstOffsets[1] = {nw, nh, 1}};
        vkCmdBlitImage(cmd, t->image, src, t->image, dst, 1, &blit, VK_FILTER_LINEAR);
        image_barrier(cmd, t, src, read, level - 1, 1, layer, 1);
        w = nw;
        h = nh;
    }
    image_barrier(cmd, t, dst, read, t->mips - 1, 1, layer, 1);
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    if (!OK(vkEndCommandBuffer(cmd)) || !OK(vkQueueSubmit(s->queue, 1, &si, VK_NULL_HANDLE)) ||
        !OK(vkQueueWaitIdle(s->queue)))
        goto bad;
    vkFreeCommandBuffers(v.device, s->pool, 1, &cmd);
    destroy_buffer(&staging);
    t->uploaded |= 1ull << layer;
    t->sampled = 1;
    return 1;
bad:
    if (cmd)
        vkFreeCommandBuffers(v.device, s->pool, 1, &cmd);
    destroy_buffer(&staging);
    return -3;
}
int32_t gfx_vk_texture_upload(uint32_t id, k_gfx_bytes data, int64_t owner) {
    FrameImage *t = lookup_image(id);
    return t && t->kind == 2 ? upload_pixels(t, 0, data, owner) : invalid();
}
int32_t gfx_vk_texture_array_upload(uint32_t id, int layer, k_gfx_bytes data, int64_t owner) {
    FrameImage *t = lookup_image(id);
    return t && t->kind == 6 ? upload_pixels(t, layer, data, owner) : invalid();
}
int32_t gfx_vk_texture_array_upload_image_ex(uint32_t id, int layer, k_gfx_bytes data, int generate,
                                             int64_t owner) {
    FrameImage *t = lookup_image(id);
    if (!t || t->kind != 6 || !owns(owner) || (!generate && t->mips > 1))
        return invalid();
    SDL_Surface *s = decode_png(data);
    if (!s)
        return invalid();
    int ok = (s->w == (int)t->extent.width && s->h == (int)t->extent.height && s->pitch == s->w * 4)
                 ? upload_pixels(t, layer, (k_gfx_bytes){s->pixels, (int64_t)s->pitch * s->h}, owner)
                 : invalid();
    SDL_DestroySurface(s);
    return ok;
}
int32_t gfx_vk_texture_array_upload_image(uint32_t id, int layer, k_gfx_bytes data, int64_t owner) {
    return gfx_vk_texture_array_upload_image_ex(id, layer, data, 1, owner);
}
uint32_t gfx_vk_sampler_create(int min, int mag, int mip, int u, int w, float aniso, int64_t owner) {
    if (!owns(owner) || !idle() || counter == UINT32_MAX || min < 0 || min > 1 || mag < 0 || mag > 1 ||
        mip < 0 || mip > 1 || u < 0 || u > 2 || w < 0 || w > 2 ||
        !(aniso >= 1 && aniso <= v.props.limits.maxSamplerAnisotropy))
        return 0;
    VkSamplerCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                              .minFilter = min,
                              .magFilter = mag,
                              .mipmapMode = mip,
                              .addressModeU = u,
                              .addressModeV = w,
                              .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                              .anisotropyEnable = aniso > 1,
                              .maxAnisotropy = aniso,
                              .maxLod = VK_LOD_CLAMP_NONE};
    for (int i = 0; i < 8; i++)
        if (!frame.sampler_ids[i]) {
            if (!OK(vkCreateSampler(v.device, &ci, NULL, &frame.samplers[i])))
                return 0;
            return frame.sampler_ids[i] = ++counter;
        }
    return 0;
}
uint8_t gfx_vk_sampler_release(uint32_t id, int64_t owner) {
    if (!owns(owner) || !id || !idle())
        return 0;
    for (int i = 0; i < 8; i++)
        if (id == frame.sampler_ids[i]) {
            vkDestroySampler(v.device, frame.samplers[i], NULL);
            frame.samplers[i] = VK_NULL_HANDLE;
            frame.sampler_ids[i] = 0;
            return 1;
        }
    return 0;
}

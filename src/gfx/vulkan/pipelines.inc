static VkShaderModule module(const uint32_t *code, size_t bytes) {
    VkShaderModule m = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = code};
    return OK(vkCreateShaderModule(v.device, &ci, NULL, &m)) ? m : VK_NULL_HANDLE;
}
static int graphics(int kind, int depth, VkShaderModule vs, VkShaderModule fs) {
    VkPipelineShaderStageCreateInfo shaders[] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vs,
         .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fs,
         .pName = "main"}};
    VkVertexInputBindingDescription binding = {0, kind == 3 ? 48 : 32, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
                                                 {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
                                                 {2, 0, VK_FORMAT_R32G32_SFLOAT, 32}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType =
                                                   VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                               .vertexBindingDescriptionCount = kind != 4,
                                               .pVertexBindingDescriptions = &binding,
                                               .vertexAttributeDescriptionCount = kind == 4   ? 0
                                                                                  : kind == 3 ? 3
                                                                                              : 2,
                                               .pVertexAttributeDescriptions = attrs};
    VkPipelineInputAssemblyStateCreateInfo ia = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1,
                                            .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType =
                                                   VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = depth,
        .depthWriteEnable = depth,
        .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
    VkPipelineColorBlendAttachmentState color = {.colorWriteMask = 15};
    VkPipelineColorBlendStateCreateInfo blend = {.sType =
                                                     VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                 .attachmentCount = 1,
                                                 .pAttachments = &color};
    VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                .dynamicStateCount = 2,
                                                .pDynamicStates = states};
    VkPipelineRenderingCreateInfo rendering = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                               .colorAttachmentCount = 1,
                                               .pColorAttachmentFormats = &frame.format,
                                               .depthAttachmentFormat =
                                                   depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       .pNext = &rendering,
                                       .stageCount = 2,
                                       .pStages = shaders,
                                       .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia,
                                       .pViewportState = &vp,
                                       .pRasterizationState = &rs,
                                       .pMultisampleState = &ms,
                                       .pDepthStencilState = &ds,
                                       .pColorBlendState = &blend,
                                       .pDynamicState = &dynamic,
                                       .layout = frame.pipeline_layout};
    return OK(
        vkCreateGraphicsPipelines(v.device, VK_NULL_HANDLE, 1, &ci, NULL, &frame.pipelines[kind][depth]));
}
static int variants(int kind, VkShaderModule vs, VkShaderModule fs) {
    int ok = vs && fs && graphics(kind, 0, vs, fs) && (kind == 4 || graphics(kind, 1, vs, fs));
    vkDestroyShaderModule(v.device, vs, NULL);
    vkDestroyShaderModule(v.device, fs, NULL);
    return ok;
}
#define MODULE(name) module(name, sizeof(name))
static int frame_pipelines(void) {
    VkDescriptorSetLayoutBinding bindings[3];
    for (int i = 0; i < 3; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){
            i, i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
            VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = 3,
                                          .pBindings = bindings};
    VkPushConstantRange range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};
    VkPipelineLayoutCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &frame.layout,
                                     .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &range};
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 512}};
    VkDescriptorPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = 512,
                                       .poolSizeCount = 2,
                                       .pPoolSizes = sizes};
    if (!OK(vkCreateDescriptorSetLayout(v.device, &li, NULL, &frame.layout)) ||
        !OK(vkCreatePipelineLayout(v.device, &pi, NULL, &frame.pipeline_layout)) ||
        !OK(vkCreateDescriptorPool(v.device, &pool, NULL, &frame.descriptors)))
        return 0;
    VkShaderModule cs = MODULE(noop_comp_spv);
    if (!cs)
        return 0;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .layout = frame.pipeline_layout,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                .module = cs,
                                                .pName = "main"}};
    int ok = OK(vkCreateComputePipelines(v.device, VK_NULL_HANDLE, 1, &ci, NULL, &frame.pipelines[2][0]));
    vkDestroyShaderModule(v.device, cs, NULL);
    return ok && variants(1, MODULE(triangle_vert_spv), MODULE(triangle_frag_spv)) &&
           variants(3, MODULE(mesh_vert_spv), MODULE(mesh_frag_spv)) &&
           variants(4, MODULE(post_vert_spv), MODULE(post_frag_spv));
}
#undef MODULE
static int frame_dispatch(uint32_t id, int x, int y, int z, int64_t owner) {
    uint32_t *limit = v.props.limits.maxComputeWorkGroupCount;
    if (!owns(owner) || id != frame.leases[2] || v.encoder != 1 || v.output || x < 1 || y < 1 || z < 1 ||
        (uint32_t)x > limit[0] || (uint32_t)y > limit[1] || (uint32_t)z > limit[2])
        return invalid();
    vkCmdBindPipeline(v.recording->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, frame.pipelines[2][0]);
    vkCmdDispatch(v.recording->cmd, x, y, z);
    return 1;
}
static void bind_graphics(int kind, Buffer *vb) {
    VkDeviceSize offset = 0;
    vkCmdBindPipeline(v.recording->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, frame.pipelines[kind][frame.depth]);
    if (vb)
        vkCmdBindVertexBuffers(v.recording->cmd, 0, 1, &vb->buffer, &offset);
}
int32_t gfx_vk_draw_range(uint32_t p, uint32_t vertex, int first, int n, int instances, int64_t owner) {
    Buffer *vb = lookup(vertex, owner);
    if (!p || p != frame.leases[1] || v.encoder != 2 || !vb || vb->kind != 1 || first < 0 || n <= 0 ||
        instances <= 0 || ((uint64_t)first + n) * 32 > vb->valid)
        return invalid();
    bind_graphics(1, vb);
    vkCmdDraw(v.recording->cmd, n, instances, first, 0);
    return 1;
}
int32_t gfx_vk_draw(uint32_t p, uint32_t vertex, int n, int instances, int64_t owner) {
    return gfx_vk_draw_range(p, vertex, 0, n, instances, owner);
}
// A recorded draw owns its descriptor snapshot until the batch retires.
static int bind_material(FrameImage *a, FrameImage *b, Buffer *mat, uint32_t sampler, uint32_t slot) {
    VkSampler s = VK_NULL_HANDLE;
    for (int i = 0; i < 8; i++)
        if (frame.samplers[i] && (!sampler || sampler == frame.sampler_ids[i])) {
            s = frame.samplers[i];
            break;
        }
    if (!s || mat->valid > v.props.limits.maxStorageBufferRange)
        return 0;
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool = frame.descriptors,
                                      .descriptorSetCount = 1,
                                      .pSetLayouts = &frame.layout};
    if (!OK(vkAllocateDescriptorSets(v.device, &ai, &set)))
        return 0;
    VkDescriptorImageInfo images[] = {{s, a->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                      {s, b->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkDescriptorBufferInfo buffer = {mat->buffer, 0, mat->valid};
    VkWriteDescriptorSet writes[3];
    for (int i = 0; i < 3; i++)
        writes[i] =
            (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstSet = set,
                                   .dstBinding = i,
                                   .descriptorCount = 1,
                                   .descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                                            : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   .pImageInfo = i < 2 ? images + i : NULL,
                                   .pBufferInfo = &buffer};
    vkUpdateDescriptorSets(v.device, 3, writes, 0, NULL);
    vkCmdBindDescriptorSets(v.recording->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, frame.pipeline_layout, 0, 1,
                            &set, 0, NULL);
    vkCmdPushConstants(v.recording->cmd, frame.pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &slot);
    return 1;
}
static int has_layer(FrameImage *img, float layer) {
    return layer >= 0 && layer < img->layers && (img->uploaded & (1ull << (uint32_t)layer));
}
int32_t gfx_vk_indexed_draw(const k_gfx_native_indexed_draw_desc *d) {
    if (!d || !owns(d->owner) || v.encoder != 2 || !d->pipeline || d->pipeline != frame.leases[3] ||
        d->index_offset < 0 || d->index_count < 1 || d->material_slot < 0)
        return invalid();
    Buffer *vb = lookup(d->vertex_buffer, d->owner), *ib = lookup(d->index_buffer, d->owner),
           *mat = lookup(d->material, d->owner);
    FrameImage *a = lookup_image(d->srgb_texture), *b = lookup_image(d->linear_texture);
    if (!vb || vb->kind != 1 || !ib || ib->kind != 3 || !mat || mat->kind != 4 || !a || !b || a->kind != 6 ||
        b->kind != 6 || ((uint64_t)d->index_offset + d->index_count) * 4 > ib->valid ||
        ((uint64_t)d->material_slot + 1) * 64 > mat->valid)
        return invalid();
    const uint32_t *indices = ib->mapped;
    for (int i = 0; i < d->index_count; i++)
        if (indices[(size_t)d->index_offset + i] >= vb->valid / 48)
            return invalid();
    float m[16];
    memcpy(m, (uint8_t *)mat->mapped + (size_t)d->material_slot * 64, sizeof m);
    if (!has_layer(a, m[6]))
        return invalid();
    for (int i = 8; i <= 12; i++)
        if (m[i] != -1 && (!has_layer(i == 12 ? a : b, m[i]) || m[i] != (uint32_t)m[i]))
            return invalid();
    if (!bind_material(a, b, mat, d->sampler, d->material_slot))
        return invalid();
    bind_graphics(3, vb);
    vkCmdBindIndexBuffer(v.recording->cmd, ib->buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(v.recording->cmd, d->index_count, 1, d->index_offset, 0, 0);
    return 1;
}
int32_t gfx_vk_draw_post(uint32_t p, uint32_t texture, uint32_t material, int64_t owner) {
    Buffer *mat = lookup(material, owner);
    FrameImage *a = lookup_image(texture);
    if (v.encoder != 2 || !p || p != frame.leases[4] || frame.depth || !a || a == frame.target ||
        a->kind != 2 || !a->sampled || !mat || mat->kind != 4 || mat->valid < 32 ||
        !bind_material(a, a, mat, 0, 0))
        return invalid();
    bind_graphics(4, NULL);
    vkCmdDraw(v.recording->cmd, 3, 1, 0, 0);
    return 1;
}

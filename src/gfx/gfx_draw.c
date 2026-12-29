// Adapted for K.
/* The gfx layer: render and compute passes, binding, uniforms, draws and
   dispatches. Every draw and dispatch first checks that what the bound
   pipeline's shaders read has been bound, which SDL_GPU leaves to the
   backend to crash on. */

#include "gfx_internal.h"

static void gfx_reset_bindings(void) {
    memset(gfx.samplers_bound, 0, sizeof gfx.samplers_bound);
    memset(gfx.textures_bound, 0, sizeof gfx.textures_bound);
    memset(gfx.buffers_bound, 0, sizeof gfx.buffers_bound);
    gfx.vbufs_bound = 0;
    gfx.index_bound = false;
}

/* --- render passes ----------------------------------------------------------- */

/* Resolve the immutable part of a pass once. A warm request and a real
   pass must see the same subresources, samples and ordered format key.
   Checking a future layout never consumes or discards the current contents. */
bool gfx_describe_pass(const k_gfx_pass_desc *d, gfx_pass_layout *layout, bool warm) {
    const char *op = warm ? "warm_pipeline" : "begin_pass";
    bool (*reject)(const char *, ...) = warm ? gfx_fail : gfx_misuse;
    if (!d) return reject("%s: missing pass description", op);
    SDL_zerop(layout);
    gfx_targets *t = &layout->targets;
    int32_t samples = 0;
    for (int i = 0; i < 4; i++) {
        if (!d->color[i].id) {
            if (d->resolve[i].id) return reject("%s: resolve %d has no source", op, i);
            continue;
        }
        if (t->ncolor != i) return reject("%s: gap before color target %d", op, i);
        gfx_texture_slot *s = gfx_texture_slot_of(d->color[i]);
        if (!s) return false;
        if (!(s->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))
            return reject("%s: color target %d lacks COLOR_TARGET usage", op, i);
        if (d->mip < 0 || d->mip >= s->desc.mips)
            return reject("%s: color target %d has no mip %d", op, i, d->mip);
        int32_t layers = s->desc.kind == K_GFX_TEXTURE_CUBE ? 6 : s->desc.depth;
        if (s->desc.kind == K_GFX_TEXTURE_3D) layers = SDL_max(1, layers >> d->mip);
        if (d->layer < 0 || d->layer >= layers)
            return reject("%s: color target %d has no layer %d", op, i, d->layer);
        const uint32_t w = (uint32_t)SDL_max(1, s->desc.width >> d->mip);
        const uint32_t h = (uint32_t)SDL_max(1, s->desc.height >> d->mip);
        if (i && (w != layout->width || h != layout->height || samples != s->desc.samples))
            return reject("%s: color targets differ in size or sample count", op);
        for (int j = 0; j < i; j++)
            if (layout->color[j] == s) return reject("%s: duplicate color target %d", op, i);
        layout->width = w;
        layout->height = h;
        samples = s->desc.samples;
        layout->color[i] = s;
        t->color[i] = s->format;
        t->ncolor++;
        if (d->resolve[i].id) {
            gfx_texture_slot *r = gfx_texture_slot_of(d->resolve[i]);
            if (!r) return false;
            if (samples < 2 || !(r->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET) ||
                r->desc.samples != 1 || r->format != s->format ||
                r->desc.width != s->desc.width || r->desc.height != s->desc.height)
                return reject("%s: resolve %d needs a multisampled source and a matching "
                              "single-sample color target", op, i);
            for (int j = 0; j < i; j++)
                if (layout->resolve[j] == r) return reject("%s: duplicate resolve target %d", op, i);
            layout->resolve[i] = r;
            layout->resolving = true;
        }
    }
    if (d->depth.id) {
        gfx_texture_slot *s = gfx_texture_slot_of(d->depth);
        if (!s) return false;
        if (!(s->usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
            return reject("%s: depth target lacks DEPTH_TARGET usage", op);
        if (t->ncolor && (layout->width != (uint32_t)s->desc.width ||
                          layout->height != (uint32_t)s->desc.height || samples != s->desc.samples))
            return reject("%s: depth and color targets differ in size or sample count", op);
        layout->depth = s;
        layout->width = (uint32_t)s->desc.width;
        layout->height = (uint32_t)s->desc.height;
        samples = s->desc.samples;
        t->has_depth = true;
        t->depth = s->format;
    }
    if (!t->ncolor && !t->has_depth) return reject("%s: pass has no targets", op);
    t->samples = samples == 8 ? SDL_GPU_SAMPLECOUNT_8 : samples == 4 ? SDL_GPU_SAMPLECOUNT_4
               : samples == 2 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
    return true;
}

uint8_t k_gfx_begin_pass(const k_gfx_pass_desc *d) {
    if (!gfx_need_device("begin_pass")) return 0;
    gfx_end_copy_batch_internal();
    if (gfx.pass || gfx.cpass)
        return gfx_misuse("begin_pass inside a %s pass: end it first",
                          gfx.pass ? "render" : "compute");
    gfx_pass_layout layout;
    if (!gfx_describe_pass(d, &layout, false)) return 0;
    const gfx_targets t = layout.targets;
    const uint32_t w = layout.width, h = layout.height;
    SDL_GPUColorTargetInfo ct[4];
    for (int i = 0; i < t.ncolor; i++) {
        gfx_texture_slot *s = layout.color[i];
        if (s->discarded && !d->clear_color)
            return gfx_misuse("begin_pass: color target %d lost its samples to an earlier "
                              "resolving pass, so it must be cleared", i);
        SDL_zero(ct[i]);
        ct[i].texture = s->tex;
        ct[i].mip_level = (Uint32)d->mip;
        ct[i].layer_or_depth_plane = (Uint32)d->layer;
        ct[i].clear_color.r = d->color_value.x;
        ct[i].clear_color.g = d->color_value.y;
        ct[i].clear_color.b = d->color_value.z;
        ct[i].clear_color.a = d->color_value.w;
        ct[i].load_op = d->clear_color ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
        ct[i].store_op = SDL_GPU_STOREOP_STORE;
        /* Cleared anyway, so while an earlier frame still reads the old
           contents, SDL may give it fresh memory rather than wait. Not the
           screen: the last frame's blit nearly always still reads it, so
           cycling it keeps two or three window-sized copies for good, and the
           GPU orders the clear after that blit without the CPU waiting. */
        ct[i].cycle = d->clear_color != 0 && d->color[i].id != gfx.screen.id &&
                      s->desc.samples < 2;
        if (layout.resolve[i]) {
            ct[i].resolve_texture = layout.resolve[i]->tex;
            /* The samples are only there to be resolved, so a tiler need not
               write them to memory. */
            ct[i].store_op = SDL_GPU_STOREOP_RESOLVE;
        }
    }
    SDL_GPUDepthStencilTargetInfo dt;
    SDL_zero(dt);
    gfx_texture_slot *depth_slot = layout.depth;
    if (depth_slot) {
        gfx_texture_slot *s = depth_slot;
        if (s->discarded && !d->clear_depth)
            return gfx_misuse("begin_pass: the depth target lost its samples to an earlier "
                              "resolving pass, so it must be cleared");
        dt.texture = s->tex;
        dt.clear_depth = d->depth_value;
        dt.load_op = d->clear_depth ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
        /* A multisampled depth can't be sampled or resolved, so after the
           resolving pass nothing reads it; before that, a later pass may
           draw on, and a single-sampled one may be a shadow map. */
        SDL_GPUStoreOp depth_store = layout.resolving && s->desc.samples > 1
                                         ? SDL_GPU_STOREOP_DONT_CARE : SDL_GPU_STOREOP_STORE;
        dt.store_op = depth_store;
        dt.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
        dt.stencil_store_op = depth_store;
        /* Not the screen's, for the same reason as the screen, nor a
           multisampled one, which isn't stored. */
        dt.cycle = d->clear_depth != 0 && d->depth.id != gfx.screen_depth.id &&
                   s->desc.samples < 2;
    }
    SDL_GPUCommandBuffer *cb = gfx_cmd();
    if (!cb) return 0;
    gfx.pass = SDL_BeginGPURenderPass(cb, ct, (Uint32)t.ncolor, t.has_depth ? &dt : NULL);
    if (!gfx.pass) return gfx_sdl_fail("beginning a render pass");
    for (int i = 0; i < t.ncolor; i++) layout.color[i]->discarded = d->resolve[i].id != 0;
    if (depth_slot) depth_slot->discarded = dt.store_op == SDL_GPU_STOREOP_DONT_CARE;
    gfx.targets = t;
    gfx.pipeline.id = 0;
    gfx.cur_stats.render_passes++;
    gfx_reset_bindings();
    SDL_GPUViewport vp = { 0, 0, (float)w, (float)h, 0, 1 };
    SDL_SetGPUViewport(gfx.pass, &vp);
    SDL_Rect sc = { 0, 0, (int)w, (int)h };
    SDL_SetGPUScissor(gfx.pass, &sc);
    return 1;
}

void k_gfx_end_pass(void) {
    if (!gfx.pass) {
        gfx_misuse("end_pass with no render pass begun");
        return;
    }
    SDL_EndGPURenderPass(gfx.pass);
    gfx.pass = NULL;
    gfx.pipeline.id = 0;
}

void k_gfx_bind_pipeline(k_gfx_pipeline p) {
    /* A failed bind cannot leave a previous pipeline drawable. */
    gfx.pipeline.id = 0;
    gfx_pipeline_slot *s = (gfx_pipeline_slot *)gfx_table_get(&gfx.pipelines, p.id);
    if (!s) return;
    if (!gfx.pass) {
        s->stats.bind_rejects++;
        gfx_misuse("bind_pipeline outside a render pass");
        return;
    }
    SDL_GPUGraphicsPipeline *gp = gfx_pipeline_for(s, &gfx.targets, false);
    if (!gp) {
        s->stats.bind_rejects++;
        return;
    }
    SDL_BindGPUGraphicsPipeline(gfx.pass, gp);
    gfx.pipeline = p;
}

void k_gfx_bind_vertex_buffer(int64_t slot, k_gfx_buffer b, int64_t offset) {
    if (!gfx.pass) {
        gfx_misuse("bind_vertex_buffer outside a render pass");
        return;
    }
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return;
    if (slot < 0 || slot > 1 || offset < 0 || offset >= s->size ||
        !(s->usage & SDL_GPU_BUFFERUSAGE_VERTEX)) {
        gfx_misuse("bind_vertex_buffer: slot %lld (0, or 1 for instances), offset %lld, of a "
                   "BUFFER_VERTEX buffer", (long long)slot, (long long)offset);
        return;
    }
    SDL_GPUBufferBinding bb = { s->buf, (Uint32)offset };
    SDL_BindGPUVertexBuffers(gfx.pass, (Uint32)slot, &bb, 1);
    gfx.vbufs_bound |= 1u << slot;
}

void k_gfx_bind_index_buffer(k_gfx_buffer b, int64_t index_size, int64_t offset) {
    if (!gfx.pass) {
        gfx_misuse("bind_index_buffer outside a render pass");
        return;
    }
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return;
    if ((index_size != 2 && index_size != 4) || offset < 0 || offset >= s->size ||
        !(s->usage & SDL_GPU_BUFFERUSAGE_INDEX)) {
        gfx_misuse("bind_index_buffer: indices of 2 or 4 bytes, not %lld, from a BUFFER_INDEX "
                   "buffer", (long long)index_size);
        return;
    }
    SDL_GPUBufferBinding bb = { s->buf, (Uint32)offset };
    SDL_BindGPUIndexBuffer(gfx.pass, &bb, index_size == 2 ? SDL_GPU_INDEXELEMENTSIZE_16BIT
                                                          : SDL_GPU_INDEXELEMENTSIZE_32BIT);
    gfx.index_bound = true;
}

/* The pass a stage's bindings go to; a misuse if it is not begun. */
static bool gfx_stage_pass(int64_t stage, int64_t slot, const char *what) {
    if (stage < K_GFX_VERTEX || stage > K_GFX_COMPUTE)
        return gfx_misuse("%s: stage %lld is not VERTEX, FRAGMENT or COMPUTE", what,
                          (long long)stage);
    if (slot < 0 || slot > 31) return gfx_misuse("%s: slot %lld", what, (long long)slot);
    if (stage == K_GFX_COMPUTE ? !gfx.cpass : !gfx.pass)
        return gfx_misuse("%s for the %s stage outside a %s pass", what, gfx_stage_name(stage),
                          stage == K_GFX_COMPUTE ? "compute" : "render");
    return true;
}

void k_gfx_bind_texture(int64_t stage, int64_t slot, k_gfx_texture t, k_gfx_sampler smp) {
    if (!gfx_stage_pass(stage, slot, "bind_texture")) return;
    gfx_texture_slot *s = gfx_texture_slot_of(t);
    gfx_sampler_slot *ss = (gfx_sampler_slot *)gfx_table_get(&gfx.samplers, smp.id);
    if (!s || !ss) return;
    if (!(s->usage & SDL_GPU_TEXTUREUSAGE_SAMPLER)) {
        gfx_misuse("bind_texture: the texture was not created SAMPLED");
        return;
    }
    SDL_GPUTextureSamplerBinding b = { s->tex, ss->smp };
    if (stage == K_GFX_VERTEX) SDL_BindGPUVertexSamplers(gfx.pass, (Uint32)slot, &b, 1);
    else if (stage == K_GFX_FRAGMENT) SDL_BindGPUFragmentSamplers(gfx.pass, (Uint32)slot, &b, 1);
    else SDL_BindGPUComputeSamplers(gfx.cpass, (Uint32)slot, &b, 1);
    gfx.samplers_bound[stage] |= 1u << slot;
}

void k_gfx_bind_storage_texture(int64_t stage, int64_t slot, k_gfx_texture t) {
    if (!gfx_stage_pass(stage, slot, "bind_storage_texture")) return;
    gfx_texture_slot *s = gfx_texture_slot_of(t);
    if (!s) return;
    uint32_t need = stage == K_GFX_COMPUTE ? SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_READ
                                            : SDL_GPU_TEXTUREUSAGE_GRAPHICS_STORAGE_READ;
    if (!(s->usage & need)) {
        gfx_misuse("bind_storage_texture: the texture was not created %s",
                   stage == K_GFX_COMPUTE ? "COMPUTE_READ" : "STORAGE_READ");
        return;
    }
    if (stage == K_GFX_VERTEX) SDL_BindGPUVertexStorageTextures(gfx.pass, (Uint32)slot, &s->tex, 1);
    else if (stage == K_GFX_FRAGMENT)
        SDL_BindGPUFragmentStorageTextures(gfx.pass, (Uint32)slot, &s->tex, 1);
    else SDL_BindGPUComputeStorageTextures(gfx.cpass, (Uint32)slot, &s->tex, 1);
    gfx.textures_bound[stage] |= 1u << slot;
}

void k_gfx_bind_storage_buffer(int64_t stage, int64_t slot, k_gfx_buffer b) {
    if (!gfx_stage_pass(stage, slot, "bind_storage_buffer")) return;
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return;
    uint32_t need = stage == K_GFX_COMPUTE ? SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ
                                            : SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
    if (!(s->usage & need)) {
        gfx_misuse("bind_storage_buffer: the buffer was not created %s",
                   stage == K_GFX_COMPUTE ? "BUFFER_COMPUTE_READ" : "BUFFER_STORAGE");
        return;
    }
    if (stage == K_GFX_VERTEX) SDL_BindGPUVertexStorageBuffers(gfx.pass, (Uint32)slot, &s->buf, 1);
    else if (stage == K_GFX_FRAGMENT)
        SDL_BindGPUFragmentStorageBuffers(gfx.pass, (Uint32)slot, &s->buf, 1);
    else SDL_BindGPUComputeStorageBuffers(gfx.cpass, (Uint32)slot, &s->buf, 1);
    gfx.buffers_bound[stage] |= 1u << slot;
}

static gfx_pipeline_slot *gfx_bound_graphics(void) {
    return (gfx_pipeline_slot *)gfx_table_find(&gfx.pipelines, gfx.pipeline.id);
}

static gfx_compute_slot *gfx_bound_compute(void) {
    return (gfx_compute_slot *)gfx_table_find(&gfx.computes, gfx.compute.id);
}

/* What a stage of the bound pipeline declares, or NULL with none bound. */
static const gfx_shader_info *gfx_bound_info(int64_t stage) {
    if (stage == K_GFX_COMPUTE) {
        gfx_compute_slot *s = gfx_bound_compute();
        return s ? &s->info : NULL;
    }
    gfx_pipeline_slot *p = gfx_bound_graphics();
    if (!p) return NULL;
    return stage == K_GFX_VERTEX ? &p->vs->info : &p->fs->info;
}

void k_gfx_push_uniforms(int64_t stage, int64_t slot, k_gfx_bytes data) {
    if (!gfx_need_device("push_uniforms")) return;
    if (stage < K_GFX_VERTEX || stage > K_GFX_COMPUTE || slot < 0 || slot > 3) {
        gfx_misuse("push_uniforms: stage %lld, slot %lld (0 to 3)", (long long)stage,
                   (long long)slot);
        return;
    }
    if (data.len <= 0 || data.len > 32768) {
        gfx_misuse("push_uniforms: %lld bytes (1 to 32768)", (long long)data.len);
        return;
    }
    /* The check v1 makes against the shader: the size. A K struct is
       packed, where a uniform block is laid out by std140, which aligns a
       vec3 or vec4 to 16 bytes; `pad` fields make up the difference. */
    const gfx_shader_info *info = gfx_bound_info(stage);
    if (info && slot < info->num_uniform_buffers && info->uniform_sizes[slot] != data.len) {
        gfx_misuse("push_uniforms: the %s shader's uniform block %lld is %u bytes by std140, "
                   "and %lld were pushed", gfx_stage_name(stage), (long long)slot,
                   info->uniform_sizes[slot], (long long)data.len);
        return;
    }
    SDL_GPUCommandBuffer *cb = gfx_cmd();
    if (!cb) return;
    if (stage == K_GFX_VERTEX)
        SDL_PushGPUVertexUniformData(cb, (Uint32)slot, data.data, (Uint32)data.len);
    else if (stage == K_GFX_FRAGMENT)
        SDL_PushGPUFragmentUniformData(cb, (Uint32)slot, data.data, (Uint32)data.len);
    else
        SDL_PushGPUComputeUniformData(cb, (Uint32)slot, data.data, (Uint32)data.len);
    gfx.uniforms_pushed[stage] |= 1u << slot;
}

void k_gfx_viewport(float x, float y, float w, float h) {
    if (!gfx.pass) {
        gfx_misuse("viewport outside a render pass");
        return;
    }
    SDL_GPUViewport vp = { x, y, w, h, 0, 1 };
    SDL_SetGPUViewport(gfx.pass, &vp);
}

void k_gfx_scissor(int64_t x, int64_t y, int64_t w, int64_t h) {
    if (!gfx.pass) {
        gfx_misuse("scissor outside a render pass");
        return;
    }
    SDL_Rect r = { (int)x, (int)y, (int)w, (int)h };
    SDL_SetGPUScissor(gfx.pass, &r);
}

/* Checks that the shaders of `stage` get everything they read. */
static bool gfx_stage_ready(int64_t stage, const gfx_shader_info *info, const char *what) {
    struct {
        uint32_t count, bound;
        const char *kind, *how;
    } need[] = {
        { info->num_samplers, gfx.samplers_bound[stage], "sampler", "bind_texture" },
        { info->num_storage_textures_ro, gfx.textures_bound[stage], "storage texture",
          "bind_storage_texture" },
        { info->num_storage_buffers_ro, gfx.buffers_bound[stage], "storage buffer",
          "bind_storage_buffer" },
        { info->num_uniform_buffers, gfx.uniforms_pushed[stage], "uniform block",
          "push_uniforms" },
    };
    for (int i = 0; i < 4; i++)
        for (uint32_t slot = 0; slot < need[i].count; slot++)
            if (!(need[i].bound & (1u << slot)))
                return gfx_misuse("%s: the %s shader reads %s %u, which no %s gave it", what,
                                  gfx_stage_name(stage), need[i].kind, slot, need[i].how);
    return true;
}

static bool gfx_ready_to_draw(const char *what) {
    if (!gfx.pass) return gfx_misuse("%s outside a render pass", what);
    gfx_pipeline_slot *p = gfx_bound_graphics();
    if (!p) return gfx_misuse("%s with no pipeline bound", what);
    uint32_t missing = p->vbuf_mask & ~gfx.vbufs_bound;
    if (missing)
        return gfx_misuse("%s: the pipeline reads vertex buffer %d, which is not bound", what,
                          missing & 1 ? 0 : 1);
    return gfx_stage_ready(K_GFX_VERTEX, &p->vs->info, what) &&
           gfx_stage_ready(K_GFX_FRAGMENT, &p->fs->info, what);
}

void k_gfx_draw(int64_t vertices, int64_t instances, int64_t first_vertex,
                 int64_t first_instance) {
    if (!gfx_ready_to_draw("draw")) return;
    if (vertices < 0 || instances < 0 || first_vertex < 0 || first_instance < 0) {
        gfx_misuse("draw: a negative count");
        return;
    }
    SDL_DrawGPUPrimitives(gfx.pass, (Uint32)vertices, (Uint32)instances, (Uint32)first_vertex,
                          (Uint32)first_instance);
    gfx.cur_stats.draw_calls++;
}

void k_gfx_draw_indexed(int64_t indices, int64_t instances, int64_t first_index,
                         int64_t vertex_offset, int64_t first_instance) {
    if (!gfx_ready_to_draw("draw_indexed")) return;
    if (!gfx.index_bound) {
        gfx_misuse("draw_indexed with no index buffer bound");
        return;
    }
    if (indices < 0 || instances < 0 || first_index < 0 || first_instance < 0) {
        gfx_misuse("draw_indexed: a negative count");
        return;
    }
    SDL_DrawGPUIndexedPrimitives(gfx.pass, (Uint32)indices, (Uint32)instances,
                                 (Uint32)first_index, (Sint32)vertex_offset,
                                 (Uint32)first_instance);
    gfx.cur_stats.draw_calls++;
}

void k_gfx_draw_indirect(k_gfx_buffer b, int64_t offset, int64_t draw_count) {
    if (!gfx_ready_to_draw("draw_indirect")) return;
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return;
    if (!(s->usage & SDL_GPU_BUFFERUSAGE_INDIRECT)) {
        gfx_misuse("draw_indirect: buffer was not created BUFFER_INDIRECT");
        return;
    }
    if (offset < 0 || draw_count < 0 || draw_count > (int64_t)0x7ffffff ||
        offset + draw_count * (int64_t)sizeof(SDL_GPUIndirectDrawCommand) > (int64_t)s->size) {
        gfx_misuse("draw_indirect: %lld draws at offset %lld exceed buffer of %u bytes",
                   (long long)draw_count, (long long)offset, s->size);
        return;
    }
    if (!draw_count) return;
    SDL_DrawGPUPrimitivesIndirect(gfx.pass, s->buf, (Uint32)offset, (Uint32)draw_count);
    gfx.cur_stats.indirect_draws += draw_count;
}

void k_gfx_draw_indexed_indirect(k_gfx_buffer b, int64_t offset, int64_t draw_count) {
    if (!gfx_ready_to_draw("draw_indexed_indirect")) return;
    if (!gfx.index_bound) {
        gfx_misuse("draw_indexed_indirect with no index buffer bound");
        return;
    }
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return;
    if (!(s->usage & SDL_GPU_BUFFERUSAGE_INDIRECT)) {
        gfx_misuse("draw_indexed_indirect: buffer was not created BUFFER_INDIRECT");
        return;
    }
    if (offset < 0 || draw_count < 0 || draw_count > (int64_t)0x7ffffff ||
        offset + draw_count * (int64_t)sizeof(SDL_GPUIndexedIndirectDrawCommand) > (int64_t)s->size) {
        gfx_misuse("draw_indexed_indirect: %lld draws at offset %lld exceed buffer of %u bytes",
                   (long long)draw_count, (long long)offset, s->size);
        return;
    }
    if (!draw_count) return;
    SDL_DrawGPUIndexedPrimitivesIndirect(gfx.pass, s->buf, (Uint32)offset, (Uint32)draw_count);
    gfx.cur_stats.indirect_draws += draw_count;
}

/* --- compute ----------------------------------------------------------------- */

uint8_t k_gfx_begin_compute(k_gfx_buffer_slice rw_buffers, k_gfx_texture_slice rw_textures) {
    if (!gfx_need_device("begin_compute")) return 0;
    gfx_end_copy_batch_internal();
    if (gfx.pass || gfx.cpass)
        return gfx_misuse("begin_compute inside a %s pass: end it first",
                          gfx.pass ? "render" : "compute");
    if (rw_buffers.len > 8 || rw_textures.len > 8)
        return gfx_misuse("begin_compute: at most 8 read-write buffers and 8 textures");
    SDL_GPUStorageBufferReadWriteBinding bb[8];
    SDL_GPUStorageTextureReadWriteBinding tb[8];
    for (int64_t i = 0; i < rw_buffers.len; i++) {
        gfx_buffer_slot *s = gfx_buffer_slot_of(rw_buffers.data[i]);
        if (!s) return 0;
        if (!(s->usage & SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE))
            return gfx_misuse("begin_compute: read-write buffer %lld was not created "
                              "BUFFER_COMPUTE_WRITE", (long long)i);
        SDL_zero(bb[i]);
        bb[i].buffer = s->buf;
    }
    for (int64_t i = 0; i < rw_textures.len; i++) {
        gfx_texture_slot *s = gfx_texture_slot_of(rw_textures.data[i]);
        if (!s) return 0;
        if (!(s->usage & (SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE |
                          SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE)))
            return gfx_misuse("begin_compute: read-write texture %lld was not created "
                              "COMPUTE_WRITE or COMPUTE_READ_WRITE", (long long)i);
        SDL_zero(tb[i]);
        tb[i].texture = s->tex;
    }
    SDL_GPUCommandBuffer *cb = gfx_cmd();
    if (!cb) return 0;
    gfx.cpass = SDL_BeginGPUComputePass(cb, tb, (Uint32)rw_textures.len, bb,
                                        (Uint32)rw_buffers.len);
    if (!gfx.cpass) return gfx_sdl_fail("beginning a compute pass");
    gfx.compute.id = 0;
    gfx.compute_rw_buffers = (int)rw_buffers.len;
    gfx.compute_rw_textures = (int)rw_textures.len;
    gfx.samplers_bound[K_GFX_COMPUTE] = gfx.textures_bound[K_GFX_COMPUTE] = 0;
    gfx.buffers_bound[K_GFX_COMPUTE] = 0;
    return 1;
}

uint8_t k_gfx_begin_compute_targets(k_gfx_buffer_slice rw_buffers,
                                    k_gfx_compute_tex_target_slice rw_textures) {
    if (!gfx_need_device("begin_compute_targets")) return 0;
    gfx_end_copy_batch_internal();
    if (gfx.pass || gfx.cpass)
        return gfx_misuse("begin_compute_targets inside a %s pass: end it first",
                          gfx.pass ? "render" : "compute");
    if (rw_buffers.len > 8 || rw_textures.len > 8)
        return gfx_misuse("begin_compute_targets: at most 8 read-write buffers and 8 textures");
    SDL_GPUStorageBufferReadWriteBinding bb[8];
    SDL_GPUStorageTextureReadWriteBinding tb[8];
    for (int64_t i = 0; i < rw_buffers.len; i++) {
        gfx_buffer_slot *s = gfx_buffer_slot_of(rw_buffers.data[i]);
        if (!s) return 0;
        if (!(s->usage & SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE))
            return gfx_misuse("begin_compute_targets: read-write buffer %lld was not created "
                              "BUFFER_COMPUTE_WRITE", (long long)i);
        SDL_zero(bb[i]);
        bb[i].buffer = s->buf;
    }
    for (int64_t i = 0; i < rw_textures.len; i++) {
        k_gfx_compute_tex_target t = rw_textures.data[i];
        gfx_texture_slot *s = gfx_texture_slot_of(t.tex);
        if (!s) return 0;
        if (!(s->usage & (SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_WRITE |
                          SDL_GPU_TEXTUREUSAGE_COMPUTE_STORAGE_SIMULTANEOUS_READ_WRITE)))
            return gfx_misuse("begin_compute_targets: read-write texture %lld was not created "
                              "COMPUTE_WRITE or COMPUTE_READ_WRITE", (long long)i);
        int32_t layers = s->desc.kind == K_GFX_TEXTURE_CUBE ? 6
                       : (s->desc.kind == K_GFX_TEXTURE_2D || s->desc.kind == K_GFX_TEXTURE_3D) ? 1
                       : s->desc.depth;
        if (t.mip < 0 || t.mip >= s->desc.mips || t.layer < 0 || t.layer >= layers)
            return gfx_misuse("begin_compute_targets: texture %lld has no mip %d, layer %d",
                              (long long)i, t.mip, t.layer);
        SDL_zero(tb[i]);
        tb[i].texture = s->tex;
        tb[i].mip_level = (Uint32)t.mip;
        tb[i].layer = (Uint32)t.layer;
        tb[i].cycle = t.cycle != 0;
    }
    SDL_GPUCommandBuffer *cb = gfx_cmd();
    if (!cb) return 0;
    gfx.cpass = SDL_BeginGPUComputePass(cb, tb, (Uint32)rw_textures.len, bb,
                                        (Uint32)rw_buffers.len);
    if (!gfx.cpass) return gfx_sdl_fail("beginning a compute pass");
    gfx.compute.id = 0;
    gfx.compute_rw_buffers = (int)rw_buffers.len;
    gfx.compute_rw_textures = (int)rw_textures.len;
    gfx.samplers_bound[K_GFX_COMPUTE] = gfx.textures_bound[K_GFX_COMPUTE] = 0;
    gfx.buffers_bound[K_GFX_COMPUTE] = 0;
    return 1;
}

void k_gfx_end_compute(void) {
    if (!gfx.cpass) {
        gfx_misuse("end_compute with no compute pass begun");
        return;
    }
    SDL_EndGPUComputePass(gfx.cpass);
    gfx.cpass = NULL;
    gfx.compute.id = 0;
}

void k_gfx_bind_compute_pipeline(k_gfx_compute_pipeline p) {
    gfx.compute.id = 0;
    if (!gfx.cpass) {
        gfx_misuse("bind_compute_pipeline outside a compute pass");
        return;
    }
    gfx_compute_slot *s = (gfx_compute_slot *)gfx_table_get(&gfx.computes, p.id);
    if (!s) return;
    if (s->info.num_storage_buffers_rw != gfx.compute_rw_buffers ||
        s->info.num_storage_textures_rw != gfx.compute_rw_textures) {
        gfx_misuse("bind_compute_pipeline: the shader writes %d buffer(s) and %d texture(s), "
                   "and begin_compute was given %d and %d", s->info.num_storage_buffers_rw,
                   s->info.num_storage_textures_rw, gfx.compute_rw_buffers,
                   gfx.compute_rw_textures);
        return;
    }
    SDL_BindGPUComputePipeline(gfx.cpass, s->p);
    gfx.compute = p;
}

void k_gfx_dispatch(int64_t x, int64_t y, int64_t z) {
    if (!gfx.cpass) {
        gfx_misuse("dispatch outside a compute pass");
        return;
    }
    gfx_compute_slot *p = gfx_bound_compute();
    if (!p) {
        gfx_misuse("dispatch with no compute pipeline bound");
        return;
    }
    if (x < 0 || y < 0 || z < 0) {
        gfx_misuse("dispatch: a negative group count");
        return;
    }
    if (!gfx_stage_ready(K_GFX_COMPUTE, &p->info, "dispatch")) return;
    SDL_DispatchGPUCompute(gfx.cpass, (Uint32)x, (Uint32)y, (Uint32)z);
    gfx.cur_stats.compute_dispatches++;
}

void k_gfx_dispatch_indirect(k_gfx_buffer b, int64_t offset) {
    if (!gfx.cpass) {
        gfx_misuse("dispatch_indirect outside a compute pass");
        return;
    }
    gfx_compute_slot *p = gfx_bound_compute();
    if (!p) {
        gfx_misuse("dispatch_indirect with no compute pipeline bound");
        return;
    }
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return;
    if (!(s->usage & SDL_GPU_BUFFERUSAGE_INDIRECT)) {
        gfx_misuse("dispatch_indirect: buffer was not created BUFFER_INDIRECT");
        return;
    }
    if (offset < 0 || offset + (int64_t)sizeof(SDL_GPUIndirectDispatchCommand) > (int64_t)s->size) {
        gfx_misuse("dispatch_indirect: offset %lld exceeds buffer of %u bytes",
                   (long long)offset, s->size);
        return;
    }
    if (!gfx_stage_ready(K_GFX_COMPUTE, &p->info, "dispatch_indirect")) return;
    SDL_DispatchGPUComputeIndirect(gfx.cpass, s->buf, (Uint32)offset);
    gfx.cur_stats.compute_dispatches++;
}

/* The gfx layer: buffers, textures and samplers, and moving data between
   them and the program. */

#include "gfx_internal.h"

#include <stdlib.h>

/* --- formats --------------------------------------------------------------- */

bool gfx_texture_format(int32_t format, SDL_GPUTextureFormat *out) {
    switch (format) {
        case K_GFX_RGBA8: *out = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM; return true;
        case K_GFX_BGRA8: *out = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM; return true;
        case K_GFX_RGBA8_SRGB: *out = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB; return true;
        case K_GFX_R8: *out = SDL_GPU_TEXTUREFORMAT_R8_UNORM; return true;
        case K_GFX_RG8: *out = SDL_GPU_TEXTUREFORMAT_R8G8_UNORM; return true;
        case K_GFX_RGBA16F: *out = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT; return true;
        case K_GFX_RGBA32F: *out = SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT; return true;
        case K_GFX_R16F: *out = SDL_GPU_TEXTUREFORMAT_R16_FLOAT; return true;
        case K_GFX_RG16F: *out = SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT; return true;
        case K_GFX_R32F: *out = SDL_GPU_TEXTUREFORMAT_R32_FLOAT; return true;
        case K_GFX_RG32F: *out = SDL_GPU_TEXTUREFORMAT_R32G32_FLOAT; return true;
        case K_GFX_R32UI: *out = SDL_GPU_TEXTUREFORMAT_R32_UINT; return true;
        case K_GFX_RGBA8UI: *out = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UINT; return true;
        case K_GFX_RGB10A2: *out = SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM; return true;
        case K_GFX_RG11B10F: *out = SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT; return true;
        case K_GFX_DEPTH16: *out = SDL_GPU_TEXTUREFORMAT_D16_UNORM; return true;
        case K_GFX_DEPTH24: *out = SDL_GPU_TEXTUREFORMAT_D24_UNORM; return true;
        case K_GFX_DEPTH32F: *out = SDL_GPU_TEXTUREFORMAT_D32_FLOAT; return true;
        case K_GFX_DEPTH24_STENCIL8: *out = SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT; return true;
        case K_GFX_BC1: *out = SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM; return true;
        case K_GFX_BC3: *out = SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM; return true;
        case K_GFX_BC7: *out = SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM; return true;
        case K_GFX_ASTC_4x4: *out = SDL_GPU_TEXTUREFORMAT_ASTC_4x4_UNORM; return true;
        case K_GFX_ASTC_5x5: *out = SDL_GPU_TEXTUREFORMAT_ASTC_5x5_UNORM; return true;
        case K_GFX_ASTC_6x6: *out = SDL_GPU_TEXTUREFORMAT_ASTC_6x6_UNORM; return true;
        case K_GFX_ASTC_8x8: *out = SDL_GPU_TEXTUREFORMAT_ASTC_8x8_UNORM; return true;
        case K_GFX_DEPTH:
            /* 32-bit float where it can be sampled too, as for a shadow map. */
            *out = gfx.dev && SDL_GPUTextureSupportsFormat(
                                  gfx.dev, SDL_GPU_TEXTUREFORMAT_D32_FLOAT, SDL_GPU_TEXTURETYPE_2D,
                                  SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET |
                                      SDL_GPU_TEXTUREUSAGE_SAMPLER)
                       ? SDL_GPU_TEXTUREFORMAT_D32_FLOAT
                       : SDL_GPU_TEXTUREFORMAT_D24_UNORM;
            return true;
        default:
            return false;
    }
}

/* BC and ASTC: sampled only, uploaded in whole blocks. */
static bool gfx_is_compressed(int32_t format) {
    return format >= K_GFX_BC1 && format <= K_GFX_ASTC_8x8;
}

static bool gfx_is_depth(SDL_GPUTextureFormat f) {
    return f == SDL_GPU_TEXTUREFORMAT_D16_UNORM || f == SDL_GPU_TEXTUREFORMAT_D24_UNORM ||
           f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT || f == SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT ||
           f == SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT;
}

const char *gfx_stage_name(int64_t stage) {
    return stage == K_GFX_VERTEX ? "vertex" : stage == K_GFX_FRAGMENT ? "fragment" : "compute";
}

gfx_texture_slot *gfx_texture_slot_of(k_gfx_texture t) {
    return (gfx_texture_slot *)gfx_table_get(&gfx.textures, t.id);
}

gfx_buffer_slot *gfx_buffer_slot_of(k_gfx_buffer b) {
    return (gfx_buffer_slot *)gfx_table_get(&gfx.buffers, b.id);
}

/* --- transfers ------------------------------------------------------------- */

/* A mapped upload or download buffer of `size` bytes. */
static SDL_GPUTransferBuffer *gfx_transfer(uint32_t size, bool upload) {
    SDL_GPUTransferBufferCreateInfo ci;
    SDL_zero(ci);
    ci.usage = upload ? SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD : SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    ci.size = size;
    SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(gfx.dev, &ci);
    if (!tb) gfx_sdl_fail("creating a transfer buffer");
    return tb;
}

/* Uploads up to GFX_STAGING_SIZE bytes are packed one after another into a
   single upload buffer of that size, kept for the device's life. Creating
   and releasing a transfer buffer for every upload costs a tenth of a
   millisecond or more each time on Direct3D 12, which a few small uploads a
   frame add up to.

   Each upload takes the next free region, mapped without cycling: nothing
   pending reads a region not yet handed out. When the next upload doesn't
   fit, the buffer is mapped with cycling and filling starts again at 0;
   SDL hands over memory it already holds once the copies from it are done,
   and only creates another copy of the whole buffer while they are pending,
   so there are only ever a few. Larger uploads (a mesh or a texture loaded
   once) get a buffer of their own.

   Texture uploads start on a 512-byte boundary, Direct3D 12's placement
   alignment (otherwise SDL copies the data again into a temporary buffer of
   its own); that is also a multiple of every texel block size, as Vulkan
   asks. Buffer uploads start on a 16-byte one. */
#define GFX_STAGING_SIZE (16u << 20)
static SDL_GPUTransferBuffer *gfx_staging;
static uint32_t gfx_staging_used;

/* Mapped memory for an upload of `size` bytes, starting at *offset in the
   transfer buffer *tb; give *tb to gfx_staging_done after the copy. */
static uint8_t *gfx_staging_map(uint32_t size, uint32_t align, SDL_GPUTransferBuffer **tb,
                                uint32_t *offset) {
    *offset = 0;
    if (size > GFX_STAGING_SIZE) {
        *tb = gfx_transfer(size, true);
        return *tb ? (uint8_t *)SDL_MapGPUTransferBuffer(gfx.dev, *tb, false) : NULL;
    }
    if (!gfx_staging) {
        gfx_staging = gfx_transfer(GFX_STAGING_SIZE, true);
        gfx_staging_used = 0;
    }
    *tb = gfx_staging;
    if (!gfx_staging) return NULL;
    uint32_t at = (gfx_staging_used + align - 1) & ~(align - 1);
    bool cycle = at > GFX_STAGING_SIZE - size;
    if (cycle) at = 0;
    uint8_t *p = (uint8_t *)SDL_MapGPUTransferBuffer(gfx.dev, gfx_staging, cycle);
    if (!p) return NULL;
    gfx_staging_used = at + size;
    *offset = at;
    return p + at;
}

/* After the copy from a gfx_staging_map's buffer is recorded. */
static void gfx_staging_done(SDL_GPUTransferBuffer *tb) {
    if (tb != gfx_staging) SDL_ReleaseGPUTransferBuffer(gfx.dev, tb);
}

/* Only the queue fence in gfx_finish covers all prior uploads, including
   fresh-resource submissions. Ordinary frame submission cannot rewind the
   arena: the driver may still be reading those bytes. Keep the allocation. */
void gfx_staging_retire(void) {
    gfx_staging_used = 0;
}

void gfx_staging_close(void) {
    if (gfx_staging && gfx.dev) SDL_ReleaseGPUTransferBuffer(gfx.dev, gfx_staging);
    gfx_staging = NULL;
    gfx_staging_used = 0;
}

void gfx_end_copy_batch_internal(void) {
    if (gfx.copy_pass) {
        SDL_EndGPUCopyPass(gfx.copy_pass);
        gfx.copy_pass = NULL;
    }
    gfx.copy_batch_active = false;
}

uint8_t k_gfx_begin_copy_batch(void) {
    if (!gfx_need_device("begin_copy_batch")) return 0;
    if (gfx.pass || gfx.cpass)
        return gfx_misuse("begin_copy_batch inside a %s pass: end it first",
                          gfx.pass ? "render" : "compute");
    if (gfx.copy_batch_active) return 1;
    SDL_GPUCommandBuffer *cb = gfx_cmd();
    if (!cb) return 0;
    gfx.copy_pass = SDL_BeginGPUCopyPass(cb);
    if (!gfx.copy_pass) return gfx_sdl_fail("beginning a copy batch");
    gfx.copy_batch_active = true;
    gfx.copy_passes++;
    return 1;
}

void k_gfx_end_copy_batch(void) {
    if (!gfx.dev) return;
    gfx_end_copy_batch_internal();
}

static SDL_GPUCopyPass *gfx_copy_pass_begin(SDL_GPUCommandBuffer *cb, bool fresh, bool *owns_pass) {
    if (!fresh && gfx.copy_batch_active && gfx.copy_pass) {
        *owns_pass = false;
        return gfx.copy_pass;
    }
    *owns_pass = true;
    gfx.copy_passes++;
    return SDL_BeginGPUCopyPass(cb);
}

static void gfx_copy_pass_end(SDL_GPUCopyPass *cp, bool owns_pass) {
    if (owns_pass && cp) SDL_EndGPUCopyPass(cp);
}

/* Where a copy is recorded. A new resource's first contents go through a
   command buffer of their own, submitted at once: it can be created
   anywhere, even inside a pass, and nothing earlier can be using it. Any
   other copy goes into the command buffer being recorded, in program order
   with the draws around it, and so cannot happen inside a pass. */
static SDL_GPUCommandBuffer *gfx_copy_cmd(bool fresh, const char *what) {
    if (fresh) {
        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(gfx.dev);
        if (!cb) gfx_sdl_fail("acquiring a command buffer");
        return cb;
    }
    if (gfx.pass || gfx.cpass) {
        gfx_misuse("%s inside a %s pass: copies happen between passes", what,
                   gfx.pass ? "render" : "compute");
        return NULL;
    }
    return gfx_cmd();
}

static bool gfx_copy_done(SDL_GPUCommandBuffer *cb, bool fresh) {
    if (!fresh) return true;
    return SDL_SubmitGPUCommandBuffer(cb) || gfx_sdl_fail("submitting an upload");
}

/* Writes `len` bytes of `data` and then `zeros` zero bytes into `buf` at
   `offset`. `cycle` lets SDL give the buffer fresh memory when a draw still
   pending uses the old, for a rewrite of the whole buffer only. */
static bool gfx_upload_buffer(SDL_GPUBuffer *buf, uint32_t offset, const void *data,
                              uint32_t len, uint32_t zeros, bool fresh, bool cycle,
                              const char *what) {
    uint32_t total = len + zeros;
    if (!total) return true;
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(fresh, what);
    if (!cb) return false;
    SDL_GPUTransferBuffer *tb = NULL;
    uint32_t at;
    uint8_t *p = gfx_cov_fi("pkg.gfx.upload_buf") ? NULL : gfx_staging_map(total, 16, &tb, &at);
    if (!p) {
        if (tb) gfx_staging_done(tb);
        if (fresh) SDL_CancelGPUCommandBuffer(cb);
        return false;
    }
    if (len) memcpy(p, data, len);
    if (zeros) memset(p + len, 0, zeros);
    SDL_UnmapGPUTransferBuffer(gfx.dev, tb);
    bool owns_cp = true;
    SDL_GPUCopyPass *cp = gfx_copy_pass_begin(cb, fresh, &owns_cp);
    SDL_GPUTransferBufferLocation src = { tb, at };
    SDL_GPUBufferRegion dst = { buf, offset, total };
    SDL_UploadToGPUBuffer(cp, &src, &dst, cycle);
    gfx_copy_pass_end(cp, owns_cp);
    gfx_staging_done(tb);
    gfx.cur_stats.bytes_uploaded += total;
    return gfx_copy_done(cb, fresh);
}

/* --- buffers --------------------------------------------------------------- */

k_gfx_buffer k_gfx_create_buffer(int64_t usage, int64_t size, k_gfx_bytes data) {
    k_gfx_buffer h = { 0 };
    if (!gfx_need_device("buffer")) return h;
    if (size < data.len) size = data.len;
    if (size <= 0 || size > 0x7fffffff) {
        gfx_misuse("a buffer of %lld bytes", (long long)size);
        return h;
    }
    if (!usage || (usage & ~(int64_t)63)) {
        gfx_misuse("buffer usage %lld is not a combination of the BUFFER_ flags", (long long)usage);
        return h;
    }
    SDL_GPUBufferCreateInfo ci;
    SDL_zero(ci);
    ci.usage = (SDL_GPUBufferUsageFlags)usage;
    ci.size = (Uint32)size;
    SDL_GPUBuffer *buf = gfx_cov_fi("pkg.gfx.create_buf") ? NULL : SDL_CreateGPUBuffer(gfx.dev, &ci);
    if (!buf) {
        gfx_sdl_fail("creating a buffer");
        return h;
    }
    /* Zeroed past the data, rather than left as whatever the memory held. */
    if (!gfx_upload_buffer(buf, 0, data.data, (uint32_t)data.len, (uint32_t)(size - data.len),
                           true, false, "buffer")) {
        SDL_ReleaseGPUBuffer(gfx.dev, buf);
        return h;
    }
    gfx_buffer_slot *s = gfx_cov_fi("pkg.gfx.buf_table") ? NULL
                       : (gfx_buffer_slot *)gfx_table_add(&gfx.buffers, &h.id);
    if (!s) {
        SDL_ReleaseGPUBuffer(gfx.dev, buf);
        return h;
    }
    s->buf = buf;
    s->size = (uint32_t)size;
    s->usage = (uint32_t)usage;
    gfx.vram_bytes += (int64_t)size;
    return h;
}

uint8_t k_gfx_update_buffer(k_gfx_buffer b, int64_t offset, k_gfx_bytes data) {
    if (!gfx_need_device("update_buffer")) return 0;
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return 0;
    if (offset < 0 || data.len < 0 || offset + data.len > (int64_t)s->size)
        return gfx_misuse("update_buffer: %lld bytes at %lld do not fit a buffer of %u",
                          (long long)data.len, (long long)offset, s->size);
    bool whole = offset == 0 && data.len == (int64_t)s->size;
    return gfx_upload_buffer(s->buf, (uint32_t)offset, data.data, (uint32_t)data.len, 0, false,
                             whole, "update_buffer");
}

/* Reads back through a download buffer: the copy is recorded after all the
   work so far, and this waits for the GPU to get through it. */
uint8_t k_gfx_read_buffer(k_gfx_buffer b, int64_t offset, k_gfx_bytes out) {
    if (!gfx_need_device("read_buffer")) return 0;
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return 0;
    if (offset < 0 || out.len < 0 || offset + out.len > (int64_t)s->size)
        return gfx_misuse("read_buffer: %lld bytes at %lld are not all in a buffer of %u",
                          (long long)out.len, (long long)offset, s->size);
    if (!out.len) return 1;
    gfx_end_copy_batch_internal();
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(false, "read_buffer");
    if (!cb) return 0;
    SDL_GPUTransferBuffer *tb = gfx_transfer((uint32_t)out.len, false);
    if (!tb) return 0;
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_GPUBufferRegion src = { s->buf, (Uint32)offset, (Uint32)out.len };
    SDL_GPUTransferBufferLocation dst = { tb, 0 };
    SDL_DownloadFromGPUBuffer(cp, &src, &dst);
    SDL_EndGPUCopyPass(cp);
    bool ok = gfx_finish();
    if (ok) {
        void *p = SDL_MapGPUTransferBuffer(gfx.dev, tb, false);
        memcpy(out.data, p, (size_t)out.len);
        SDL_UnmapGPUTransferBuffer(gfx.dev, tb);
    }
    SDL_ReleaseGPUTransferBuffer(gfx.dev, tb);
    return ok;
}

uint8_t k_gfx_copy_buffer(k_gfx_buffer src, int64_t src_offset, k_gfx_buffer dst,
                          int64_t dst_offset, int64_t size) {
    if (!gfx_need_device("copy_buffer")) return 0;
    gfx_buffer_slot *ss = gfx_buffer_slot_of(src);
    gfx_buffer_slot *ds = gfx_buffer_slot_of(dst);
    if (!ss || !ds) return 0;
    if (src_offset < 0 || dst_offset < 0 || size < 0 ||
        src_offset + size > (int64_t)ss->size || dst_offset + size > (int64_t)ds->size)
        return gfx_misuse("copy_buffer: %lld bytes from %lld (of %u) to %lld (of %u) out of range",
                          (long long)size, (long long)src_offset, ss->size,
                          (long long)dst_offset, ds->size);
    if (!size) return 1;
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(false, "copy_buffer");
    if (!cb) return 0;
    bool owns_cp = true;
    SDL_GPUCopyPass *cp = gfx_copy_pass_begin(cb, false, &owns_cp);
    SDL_GPUBufferLocation s_loc = { ss->buf, (Uint32)src_offset };
    SDL_GPUBufferLocation d_loc = { ds->buf, (Uint32)dst_offset };
    SDL_CopyGPUBufferToBuffer(cp, &s_loc, &d_loc, (Uint32)size,
                              dst_offset == 0 && size == (int64_t)ds->size);
    gfx_copy_pass_end(cp, owns_cp);
    return 1;
}

int64_t k_gfx_buffer_size(k_gfx_buffer b) {
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    return s ? s->size : 0;
}

void k_gfx_release_buffer(k_gfx_buffer b) {
    if (!gfx_need_device("release_buffer")) return;
    gfx_buffer_slot *s = gfx_buffer_slot_of(b);
    if (!s) return;
    SDL_ReleaseGPUBuffer(gfx.dev, s->buf);
    gfx.vram_bytes -= (int64_t)s->size;
    if (gfx.vram_bytes < 0) gfx.vram_bytes = 0;
    gfx_table_remove(&gfx.buffers, b.id);
}

/* --- textures -------------------------------------------------------------- */

static int32_t gfx_mip_size(int32_t size, int32_t mip) {
    size >>= mip;
    return size < 1 ? 1 : size;
}

static SDL_GPUSampleCount gfx_samples(int32_t n) {
    switch (n) {
        case 2: return SDL_GPU_SAMPLECOUNT_2;
        case 4: return SDL_GPU_SAMPLECOUNT_4;
        case 8: return SDL_GPU_SAMPLECOUNT_8;
        default: return SDL_GPU_SAMPLECOUNT_1;
    }
}

k_gfx_texture k_gfx_create_texture(const k_gfx_texture_desc *desc) {
    k_gfx_texture h = { 0 };
    if (!gfx_need_device("texture")) return h;
    k_gfx_texture_desc d = *desc;
    SDL_GPUTextureFormat format;
    if (!gfx_texture_format(d.format, &format)) {
        gfx_misuse("texture format %d is not one of gfx's formats", d.format);
        return h;
    }
    if (d.kind < K_GFX_TEXTURE_2D || d.kind > K_GFX_TEXTURE_CUBE) {
        gfx_misuse("texture kind %d is not one of TEXTURE_2D, _2D_ARRAY, _3D or _CUBE", d.kind);
        return h;
    }
    if (d.width < 1 || d.height < 1 || d.width > 16384 || d.height > 16384) {
        gfx_misuse("a texture of %d x %d", d.width, d.height);
        return h;
    }
    if (d.kind == K_GFX_TEXTURE_CUBE && d.width != d.height) {
        gfx_misuse("a cube texture must be square, not %d x %d", d.width, d.height);
        return h;
    }
    if (d.kind == K_GFX_TEXTURE_2D || d.kind == K_GFX_TEXTURE_CUBE) d.depth = 1;
    if (d.depth < 1 || d.depth > 2048) {
        gfx_misuse("a texture %s of %d", d.kind == K_GFX_TEXTURE_3D ? "depth" : "layer count",
                   d.depth);
        return h;
    }
    if (d.samples != 2 && d.samples != 4 && d.samples != 8) d.samples = 1;
    int32_t largest = d.width > d.height ? d.width : d.height;
    if (d.kind == K_GFX_TEXTURE_3D && d.depth > largest) largest = d.depth;
    int32_t chain = 1;
    while (largest >> chain) chain++;
    if (d.mips <= 0 || d.mips > chain) d.mips = chain;
    uint32_t usage = (uint32_t)d.usage;
    if (!usage || (usage & ~127u)) {
        gfx_misuse("texture usage %d is not a combination of the usage flags", d.usage);
        return h;
    }
    bool depth = gfx_is_depth(format);
    if (depth != ((usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET) != 0)) {
        gfx_misuse(depth ? "a depth format needs DEPTH_TARGET usage"
                         : "DEPTH_TARGET usage needs a depth format");
        return h;
    }
    if (d.samples > 1 && (d.kind != K_GFX_TEXTURE_2D || d.mips != 1 ||
                          (usage & ~(uint32_t)(SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                                               SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET)))) {
        gfx_misuse("a multisampled texture is a 2D target with one mip, drawn into and resolved, "
                   "not sampled or stored to");
        return h;
    }
    /* Generating mips draws into each level, which needs a color target. */
    if (gfx_is_compressed(d.format) && usage != SDL_GPU_TEXTUREUSAGE_SAMPLER) {
        gfx_misuse("a compressed texture can only be SAMPLED");
        return h;
    }
    if (d.mips > 1 && (usage & SDL_GPU_TEXTUREUSAGE_SAMPLER) && !depth &&
        !gfx_is_compressed(d.format))
        usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    SDL_GPUTextureType type = (SDL_GPUTextureType)d.kind;
    if (!SDL_GPUTextureSupportsFormat(gfx.dev, format, type, usage)) {
        gfx_fail("this device does not support texture format %d with usage %u", d.format, usage);
        return h;
    }
    SDL_GPUSampleCount sc = gfx_samples(d.samples);
    if (sc != SDL_GPU_SAMPLECOUNT_1 &&
        (gfx_cov_fi("pkg.gfx.msaa_unsup") || !SDL_GPUTextureSupportsSampleCount(gfx.dev, format, sc))) {
        gfx_fail("this device does not support %dx MSAA for texture format %d", d.samples, d.format);
        return h;
    }
    SDL_GPUTextureCreateInfo ci;
    SDL_zero(ci);
    ci.type = type;
    ci.format = format;
    ci.usage = usage;
    ci.width = (Uint32)d.width;
    ci.height = (Uint32)d.height;
    ci.layer_count_or_depth = (Uint32)(d.kind == K_GFX_TEXTURE_CUBE ? 6 : d.depth);
    ci.num_levels = (Uint32)d.mips;
    ci.sample_count = sc;
    SDL_GPUTexture *tex = gfx_cov_fi("pkg.gfx.create_tex") ? NULL : SDL_CreateGPUTexture(gfx.dev, &ci);
    if (!tex) {
        gfx_sdl_fail("creating a texture");
        return h;
    }
    gfx_texture_slot *s = gfx_cov_fi("pkg.gfx.tex_table") ? NULL
                        : (gfx_texture_slot *)gfx_table_add(&gfx.textures, &h.id);
    if (!s) {
        SDL_ReleaseGPUTexture(gfx.dev, tex);
        return h;
    }
    s->tex = tex;
    s->format = format;
    s->usage = usage;
    s->desc = d;
    s->desc.usage = (int32_t)usage;
    int64_t est = 0;
    int32_t layers = d.kind == K_GFX_TEXTURE_CUBE ? 6 : (d.kind == K_GFX_TEXTURE_2D_ARRAY ? d.depth : 1);
    for (int32_t m = 0; m < d.mips; m++) {
        uint32_t mw = (uint32_t)gfx_mip_size(d.width, m);
        uint32_t mh = (uint32_t)gfx_mip_size(d.height, m);
        uint32_t md = d.kind == K_GFX_TEXTURE_3D ? (uint32_t)gfx_mip_size(d.depth, m) : (uint32_t)layers;
        est += (int64_t)SDL_CalculateGPUTextureFormatSize(format, mw, mh, md);
    }
    est *= (int64_t)(d.samples > 1 ? d.samples : 1);
    s->byte_size = est;
    gfx.vram_bytes += est;
    return h;
}

/* The region of `s` that `r` names, with w == 0 as the whole mip; a misuse
   if it is not all inside the texture. */
static bool gfx_region(gfx_texture_slot *s, const k_gfx_region *r, SDL_GPUTextureRegion *out,
                       const char *what) {
    const k_gfx_texture_desc *d = &s->desc;
    if (r->mip < 0 || r->mip >= d->mips)
        return gfx_misuse("%s: mip %d of a texture with %d", what, r->mip, d->mips);
    int32_t layers = d->kind == K_GFX_TEXTURE_CUBE ? 6
                   : d->kind == K_GFX_TEXTURE_2D_ARRAY ? d->depth : 1;
    if (r->layer < 0 || r->layer >= layers)
        return gfx_misuse("%s: layer %d of a texture with %d", what, r->layer, layers);
    int32_t mw = gfx_mip_size(d->width, r->mip), mh = gfx_mip_size(d->height, r->mip);
    int32_t md = d->kind == K_GFX_TEXTURE_3D ? gfx_mip_size(d->depth, r->mip) : 1;
    SDL_zero(*out);
    out->texture = s->tex;
    out->mip_level = (Uint32)r->mip;
    out->layer = (Uint32)r->layer;
    if (r->w == 0) {
        out->w = (Uint32)mw;
        out->h = (Uint32)mh;
        out->d = (Uint32)md;
        return true;
    }
    int32_t h = r->h ? r->h : 1, dd = r->d ? r->d : 1;
    if (r->x < 0 || r->y < 0 || r->z < 0 || r->w < 0 || h < 0 || dd < 0 || r->x + r->w > mw ||
        r->y + h > mh || r->z + dd > md)
        return gfx_misuse("%s: region %d,%d,%d + %d x %d x %d is outside the %d x %d x %d mip",
                          what, r->x, r->y, r->z, r->w, h, dd, mw, mh, md);
    out->x = (Uint32)r->x;
    out->y = (Uint32)r->y;
    out->z = (Uint32)r->z;
    out->w = (Uint32)r->w;
    out->h = (Uint32)h;
    out->d = (Uint32)dd;
    return true;
}

static bool gfx_texture_bytes(gfx_texture_slot *s, const SDL_GPUTextureRegion *reg, int64_t len,
                              const char *what) {
    /* Whole blocks: a compressed region's edges round up to them. */
    int64_t want = (int64_t)SDL_CalculateGPUTextureFormatSize(s->format, reg->w, reg->h, reg->d);
    if (len != want)
        return gfx_misuse("%s: %lld bytes for a %u x %u x %u region of %lld", what,
                          (long long)len, reg->w, reg->h, reg->d, (long long)want);
    return true;
}

static bool gfx_upload_texture(const SDL_GPUTextureRegion *reg, const void *data, uint32_t len,
                               bool fresh, const char *what) {
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(fresh, what);
    if (!cb) return false;
    SDL_GPUTransferBuffer *tb = NULL;
    uint32_t at;
    uint8_t *p = gfx_cov_fi("pkg.gfx.upload_tex") ? NULL : gfx_staging_map(len, 512, &tb, &at);
    if (!p) {
        if (tb) gfx_staging_done(tb);
        if (fresh) SDL_CancelGPUCommandBuffer(cb);
        return false;
    }
    memcpy(p, data, len);
    SDL_UnmapGPUTransferBuffer(gfx.dev, tb);
    bool owns_cp = true;
    SDL_GPUCopyPass *cp = gfx_copy_pass_begin(cb, fresh, &owns_cp);
    SDL_GPUTextureTransferInfo src;
    SDL_zero(src);
    src.transfer_buffer = tb;
    src.offset = at;
    /* 0: tightly packed, in whole blocks. Vulkan's row length must be whole
       blocks, which a compressed region's width need not be (2048 in 6x6). */
    src.pixels_per_row = 0;
    src.rows_per_layer = 0;
    SDL_UploadToGPUTexture(cp, &src, reg, false);
    gfx_copy_pass_end(cp, owns_cp);
    gfx_staging_done(tb);
    gfx.cur_stats.bytes_uploaded += len;
    return gfx_copy_done(cb, fresh);
}

uint8_t k_gfx_update_texture(k_gfx_texture t, const k_gfx_region *region, k_gfx_bytes data) {
    if (!gfx_need_device("update_texture")) return 0;
    gfx_texture_slot *s = gfx_texture_slot_of(t);
    if (!s) return 0;
    if (s->desc.samples > 1) return gfx_misuse("update_texture: a multisampled texture");
    /* A compressed region's edges must fall on its blocks, so it takes whole
       mips only, which is what a file of mips holds anyway. */
    if (gfx_is_compressed(s->desc.format) && region->w != 0)
        return gfx_misuse("update_texture: a compressed texture takes whole mips (region w 0)");
    SDL_GPUTextureRegion reg;
    if (!gfx_region(s, region, &reg, "update_texture") ||
        !gfx_texture_bytes(s, &reg, data.len, "update_texture"))
        return 0;
    return gfx_upload_texture(&reg, data.data, (uint32_t)data.len, false, "update_texture");
}

/* The pixels of a texture region, into `out`, waiting for the GPU. */
static bool gfx_download_texture(const SDL_GPUTextureRegion *reg, void *out, uint32_t len,
                                 const char *what) {
    gfx_end_copy_batch_internal();
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(false, what);
    if (!cb) return false;
    SDL_GPUTransferBuffer *tb = gfx_transfer(len, false);
    if (!tb) return false;
    SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cb);
    SDL_GPUTextureTransferInfo dst;
    SDL_zero(dst);
    dst.transfer_buffer = tb;
    dst.pixels_per_row = reg->w;
    dst.rows_per_layer = reg->h;
    SDL_DownloadFromGPUTexture(cp, reg, &dst);
    SDL_EndGPUCopyPass(cp);
    bool ok = gfx_finish();
    if (ok) {
        void *p = SDL_MapGPUTransferBuffer(gfx.dev, tb, false);
        memcpy(out, p, len);
        SDL_UnmapGPUTransferBuffer(gfx.dev, tb);
    }
    SDL_ReleaseGPUTransferBuffer(gfx.dev, tb);
    return ok;
}

static bool gfx_readable(gfx_texture_slot *s, const char *what) {
    if (s->desc.samples > 1)
        return gfx_misuse("%s: a multisampled texture; read the texture it resolves to", what);
    if (gfx_is_depth(s->format)) return gfx_misuse("%s: a depth texture cannot be read back", what);
    if (gfx_is_compressed(s->desc.format))
        return gfx_misuse("%s: a compressed texture cannot be read back", what);
    return true;
}

uint8_t k_gfx_read_texture(k_gfx_texture t, const k_gfx_region *region, k_gfx_bytes out) {
    if (!gfx_need_device("read_texture")) return 0;
    gfx_texture_slot *s = gfx_texture_slot_of(t);
    if (!s || !gfx_readable(s, "read_texture")) return 0;
    SDL_GPUTextureRegion reg;
    if (!gfx_region(s, region, &reg, "read_texture") ||
        !gfx_texture_bytes(s, &reg, out.len, "read_texture"))
        return 0;
    return gfx_download_texture(&reg, out.data, (uint32_t)out.len, "read_texture");
}

uint8_t k_gfx_save_png(k_gfx_texture t, k_gfx_bytes path) {
    if (!gfx_need_device("save_png")) return 0;
    gfx_texture_slot *s = gfx_texture_slot_of(t);
    if (!s || !gfx_readable(s, "save_png")) return 0;
    SDL_PixelFormat pf;
    if (s->format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM ||
        s->format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB)
        pf = SDL_PIXELFORMAT_RGBA32;
    else if (s->format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM)
        pf = SDL_PIXELFORMAT_BGRA32;
    else
        return gfx_misuse("save_png: only an RGBA8, RGBA8_SRGB or BGRA8 texture");
    k_gfx_region r = { 0 };
    SDL_GPUTextureRegion reg;
    if (!gfx_region(s, &r, &reg, "save_png")) return 0;
    uint32_t len = reg.w * reg.h * 4;
    uint8_t *pixels = (uint8_t *)malloc(len);
    bool ok = gfx_download_texture(&reg, pixels, len, "save_png");
    /* The screen is saved as it is shown: opaque, whatever alpha drawing
       left in it. */
    if (ok && t.id == gfx.screen.id)
        for (uint32_t i = 3; i < len; i += 4) pixels[i] = 255;
    if (ok) {
        char buf[1024];
        size_t n = path.len < 0 ? 0 : (size_t)path.len;
        if (n >= sizeof buf) n = sizeof buf - 1;
        if (n) memcpy(buf, path.data, n);
        buf[n] = 0;
        SDL_Surface *surf = SDL_CreateSurfaceFrom((int)reg.w, (int)reg.h, pf, pixels,
                                                  (int)reg.w * 4);
        ok = surf && SDL_SavePNG(surf, buf);
        if (!ok) gfx_sdl_fail("save_png");
        SDL_DestroySurface(surf);
    }
    free(pixels);
    return ok;
}

k_gfx_texture k_gfx_load_texture(k_gfx_bytes path, int64_t flags) {
    k_gfx_texture h = { 0 };
    if (!gfx_need_device("load_texture")) return h;
    char buf[1024];
    size_t n = path.len < 0 ? 0 : (size_t)path.len;
    if (n >= sizeof buf) n = sizeof buf - 1;
    if (n) memcpy(buf, path.data, n);
    buf[n] = 0;
    bool bmp = n >= 4 && SDL_strcasecmp(buf + n - 4, ".bmp") == 0;
    SDL_Surface *loaded = bmp ? SDL_LoadBMP(buf) : SDL_LoadPNG(buf);
    if (!loaded) {
        gfx_fail("cannot load %s: %s", buf, SDL_GetError());
        return h;
    }
    SDL_Surface *rgba = gfx_cov_fi("pkg.gfx.convert_img") ? NULL
                      : SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(loaded);
    if (!rgba) {
        gfx_sdl_fail("converting an image");
        return h;
    }
    k_gfx_texture_desc d;
    SDL_zero(d);
    d.kind = K_GFX_TEXTURE_2D;
    d.format = (flags & K_GFX_LOAD_SRGB) ? K_GFX_RGBA8_SRGB : K_GFX_RGBA8;
    d.usage = K_GFX_SAMPLED;
    d.width = rgba->w;
    d.height = rgba->h;
    d.depth = 1;
    d.mips = (flags & K_GFX_LOAD_MIPS) ? 0 : 1;
    d.samples = 1;
    h = k_gfx_create_texture(&d);
    gfx_texture_slot *s = (gfx_texture_slot *)gfx_table_find(&gfx.textures, h.id);
    if (s) {
        /* Rows as the surface has them, which may be padded. */
        size_t row = (size_t)rgba->w * 4;
        uint8_t *tight = (uint8_t *)malloc(row * (size_t)rgba->h);
        for (int y = 0; y < rgba->h; y++)
            memcpy(tight + row * (size_t)y, (uint8_t *)rgba->pixels + (size_t)rgba->pitch * (size_t)y,
                   row);
        k_gfx_region r = { 0 };
        SDL_GPUTextureRegion reg;
        gfx_region(s, &r, &reg, "load_texture");
        bool ok = gfx_upload_texture(&reg, tight, (uint32_t)(row * (size_t)rgba->h), true,
                                     "load_texture");
        free(tight);
        if (ok && s->desc.mips > 1) {
            SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(gfx.dev);
            if (cb) {
                SDL_GenerateMipmapsForGPUTexture(cb, s->tex);
                SDL_SubmitGPUCommandBuffer(cb);
            }
        }
        if (!ok) {
            k_gfx_release_texture(h);
            h.id = 0;
        }
    }
    SDL_DestroySurface(rgba);
    return h;
}

uint8_t k_gfx_blit_texture(k_gfx_texture src, const k_gfx_region *src_region,
                           k_gfx_texture dst, const k_gfx_region *dst_region, int64_t filter) {
    if (!gfx_need_device("blit_texture")) return 0;
    gfx_texture_slot *ss = gfx_texture_slot_of(src);
    gfx_texture_slot *ds = gfx_texture_slot_of(dst);
    if (!ss || !ds) return 0;
    if (!(ss->usage & SDL_GPU_TEXTUREUSAGE_SAMPLER))
        return gfx_misuse("blit_texture: source texture was not created SAMPLED");
    if (!(ds->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))
        return gfx_misuse("blit_texture: destination texture was not created COLOR_TARGET");
    if (gfx_is_depth(ss->format) || gfx_is_depth(ds->format))
        return gfx_misuse("blit_texture: cannot blit depth textures");
    k_gfx_region sr = *src_region;
    k_gfx_region dr = *dst_region;
    int32_t slayers = ss->desc.kind == K_GFX_TEXTURE_CUBE ? 6
                    : ss->desc.kind == K_GFX_TEXTURE_2D ? 1 : ss->desc.depth;
    int32_t dlayers = ds->desc.kind == K_GFX_TEXTURE_CUBE ? 6
                    : ds->desc.kind == K_GFX_TEXTURE_2D ? 1 : ds->desc.depth;
    if (sr.mip < 0 || sr.mip >= ss->desc.mips || sr.layer < 0 || sr.layer >= slayers ||
        dr.mip < 0 || dr.mip >= ds->desc.mips || dr.layer < 0 || dr.layer >= dlayers)
        return gfx_misuse("blit_texture: mip or layer out of range");
    int32_t smw = gfx_mip_size(ss->desc.width, sr.mip), smh = gfx_mip_size(ss->desc.height, sr.mip);
    int32_t dmw = gfx_mip_size(ds->desc.width, dr.mip), dmh = gfx_mip_size(ds->desc.height, dr.mip);
    if (sr.w <= 0) { sr.x = 0; sr.y = 0; sr.w = smw; sr.h = smh; }
    if (dr.w <= 0) { dr.x = 0; dr.y = 0; dr.w = dmw; dr.h = dmh; }
    if (sr.x < 0 || sr.y < 0 || sr.w <= 0 || sr.h <= 0 || sr.x + sr.w > smw || sr.y + sr.h > smh ||
        dr.x < 0 || dr.y < 0 || dr.w <= 0 || dr.h <= 0 || dr.x + dr.w > dmw || dr.y + dr.h > dmh)
        return gfx_misuse("blit_texture: region out of bounds");
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(false, "blit_texture");
    if (!cb) return 0;
    SDL_GPUBlitInfo info;
    SDL_zero(info);
    info.source.texture = ss->tex;
    info.source.mip_level = (Uint32)sr.mip;
    info.source.layer_or_depth_plane = (Uint32)sr.layer;
    info.source.x = (Uint32)sr.x;
    info.source.y = (Uint32)sr.y;
    info.source.w = (Uint32)sr.w;
    info.source.h = (Uint32)sr.h;
    info.destination.texture = ds->tex;
    info.destination.mip_level = (Uint32)dr.mip;
    info.destination.layer_or_depth_plane = (Uint32)dr.layer;
    info.destination.x = (Uint32)dr.x;
    info.destination.y = (Uint32)dr.y;
    info.destination.w = (Uint32)dr.w;
    info.destination.h = (Uint32)dr.h;
    info.load_op = (dr.x == 0 && dr.y == 0 && dr.w == dmw && dr.h == dmh)
                       ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_LOAD;
    info.filter = filter == K_GFX_NEAREST ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
    SDL_BlitGPUTexture(cb, &info);
    return 1;
}

uint8_t k_gfx_copy_texture(k_gfx_texture src, const k_gfx_region *src_region,
                           k_gfx_texture dst, const k_gfx_region *dst_region) {
    if (!gfx_need_device("copy_texture")) return 0;
    gfx_texture_slot *ss = gfx_texture_slot_of(src);
    gfx_texture_slot *ds = gfx_texture_slot_of(dst);
    if (!ss || !ds) return 0;
    if (ss->format != ds->format)
        return gfx_misuse("copy_texture: source and destination textures must have the same format");
    k_gfx_region sr = *src_region;
    k_gfx_region dr = *dst_region;
    int32_t slayers = ss->desc.kind == K_GFX_TEXTURE_CUBE ? 6
                    : ss->desc.kind == K_GFX_TEXTURE_2D ? 1 : ss->desc.depth;
    int32_t dlayers = ds->desc.kind == K_GFX_TEXTURE_CUBE ? 6
                    : ds->desc.kind == K_GFX_TEXTURE_2D ? 1 : ds->desc.depth;
    if (sr.mip < 0 || sr.mip >= ss->desc.mips || sr.layer < 0 || sr.layer >= slayers ||
        dr.mip < 0 || dr.mip >= ds->desc.mips || dr.layer < 0 || dr.layer >= dlayers)
        return gfx_misuse("copy_texture: mip or layer out of range");
    int32_t smw = gfx_mip_size(ss->desc.width, sr.mip), smh = gfx_mip_size(ss->desc.height, sr.mip);
    int32_t smd = ss->desc.kind == K_GFX_TEXTURE_3D ? gfx_mip_size(ss->desc.depth, sr.mip) : 1;
    int32_t dmw = gfx_mip_size(ds->desc.width, dr.mip), dmh = gfx_mip_size(ds->desc.height, dr.mip);
    int32_t dmd = ds->desc.kind == K_GFX_TEXTURE_3D ? gfx_mip_size(ds->desc.depth, dr.mip) : 1;
    if (sr.w <= 0) { sr.x = 0; sr.y = 0; sr.z = 0; sr.w = smw; sr.h = smh; sr.d = smd; }
    if (sr.d <= 0) sr.d = 1;
    if (dr.w <= 0) { dr.w = sr.w; dr.h = sr.h; dr.d = sr.d; }
    if (dr.d <= 0) dr.d = sr.d;
    if (sr.w != dr.w || sr.h != dr.h || sr.d != dr.d ||
        sr.x < 0 || sr.y < 0 || sr.z < 0 || sr.x + sr.w > smw || sr.y + sr.h > smh || sr.z + sr.d > smd ||
        dr.x < 0 || dr.y < 0 || dr.z < 0 || dr.x + dr.w > dmw || dr.y + dr.h > dmh || dr.z + dr.d > dmd)
        return gfx_misuse("copy_texture: region size mismatch or out of bounds");
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(false, "copy_texture");
    if (!cb) return 0;
    bool owns_cp = true;
    SDL_GPUCopyPass *cp = gfx_copy_pass_begin(cb, false, &owns_cp);
    SDL_GPUTextureLocation s_loc;
    SDL_GPUTextureLocation d_loc;
    SDL_zero(s_loc);
    SDL_zero(d_loc);
    s_loc.texture = ss->tex;
    s_loc.mip_level = (Uint32)sr.mip;
    s_loc.layer = (Uint32)sr.layer;
    s_loc.x = (Uint32)sr.x;
    s_loc.y = (Uint32)sr.y;
    s_loc.z = (Uint32)sr.z;
    d_loc.texture = ds->tex;
    d_loc.mip_level = (Uint32)dr.mip;
    d_loc.layer = (Uint32)dr.layer;
    d_loc.x = (Uint32)dr.x;
    d_loc.y = (Uint32)dr.y;
    d_loc.z = (Uint32)dr.z;
    bool cycle_dst = (dr.x == 0 && dr.y == 0 && dr.z == 0 && dr.w == dmw && dr.h == dmh && dr.d == dmd
                      && ds->desc.mips == 1 && dlayers == 1);
    SDL_CopyGPUTextureToTexture(cp, &s_loc, &d_loc, (Uint32)sr.w, (Uint32)sr.h, (Uint32)sr.d, cycle_dst);
    gfx_copy_pass_end(cp, owns_cp);
    return 1;
}

void k_gfx_generate_mips(k_gfx_texture t) {
    if (!gfx_need_device("generate_mips")) return;
    gfx_texture_slot *s = gfx_texture_slot_of(t);
    if (!s) return;
    if (s->desc.mips < 2 || !(s->usage & SDL_GPU_TEXTUREUSAGE_SAMPLER) ||
        gfx_is_compressed(s->desc.format)) {
        gfx_misuse("generate_mips: an uncompressed sampled texture with more than one mip");
        return;
    }
    SDL_GPUCommandBuffer *cb = gfx_copy_cmd(false, "generate_mips");
    if (cb) SDL_GenerateMipmapsForGPUTexture(cb, s->tex);
}

uint8_t k_gfx_texture_info(k_gfx_texture t, k_gfx_texture_desc *out) {
    gfx_texture_slot *s = (gfx_texture_slot *)gfx_table_find(&gfx.textures, t.id);
    if (!s) return 0;
    *out = s->desc;
    return 1;
}

/* Whether `format` is one of gfx's and this device can make a 2D texture of
   it with `usage`. */
uint8_t k_gfx_format_supported(int32_t format, int32_t usage) {
    if (!gfx_need_device("format_supported")) return 0;
    SDL_GPUTextureFormat f;
    if (!gfx_texture_format(format, &f) || !usage || (usage & ~127)) return 0;
    if (gfx_is_compressed(format) && usage != SDL_GPU_TEXTUREUSAGE_SAMPLER) return 0;
    return SDL_GPUTextureSupportsFormat(gfx.dev, f, SDL_GPU_TEXTURETYPE_2D,
                                        (SDL_GPUTextureUsageFlags)usage);
}

void k_gfx_release_texture(k_gfx_texture t) {
    if (!gfx_need_device("release_texture")) return;
    if (t.id && (t.id == gfx.screen.id || t.id == gfx.screen_depth.id)) {
        gfx_misuse("release_texture: the screen belongs to gfx");
        return;
    }
    gfx_texture_slot *s = gfx_texture_slot_of(t);
    if (!s) return;
    SDL_ReleaseGPUTexture(gfx.dev, s->tex);
    gfx.vram_bytes -= s->byte_size;
    if (gfx.vram_bytes < 0) gfx.vram_bytes = 0;
    gfx_table_remove(&gfx.textures, t.id);
}

/* --- samplers -------------------------------------------------------------- */

k_gfx_sampler k_gfx_create_sampler(const k_gfx_sampler_desc *desc) {
    k_gfx_sampler h = { 0 };
    if (!gfx_need_device("sampler")) return h;
    const k_gfx_sampler_desc *d = desc;
    if ((uint32_t)d->min_filter > 1 || (uint32_t)d->mag_filter > 1 || (uint32_t)d->mip_filter > 1 ||
        (uint32_t)d->wrap_u > 2 || (uint32_t)d->wrap_v > 2 || (uint32_t)d->wrap_w > 2 ||
        (uint32_t)d->compare > 8) {
        gfx_misuse("a sampler with filters, wraps or a compare that are not gfx's constants");
        return h;
    }
    SDL_GPUSamplerCreateInfo ci;
    SDL_zero(ci);
    ci.min_filter = (SDL_GPUFilter)d->min_filter;
    ci.mag_filter = (SDL_GPUFilter)d->mag_filter;
    ci.mipmap_mode = (SDL_GPUSamplerMipmapMode)d->mip_filter;
    ci.address_mode_u = (SDL_GPUSamplerAddressMode)d->wrap_u;
    ci.address_mode_v = (SDL_GPUSamplerAddressMode)d->wrap_v;
    ci.address_mode_w = (SDL_GPUSamplerAddressMode)d->wrap_w;
    ci.max_anisotropy = d->max_anisotropy;
    ci.enable_anisotropy = d->max_anisotropy > 1.0f;
    ci.compare_op = (SDL_GPUCompareOp)d->compare;
    ci.enable_compare = d->compare != 0;
    ci.min_lod = 0.0f;
    ci.max_lod = 1000.0f;
    SDL_GPUSampler *smp = gfx_cov_fi("pkg.gfx.create_smp") ? NULL : SDL_CreateGPUSampler(gfx.dev, &ci);
    if (!smp) {
        gfx_sdl_fail("creating a sampler");
        return h;
    }
    gfx_sampler_slot *s = gfx_cov_fi("pkg.gfx.smp_table") ? NULL
                        : (gfx_sampler_slot *)gfx_table_add(&gfx.samplers, &h.id);
    if (!s) {
        SDL_ReleaseGPUSampler(gfx.dev, smp);
        return h;
    }
    s->smp = smp;
    return h;
}

void k_gfx_release_sampler(k_gfx_sampler smp) {
    if (!gfx_need_device("release_sampler")) return;
    gfx_sampler_slot *s = (gfx_sampler_slot *)gfx_table_get(&gfx.samplers, smp.id);
    if (!s) return;
    SDL_ReleaseGPUSampler(gfx.dev, s->smp);
    gfx_table_remove(&gfx.samplers, smp.id);
}

/* --- teardown -------------------------------------------------------------- */

static void gfx_free_buffer(void *item) {
    SDL_ReleaseGPUBuffer(gfx.dev, ((gfx_buffer_slot *)item)->buf);
}

static void gfx_free_texture(void *item) {
    SDL_ReleaseGPUTexture(gfx.dev, ((gfx_texture_slot *)item)->tex);
}

static void gfx_free_sampler(void *item) {
    SDL_ReleaseGPUSampler(gfx.dev, ((gfx_sampler_slot *)item)->smp);
}

void gfx_release_resources(void) {
    gfx_table_each(&gfx.buffers, gfx_free_buffer);
    gfx_table_each(&gfx.textures, gfx_free_texture);
    gfx_table_each(&gfx.samplers, gfx_free_sampler);
    gfx_table_clear(&gfx.buffers);
    gfx_table_clear(&gfx.textures);
    gfx_table_clear(&gfx.samplers);
    gfx.vram_bytes = 0;
}

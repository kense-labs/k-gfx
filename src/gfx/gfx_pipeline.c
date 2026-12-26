// Adapted for K.
/* The gfx layer: shaders from the blobs embed_shader produces, graphics
   pipelines, and compute pipelines. */

#include "gfx_internal.h"

#include <stdlib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <wchar.h>
#pragma warning(push)
#pragma warning(disable: 4115)
#include <d3dcompiler.h>
#pragma warning(pop)
#endif

/* --- DXBC ------------------------------------------------------------------ */
/* SDL_GPU's D3D12 backend takes DXBC. The blob carries HLSL, which the
   system's own FXC, d3dcompiler_47.dll (part of Windows 10 and 11), turns
   into DXBC: loaded by name, so no SDK import library is needed. */

#ifdef _WIN32
typedef HRESULT(WINAPI *gfx_d3dcompile_fn)(LPCVOID src, SIZE_T size, LPCSTR name,
                                           const D3D_SHADER_MACRO *defines, ID3DInclude *include,
                                           LPCSTR entry, LPCSTR target, UINT flags1, UINT flags2,
                                           ID3DBlob **code, ID3DBlob **errors);

/* Minimal frozen COM vtable ABI for dxcompiler.dll (SM 6.0+ DXIL) — zero external SDK header required. */
typedef struct {
    const void *Ptr;
    SIZE_T Size;
    UINT Encoding;
} gfx_dxc_buffer;

typedef HRESULT(WINAPI *gfx_dxc_create_fn)(const GUID *rclsid, const GUID *riid, void **ppv);

typedef struct gfx_dxc_blob gfx_dxc_blob;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(gfx_dxc_blob *, const GUID *, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(gfx_dxc_blob *);
    ULONG(STDMETHODCALLTYPE *Release)(gfx_dxc_blob *);
    void *(STDMETHODCALLTYPE *GetBufferPointer)(gfx_dxc_blob *);
    SIZE_T(STDMETHODCALLTYPE *GetBufferSize)(gfx_dxc_blob *);
} gfx_dxc_blob_vtbl;
struct gfx_dxc_blob { const gfx_dxc_blob_vtbl *lpVtbl; };

typedef struct gfx_dxc_result gfx_dxc_result;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(gfx_dxc_result *, const GUID *, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(gfx_dxc_result *);
    ULONG(STDMETHODCALLTYPE *Release)(gfx_dxc_result *);
    HRESULT(STDMETHODCALLTYPE *GetStatus)(gfx_dxc_result *, HRESULT *);
    HRESULT(STDMETHODCALLTYPE *GetResult)(gfx_dxc_result *, gfx_dxc_blob **);
    HRESULT(STDMETHODCALLTYPE *GetErrorBuffer)(gfx_dxc_result *, gfx_dxc_blob **);
} gfx_dxc_result_vtbl;
struct gfx_dxc_result { const gfx_dxc_result_vtbl *lpVtbl; };

typedef struct gfx_dxc_compiler3 gfx_dxc_compiler3;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(gfx_dxc_compiler3 *, const GUID *, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(gfx_dxc_compiler3 *);
    ULONG(STDMETHODCALLTYPE *Release)(gfx_dxc_compiler3 *);
    HRESULT(STDMETHODCALLTYPE *Compile)(gfx_dxc_compiler3 *, const gfx_dxc_buffer *, const LPCWSTR *,
                                        UINT32, void *, const GUID *, void **);
} gfx_dxc_compiler3_vtbl;
struct gfx_dxc_compiler3 { const gfx_dxc_compiler3_vtbl *lpVtbl; };

static const GUID GFX_CLSID_DXC_COMPILER =
    { 0x73e22d93, 0xe6ce, 0x47f3, { 0xb5, 0xbf, 0xf0, 0x66, 0x4f, 0x39, 0xc1, 0xb0 } };
static const GUID GFX_IID_DXC_COMPILER3 =
    { 0x228b4687, 0x5a6a, 0x4730, { 0x90, 0x0c, 0x97, 0x02, 0xb2, 0x20, 0x3f, 0x54 } };
static const GUID GFX_IID_DXC_RESULT =
    { 0x58346cda, 0xdde7, 0x4497, { 0x94, 0x61, 0x6f, 0x87, 0xaf, 0x5e, 0x06, 0x59 } };
#endif

bool gfx_have_dxil(void) {
#ifdef _WIN32
    wchar_t fxc_env[4];
    if (GetEnvironmentVariableW(L"K_GFX_FORCE_FXC", fxc_env, 4) > 0 && fxc_env[0] == L'1')
        return false;
    if (!gfx.dxc_create_instance) {
        HMODULE mod = NULL;
        wchar_t custom[MAX_PATH];
        if (GetEnvironmentVariableW(L"K_GFX_DXC_PATH", custom, MAX_PATH) > 0)
            mod = LoadLibraryExW(custom, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!mod) mod = LoadLibraryW(L"dxcompiler.dll");
        if (!mod) {
            /* Probe Windows 10/11 SDK x64 bin directories so dxil.dll loads beside dxcompiler.dll. */
            const wchar_t *root = L"C:\\Program Files (x86)\\Windows Kits\\10\\bin\\";
            WIN32_FIND_DATAW fd;
            wchar_t pat[MAX_PATH];
            _snwprintf(pat, MAX_PATH, L"%s10.*", root);
            pat[MAX_PATH - 1] = L'\0';
            HANDLE hf = FindFirstFileW(pat, &fd);
            wchar_t best[MAX_PATH] = { 0 };
            if (hf != INVALID_HANDLE_VALUE) {
                do {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                        wcscmp(fd.cFileName, best) > 0) {
                        wchar_t cand[MAX_PATH];
                        _snwprintf(cand, MAX_PATH, L"%s%s\\x64\\dxcompiler.dll", root, fd.cFileName);
                        cand[MAX_PATH - 1] = L'\0';
                        if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
                            wcsncpy(best, fd.cFileName, MAX_PATH - 1);
                            best[MAX_PATH - 1] = L'\0';
                        }
                    }
                } while (FindNextFileW(hf, &fd));
                FindClose(hf);
            }
            if (best[0]) {
                wchar_t cand[MAX_PATH];
                _snwprintf(cand, MAX_PATH, L"%s%s\\x64\\dxcompiler.dll", root, best);
                cand[MAX_PATH - 1] = L'\0';
                mod = LoadLibraryExW(cand, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
            }
        }
        if (mod) {
            void *fn = (void *)GetProcAddress(mod, "DxcCreateInstance");
            if (fn) {
                gfx_dxc_compiler3 *probe = NULL;
                if (SUCCEEDED(((gfx_dxc_create_fn)fn)(&GFX_CLSID_DXC_COMPILER,
                                                      &GFX_IID_DXC_COMPILER3, (void **)&probe)) && probe) {
                    probe->lpVtbl->Release(probe);
                    gfx.dxcompiler_dll = (void *)mod;
                    gfx.dxc_create_instance = fn;
                } else {
                    FreeLibrary(mod);
                }
            } else {
                FreeLibrary(mod);
            }
        }
    }
    return gfx.dxc_create_instance != NULL;
#else
    return false;
#endif
}

bool gfx_have_dxbc(void) {
#ifdef _WIN32
    if (!gfx.d3dcompile) {
        if (!gfx.d3dcompiler) gfx.d3dcompiler = (void *)LoadLibraryW(L"d3dcompiler_47.dll");
        if (gfx.d3dcompiler)
            gfx.d3dcompile = (void *)GetProcAddress((HMODULE)gfx.d3dcompiler, "D3DCompile");
    }
    return gfx.d3dcompile != NULL;
#else
    return false;
#endif
}

#ifdef _WIN32
static void gfx_dxbc_hash128(const char *hlsl, size_t len, int stage, uint64_t *h1_out, uint64_t *h2_out) {
    uint64_t h1 = 14695981039346656037ULL ^ (uint64_t)(stage + 1) * 1099511628211ULL;
    uint64_t h2 = 0x9e3779b97f4a7c15ULL ^ ((uint64_t)len * 0xbf58476d1ce4e5b9ULL);
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)hlsl[i];
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 ^ ((uint64_t)c + (i & 255U))) * 0x94d049bb133111ebULL;
    }
    *h1_out = h1;
    *h2_out = h2;
}

static bool gfx_dxbc_cache_path(const char *hlsl, size_t len, int stage, wchar_t *out, size_t cap) {
    wchar_t env[4];
    if (GetEnvironmentVariableW(L"K_GFX_NO_DXBC_CACHE", env, 4) > 0 && env[0] == L'1') return false;
    wchar_t tmp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n + 64 >= cap) return false;
    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%sk_gfx_dxbc_cache", tmp);
    dir[MAX_PATH - 1] = L'\0';
    CreateDirectoryW(dir, NULL);
    uint64_t h1 = 0, h2 = 0;
    gfx_dxbc_hash128(hlsl, len, stage, &h1, &h2);
    int w = _snwprintf(out, cap, L"%s\\v1_%d_%016llx%016llx.dxbc", dir, stage,
                       (unsigned long long)h1, (unsigned long long)h2);
    return w > 0 && (size_t)w < cap;
}

static bool gfx_dxbc_cache_load(const wchar_t *path, void **code, size_t *size) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER li;
    if (!GetFileSizeEx(f, &li) || li.QuadPart < 32 || li.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(f);
        return false;
    }
    size_t sz = (size_t)li.QuadPart;
    void *buf = malloc(sz);
    DWORD rd = 0;
    bool ok = buf && ReadFile(f, buf, (DWORD)sz, &rd, NULL) && rd == (DWORD)sz &&
              memcmp(buf, "DXBC", 4) == 0;
    CloseHandle(f);
    if (!ok) {
        free(buf);
        return false;
    }
    *code = buf;
    *size = sz;
    return true;
}

static void gfx_dxbc_cache_save(const wchar_t *path, const void *code, size_t size) {
    if (size < 32 || size > 16 * 1024 * 1024) return;
    wchar_t tmp[MAX_PATH + 64];
    _snwprintf(tmp, MAX_PATH + 64, L"%s.%lu.%lu.tmp", path,
               (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
    tmp[MAX_PATH + 63] = L'\0';
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    BOOL ok = WriteFile(f, code, (DWORD)size, &wr, NULL) && wr == (DWORD)size;
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp);
}

static bool gfx_compile_hlsl(const char *hlsl, size_t len, int stage, void **code, size_t *size) {
    static const char *targets[] = { "vs_5_1", "ps_5_1", "cs_5_1" };
    wchar_t cpath[MAX_PATH + 64];
    bool use_cache = gfx_dxbc_cache_path(hlsl, len, stage, cpath, MAX_PATH + 64);
    if (use_cache && gfx_dxbc_cache_load(cpath, code, size)) return true;
    ID3DBlob *out = NULL, *errors = NULL;
    HRESULT hr = ((gfx_d3dcompile_fn)gfx.d3dcompile)(hlsl, len, "embedded shader", NULL, NULL,
                                                     "main", targets[stage], 0, 0, &out, &errors);
    if (FAILED(hr)) {
        const char *msg = errors ? (const char *)ID3D10Blob_GetBufferPointer(errors) : "";
        gfx_misuse("FXC could not compile the HLSL for a %s shader: %s", targets[stage], msg);
        if (errors) ID3D10Blob_Release(errors);
        if (out) ID3D10Blob_Release(out);
        return false;
    }
    *size = ID3D10Blob_GetBufferSize(out);
    *code = malloc(*size);
    memcpy(*code, ID3D10Blob_GetBufferPointer(out), *size);
    ID3D10Blob_Release(out);
    if (errors) ID3D10Blob_Release(errors);
    if (use_cache) gfx_dxbc_cache_save(cpath, *code, *size);
    return true;
}

static bool gfx_dxil_cache_path(const char *hlsl, size_t len, int stage, wchar_t *out, size_t cap) {
    wchar_t env[4];
    if (GetEnvironmentVariableW(L"K_GFX_NO_DXBC_CACHE", env, 4) > 0 && env[0] == L'1') return false;
    wchar_t tmp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n + 64 >= cap) return false;
    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%sk_gfx_dxil_cache", tmp);
    dir[MAX_PATH - 1] = L'\0';
    CreateDirectoryW(dir, NULL);
    uint64_t h1 = 0, h2 = 0;
    gfx_dxbc_hash128(hlsl, len, stage + 16, &h1, &h2);
    int w = _snwprintf(out, cap, L"%s\\v1_%d_%016llx%016llx.dxil", dir, stage,
                       (unsigned long long)h1, (unsigned long long)h2);
    return w > 0 && (size_t)w < cap;
}

static bool gfx_compile_hlsl_dxil(const char *hlsl, size_t len, int stage, void **code, size_t *size) {
    static const wchar_t *targets[] = { L"vs_6_0", L"ps_6_0", L"cs_6_0" };
    wchar_t cpath[MAX_PATH + 64];
    bool use_cache = gfx_dxil_cache_path(hlsl, len, stage, cpath, MAX_PATH + 64);
    if (use_cache && gfx_dxbc_cache_load(cpath, code, size)) return true;
    gfx_dxc_compiler3 *comp = NULL;
    HRESULT hr = ((gfx_dxc_create_fn)gfx.dxc_create_instance)(
        &GFX_CLSID_DXC_COMPILER, &GFX_IID_DXC_COMPILER3, (void **)&comp);
    if (FAILED(hr) || !comp) {
        return gfx_misuse("DXC could not instantiate IDxcCompiler3 (hr=0x%08lx)", (unsigned long)hr);
    }
    gfx_dxc_buffer src_buf = { hlsl, len, 65001u /* CP_UTF8 */ };
    const LPCWSTR args[] = { L"-E", L"main", L"-T", targets[stage], L"-O3" };
    gfx_dxc_result *res = NULL;
    hr = comp->lpVtbl->Compile(comp, &src_buf, args, 5, NULL, &GFX_IID_DXC_RESULT, (void **)&res);
    comp->lpVtbl->Release(comp);
    if (FAILED(hr) || !res) {
        return gfx_misuse("DXC Compile call failed (hr=0x%08lx)", (unsigned long)hr);
    }
    HRESULT status = E_FAIL;
    res->lpVtbl->GetStatus(res, &status);
    if (FAILED(status)) {
        gfx_dxc_blob *err = NULL;
        const char *msg = "";
        if (SUCCEEDED(res->lpVtbl->GetErrorBuffer(res, &err)) && err &&
            err->lpVtbl->GetBufferSize(err) > 0) {
            msg = (const char *)err->lpVtbl->GetBufferPointer(err);
        }
        gfx_misuse("DXC could not compile SM 6.0 HLSL (stage %d): %s", stage, msg);
        if (err) err->lpVtbl->Release(err);
        res->lpVtbl->Release(res);
        return false;
    }
    gfx_dxc_blob *obj = NULL;
    hr = res->lpVtbl->GetResult(res, &obj);
    res->lpVtbl->Release(res);
    if (FAILED(hr) || !obj || obj->lpVtbl->GetBufferSize(obj) < 32) {
        if (obj) obj->lpVtbl->Release(obj);
        return gfx_misuse("DXC returned empty DXIL output");
    }
    *size = obj->lpVtbl->GetBufferSize(obj);
    *code = malloc(*size);
    memcpy(*code, obj->lpVtbl->GetBufferPointer(obj), *size);
    obj->lpVtbl->Release(obj);
    if (use_cache) gfx_dxbc_cache_save(cpath, *code, *size);
    return true;
}
#endif

/* --- blobs ----------------------------------------------------------------- */

bool gfx_read_blob(k_gfx_bytes blob, k_gfx_blob_header *h, gfx_shader_info *info) {
    if (blob.len >= (int64_t)sizeof *h) memcpy(h, blob.data, sizeof *h);
    if (blob.len < (int64_t)sizeof *h || memcmp(h->magic, K_GFX_BLOB_MAGIC, 4) != 0)
        return gfx_misuse("not a shader: pass what embed_shader returns");
    if (h->version != K_GFX_BLOB_VERSION)
        return gfx_misuse("a shader blob of version %d, where this gfx reads version %d",
                          h->version, K_GFX_BLOB_VERSION);
    uint64_t len = (uint64_t)blob.len;
    if (h->stage > K_GFX_STAGE_COMPUTE || h->num_uniform_buffers > 4 || h->num_inputs > 16 ||
        (uint64_t)h->spirv_offset + h->spirv_size > len ||
        (uint64_t)h->msl_offset + h->msl_size >= len ||
        (uint64_t)h->hlsl_offset + h->hlsl_size >= len)
        return gfx_misuse("a damaged shader blob");
    memset(info, 0, sizeof *info);
    info->stage = h->stage;
    info->num_samplers = h->num_samplers;
    info->num_storage_textures_ro = h->num_storage_textures_ro;
    info->num_storage_textures_rw = h->num_storage_textures_rw;
    info->num_storage_buffers_ro = h->num_storage_buffers_ro;
    info->num_storage_buffers_rw = h->num_storage_buffers_rw;
    info->num_uniform_buffers = h->num_uniform_buffers;
    memcpy(info->local_size, h->local_size, sizeof info->local_size);
    const uint8_t *p = blob.data + sizeof *h;
    for (int i = 0; i < h->num_uniform_buffers; i++, p += 4) memcpy(&info->uniform_sizes[i], p, 4);
    info->num_inputs = h->num_inputs;
    for (int i = 0; i < h->num_inputs; i++, p += sizeof(k_gfx_blob_input))
        memcpy(&info->inputs[i], p, sizeof(k_gfx_blob_input));
    return true;
}

bool gfx_shader_code(k_gfx_bytes blob, const k_gfx_blob_header *h, void **code, size_t *size,
                     const char **entry) {
    *entry = "main";
    if (!gfx_cov_fi("pkg.gfx.no_shader_fmt")) {
        if (gfx.format == SDL_GPU_SHADERFORMAT_SPIRV) {
            /* A copy, since the words must be 4-byte aligned and nothing aligns
               the array the blob lives in. */
            *size = h->spirv_size;
            *code = malloc(*size);
            memcpy(*code, blob.data + h->spirv_offset, *size);
            return true;
        }
        if (gfx.format == SDL_GPU_SHADERFORMAT_MSL) {
            *entry = "main0";
            *size = h->msl_size;
            *code = malloc(*size + 1);
            memcpy(*code, blob.data + h->msl_offset, *size + 1);
            return true;
        }
#ifdef _WIN32
        if (gfx.format == SDL_GPU_SHADERFORMAT_DXIL)
            return gfx_compile_hlsl_dxil((const char *)blob.data + h->hlsl_offset, h->hlsl_size,
                                         h->stage, code, size);
        if (gfx.format == SDL_GPU_SHADERFORMAT_DXBC)
            return gfx_compile_hlsl((const char *)blob.data + h->hlsl_offset, h->hlsl_size, h->stage,
                                    code, size);
#endif
    }
    return gfx_misuse("no shader format this device takes");
}

static uint64_t gfx_hash(const uint8_t *p, int64_t n) {
    uint64_t hash = 14695981039346656037ull;
    for (int64_t i = 0; i < n; i++) hash = (hash ^ p[i]) * 1099511628211ull;
    return hash;
}

gfx_shader *gfx_get_shader(k_gfx_bytes blob, int stage) {
    k_gfx_blob_header h;
    gfx_shader_info info;
    if (!gfx_read_blob(blob, &h, &info)) return NULL;
    static const char *names[] = { "vertex", "fragment", "compute" };
    if (h.stage != stage) {
        gfx_misuse("a %s shader where a %s shader goes", names[h.stage], names[stage]);
        return NULL;
    }
    uint64_t hash = gfx_hash(blob.data, blob.len);
    for (int i = 0; i < gfx.nshaders; i++)
        if (gfx.shaders[i]->hash == hash && gfx.shaders[i]->size == (uint32_t)blob.len)
            return gfx.shaders[i];
    void *code;
    size_t size;
    const char *entry;
    if (!gfx_shader_code(blob, &h, &code, &size, &entry)) return NULL;
    SDL_GPUShaderCreateInfo ci;
    SDL_zero(ci);
    ci.code = (const Uint8 *)code;
    ci.code_size = size;
    ci.entrypoint = entry;
    ci.format = gfx.format;
    ci.stage = stage == K_GFX_STAGE_VERTEX ? SDL_GPU_SHADERSTAGE_VERTEX
                                            : SDL_GPU_SHADERSTAGE_FRAGMENT;
    ci.num_samplers = info.num_samplers;
    ci.num_storage_textures = info.num_storage_textures_ro;
    ci.num_storage_buffers = info.num_storage_buffers_ro;
    ci.num_uniform_buffers = info.num_uniform_buffers;
    SDL_GPUShader *shader = SDL_CreateGPUShader(gfx.dev, &ci);
    free(code);
    if (!shader) {
        gfx_misuse("creating a %s shader: %s", names[stage], SDL_GetError());
        return NULL;
    }
    if (gfx.nshaders == gfx.shaders_cap) {
        gfx.shaders_cap = gfx.shaders_cap ? gfx.shaders_cap * 2 : 16;
        gfx.shaders = (gfx_shader **)realloc(gfx.shaders, sizeof(gfx_shader *) * (size_t)gfx.shaders_cap);
    }
    gfx_shader *s = (gfx_shader *)calloc(1, sizeof *s);
    s->hash = hash;
    s->size = (uint32_t)blob.len;
    s->shader = shader;
    s->info = info;
    gfx.shaders[gfx.nshaders++] = s;
    return s;
}

/* --- vertex layout ------------------------------------------------------- */

typedef struct {
    SDL_GPUVertexElementFormat format;
    uint32_t size;
    char kind;      /* 'f' float, 'i' signed, 'u' unsigned: what the shader input must be */
} gfx_vertex_format;

/* By the VERTEX_* constant. */
static const gfx_vertex_format gfx_vertex_formats[] = {
    { SDL_GPU_VERTEXELEMENTFORMAT_INVALID, 0, 0 },
    { SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, 4, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, 8, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, 12, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, 16, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_INT, 4, 'i' },
    { SDL_GPU_VERTEXELEMENTFORMAT_INT2, 8, 'i' },
    { SDL_GPU_VERTEXELEMENTFORMAT_INT3, 12, 'i' },
    { SDL_GPU_VERTEXELEMENTFORMAT_INT4, 16, 'i' },
    { SDL_GPU_VERTEXELEMENTFORMAT_UINT, 4, 'u' },
    { SDL_GPU_VERTEXELEMENTFORMAT_UINT2, 8, 'u' },
    { SDL_GPU_VERTEXELEMENTFORMAT_UINT3, 12, 'u' },
    { SDL_GPU_VERTEXELEMENTFORMAT_UINT4, 16, 'u' },
    { SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, 4, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_BYTE4_NORM, 4, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4, 4, 'u' },
    { SDL_GPU_VERTEXELEMENTFORMAT_SHORT2, 4, 'i' },
    { SDL_GPU_VERTEXELEMENTFORMAT_SHORT4, 8, 'i' },
    { SDL_GPU_VERTEXELEMENTFORMAT_USHORT2_NORM, 4, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_USHORT4_NORM, 8, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_HALF2, 4, 'f' },
    { SDL_GPU_VERTEXELEMENTFORMAT_HALF4, 8, 'f' },
};

/* The VERTEX_* format a shader input of this type reads by default. */
static int gfx_input_format(uint8_t type) {
    switch (type) {
        case K_GFX_INPUT_FLOAT: return K_GFX_VERTEX_FLOAT;
        case K_GFX_INPUT_FLOAT2: return K_GFX_VERTEX_FLOAT2;
        case K_GFX_INPUT_FLOAT3: return K_GFX_VERTEX_FLOAT3;
        case K_GFX_INPUT_FLOAT4: return K_GFX_VERTEX_FLOAT4;
        case K_GFX_INPUT_INT: return K_GFX_VERTEX_INT;
        case K_GFX_INPUT_INT2: return K_GFX_VERTEX_INT2;
        case K_GFX_INPUT_INT3: return K_GFX_VERTEX_INT3;
        case K_GFX_INPUT_INT4: return K_GFX_VERTEX_INT4;
        case K_GFX_INPUT_UINT: return K_GFX_VERTEX_UINT;
        case K_GFX_INPUT_UINT2: return K_GFX_VERTEX_UINT2;
        case K_GFX_INPUT_UINT3: return K_GFX_VERTEX_UINT3;
        case K_GFX_INPUT_UINT4: return K_GFX_VERTEX_UINT4;
        default: return 0;
    }
}

static char gfx_input_kind(uint8_t type) {
    switch (type) {
        case K_GFX_INPUT_INT: case K_GFX_INPUT_INT2: case K_GFX_INPUT_INT3:
        case K_GFX_INPUT_INT4:
            return 'i';
        case K_GFX_INPUT_UINT: case K_GFX_INPUT_UINT2: case K_GFX_INPUT_UINT3:
        case K_GFX_INPUT_UINT4:
            return 'u';
        default:
            return 'f';
    }
}

/* The vertex buffers a pipeline reads, from the vertex shader's inputs:
   each input in location order, packed one after the other the way a
   packed K struct lays out its fields, in buffer 0, or per instance in
   buffer 1 from desc->instance_location on. */
static bool gfx_vertex_layout(gfx_pipeline_slot *p) {
    k_gfx_blob_input in[16];
    int n = p->vs->info.num_inputs;
    memcpy(in, p->vs->info.inputs, sizeof(in[0]) * (size_t)n);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && in[j - 1].location > in[j].location; j--) {
            k_gfx_blob_input t = in[j];
            in[j] = in[j - 1];
            in[j - 1] = t;
        }
    uint32_t offset[2] = { 0, 0 };
    for (int i = 0; i < n; i++) {
        int loc = in[i].location;
        int slot = p->desc.instance_location >= 0 && loc >= p->desc.instance_location ? 1 : 0;
        int columns = in[i].type == K_GFX_INPUT_MAT4 ? 4 : 1;
        int fmt = columns == 4 ? K_GFX_VERTEX_FLOAT4 : gfx_input_format(in[i].type);
        int override = p->desc.formats[loc];
        if (override) {
            if (columns == 4 || override > K_GFX_VERTEX_HALF4 ||
                gfx_vertex_formats[override].kind != gfx_input_kind(in[i].type))
                return gfx_misuse("PipelineDesc.formats[%d]: format %d cannot feed the vertex "
                                  "shader's input at location %d", loc, override, loc);
            fmt = override;
        }
        for (int c = 0; c < columns; c++) {
            SDL_GPUVertexAttribute *a = &p->attrs[p->nattrs++];
            a->location = (Uint32)(loc + c);
            a->buffer_slot = (Uint32)slot;
            a->format = gfx_vertex_formats[fmt].format;
            a->offset = offset[slot];
            offset[slot] += gfx_vertex_formats[fmt].size;
        }
    }
    for (int slot = 0; slot < 2; slot++) {
        if (!offset[slot]) continue;
        SDL_GPUVertexBufferDescription *vb = &p->vbufs[p->nvbufs++];
        vb->slot = (Uint32)slot;
        vb->pitch = offset[slot];
        vb->input_rate = slot ? SDL_GPU_VERTEXINPUTRATE_INSTANCE : SDL_GPU_VERTEXINPUTRATE_VERTEX;
        p->vbuf_mask |= 1u << slot;
    }
    return true;
}

/* --- graphics pipelines ------------------------------------------------------ */

static SDL_GPUColorTargetBlendState gfx_blend(int32_t mode) {
    SDL_GPUColorTargetBlendState b;
    SDL_zero(b);
    b.color_blend_op = SDL_GPU_BLENDOP_ADD;
    b.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    b.enable_blend = mode != K_GFX_BLEND_NONE;
    switch (mode) {
        case K_GFX_BLEND_ALPHA:
            b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case K_GFX_BLEND_ADD:
            b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            break;
        case K_GFX_BLEND_PREMULTIPLIED:
            b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case K_GFX_BLEND_MULTIPLY:
            b.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
            b.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            b.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            b.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            break;
        default:
            break;
    }
    return b;
}

SDL_GPUGraphicsPipeline *gfx_pipeline_for(gfx_pipeline_slot *p, const gfx_targets *t) {
    for (int i = 0; i < p->nvariants; i++)
        if (!memcmp(&p->variants[i].targets, t, sizeof *t)) return p->variants[i].p;
    if (p->nvariants == GFX_MAX_VARIANTS) {
        gfx_misuse("a pipeline drawn into more than %d different combinations of target formats",
                   GFX_MAX_VARIANTS);
        return NULL;
    }
    const k_gfx_pipeline_desc *d = &p->desc;
    SDL_GPUGraphicsPipelineCreateInfo ci;
    SDL_zero(ci);
    ci.vertex_shader = p->vs->shader;
    ci.fragment_shader = p->fs->shader;
    ci.vertex_input_state.vertex_buffer_descriptions = p->vbufs;
    ci.vertex_input_state.num_vertex_buffers = (Uint32)p->nvbufs;
    ci.vertex_input_state.vertex_attributes = p->attrs;
    ci.vertex_input_state.num_vertex_attributes = (Uint32)p->nattrs;
    ci.primitive_type = (SDL_GPUPrimitiveType)d->primitive;
    ci.rasterizer_state.fill_mode = d->wireframe ? SDL_GPU_FILLMODE_LINE : SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = (SDL_GPUCullMode)d->cull;
    ci.rasterizer_state.front_face = d->clockwise ? SDL_GPU_FRONTFACE_CLOCKWISE
                                                  : SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.rasterizer_state.depth_bias_constant_factor = d->depth_bias;
    ci.rasterizer_state.depth_bias_slope_factor = d->depth_bias_slope;
    ci.rasterizer_state.enable_depth_bias = d->depth_bias != 0.0f || d->depth_bias_slope != 0.0f;
    ci.rasterizer_state.enable_depth_clip = true;
    ci.multisample_state.sample_count = t->samples;
    ci.depth_stencil_state.compare_op = d->depth_compare ? (SDL_GPUCompareOp)d->depth_compare
                                                         : SDL_GPU_COMPAREOP_LESS;
    ci.depth_stencil_state.enable_depth_test = d->depth_test && t->has_depth;
    ci.depth_stencil_state.enable_depth_write = d->depth_write && t->has_depth;
    SDL_GPUColorTargetDescription colors[4];
    for (int i = 0; i < t->ncolor; i++) {
        SDL_zero(colors[i]);
        colors[i].format = t->color[i];
        colors[i].blend_state = gfx_blend(d->blend);
    }
    ci.target_info.color_target_descriptions = colors;
    ci.target_info.num_color_targets = (Uint32)t->ncolor;
    ci.target_info.depth_stencil_format = t->depth;
    ci.target_info.has_depth_stencil_target = t->has_depth;
    SDL_GPUGraphicsPipeline *gp = gfx_cov_fi("pkg.gfx.create_pipe") ? NULL
                                : SDL_CreateGPUGraphicsPipeline(gfx.dev, &ci);
    if (!gp) {
        gfx_misuse("creating a pipeline: %s", SDL_GetError());
        return NULL;
    }
    gfx_variant *v = &p->variants[p->nvariants++];
    v->targets = *t;
    v->p = gp;
    return gp;
}

k_gfx_pipeline k_gfx_create_pipeline(k_gfx_bytes vs, k_gfx_bytes fs,
                                       const k_gfx_pipeline_desc *desc) {
    k_gfx_pipeline h = { 0 };
    if (!gfx_need_device("pipeline")) return h;
    const k_gfx_pipeline_desc *d = desc;
    if ((uint32_t)d->primitive > 4 || (uint32_t)d->cull > 2 || (uint32_t)d->blend > 4 ||
        (uint32_t)d->depth_compare > 8 || d->instance_location > 15) {
        gfx_misuse("a PipelineDesc with a primitive, cull, blend or compare that is not one of "
                   "gfx's constants");
        return h;
    }
    gfx_shader *v = gfx_get_shader(vs, K_GFX_STAGE_VERTEX);
    gfx_shader *f = v ? gfx_get_shader(fs, K_GFX_STAGE_FRAGMENT) : NULL;
    if (!f) return h;
    gfx_pipeline_slot *p = (gfx_pipeline_slot *)gfx_table_add(&gfx.pipelines, &h.id);
    if (!p) return h;
    p->vs = v;
    p->fs = f;
    p->desc = *d;
    /* The SDL pipeline itself waits for the pass it is bound in, whose
       targets it has to match: guessing the screen's here would fail for a
       shader writing integers to an R32UI target. */
    if (!gfx_vertex_layout(p)) {
        gfx_table_remove(&gfx.pipelines, h.id);
        h.id = 0;
    }
    return h;
}

/* Create the SDL graphics-pipeline variant for a target description without
   opening a render pass or recording GPU work. This is the explicit warm-up
   path used by cooked PSO manifests. The existing bind path remains lazy and
   unchanged for callers that do not opt into warm-up. */
uint8_t k_gfx_warm_pipeline(k_gfx_pipeline h, const k_gfx_pass_desc *d) {
    if (!gfx_need_device("warm_pipeline")) return 0;
    if (!d) return gfx_fail("warm_pipeline: missing pass description");
    if (gfx.pass || gfx.cpass)
        return gfx_misuse("warm_pipeline must run outside a render or compute pass");
    gfx_pipeline_slot *p = (gfx_pipeline_slot *)gfx_table_get(&gfx.pipelines, h.id);
    if (!p) return 0;

    gfx_targets t;
    SDL_zero(t);
    t.samples = SDL_GPU_SAMPLECOUNT_1;
    uint32_t w = 0, height = 0;
    int32_t samples = 0;
    for (int i = 0; i < 4 && d->color[i].id; i++) {
        gfx_texture_slot *s = gfx_texture_slot_of(d->color[i]);
        if (!s) return 0;
        if (!(s->usage & SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))
            return gfx_fail("warm_pipeline: color target %d lacks COLOR_TARGET usage", i);
        int32_t layers = s->desc.kind == K_GFX_TEXTURE_CUBE ? 6
                       : s->desc.kind == K_GFX_TEXTURE_2D ? 1 : s->desc.depth;
        if (d->mip < 0 || d->mip >= s->desc.mips || d->layer < 0 || d->layer >= layers)
            return gfx_fail("warm_pipeline: color target %d has no mip %d, layer %d", i,
                            d->mip, d->layer);
        uint32_t tw = (uint32_t)s->desc.width >> d->mip;
        uint32_t th = (uint32_t)s->desc.height >> d->mip;
        tw = tw ? tw : 1;
        th = th ? th : 1;
        if (i && (tw != w || th != height || s->desc.samples != samples))
            return gfx_fail("warm_pipeline: color targets differ in size or sample count");
        w = tw;
        height = th;
        samples = s->desc.samples;
        t.color[i] = s->format;
        t.ncolor = i + 1;
    }
    if (d->depth.id) {
        gfx_texture_slot *s = gfx_texture_slot_of(d->depth);
        if (!s) return 0;
        if (!(s->usage & SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET))
            return gfx_fail("warm_pipeline: depth target lacks DEPTH_TARGET usage");
        if (t.ncolor && (uint32_t)s->desc.width != w)
            return gfx_fail("warm_pipeline: depth and color target widths differ");
        if (t.ncolor && (uint32_t)s->desc.height != height)
            return gfx_fail("warm_pipeline: depth and color target heights differ");
        if (t.ncolor && s->desc.samples != samples)
            return gfx_fail("warm_pipeline: depth and color sample counts differ");
        t.has_depth = true;
        t.depth = s->format;
        if (!t.ncolor) samples = s->desc.samples;
    }
    if (!t.ncolor && !t.has_depth)
        return gfx_fail("warm_pipeline: pass has no color or depth target");
    t.samples = samples == 8 ? SDL_GPU_SAMPLECOUNT_8 : samples == 4 ? SDL_GPU_SAMPLECOUNT_4
              : samples == 2 ? SDL_GPU_SAMPLECOUNT_2 : SDL_GPU_SAMPLECOUNT_1;
    return gfx_pipeline_for(p, &t) != NULL;
}

static void gfx_free_pipeline(void *item) {
    gfx_pipeline_slot *p = (gfx_pipeline_slot *)item;
    for (int i = 0; i < p->nvariants; i++) SDL_ReleaseGPUGraphicsPipeline(gfx.dev, p->variants[i].p);
    p->nvariants = 0;
}

void k_gfx_release_pipeline(k_gfx_pipeline p) {
    if (!gfx_need_device("release_pipeline")) return;
    gfx_pipeline_slot *s = (gfx_pipeline_slot *)gfx_table_get(&gfx.pipelines, p.id);
    if (!s) return;
    if (gfx.pipeline == s) gfx.pipeline = NULL;
    gfx_free_pipeline(s);
    gfx_table_remove(&gfx.pipelines, p.id);
}

/* --- compute pipelines ------------------------------------------------------- */

k_gfx_compute_pipeline k_gfx_create_compute_pipeline(k_gfx_bytes cs) {
    k_gfx_compute_pipeline h = { 0 };
    if (!gfx_need_device("compute_pipeline")) return h;
    k_gfx_blob_header bh;
    gfx_shader_info info;
    if (!gfx_read_blob(cs, &bh, &info)) return h;
    if (bh.stage != K_GFX_STAGE_COMPUTE) {
        gfx_misuse("a %s shader where a compute shader goes",
                   bh.stage == K_GFX_STAGE_VERTEX ? "vertex" : "fragment");
        return h;
    }
    void *code;
    size_t size;
    const char *entry;
    if (!gfx_shader_code(cs, &bh, &code, &size, &entry)) return h;
    SDL_GPUComputePipelineCreateInfo ci;
    SDL_zero(ci);
    ci.code = (const Uint8 *)code;
    ci.code_size = size;
    ci.entrypoint = entry;
    ci.format = gfx.format;
    ci.num_samplers = info.num_samplers;
    ci.num_readonly_storage_textures = info.num_storage_textures_ro;
    ci.num_readonly_storage_buffers = info.num_storage_buffers_ro;
    ci.num_readwrite_storage_textures = info.num_storage_textures_rw;
    ci.num_readwrite_storage_buffers = info.num_storage_buffers_rw;
    ci.num_uniform_buffers = info.num_uniform_buffers;
    ci.threadcount_x = info.local_size[0] ? info.local_size[0] : 1;
    ci.threadcount_y = info.local_size[1] ? info.local_size[1] : 1;
    ci.threadcount_z = info.local_size[2] ? info.local_size[2] : 1;
    SDL_GPUComputePipeline *cp = SDL_CreateGPUComputePipeline(gfx.dev, &ci);
    free(code);
    if (!cp) {
        gfx_misuse("creating a compute pipeline: %s", SDL_GetError());
        return h;
    }
    gfx_compute_slot *s = gfx_cov_fi("pkg.gfx.compute_table") ? NULL
                        : (gfx_compute_slot *)gfx_table_add(&gfx.computes, &h.id);
    if (!s) {
        SDL_ReleaseGPUComputePipeline(gfx.dev, cp);
        return h;
    }
    s->p = cp;
    s->info = info;
    return h;
}

k_gfx_compute_pipeline k_gfx_compute_from_bytecode(k_gfx_bytes code, k_gfx_bytes entry,
                                                   const k_gfx_bytecode_desc *desc) {
    k_gfx_compute_pipeline h = { 0 };
    if (!gfx_need_device("compute_from_bytecode")) return h;
    if (!desc || !code.data || code.len <= 0 || code.len > 16 * 1024 * 1024 ||
        !entry.data || entry.len <= 0 || entry.len >= 64) {
        gfx_fail("compute_from_bytecode: invalid code, entrypoint, or descriptor");
        return h;
    }
    SDL_GPUShaderFormat sdl_fmt = SDL_GPU_SHADERFORMAT_INVALID;
    if (desc->format == K_GFX_SHADER_FMT_SPIRV) {
        sdl_fmt = SDL_GPU_SHADERFORMAT_SPIRV;
        if (code.len < 20 || (code.len & 3) != 0) {
            gfx_fail("compute_from_bytecode: truncated SPIR-V bytecode");
            return h;
        }
        uint32_t magic = 0;
        memcpy(&magic, code.data, 4);
        if (magic != 0x07230203u) {
            gfx_fail("compute_from_bytecode: invalid SPIR-V magic");
            return h;
        }
    } else if (desc->format == K_GFX_SHADER_FMT_DXBC || desc->format == K_GFX_SHADER_FMT_DXIL) {
        sdl_fmt = (desc->format == K_GFX_SHADER_FMT_DXIL) ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_DXBC;
        if (code.len < 32 || memcmp(code.data, "DXBC", 4) != 0) {
            gfx_fail("compute_from_bytecode: invalid DXBC/DXIL container magic");
            return h;
        }
    } else if (desc->format == K_GFX_SHADER_FMT_MSL) {
        sdl_fmt = SDL_GPU_SHADERFORMAT_MSL;
        if (memchr(code.data, '\0', (size_t)code.len) != NULL) {
            gfx_fail("compute_from_bytecode: embedded NUL in MSL source");
            return h;
        }
    } else {
        gfx_fail("compute_from_bytecode: unsupported shader format id %d", desc->format);
        return h;
    }
    SDL_GPUShaderFormat supported = SDL_GetGPUShaderFormats(gfx.dev);
    if ((supported & sdl_fmt) == 0) {
        gfx_fail("compute_from_bytecode: shader format %d not supported by active GPU driver", desc->format);
        return h;
    }
    if (desc->num_samplers < 0 || desc->num_storage_tex_ro < 0 || desc->num_storage_tex_rw < 0 ||
        desc->num_storage_buf_ro < 0 || desc->num_storage_buf_rw < 0 ||
        desc->num_uniform_bufs < 0 || desc->num_uniform_bufs > 4) {
        gfx_fail("compute_from_bytecode: invalid resource binding counts");
        return h;
    }
    char ep[64];
    memcpy(ep, entry.data, (size_t)entry.len);
    ep[entry.len] = '\0';
    uint8_t *buf = (uint8_t *)malloc((size_t)code.len + 1u);
    if (!buf) {
        gfx_fail("compute_from_bytecode: out of memory");
        return h;
    }
    memcpy(buf, code.data, (size_t)code.len);
    buf[code.len] = '\0';
    SDL_GPUComputePipelineCreateInfo ci;
    SDL_zero(ci);
    ci.code = buf;
    ci.code_size = (size_t)code.len;
    ci.entrypoint = ep;
    ci.format = sdl_fmt;
    ci.num_samplers = (Uint32)desc->num_samplers;
    ci.num_readonly_storage_textures = (Uint32)desc->num_storage_tex_ro;
    ci.num_readonly_storage_buffers = (Uint32)desc->num_storage_buf_ro;
    ci.num_readwrite_storage_textures = (Uint32)desc->num_storage_tex_rw;
    ci.num_readwrite_storage_buffers = (Uint32)desc->num_storage_buf_rw;
    ci.num_uniform_buffers = (Uint32)desc->num_uniform_bufs;
    ci.threadcount_x = desc->local_x > 0 ? (Uint32)desc->local_x : 1u;
    ci.threadcount_y = desc->local_y > 0 ? (Uint32)desc->local_y : 1u;
    ci.threadcount_z = desc->local_z > 0 ? (Uint32)desc->local_z : 1u;
    SDL_GPUComputePipeline *cp = SDL_CreateGPUComputePipeline(gfx.dev, &ci);
    free(buf);
    if (!cp) {
        gfx_fail("compute_from_bytecode: %s", SDL_GetError());
        return h;
    }
    gfx_compute_slot *s = (gfx_compute_slot *)gfx_table_add(&gfx.computes, &h.id);
    if (!s) {
        SDL_ReleaseGPUComputePipeline(gfx.dev, cp);
        return h;
    }
    gfx_shader_info info;
    memset(&info, 0, sizeof info);
    info.stage = K_GFX_STAGE_COMPUTE;
    info.num_samplers = (uint8_t)desc->num_samplers;
    info.num_storage_textures_ro = (uint8_t)desc->num_storage_tex_ro;
    info.num_storage_textures_rw = (uint8_t)desc->num_storage_tex_rw;
    info.num_storage_buffers_ro = (uint8_t)desc->num_storage_buf_ro;
    info.num_storage_buffers_rw = (uint8_t)desc->num_storage_buf_rw;
    info.num_uniform_buffers = (uint8_t)desc->num_uniform_bufs;
    info.local_size[0] = ci.threadcount_x;
    info.local_size[1] = ci.threadcount_y;
    info.local_size[2] = ci.threadcount_z;
    s->p = cp;
    s->info = info;
    return h;
}

static void gfx_free_compute(void *item) {
    SDL_ReleaseGPUComputePipeline(gfx.dev, ((gfx_compute_slot *)item)->p);
}

void k_gfx_release_compute_pipeline(k_gfx_compute_pipeline p) {
    if (!gfx_need_device("release_compute_pipeline")) return;
    gfx_compute_slot *s = (gfx_compute_slot *)gfx_table_get(&gfx.computes, p.id);
    if (!s) return;
    if (gfx.compute == s) gfx.compute = NULL;
    gfx_free_compute(s);
    gfx_table_remove(&gfx.computes, p.id);
}

void gfx_release_pipelines(void) {
    gfx_table_each(&gfx.pipelines, gfx_free_pipeline);
    gfx_table_each(&gfx.computes, gfx_free_compute);
    gfx_table_clear(&gfx.pipelines);
    gfx_table_clear(&gfx.computes);
    for (int i = 0; i < gfx.nshaders; i++) {
        SDL_ReleaseGPUShader(gfx.dev, gfx.shaders[i]->shader);
        free(gfx.shaders[i]);
    }
    free(gfx.shaders);
    gfx.shaders = NULL;
    gfx.nshaders = gfx.shaders_cap = 0;
}

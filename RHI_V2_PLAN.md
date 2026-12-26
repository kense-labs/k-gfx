# k-gfx RHI v2.0 Implementation Gates

This document records the implementation boundary for KX v4.0. It is based on
the current SDL_GPU backend in this repository and keeps unsupported hardware
features disabled until a backend can prove that it implements them.

## Current baseline

| Area | Current state | v2 exit condition |
| --- | --- | --- |
| Shader input | `embed_shader` produces a multi-format blob. Runtime selection supports SPIR-V, DXBC, DXIL, and MSL. | Graphics and compute stages can load an offline artifact without compiling source during the first frame. The artifact records stage, entry point, resource layout, and a content hash. |
| Graphics PSO | `SDL_CreateGPUGraphicsPipeline` is called lazily from `gfx_pipeline_for`. A pipeline has at most 16 target variants. | A versioned disk manifest is validated before use. Every required target variant is warmed before frame zero. A stale or corrupt manifest is rejected and rebuilt. |
| Compute PSO | Precompiled compute bytecode is accepted by `compute_from_bytecode`. | Compute and graphics artifacts share one cache key and one warm-up report. |
| Queue submission | The layer records one SDL GPU command buffer and submits it on the SDL-managed queue. | Queue identity, submission serial, and explicit wait/signal fence are represented in the API. Async compute is enabled only when the selected native backend reports a second usable queue. |
| Resource aliasing | `kx/engine/application/rdg_runtime.k` aliases logical textures to separate SDL texture objects. | A native backend allocates placed resources from a heap and proves non-overlapping lifetimes before aliasing. The SDL fallback keeps separate resources and reports that aliasing is unavailable. |
| Bindless | No descriptor heap or descriptor indexing API is exposed. | A backend-specific descriptor table is exposed through a bounded handle API. The fallback uses the existing bind calls and reports `has_bindless = false`. |
| Mesh and ray features | No mesh shader or hardware ray query is exposed. | Capability probes are explicit. Nanite and path tracing continue to use the existing compute fallback when the probe is false. |

## Capability contract

The public `DeviceCaps` structure must gain explicit fields for
`has_async_compute`, `has_heap_aliasing`, `has_bindless`, `has_mesh_shader`, and
`has_ray_query`. A field is true only after the native backend and the device
feature query both succeed. Unknown and unsupported states are false. KX must
select a fallback path when a field is false and must record the selected path
in the frame telemetry.

The capability contract is deliberately conservative. SDL_GPU currently does
not provide enough information to claim native queue separation, placed
resources, descriptor indexing, mesh shaders, or ray queries. Those fields
therefore remain false until a native backend integration supplies the query
and the operation itself.

The C boundary exposes operation probes and fail-closed entry points for queue
submit, fence wait, heap creation and descriptor-table creation. SDL returns
unsupported or a zero handle for these calls. A backend may enable a capability
only after its probe and operation both succeed.

## Artifact and PSO cache format

The v2 cache is a versioned binary file with the following records.

1. A header contains the magic, format version, backend identifier, device
   identity, shader compiler identity, and record count.
2. Each shader record contains stage, entry point, resource counts, local size,
   bytecode format, byte length, and a 256-bit content digest.
3. Each PSO record contains the two shader digests, target formats, sample
   count, vertex layout, raster state, depth state, and blend state.
4. A footer contains a digest over the complete file.

The loader rejects a record when any identity or bounds check fails. It never
executes source compilation on the render thread. Cache rebuilds run in the
asset or cook command and publish through an atomic rename.

## First vertical slice implemented

The live SDL fallback now has the first artifact and PSO path needed by the
cook pipeline.

- `ShaderArtifact` carries a versioned magic, stage, format, entry hash,
  byte length, SHA-256 `ArtifactDigest256`, reflected resource counts, and
  compute local size.
- `artifact_valid` accepts the v1 reader format and emits v2 records, while rejecting stale versions outside those two formats, unsupported format, wrong stage,
  truncated bytes, digest mismatch, invalid workgroup size, or negative
  resource counts before a backend call.
- `pipeline_from_artifacts` and `compute_from_artifact` validate cooked
  records and then call the existing live pipeline constructors.
- `PsoArtifact` binds shader digests to target formats and sample count.
  `pipeline_from_pso_artifact` rejects a digest or target mismatch before
  allocating a pipeline and returns a warmed live handle on success.
- `warm_pipeline` reaches the existing pipeline variant table without opening
  a pass. It validates target usage, dimensions, mip, layer, sample count, and
  depth compatibility before creating the SDL graphics PSO variant.

This slice deliberately keeps the SDL fallback as the source of truth. Native
Metal, D3D12, and Vulkan queue, heap, and descriptor operations remain gated
by capability bits until their backend implementations are available. The K
package now provides the pure-K SHA-256 digest, bounded manifest header/record
codec and canonical body-digest verification. Atomic file publication and runtime manifest discovery remain
owned by `kx_cook` and the KX application layer.

## Native backend rollout

### Metal

Implement an MSL artifact loader, command queue serial tracking, and a fence
adapter over `MTLSharedEvent`. Heap aliasing uses `MTLHeap` only after resource
size and alignment are queried. Argument buffers provide the bindless path.
The runtime must keep the fallback path for devices without argument-buffer
tier 2 support.

### D3D12

Load DXIL through the native pipeline state path, use separate direct and
compute queues when the adapter exposes them, and bridge synchronization with
`ID3D12Fence`. Placed resources and heap aliasing require queried allocation
alignment. Resource descriptor heaps are bounded and generation checked.

### Vulkan

Load SPIR-V modules without a runtime compiler, use queue-family discovery for
async compute, and bridge synchronization with timeline semaphores. Memory
aliasing uses `VK_KHR_bind_memory2` and dedicated allocation requirements.
Descriptor indexing, mesh shaders, and ray queries are enabled only when their
feature bits and limits are present.

## Verification gates

Every new C entry point gets an API table entry, a K wrapper, a headless smoke
test, and a negative test for unsupported hardware. Every K domain planner
function receives a meaningful `requires` and `ensures` contract and is run
with `k verify <entry.k> --solver builtin --stats`.

Queue ownership, fence ordering, cache publication, and resource lifetime
remain covered by TLA+/TLC models with planted mutants. A passing K contract
does not replace these concurrent-state checks.

The release gate requires live runs on macOS arm64 Metal, Windows 11 RTX 4090
D3D12, Linux Vulkan, and macOS x86_64 AMD D700. The report must include the
backend, capability bitmask, cache hit rate, first-frame compile count, queue
wait count, peak VRAM, and the final handle count. The gate fails if any handle
remains live or if an unsupported feature is reported as enabled.

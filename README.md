# k_gfx

<!-- Adapted for K. -->

Graphics, audio and user interfaces for the
[K](../../README.md) programming language: `gfx`, a
window, input, GPU buffers, textures, graphics and compute pipelines on
SDL3's GPU API; `audio`, procedural PCM sound effects through SDL3; and
`ui`, immediate-mode windows and widgets on Nuklear, drawn through gfx. The K
modules `gfx.k` and `audio.k` live here. The separate `kense-labs/k-ui`
package supplies `ui.k`. The three C layers share the SDL build and UI
draws through gfx. CMake resolves these dependencies from pinned archives.

The API references are in K's standard library documentation:
[gfx](../../docs/stdlib.md#gfx),
[audio](../../docs/stdlib.md#audio)
and [ui](../../docs/stdlib.md#ui).
[Graphics](../../docs/design/gfx.md), [audio](../../docs/design/audio.md) and
[UI](../../docs/design/ui.md) describe how the layers are built.

## Using it

The v2.0 RHI rollout and its fail-closed native backend gates are documented
in [RHI_V2_PLAN.md](RHI_V2_PLAN.md).

The first v2 vertical slice is live in the package API. `ShaderArtifact` and
`PsoArtifact` validate version, stage, format, digest, resource layout, target
formats and sample count before reaching the backend. `compute_from_artifact`,
`pipeline_from_artifacts` and `pipeline_from_pso_artifact` use the existing
live handle tables, while `warm_pipeline` materializes a graphics PSO variant
against real targets before frame zero. The SDL_GPU fallback remains
fail-closed. Native queue, heap aliasing, descriptor indexing, mesh shader and
ray query capabilities stay disabled until their backend operations are
implemented and verified on hardware.

### Managed graphics pipeline diagnostics

Use `gfx::pipeline_stats(p, stats)` with a live managed graphics pipeline and
a `gfx::PipelineStats` output. Read before and after a phase to measure
changes. Counters belong to one handle generation and survive `reset_stats()`.
A missing or released handle returns false and clears the output.

- Warm and bind calls each count hits, successful creations and rejections
  separately. Invalid pipeline handles have no owner to charge.
- `warmed_bind_hits` counts binds that found a variant after an explicit
  successful warm. A second lazy bind alone cannot increase this counter.
- `warm_create_ns` and `bind_create_ns` accumulate CPU elapsed time inside
  successful SDL graphics pipeline creation calls. Driver cache hits, shader
  compiler work and GPU duration require separate measurements.
- Use `gfx::error()` immediately after rejection. Warm and draw validate
  the same contiguous color slots, subresources, dimensions, sample counts,
  resolve destinations and depth requirements. A failed graphics or compute
  bind invalidates the previous binding.

The adapter runner invokes `test/pipeline_cache_test.k` in separate managed
processes with native swapchain submission disabled. It checks pixel and
storage readback, 4x MSAA resolve, table growth and stale handles. The
`--failed-bind` process must report the expected errors, demonstrate recovery
with valid bindings and exit with the public misuse error.

The v2 artifact contract also exposes a pure-K SHA-256 `ArtifactDigest256`,
bounded version-2 manifest header and record encoding, footer-digest
verification, and a
`NativeRhiDevice` capability contract for queue serials, fences, heaps and
descriptor tables. The SDL fallback constructs a single graphics queue and
reports `backend_kind() == BACKEND_SDL_GPU`. It returns unsupported for async
compute, heap aliasing, bindless, mesh shader and ray query operations.
The C boundary also exposes explicit native operation probes, queue submit,
fence wait, heap creation and descriptor-table creation. SDL returns
`RHI_UNSUPPORTED` or a zero handle for each operation until a real backend
implements and validates it.

The three are blessed packages of K: a program imports them by name,

```klang
import gfx;
import audio;
import ui;
```

The package ships with K. A compiler built with `-DK_BUILTIN_LIBS=all`
has the package compiled in. Otherwise `k` builds the package's native
dependencies with CMake and a C compiler on first use and caches the build
under `K_HOME`.

To use a particular version, a fork, or a checkout of your own, declare the
package in the program's root file instead, under its package name `gfx`;
the other two modules are then `gfx.audio` and `gfx.ui`:

```klang
import gfx from "../my-gfx";
import gfx.audio;
import gfx.ui;
```

`k build program.k` links the layers into the executable, and
`k program.k` runs it in-process. Shaders are GLSL, compiled into
the program by the compiler's `embed_shader`. Programs in K's
[samples](../../samples/README.md) show all
three modules in use.

## Layout

| | |
|---|---|
| `gfx.k`, `audio.k`, external `k-ui/ui.k` | the modules: constants, the structs that cross to C, the `extern fn`s and thin wrappers |
| `gfx.build` | the package's sidecar: the CMake target to build, and that its functions run on the main thread only |
| `CMakeLists.txt` | builds SDL3, `k_gfx`, `k_audio` and `k_ui` as static libraries, carried by the target `k_gfx_package` |
| `src/gfx/`, `src/audio/`, `src/ui/` | the layers; each `*_api.h` lists every function its module declares, and `test/api_check.py` checks the two agree |
| `src/gfx/gfx_blob.h` | the shader blob the compiler writes and the layer reads, a copy of the compiler's header kept in step by the blob's version |
| `test/audio_device.c` | the audio layer's own test, the CMake target `k_audio_test` |
| `test/window/` | the gfx showcase and input test, which need a display and a GPU; run from a K checkout |
| `LICENSE-*.txt` | licenses for the pinned native dependencies |

The headless tests of the modules run in K's own test suite.

## License

The package retains the Apache License 2.0. SDL and Nuklear have their own
licenses.

### Native adapter regression

Run `python3 -B test/native_adapters.py` from the package root on macOS
or Windows with a GPU, an interactive desktop and a populated locked build
cache. Windows CI can continue to call `test/windows_d3d12.py`. The runner
rejects skipped tests and requires the expected backend and recovery markers.

On macOS the runner builds `test/metal` and runs its CTest suite with Metal
API validation. A reserved queue position delays a committed frame for the
full five-second fence wait. Releasing the reservation must let that same
frame finish with its pixels intact. Two other cases inject an error in the
completion handler of a real command. Only errors from the current device
may invalidate its handles.

On Windows run the standalone hardware checks before the adapter runner.

```
cmake -S test/d3d12 -B build/d3d12 -A x64 -DK_GFX_TEST_WARP=OFF
cmake --build build/d3d12 --config Release --parallel 1
ctest --test-dir build/d3d12 -C Release -j1 -V --no-tests=error
```

The tests remove a process-local D3D12 device, hold the direct and compute
queues behind fences, and inject errors during notification registration,
Signal and Present. Each case ends with a 65×63 swapchain readback. The
adapter uses separate queue events and rechecks the fence after each wake.
If recovery times out, public handles stay invalid while GPU objects stay
alive. Retry recovery after the queue drains. WARP runs cover software only.

The pixel gate checks both the color attachment and post-process output of a
three-layer scene at 324×180, 644×360 and 1280×720. Near geometry is submitted first.
Every RGBA8 pixel must match the expected region, including where the layers
overlap. The separate 7×3 test covers channel order, row padding, and the
one-code-point rounding difference for half red.

Upload vertex, index, material and texture data before recording. Once a
draw references a resource, wait for the corresponding graphics fence before
writing it again. A timeout leaves the resource in use. Retry the wait or
recover the device on loss. Metal restores the previous resource, pipeline
and sampler serials when a later recording is aborted. It also rejects CPU
uploads to swapchain images. D3D12 uses a shared direct allocator and rejects
uploads while recording or while its last submission is outstanding.

On Metal and D3D12, initialize buffers contiguously from offset zero. Partial updates
inside that range preserve the initialized tail. Indexed draws validate
each referenced 48-byte mesh vertex and all texture layers selected by
the 64-byte material record. Upload mipmapped arrays with image mip
generation enabled. Post-processing requires an uploaded texture or a
stored render pass and rejects the active color target and swapchain images.

Both adapters cache the maximum index of up to 16 ranges per index buffer.
A cache hit still checks the current vertex buffer's initialized length.
A write invalidates all cached ranges for that allocation. D3D12 maintains
a CPU copy of the index bytes because its default heap cannot be mapped.
Budget one additional CPU byte per allocated index byte on that backend.
Run the independent byte-range checks from the package root with
`cc -O2 -std=c11 test/native_indices_test.c -o build/native_indices && build/native_indices`.
The hardware suite checks two 300,000-index draws with one visible triangle,
a short vertex buffer, colliding ranges, and a one-byte edit and repair.

Material layer coordinates are checked before binding. Both adapters
take the integer part of a nonnegative layer for every map. The sentinel
-1 disables an optional map. The dense mesh regression uses contrasting
adjacent layers to expose disagreements between validation and sampling.

The adapter runner also renders a 250 × 200 grid of 5 × 4 pixel cells.
Each of its 100,000 triangles has a distinct RGB ID and covers ten pixels.
The two modes use one mesh draw or 200 row draws, each followed by one
post-process draw. Both include the first frame in 120 offscreen samples
and verify the first and last frames plus a separate pre-present capture.
Find timings in `native-profile.json` under `dense_grid.mesh_draws`.
The 200-draw capture is saved in `native-grid.rgba`. Compare the two hosts
with `python3 -B test/native_grid.py metal.rgba windows.rgba` and run
`python3 -B test/native_grid_test.py` for the independent checker tests.
The draw modes share one static mesh. This does not measure 100,000
independently transformed instances.

For an optional snapshot of the native swapchain image, finish the render
encoder and call `native_swapchain_present_capture(device, target, owner)`
once in place of `native_swapchain_present`. Both Metal and D3D12 encode a
GPU copy on the active graphics queue before presentation. Normal presentation
does not allocate a snapshot. On failure abort the unsubmitted command.
After successful command submission, wait for that frame's graphics fence
and call `native_resource_readback(device, target, pixels, owner)` before
releasing the acquired target. Supply exactly width × height × 4 bytes in
physical pixels. Readback strips padding and returns RGBA8 in top-down rows.
The snapshot expires on release or device recovery. Failed submissions,
stale handles and incomplete waits cannot produce a valid readback.
This captures the image supplied to the compositor, before display transforms.

The adapter runner re-renders the three-layer scene into actual drawables
after the offscreen samples. The three concatenated RGBA frames are in
`native-present.rgba` next to `native-profile.json`. Each frame must match
the corresponding offscreen output and an independent geometry check.
Run `python3 -B test/native_capture.py metal.rgba d3d12.rgba` on the two
files to check both byte streams again, with no per-channel tolerance.
Run `python3 -B test/native_capture_test.py` for framing and channel negatives.

Run `python3 -B test/api_check.py --consumer ../kx` for all three ABI checks.
The checker runs `k audit` in the consumer, then reads the exact k-ui revision
from the K package cache. A missing lock or package fails the UI check.

For a resizable `WINDOW_ONLY` window on Metal or D3D12, call
`native_window_resize(device, width, height, owner)` between frames. The
request is in window units. Read `screen_size()` for the actual pixel extent
and use it for the next acquire and depth attachment. A compositor may
constrain a request, so recheck the size even on failure. The call rejects
an active encoder, a held drawable, or an unfinished graphics submission.

Metal and D3D12 handles are opaque 32-bit tokens. Resources, pipelines,
samplers, heaps, descriptor tables (D3D12) and acquired drawables use one
sequence per adapter. Zero means creation failed. Reusing a slot or recovering
the device never restarts the sequence. Exhausting the sequence rejects new
allocations while existing objects remain releasable. Handles are local to the
running adapter and must never be persisted or converted to slot indices.
Release owned resources, pipelines and samplers before giving up the owner
lease. D3D12 also requires release of the owned descriptor table.

The adapter test compiles a standalone C boundary check with cc or MSVC cl
and exercises cache collisions and token exhaustion. The hardware capacity
test fills all 512 Metal or 1022 available D3D12 resource slots, recycles one
under the same owner, then checks stale tokens, wrong types, owner conflicts
and device recreation. Only the standalone test advances the counter
artificially.

A swapchain handle is opaque and valid for one acquisition. Cancel an
unsubmitted acquisition with `native_command_abort`. Once submitted, wait
for its graphics fence and release the handle even if a later abort was
requested. An abort cannot revoke submitted work. Never save the handle as
a slot number or reuse it for another frame. The adapter gate includes six
window size changes with abort, retry, depth and stale handle checks.

### Native graphics profiling

On Metal and D3D12, use `native_profiled_begin(device, wait, signal, owner)`
in place of a graphics command begin. Record and end the command as usual.
After a successful graphics fence wait for `signal`, call
`native_gpu_sample(device, signal, owner, sample)`. Status 1 returns a
sample. Zero means completion is pending, including a possible delay between
a Metal shared event and the final driver timestamps. Negative results
indicate invalid state, unavailable counters or a backend error. Only status
1 writes the output. Read before starting another graphics command or
releasing the owner. An aborted recording or device teardown invalidates it.

- Metal reports command-buffer GPU start to end, device allocation bytes
  and the recommended maximum working set on unified memory.
- D3D12 resolves two direct-queue timestamps into a reusable readback
  buffer. DXGI supplies process usage and budget for the local segment
  on the selected adapter. Internal upload serials are not sample keys.
- Memory is queried at sample read time. Neither metric measures exclusive
  physical residency. The managed `vram_budget()` estimate is unrelated.

For per-encoder timing, use `native_pass_profile_begin` with the same
arguments. This opt-in graphics submission still supports
`native_gpu_sample`. After completion, use
`native_gpu_pass(device, signal, owner, index, span)`. The status and output
rules above apply. Successful render and compute encoder begins receive
consecutive indices starting at zero. `span.pass_count` includes both kinds.
This mode rejects encoder 33 before recording it. The ordinary and
whole-command modes have no such counter limit.

- Metal requires stage-boundary timestamp sampling. The adapter reuses one
  counter buffer after both fence retirement and the completion callback.
  It [calibrates the clock](https://developer.apple.com/documentation/metal/converting-gpu-timestamps-into-cpu-time)
  with CPU and GPU timestamps. A render interval spans the earliest start to
  the latest end of its vertex and fragment stages. Stages and encoders can
  overlap. Adding their durations can overstate command time.
- D3D12 uses [direct-queue timestamps](https://learn.microsoft.com/en-us/windows/desktop/direct3d12/timing)
  around each encoder. Only the recorded pairs are resolved. D3D12 and
  compute encoders report unavailable stage durations as -1 in K and
  null in the JSON samples. The two backends have different timing boundaries.
- The runner repeats both grid modes with `--passes` in a separate process.
  See `dense_grid.instrumented` for full command and `passes.mesh` and
  `passes.post` samples. Compare image bytes to the original run. Keep the
  original `dense_grid.mesh_draws` measurements separate when evaluating
  performance. Sampling changes the workload.

The adapter regression writes `native-profile.json` under
`build/metal-e2e` or `build/windows-e2e` after all checks succeed. It records
all 120 submissions of a 1280×720 offscreen scene with three indexed draws
and one post pass. P50, P95, P99 and maximum use nearest ranks, including
the first frame. CPU submission and fence-wait times are in microseconds,
GPU durations in nanoseconds. Pixel readback is outside the measured
commands. Separate fault runs cover submission failure, timeout and device
recovery. This workload does not measure display latency or frame pacing.

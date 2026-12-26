# k_gfx

<!-- Adapted for K. -->

Graphics, audio and user interfaces for the
[K](../../README.md) programming language: `gfx`, a
window, input, GPU buffers, textures, graphics and compute pipelines on
SDL3's GPU API; `audio`, procedural PCM sound effects through SDL3; and
`ui`, immediate-mode windows and widgets on Nuklear, drawn through gfx. One
K *package* with three modules, since the three share one SDL build
and ui draws through gfx: `gfx.k`, `audio.k` and `ui.k`, their
C layers under `src/`, and the CMakeLists that builds the layers with SDL3
and Nuklear. CMake resolves these dependencies from pinned archives.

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
| `gfx.k`, `audio.k`, `ui.k` | the modules: constants, the structs that cross to C, the `extern fn`s and thin wrappers |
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

"""Strict Metal and D3D12 E2E. A skipped K test cannot satisfy this gate."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from native_capture import SIZES, check_capture
from native_grid import check_grid, grid_profiles, pass_profiles, percentiles

if sys.platform not in ("win32", "darwin"):
    sys.exit("Requires a D3D12 or Metal adapter")
windows = sys.platform == "win32"
backend = 2 if windows else 1


root = Path(__file__).resolve().parents[1]
output = root / "build" / ("windows-e2e" if windows else "metal-e2e")
output.mkdir(parents=True, exist_ok=True)
built = set()

# Windows runs its D3D12 CTest project before this script in CI.
if not windows:
    metal = output / "retirement"
    subprocess.run(["cmake", "-S", str(root / "test/metal"), "-B", str(metal),
                    "-DCMAKE_BUILD_TYPE=Release"], check=True)
    subprocess.run(["cmake", "--build", str(metal), "--config", "Release", "--parallel", "1"], check=True)
    checks = subprocess.run(["ctest", "--test-dir", str(metal), "-C", "Release", "-j1", "-V",
                             "--no-tests=error", "--output-junit", "results.xml"],
                            env=dict(os.environ, MTL_DEBUG_LAYER="1", K_GFX_NATIVE_FAULT=""),
                            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(checks.stdout)
    checks.check_returncode()
    for fault, serial in (("late_completion", 1), ("current_error", 1), ("fence_timeout", 2)):
        marker = f"passed fault={fault} serial={serial} pixels=4095 owner_released=1"
        if checks.stdout.count(marker) != 1:
            sys.exit(f"Failed or skipped Metal {fault}")

token_test = output / ("native_tokens.exe" if windows else "native_tokens")
source = str(root / "test" / "native_tokens_test.c")
compile_test = (["cl", "/nologo", "/W4", "/WX", "/TC", source, "/Fe:" + str(token_test)]
                if windows else ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                                 source, "-o", str(token_test)])
subprocess.run(compile_test, cwd=output, check=True)
subprocess.run([str(token_test)], cwd=output, check=True)


def run(name, marker, fault="", jit=False, args=(), *, managed=False):
    env = dict(os.environ, K_GFX_NATIVE_SWAPCHAIN="0" if managed else "1", K_GFX_NATIVE_FAULT=fault)
    binary = output / (name + (".exe" if windows else ""))
    if not jit and name not in built:
        subprocess.run(["k", "build", f"test/{name}_test.k", "--offline", "--locked",
                        "--stdlib", ".", "-o", str(binary)], cwd=root, check=True)
        built.add(name)
    command = (["k", "run", f"test/{name}_test.k", "--offline", "--locked", "--stdlib", "."]
               if jit else [str(binary)])
    result = subprocess.run(command + list(args), cwd=root, env=env, text=True, stdout=subprocess.PIPE, timeout=180)
    print(result.stdout)
    recovered = [line.strip() for line in result.stdout.splitlines() if line.startswith("recovered ")]
    if result.returncode or marker not in result.stdout or recovered != ([f"recovered {fault}"] if fault else []):
        sys.exit(f"Failed or skipped {name} {fault}")
    return result.stdout


# A separate headless SDL process checks managed variants. No native stream
# is opened here and these results never enable native capabilities.
driver = "direct3d12" if windows else "metal"
managed = run("pipeline_cache", f"ok PSO variants and MSAA driver={driver}", managed=True)
if "ok bound tables grew graphics=129 compute=65" not in managed:
    sys.exit("Missing pipeline table growth test")
cache_binary = output / ("pipeline_cache.exe" if windows else "pipeline_cache")
bad = subprocess.run([str(cache_binary), "--failed-bind"], cwd=root, text=True, stdout=subprocess.PIPE,
                     stderr=subprocess.STDOUT, timeout=180,
                     env=dict(os.environ, K_GFX_NATIVE_SWAPCHAIN="0", K_GFX_NATIVE_FAULT=""))
print(bad.stdout)
if (bad.returncode != 1 or f"ok rejected stale draw driver={driver}" not in bad.stdout or
        "gfx: dispatch with no compute pipeline bound" not in bad.stdout or
        "klang runtime error: gfx: draw with no pipeline bound" not in bad.stdout):
    sys.exit("Missing failed bind rejection, recovery or final misuse error")

if windows:
    run("native_d3d12_e2e", "ok D3D12 material readback and recovery")
inputs = run("native_inputs", f"ok native input bounds and aborted target backend={backend}")
if sum(line.startswith("index range 300000 first_us=") for line in inputs.splitlines()) != 2:
    sys.exit("Missing large index range and partial repair checks")
with tempfile.TemporaryDirectory(dir=output) as tmp:
    target = Path(tmp) / "present.rgba"
    pixels = run("native_pixels", "ok native RGBA8 7x3", args=("--capture", str(target)))
    presented, capture = check_capture(target)
markers = [f"present {w}x{h} bytes={w*h*4} mismatches=0" for w, h in SIZES]
if [line for line in pixels.splitlines() if line.startswith("present ")] != markers:
    sys.exit("Missing pre-present pixel checks")
expected = [f"scene {size} post={post} mismatches=0"
            for size in ("324x180", "644x360", "1280x720") for post in ("false", "true")]
if (f"backend={backend} rgba=" not in pixels or
        [line for line in pixels.splitlines() if line.startswith("scene ")] != expected):
    sys.exit("Missing or inconsistent scene readback")
fields = ("frame", "serial", "gpu_ns", "cpu_submit_us", "cpu_wait_us", "memory_bytes", "budget_bytes")


def profile_report(lines):
    samples = []
    for line in lines:
        if not line.startswith("profile "):
            continue
        values = [int(v) for v in line.split()[1:]]
        if len(values) != len(fields):
            sys.exit("Malformed native profile")
        row = dict(zip(fields, values))
        if (row["frame"] != len(samples) or row["serial"] <= 0 or
                (samples and row["serial"] != samples[-1]["serial"] + 1) or
                min(row["gpu_ns"], row["memory_bytes"], row["budget_bytes"]) <= 0 or
                min(row["cpu_submit_us"], row["cpu_wait_us"]) < 0):
            sys.exit("Rejected invalid native profile sample")
        samples.append(row)
    if len(samples) != 120:
        sys.exit("Expected all 120 GPU samples")

    summary = {name: percentiles(samples, name) for name in fields[2:]}
    return dict(summary=summary, samples=samples)


report = dict(schema="gfx.native.profile.v1", backend="d3d12" if windows else "metal",
              memory_scope="dxgi_process_local" if windows else "metal_device_allocations",
              scene="indexed_layers_post_1280x720", **profile_report(pixels.splitlines()))
print("native profile", json.dumps(report["summary"], sort_keys=True))
with tempfile.TemporaryDirectory(dir=output) as tmp:
    target = Path(tmp) / "grid.rgba"
    grid = run("native_grid", f"ok visible triangles=100000 backend={backend}", args=(str(target),))
    grid_bytes, geometry = check_grid(target)
    timed_target = Path(tmp) / "instrumented.rgba"
    timed = run("native_grid", f"ok visible triangles=100000 backend={backend}",
                args=(str(timed_target), "--passes"))
    if check_grid(timed_target) != (grid_bytes, geometry):
        sys.exit("Profiling changed the presented grid")


def grid_report(text):
    modes = {str(n): profile_report(lines) for n, lines in grid_profiles(text).items()}
    if modes["200"]["samples"][0]["serial"] != modes["1"]["samples"][-1]["serial"] + 2:
        sys.exit("Expected one unprofiled present between dense mesh sequences")
    return modes


report["dense_grid"] = dict(geometry=geometry, mesh_draws=grid_report(grid), post_draws=1,
                            instrumented=pass_profiles(timed, report["backend"], grid_report(timed)))

for fault in ("submit_once", "fence_timeout_once", "device_lost_once"):
    recovery = run("native_profile_fault", "ok native profile recovery", fault)
    if recovery.count("ok native compute profile passes=32 serial=") != 1:
        sys.exit("Missing compute timestamp capacity check")
capacity = run("native_capacity", f"ok native capacity backend={backend} released={1022 if windows else 512}")
if "ok stale handle rejection after reuse, cross-type access and recovery" not in capacity:
    sys.exit("Missing native handle lifetime checks")
run("native_pipeline_e2e", "ok native buffer texture pipeline draw dispatch")
if windows:
    run("native_pipeline_e2e", "ok native buffer texture pipeline draw dispatch", jit=True)
resize = run("native_resize", f"ok native resize backend={backend} frames=6")
if sum(line.startswith("resize window=") for line in resize.splitlines()) != 6:
    sys.exit("Missing native resize frames")
run("native_window_frame_e2e", "ok native regular-window frame")
for fault in ("", "heap_once", "swapchain_once", "submit_once", "fence_timeout_once", "device_lost_once"):
    run("native_frame_e2e", "ok native swapchain frame", fault)


report["pre_present"] = capture
(output / "native-grid.rgba").write_bytes(grid_bytes)
(output / "native-present.rgba").write_bytes(presented)
(output / "native-profile.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")

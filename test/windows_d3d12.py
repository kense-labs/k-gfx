"""Strict Windows E2E. A skipped K test cannot satisfy this gate."""
import os
from pathlib import Path
import subprocess
import sys

if sys.platform != "win32":
    sys.exit("Requires Windows and a D3D12 adapter")


root = Path(__file__).resolve().parents[1]
output = root / "build" / "windows-e2e"
output.mkdir(parents=True, exist_ok=True)
built = set()


def run(name, marker, fault="", jit=False):
    env = dict(os.environ, K_GFX_NATIVE_SWAPCHAIN="1", K_GFX_NATIVE_FAULT=fault)
    binary = output / (name + ".exe")
    if not jit and name not in built:
        subprocess.run(["k", "build", f"test/{name}_test.k", "--offline", "--locked",
                        "--stdlib", ".", "-o", str(binary)], cwd=root, check=True)
        built.add(name)
    command = (["k", "run", f"test/{name}_test.k", "--offline", "--locked", "--stdlib", "."]
               if jit else [str(binary)])
    result = subprocess.run(command, cwd=root, env=env, text=True, stdout=subprocess.PIPE, timeout=180)
    print(result.stdout)
    recovered = [line.strip() for line in result.stdout.splitlines() if line.startswith("recovered ")]
    if result.returncode or marker not in result.stdout or recovered != ([f"recovered {fault}"] if fault else []):
        sys.exit(f"Failed or skipped {name} {fault}")


run("native_d3d12_e2e", "ok D3D12 material readback and recovery")
run("native_pipeline_e2e", "ok native buffer texture pipeline draw dispatch")
run("native_pipeline_e2e", "ok native buffer texture pipeline draw dispatch", jit=True)
run("native_window_frame_e2e", "ok native regular-window frame")
for fault in ("", "heap_once", "swapchain_once", "submit_once", "fence_timeout_once", "device_lost_once"):
    run("native_frame_e2e", "ok native swapchain frame", fault)

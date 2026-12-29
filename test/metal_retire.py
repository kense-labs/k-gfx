"""Run the managed Metal fence regression from the k-gfx package root."""
from pathlib import Path
import os
import re
import subprocess
import sys

if sys.platform != "darwin":
    sys.exit("Requires macOS Metal")
root = Path(__file__).resolve().parents[1]
exe = root / "build" / "metal-retire"
exe.parent.mkdir(exist_ok=True)
subprocess.run(["k", "build", "test/metal_retire_test.k", "--offline", "--locked",
                "--stdlib", ".", "-o", str(exe)], cwd=root, check=True)
run = subprocess.run(["/usr/bin/time", "-l", str(exe)], cwd=root,
                     env=dict(os.environ, K_GFX_NATIVE_SWAPCHAIN="0", K_GFX_NATIVE_FAULT=""),
                     capture_output=True, text=True, check=True)
print(run.stdout, run.stderr)
peak = re.search(r"(\d+)\s+peak memory footprint", run.stderr)
if "ok 180 frames, 32 targets" not in run.stdout or not peak:
    sys.exit("Missing pixel checks or physical footprint")
# Half of one backing per target per frame already implies sustained retention.
if int(peak[1]) >= 180 * 32 * 256 * 256 * 4 // 2:
    sys.exit("Metal retained completed render targets")

"""Keep the D3D12 hardware gate Windows-only."""
from pathlib import Path
import runpy
import sys

if sys.platform != "win32":
    sys.exit("Requires Windows and a D3D12 adapter")

runpy.run_path(str(Path(__file__).with_name("native_adapters.py")), run_name="__main__")

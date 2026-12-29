"""Validate the dense native mesh independently of the shader and K raster checks."""
import hashlib
from pathlib import Path
import sys


def check_grid(path):
    raw = Path(path).read_bytes()
    if len(raw) != 1250 * 800 * 4:
        raise ValueError("Expected a packed 1250x800 RGBA8 grid")
    # From top to bottom, the left triangle occupies 1, 2, 3, 4
    # samples of each five-pixel row. Each triangle therefore owns ten pixels.
    for y in range(800):
        row, sub = divmod(y, 4)
        expected = b"".join(bytes((x, row + 1, 192, 255)) * (sub + 1) +
                            bytes((x, row + 1, 64, 255)) * (4 - sub)
                            for x in range(1, 251))
        actual = raw[y * 5000:(y + 1) * 5000]
        if actual != expected:
            i = next(i for i in range(5000) if actual[i] != expected[i])
            raise ValueError(f"grid ({i//4},{y}) channel {i%4} expected {expected[i]} got {actual[i]}")
    return raw, dict(width=1250, height=800, format="RGBA8", visible_triangles=100000,
                     pixels_per_triangle=10, sha256=hashlib.sha256(raw).hexdigest())


def grid_profiles(text):
    checks = [f"visible {draws} {frame} mismatches=0 rgb=1,1,192"
              for draws in (1, 200) for frame in (0, 119, 120)]
    if [line for line in text.splitlines() if line.startswith("visible ")] != checks:
        raise ValueError("Missing dense mesh pixel check")
    groups = {1: [], 200: []}
    for line in text.splitlines():
        if not line.startswith("grid "):
            continue
        _, draws, *values = line.split()
        draws = int(draws)
        if draws not in groups or (draws == 200 and len(groups[1]) != 120):
            raise ValueError("Unexpected mesh submission sequence")
        groups[draws].append("profile " + " ".join(values))
    return groups


def percentiles(rows, field):
    values = sorted(row[field] for row in rows)
    return {f"p{p}": values[(p * len(values) + 99) // 100 - 1] for p in (50, 95, 99, 100)}


def pass_profiles(text, backend, profiles):
    """Pair each of two render passes with its own instrumented frame."""
    lines = [line for line in text.splitlines() if line.startswith("pass ")]
    if backend not in ("metal", "d3d12") or len(lines) != 480:
        raise ValueError("Expected 480 hardware render pass samples")
    records = iter(lines)
    result = {}
    for draws in (1, 200):
        frames = profiles[str(draws)]["samples"]
        if len(frames) != 120:
            raise ValueError("Expected 120 instrumented frames")
        passes = {"mesh": [], "post": []}
        for frame, row in enumerate(frames):
            for index, rows in enumerate(passes.values()):
                _, mode, n, serial, i, duration, vertex, fragment = next(records).split()
                if (tuple(map(int, (mode, n, serial, i))) != (draws, frame, row["serial"], index)
                        or frame != row["frame"]):
                    raise ValueError("Unmatched pass, serial or frame")
                gpu, vs, fs = map(int, (duration, vertex, fragment))
                if not 0 < gpu <= row["gpu_ns"]:
                    raise ValueError("Pass duration outside command duration")
                if backend == "metal":
                    if not (0 < vs <= gpu and 0 < fs <= gpu):
                        raise ValueError("Metal stage outside pass duration")
                elif (vs, fs) != (-1, -1):
                    raise ValueError("Unexpected D3D12 stage timestamp")
                rows.append(dict(frame=frame, serial=row["serial"], gpu_ns=gpu,
                                 vertex_ns=vs if vs > 0 else None, fragment_ns=fs if fs > 0 else None))
        result[str(draws)] = dict(profiles[str(draws)], passes={
            name: dict(samples=rows, summary={key: percentiles(rows, key)
                       for key in ("gpu_ns", "vertex_ns", "fragment_ns") if rows[0][key] is not None})
            for name, rows in passes.items()})
    return result


if __name__ == "__main__":
    if len(sys.argv) != 3 or Path(sys.argv[1]).samefile(sys.argv[2]):
        sys.exit("Pass separate Metal and D3D12 grid captures")
    left, report = check_grid(sys.argv[1])
    right, _ = check_grid(sys.argv[2])
    if left != right:
        sys.exit("Native grid captures differ")
    print(report["sha256"])

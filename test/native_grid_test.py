"""Negative checks for the 100k-triangle RGBA and timing evidence."""
from pathlib import Path
import tempfile
import unittest

from native_grid import check_grid, grid_profiles, pass_profiles


class GridTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Evaluate signed distance to the diagonal at sample centers.
        cls.raw = b"".join(bytes((x//5 + 1, y//4 + 1,
                                64 if ((x%5 + .5)/5 > (y%4 + .5)/4) else 192, 255))
                           for y in range(800) for x in range(1250))

    def test_ids(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "image"
            path.write_bytes(self.raw)
            raw, report = check_grid(path)
            self.assertEqual(report["visible_triangles"], 100000)
            self.assertEqual(len(set(zip(raw[::4], raw[1::4], raw[2::4]))), 100000)
            for bad in (raw[:-1], raw + bytes(4), bytes([255])*len(raw),
                        raw[4:8] + raw[4:], raw[:-1] + bytes(1)):
                path.write_bytes(bad)
                with self.assertRaises(ValueError):
                    check_grid(path)

    def test_pass_timestamps(self):
        profiles = {str(d): dict(samples=[dict(frame=f, serial=f+base, gpu_ns=80) for f in range(120)])
                    for d, base in ((1, 1), (200, 122))}
        lines = [f"pass {d} {f} {base+f} {p} 70 50 40"
                 for d, base in ((1, 1), (200, 122)) for f in range(120) for p in (0, 1)]
        trace = "\n".join(lines)
        metal = pass_profiles(trace, "metal", profiles)
        self.assertEqual(metal["200"]["passes"]["post"]["summary"]["fragment_ns"]["p99"], 40)
        direct = trace.replace(" 70 50 40", " 70 -1 -1")
        d3d = pass_profiles(direct, "d3d12", profiles)
        self.assertIsNone(d3d["1"]["passes"]["mesh"]["samples"][1]["vertex_ns"])
        with self.assertRaises(ValueError):
            pass_profiles(trace, "d3d12", profiles)
        for bad in (lines[:-1], lines + lines[-1:], lines[:1] + lines[:-1], lines[::-1],
                    direct.splitlines(), ["pass 1 0 2 0 70 50 40"] + lines[1:],
                    ["pass 1 0 1 1 70 50 40"] + lines[1:],
                    ["pass 1 0 1 0 2916 2083 1666"] + lines[1:],
                    ["pass 1 0 1 0 70 50 71"] + lines[1:],
                    ["pass 1 0 1 0 70 0 40"] + lines[1:],
                    ["pass 1 0 1 0 70 30"] + lines[1:]):
            with self.assertRaises(ValueError):
                pass_profiles("\n".join(bad), "metal", profiles)

    def test_lost_frame_and_draw_order(self):
        checks = [f"visible {d} {n} mismatches=0 rgb=1,1,192"
                  for d in (1, 200) for n in (0, 119, 120)]
        for lines in (checks[:-1], checks + checks[:1], checks[::-1],
                      checks + ["grid 200 0 1 2 3 4 5 6"], checks + ["grid 2 0 1 2 3 4 5 6"]):
            with self.assertRaises(ValueError):
                grid_profiles("\n".join(lines))


if __name__ == "__main__":
    unittest.main()

"""Check that malformed captures cannot be certified by the native pixel gate."""
from pathlib import Path
import tempfile
import unittest

from native_capture import check_capture, expected_frame, SIZES, TOTAL


class NativeCaptureTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.images = b"".join(expected_frame(w, h) for w, h in SIZES)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "capture.rgba"

    def test_region_boundaries(self):
        r, g, b = (bytes.fromhex(color) for color in ("ff0000ff", "00ff00ff", "0000ffff"))
        self.assertEqual(expected_frame(4, 4), r*3 + b + r*3 + g + (b + g*3)*2)
        self.path.write_bytes(self.images)
        _, report = check_capture(self.path)
        self.assertEqual(report["bytes"], 4847040)
        self.assertEqual([f["offset"] for f in report["frames"]], [0, 233280, 1160640])

    def test_size_and_padding(self):
        for bad in (b"", self.images[:-1], self.images + b"!", self.images[:1296] + bytes(240) + self.images[1296:]):
            self.path.write_bytes(bad)
            with self.assertRaises(ValueError):
                check_capture(self.path)

    def test_channel_and_plane_changes(self):
        for offset in (0, 1, 2, 3, 233280, 1160640, TOTAL-1):
            bad = bytearray(self.images)
            bad[offset] ^= 1
            self.path.write_bytes(bad)
            with self.assertRaisesRegex(ValueError, "expected"):
                check_capture(self.path)


if __name__ == "__main__":
    unittest.main()

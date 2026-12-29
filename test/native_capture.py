"""Check raw, tightly packed pre-present RGBA8 frames against the scene geometry."""
import argparse
import hashlib
import json
from pathlib import Path

SIZES = ((324, 180), (644, 360), (1280, 720))
TOTAL = sum(w*h*4 for w, h in SIZES)


def expected_frame(width, height):
    # Front red rectangle masks the middle green rectangle. The far plane
    # covers everything else. The scene divides the screen at quarter edges.
    red = bytes((255, 0, 0, 255))
    green = bytes((0, 255, 0, 255))
    blue = bytes((0, 0, 255, 255))
    x, y = width // 4, height // 4
    top = red * (3*x) + blue * x
    overlap = red * (3*x) + green * x
    bottom = blue * x + green * (3*x)
    return top * y + overlap * y + bottom * (2*y)


def check_capture(path):
    with path.open("rb") as source:
        raw = source.read(TOTAL + 1)
    if len(raw) != TOTAL:
        raise ValueError(f"{path} must contain exactly {TOTAL} bytes")
    frames = []
    offset = 0
    for w, h in SIZES:
        expected = expected_frame(w, h)
        image = raw[offset:offset + len(expected)]
        if image != expected:
            at = next(i for i, (a, b) in enumerate(zip(image, expected)) if a != b)
            raise ValueError(f"{path} {w}x{h} ({at//4%w},{at//4//w}) {'RGBA'[at%4]} "
                             f"expected {expected[at]}, got {image[at]}")
        frames.append(dict(width=w, height=h, offset=offset, bytes=len(image),
                           sha256=hashlib.sha256(image).hexdigest()))
        offset += len(image)
    return raw, dict(format="RGBA8", stage="pre_present", frames=frames,
                     sha256=hashlib.sha256(raw).hexdigest(), bytes=len(raw))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("left", type=Path)
    parser.add_argument("right", type=Path)
    args = parser.parse_args()
    if args.left.samefile(args.right):
        parser.error("two separate captures required")
    left, report = check_capture(args.left)
    right, _ = check_capture(args.right)
    if left != right:
        raise SystemExit("Pre-present captures differ")
    print(json.dumps(report, indent=2))

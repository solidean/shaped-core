#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.14"
# dependencies = ["flip-evaluator==1.7", "numpy"]
# ///
"""The expected values of flip-test.cc, from NVIDIA's reference FLIP (flip-evaluator, BSD-3-Clause).

The two images are drawn here exactly as the test draws them, so no image is committed.
Run it with `uv run flip_reference.py` and paste what it prints into the test.
"""

import flip_evaluator as flip
import numpy as np

WIDTH = 96
HEIGHT = 64


def hashed(x: int, y: int, c: int) -> int:
    """flip-test.cc's hash, in 32-bit unsigned arithmetic."""
    return ((x * 73856093) ^ (y * 19349663) ^ (c * 83492791)) & 0xFFFFFFFF


def reference(x: int, y: int, c: int) -> int:
    """A gradient, a red square and a checkerboard."""
    if x >= 64:
        return 200 if (x // 4 + y // 4) % 2 == 0 else 30
    if 20 <= x < 36 and 10 <= y < 26:
        return 230 if c == 0 else 40
    return [x * 255 // 95, y * 255 // 63, (x + y) * 255 // 158][c]


def test(x: int, y: int, c: int) -> int:
    """The reference greened on the left, its square moved two texels, noise below, and the checkerboard's right half flattened."""
    if x >= 80:
        return 115
    if 22 <= x < 38 and 10 <= y < 26:
        return 230 if c == 0 else 40
    if 20 <= x < 22 and 10 <= y < 26:
        return [x * 255 // 95, y * 255 // 63, (x + y) * 255 // 158][c]
    v = reference(x, y, c)
    if x < 16 and c == 1:
        v += 25
    if y >= 40 and 40 <= x < 60:
        v += hashed(x, y, c) % 41 - 20
    return max(0, min(255, v))


def image(f) -> np.ndarray:
    return np.array([[[f(x, y, c) / 255.0 for c in range(3)] for x in range(WIDTH)] for y in range(HEIGHT)], dtype=np.float32)


error, mean, _ = flip.evaluate(image(reference), image(test), "LDR", applyMagma=False)
print(f"mean {mean:.7f}")
for x, y in [(2, 2), (10, 30), (21, 15), (30, 18), (37, 20), (45, 50), (55, 45), (70, 10), (79, 33), (85, 20), (90, 60), (63, 5)]:
    print(f"{{{x}, {y}, {float(np.asarray(error)[y, x].ravel()[0]):.7f}f}},")

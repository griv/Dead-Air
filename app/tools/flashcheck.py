#!/usr/bin/env python3
"""The flash check: the screen's relative luminance frame by frame (shots 33 ms apart, tests/flash.txt), and its
general flashes per second as WCAG 2.x counts them: a flash is a pair of opposing changes of at least 0.1 in relative
luminance where the darker state is below 0.8; no more than 3 in any one second. Whole-screen means only: a flash
over a smaller area counts less, so this is the strict reading for a screen this size.
  tools/flashcheck.py DIR   (exits 1 over 3 a second)"""
import sys
from pathlib import Path
import numpy as np
from PIL import Image
def lum(p):
    a = np.asarray(Image.open(p).convert("L"), dtype=np.float64) / 255.0
    lin = np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)
    return float(lin.mean())
d = Path(sys.argv[1])
files = sorted(d.glob("f[0-9][0-9][0-9][0-9].png"))
L = np.array([lum(p) for p in files])
# turning points: changes of >= 0.1 in one direction, the darker side below 0.8
events = []          # (frame, direction)
lo = hi = L[0]; lo_i = hi_i = 0; direction = 0
for i, v in enumerate(L):
    if direction >= 0 and v >= lo + 0.1 and lo < 0.8:
        events.append((i, +1)); direction = -1; hi = v; hi_i = i
    elif direction <= 0 and v <= hi - 0.1 and v < 0.8:
        events.append((i, -1)); direction = +1; lo = v; lo_i = i
    lo = min(lo, v) if direction >= 0 else lo
    hi = max(hi, v) if direction <= 0 else hi
    if direction == -1: hi = max(hi, v)
    if direction == +1: lo = min(lo, v)
worst = 0
fps = 1000 / 33.0
for i in range(len(L)):
    k = sum(1 for f, _ in events if i <= f < i + fps)
    worst = max(worst, k // 2)
print(f"{len(L)} frames, luminance {L.min():.3f} .. {L.max():.3f}, {len(events)} transitions of >= 0.1, "
      f"at most {worst} flashes in any second (limit 3)")
for f, dirn in events[:40]:
    print(f"  frame {f:4d} ({f * 33 / 1000:5.2f} s) {'up' if dirn > 0 else 'down'} -> {L[f]:.3f}")
sys.exit(1 if worst > 3 else 0)

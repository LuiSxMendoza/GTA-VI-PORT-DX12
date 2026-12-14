#!/usr/bin/env python3
"""Full-resolution band/scanline analysis over a PNG dumped from a capture.

The in-game verify thumbnails (640x360, 1-in-6 sampling) are blind to 1/2/3/6 px
period stripes; this reads the real image and reports:

  * overall distinct colour count (32-bit packed),
  * per-row mean R/G/B and the row-to-row delta distribution,
  * dominant vertical period via autocorrelation + FFT on the row signal,
  * worst rows (largest delta vs previous row) with coordinates.

Usage:
    python band_check.py <image.png> [--top 12] [--crop x0,y0,x1,y1]
"""

from __future__ import annotations

import argparse
import sys

import numpy as np
from PIL import Image


def load_rgb(path: str, crop: str | None):
    img = Image.open(path)
    img.load()
    if img.mode not in ("RGB", "RGBA"):
        img = img.convert("RGB")
    arr = np.asarray(img)
    if crop:
        x0, y0, x1, y1 = (int(v) for v in crop.split(","))
        arr = arr[y0:y1, x0:x1]
    return arr


def dominant_periods(signal: np.ndarray, top: int = 6):
    s = signal.astype(np.float64)
    s = s - s.mean()
    n = len(s)
    if n < 8 or not np.any(s):
        return []
    ac = np.correlate(s, s, mode="full")[n - 1:]
    ac = ac / (ac[0] if ac[0] else 1.0)
    # Interior local maxima of the autocorrelation = candidate periods.
    cand = []
    for lag in range(2, min(n // 2, 64)):
        if ac[lag] > ac[lag - 1] and ac[lag] >= ac[lag + 1]:
            cand.append((lag, float(ac[lag])))
    spec = np.abs(np.fft.rfft(s))
    freqs = np.fft.rfftfreq(n, d=1.0)
    fft_peaks = []
    for idx in np.argsort(spec[2: min(len(spec), 129)])[::-1][:top]:
        i = idx + 2
        if freqs[i] > 0:
            fft_peaks.append((float(1.0 / freqs[i]), float(spec[i])))
    return sorted(cand, key=lambda kv: -kv[1])[:top], fft_peaks


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--top", type=int, default=12)
    ap.add_argument("--crop", default=None, help="x0,y0,x1,y1")
    ap.add_argument("--delta", type=float, default=3.0, help="row-delta threshold for 'changed row'")
    args = ap.parse_args()

    arr = load_rgb(args.image, args.crop)
    h, w = arr.shape[:2]
    rgb = arr[:, :, :3].astype(np.int32)

    packed = (rgb[:, :, 0] << 16) | (rgb[:, :, 1] << 8) | rgb[:, :, 2]
    uniq = np.unique(packed)
    print("image            : %s" % args.image)
    print("size             : %dx%d  channels=%d" % (w, h, arr.shape[2]))
    print("unique colours   : %d" % len(uniq))
    if len(uniq) <= 12:
        print("palette          : %s" % ", ".join(
            "#%06X x%d" % (int(c), int((packed == c).sum())) for c in uniq))

    rows = rgb.mean(axis=1)  # (h,3)
    gray = rows.mean(axis=1)
    d = np.abs(np.diff(gray, prepend=gray[0]))
    changed = int((d > args.delta).sum())

    print("row mean R/G/B   : %.2f / %.2f / %.2f (std %.2f)" % (
        rows[:, 0].mean(), rows[:, 1].mean(), rows[:, 2].mean(), gray.std()))
    print("row-to-row delta : mean=%.3f max=%.3f  rows>%.1f: %d/%d (%.1f%%)" % (
        d.mean(), d.max(), args.delta, changed, h, 100.0 * changed / max(h, 1)))

    worst = np.argsort(d)[::-1][: args.top]
    print("worst rows       :")
    for y in sorted(int(v) for v in worst):
        print("  y=%4d  mean=%.2f  delta=%.2f  rowRGB=(%.1f,%.1f,%.1f)" % (
            y, gray[y], d[y], rows[y, 0], rows[y, 1], rows[y, 2]))

    for axis_name, sig in (("rows", gray), ("cols", rgb.mean(axis=0).mean(axis=1))):
        res = dominant_periods(sig, top=6)
        if isinstance(res, tuple) and len(res) == 2:
            ac, fft = res
            print("autocorr %s     : %s" % (axis_name, ", ".join("p=%d r=%.3f" % p for p in ac) or "none"))
            print("fft %s          : %s" % (axis_name, ", ".join("p=%.2f mag=%.0f" % p for p in fft) or "none"))
        else:
            print("%s periods      : none" % axis_name)

    # Horizontal-stripe test: identical pixels down a column -> vertical run length.
    col0 = packed[:, w // 3]
    runs, cur = [], 1
    for i in range(1, len(col0)):
        if col0[i] == col0[i - 1]:
            cur += 1
        else:
            runs.append(cur)
            cur = 1
    runs.append(cur)
    runs = np.asarray(runs)
    print("vertical runs    : count=%d mean=%.2f max=%d  run==1 %.1f%%  run==2 %.1f%%  run>=3 %.1f%%" % (
        len(runs), runs.mean(), runs.max(),
        100.0 * (runs == 1).mean(), 100.0 * (runs == 2).mean(), 100.0 * (runs >= 3).mean()))

    print("DONE")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

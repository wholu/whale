#!/usr/bin/env python3
"""P1 Glint quality measurements on dumped PNG frames (standard library only).

Reuses the hand-written PNG decoder in tools/glint_calibrate.py so the lane has no Pillow
dependency. Display-referred luminance matches the existing calibration tool.

Usage:
  python tools/glint_quality.py patches IMG --mask MASK --rect X,Y,W,H [--rect ...]
  python tools/glint_quality.py holes   IMG --mask MASK [--threshold F]
  python tools/glint_quality.py diff    A B --mask MASK
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import glint_calibrate as calibrate  # noqa: E402


def mask_pixels(path, width, height):
    _, _, channels, pixels = calibrate.read_png(path)
    out = bytearray(width * height)
    for index in range(width * height):
        base = index * channels
        value = calibrate.luminance_rgb(pixels[base], pixels[base + 1], pixels[base + 2])
        out[index] = 1 if value >= 0.05 else 0
    return out


def image_luma(path, width, height):
    _, _, channels, pixels = calibrate.read_png(path)
    out = [0.0] * (width * height)
    for index in range(width * height):
        base = index * channels
        out[index] = calibrate.luminance_rgb(pixels[base], pixels[base + 1], pixels[base + 2])
    return out


def parse_rect(text):
    values = [int(part) for part in text.split(",")]
    if len(values) != 4:
        raise argparse.ArgumentTypeError("rect must be x,y,w,h")
    return values


def command_patches(args):
    width, height, channels, pixels = calibrate.read_png(args.image)
    mask = mask_pixels(args.mask, width, height)
    print(f"patches {args.image} ({width}x{height})")
    worst = 0.0
    for rect in args.rect:
        x, y, w, h = rect
        values = []
        for py in range(y, min(y + h, height)):
            for px in range(x, min(x + w, width)):
                index = py * width + px
                if not mask[index]:
                    continue
                base = index * channels
                values.append(calibrate.luminance_rgb(pixels[base], pixels[base + 1],
                                                      pixels[base + 2]))
        if not values:
            print(f"  rect {x},{y},{w},{h}: no lit pixels")
            continue
        mean = sum(values) / len(values)
        variance = sum((value - mean) ** 2 for value in values) / len(values)
        std = variance ** 0.5
        worst = max(worst, std)
        print(f"  rect {x},{y},{w},{h}: n={len(values)} mean={mean:.5f} "
              f"std={std:.5f} variance={variance:.8f}")
    print(f"  worst std {worst:.5f}")
    return 0


def command_holes(args):
    width, height, _, _ = calibrate.read_png(args.image)
    mask = mask_pixels(args.mask, width, height)
    luma = image_luma(args.image, width, height)
    lit = 0
    holes = 0
    for index in range(width * height):
        if not mask[index]:
            continue
        lit += 1
        if luma[index] <= args.threshold:
            holes += 1
    print(f"holes {args.image}: lit={lit} holes={holes} "
          f"fraction={(100.0 * holes / max(lit, 1)):.4f}% threshold={args.threshold}")
    return 0


def command_diff(args):
    aw, ah, _, _ = calibrate.read_png(args.a)
    bw, bh, _, _ = calibrate.read_png(args.b)
    if (aw, ah) != (bw, bh):
        print("images have different sizes", file=sys.stderr)
        return 2
    mask = mask_pixels(args.mask, aw, ah)
    la = image_luma(args.a, aw, ah)
    lb = image_luma(args.b, bw, bh)
    deltas = [abs(lb[i] - la[i]) for i in range(aw * ah) if mask[i]]
    if not deltas:
        print("no lit pixels")
        return 0
    mean = sum(deltas) / len(deltas)
    print(f"diff {args.a} -> {args.b}: n={len(deltas)} mean|delta|={mean:.6f} "
          f"max={max(deltas):.6f}")
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    patches = sub.add_parser("patches")
    patches.add_argument("image")
    patches.add_argument("--mask", required=True)
    patches.add_argument("--rect", type=parse_rect, action="append", required=True)
    patches.set_defaults(func=command_patches)
    holes = sub.add_parser("holes")
    holes.add_argument("image")
    holes.add_argument("--mask", required=True)
    holes.add_argument("--threshold", type=float, default=0.01)
    holes.set_defaults(func=command_holes)
    diff = sub.add_parser("diff")
    diff.add_argument("a")
    diff.add_argument("b")
    diff.add_argument("--mask", required=True)
    diff.set_defaults(func=command_diff)
    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

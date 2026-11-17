#!/usr/bin/env python3
"""Luminance and clipping statistics for Glint calibration captures.

Pure standard library: decodes 8-bit non-interlaced PNGs (RGB/RGBA, colour type 2/6) by hand,
so it runs without Pillow.

Display-referred statistics are computed on the 8-bit sRGB capture written by `--dump-frame`:
  luminance = 0.2126 R + 0.7152 G + 0.0722 B   (sRGB-encoded 0..1)
  clipped   = any channel == 255
"Lit" pixels exclude the sky. Pass `--mask` with a capture of the same camera rendered with
`--sky-intensity 0 --no-bloom`: sky pixels are black there and geometry keeps its lighting.

Usage:
  python tools/glint_calibrate.py stats  IMG [--mask MASK] [--mask-threshold 0.05]
  python tools/glint_calibrate.py compare OFF ON [--mask MASK] [--mask-threshold 0.05]
"""

import argparse
import struct
import sys
import zlib


def read_png(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    offset = 8
    width = height = bit_depth = color_type = None
    interlace = 0
    idat = bytearray()
    while offset < len(data):
        length, chunk_type = struct.unpack(">I4s", data[offset:offset + 8])
        payload = data[offset + 8:offset + 8 + length]
        offset += 12 + length
        if chunk_type == b"IHDR":
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack(
                ">IIBBBBB", payload)
        elif chunk_type == b"IDAT":
            idat += payload
        elif chunk_type == b"IEND":
            break
    if bit_depth != 8 or color_type not in (2, 6) or interlace != 0:
        raise ValueError(f"{path}: unsupported PNG (depth {bit_depth}, type {color_type}, "
                         f"interlace {interlace})")
    channels = 3 if color_type == 2 else 4
    stride = width * channels
    raw = zlib.decompress(bytes(idat))
    pixels = bytearray(width * height * channels)
    previous = bytearray(stride)
    cursor = 0
    for row in range(height):
        filter_type = raw[cursor]
        cursor += 1
        line = bytearray(raw[cursor:cursor + stride])
        cursor += stride
        if filter_type == 1:  # Sub
            for index in range(channels, stride):
                line[index] = (line[index] + line[index - channels]) & 0xFF
        elif filter_type == 2:  # Up
            for index in range(stride):
                line[index] = (line[index] + previous[index]) & 0xFF
        elif filter_type == 3:  # Average
            for index in range(stride):
                left = line[index - channels] if index >= channels else 0
                line[index] = (line[index] + ((left + previous[index]) >> 1)) & 0xFF
        elif filter_type == 4:  # Paeth
            for index in range(stride):
                left = line[index - channels] if index >= channels else 0
                up = previous[index]
                up_left = previous[index - channels] if index >= channels else 0
                estimate = left + up - up_left
                pa = abs(estimate - left)
                pb = abs(estimate - up)
                pc = abs(estimate - up_left)
                if pa <= pb and pa <= pc:
                    predictor = left
                elif pb <= pc:
                    predictor = up
                else:
                    predictor = up_left
                line[index] = (line[index] + predictor) & 0xFF
        elif filter_type != 0:
            raise ValueError(f"{path}: bad filter {filter_type}")
        pixels[row * stride:(row + 1) * stride] = line
        previous = line
    return width, height, channels, pixels


def luminance_rgb(r, g, b):
    return 0.2126 * r / 255.0 + 0.7152 * g / 255.0 + 0.0722 * b / 255.0


def collect(path, mask_path=None, mask_threshold=0.05):
    width, height, channels, pixels = read_png(path)
    mask = None
    if mask_path:
        mw, mh, mchannels, mpixels = read_png(mask_path)
        if (mw, mh) != (width, height):
            raise ValueError("mask size does not match image size")
        mask = bytearray(width * height)
        for index in range(width * height):
            base = index * mchannels
            value = luminance_rgb(mpixels[base], mpixels[base + 1], mpixels[base + 2])
            mask[index] = 1 if value >= mask_threshold else 0
    samples = []
    for index in range(width * height):
        if mask is not None and not mask[index]:
            continue
        base = index * channels
        r, g, b = pixels[base], pixels[base + 1], pixels[base + 2]
        samples.append(((r, g, b), luminance_rgb(r, g, b)))
    return width, height, samples


def summarize(samples):
    if not samples:
        return None
    luma = sorted(value for _, value in samples)
    count = len(luma)
    mean = sum(luma) / count
    median = luma[count // 2] if count % 2 else 0.5 * (luma[count // 2 - 1] + luma[count // 2])
    p95 = luma[min(count - 1, int(count * 0.95))]
    clipped = sum(1 for (r, g, b), _ in samples if r == 255 or g == 255 or b == 255)
    saturated = sum(1 for _, value in samples if value >= 1.0 - 1e-9)
    return {
        "count": count,
        "mean": mean,
        "median": median,
        "p95": p95,
        "clipped": clipped / count,
        "white": saturated / count,
    }


def print_stats(label, stats):
    if stats is None:
        print(f"{label}: no pixels")
        return
    print(f"{label}: n={stats['count']} mean={stats['mean']:.4f} median={stats['median']:.4f} "
          f"p95={stats['p95']:.4f} clipped(any channel==255)={stats['clipped'] * 100:.3f}% "
          f"white(luma==1)={stats['white'] * 100:.3f}%")


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    stats_parser = sub.add_parser("stats")
    stats_parser.add_argument("image")
    stats_parser.add_argument("--mask")
    stats_parser.add_argument("--mask-threshold", type=float, default=0.05)
    compare_parser = sub.add_parser("compare")
    compare_parser.add_argument("off")
    compare_parser.add_argument("on")
    compare_parser.add_argument("--mask")
    compare_parser.add_argument("--mask-threshold", type=float, default=0.05)
    args = parser.parse_args(argv)

    if args.command == "stats":
        _, _, samples = collect(args.image, args.mask, args.mask_threshold)
        print_stats(args.image, summarize(samples))
        return 0

    off_w, off_h, off_samples = collect(args.off, args.mask, args.mask_threshold)
    on_w, on_h, on_samples = collect(args.on, args.mask, args.mask_threshold)
    if (off_w, off_h) != (on_w, on_h) or len(off_samples) != len(on_samples):
        print("captures have different sizes", file=sys.stderr)
        return 2
    off_stats = summarize(off_samples)
    on_stats = summarize(on_samples)
    print_stats("off", off_stats)
    print_stats("on ", on_stats)
    if off_stats and on_stats:
        print(f"mean delta {100.0 * (on_stats['mean'] / off_stats['mean'] - 1.0):+.2f}%   "
              f"median delta {100.0 * (on_stats['median'] / off_stats['median'] - 1.0):+.2f}%")
    deltas = []
    off_luma = [value for _, value in off_samples]
    on_luma = [value for _, value in on_samples]
    for a, b in zip(off_luma, on_luma):
        deltas.append(abs(b - a))
    print(f"per-pixel |delta| mean={sum(deltas) / len(deltas):.4f} max={max(deltas):.4f}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

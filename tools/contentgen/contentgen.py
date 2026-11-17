#!/usr/bin/env python3
"""Deterministic, offline prop and scene generator for whale.

The tool has three commands:

  generate  read a versioned brief and write meshes, textures, a cooker
            source manifest, a material table, and a Mosaic world manifest
  validate  validate a generated bundle without cooking
  cook      validate, run whale_cook --repro, then read every cooked product
            through the normal whale_asset / whale_mosaic readers

Only the Python standard library is used.  Every random value comes from an
explicit SplitMix64 stream derived from (seed, purpose, index); there is no
global RNG, wall clock, locale, or hash-order dependency.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

BRIEF_FORMAT = "whale.contentgen.brief"
BRIEF_VERSION = 1
BUNDLE_FORMAT = "whale.contentgen.bundle"
BUNDLE_VERSION = 1
MATERIALS_FORMAT = "whale.contentgen.materials"
MATERIALS_VERSION = 1

MASK64 = (1 << 64) - 1
MASK128 = (1 << 128) - 1

# FNV-1a 128 offset basis and the full prime 2^88 + 0x13B.  This matches
# engine/asset/src/Hash.cpp exactly so bundle hashes can be reproduced by the
# C++ tooling if a future importer needs it.
FNV128_OFFSET = 0x6C62272E07BB014262B821756295C58D
FNV128_PRIME = (1 << 88) + 0x13B

FNV64_OFFSET = 0xCBF29CE484222325
FNV64_PRIME = 0x100000001B3

SUPPORTED_CLASSES = ("stone", "wood", "foliage", "metal", "cloth", "glass")
ARCHETYPES = ("crate", "barrel", "pillar", "roof", "bush")
ARCHETYPE_SHAPE = {
    "crate": "box",
    "barrel": "cylinder",
    "pillar": "cylinder",
    "roof": "roof",
    "bush": "card",
}
ARCHETYPE_CLASSES = {
    "crate": ("wood", "stone", "metal"),
    "barrel": ("wood", "metal"),
    "pillar": ("stone", "stone", "metal"),
    "roof": ("stone", "wood"),
    "bush": ("foliage",),
}
CLASS_DEFAULTS = {
    "stone": ([0.44, 0.41, 0.36, 1.0], 0.0, 0.78),
    "wood": ([0.36, 0.24, 0.14, 1.0], 0.0, 0.68),
    "foliage": ([0.18, 0.34, 0.14, 1.0], 0.0, 0.62),
    "metal": ([0.58, 0.60, 0.62, 1.0], 0.92, 0.32),
    "cloth": ([0.62, 0.55, 0.46, 1.0], 0.0, 0.88),
    "glass": ([0.72, 0.82, 0.84, 1.0], 0.0, 0.08),
}
DEFAULT_BUDGETS = {
    "max_triangles": 2048,
    "max_vertices": 4096,
    "max_texture_dimension": 256,
    "max_texture_bytes": 1 << 20,
    "max_assets": 4096,
}
SAFE_NAME = re.compile(r"^[A-Za-z0-9._-]{1,96}$")
SAFE_CLASS = re.compile(r"^[a-z][a-z0-9_]{0,31}$")
HEX_COLOR = re.compile(r"^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$")


def is_safe_name(value) -> bool:
    """A name safe for a filename and for a world-manifest field."""
    return (
        isinstance(value, str)
        and bool(SAFE_NAME.match(value))
        and value not in (".", "..")
        and ".." not in value
    )


class ContentgenError(Exception):
    """A brief or generation error with a stable diagnostic code."""

    def __init__(self, code: str, message: str, field: str | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.field = field


# ---------------------------------------------------------------------------
# Hashing, seeds, and deterministic random numbers
# ---------------------------------------------------------------------------


def fnv1a128(data: bytes) -> tuple[int, int]:
    value = FNV128_OFFSET
    for byte in data:
        value ^= byte
        value = (value * FNV128_PRIME) & MASK128
    return (value >> 64) & MASK64, value & MASK64


def hash128_hex(data: bytes) -> str:
    hi, lo = fnv1a128(data)
    return f"{hi:016x}{lo:016x}"


def fnv1a64(text: bytes, seed: int) -> int:
    value = seed & MASK64
    for byte in text:
        value ^= byte
        value = (value * FNV64_PRIME) & MASK64
    return value


def make_actor_guid(world_name: str, actor_name: str, cell: tuple[int, int]) -> str:
    canonical = (
        world_name
        + "\0"
        + actor_name
        + "\0"
        + str(cell[0])
        + "\0"
        + str(cell[1])
    ).encode("utf-8")
    high = fnv1a64(canonical, FNV64_OFFSET)
    low = fnv1a64(canonical, 0x84222325CBF29CE4)
    if (high | low) == 0:
        low = 1
    return f"{high:016x}{low:016x}"


def derive_seed(base_seed: int, *parts: object) -> int:
    text = "\0".join(str(part) for part in parts).encode("utf-8")
    return fnv1a64(text, base_seed & MASK64)


class Rng:
    """SplitMix64; identical state advance to the Mosaic demo generator."""

    def __init__(self, seed: int):
        self.state = seed & MASK64

    def next_u64(self) -> int:
        self.state = (self.state + 0x9E3779B97F4A7C15) & MASK64
        value = self.state
        value = ((value ^ (value >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
        value = ((value ^ (value >> 27)) * 0x94D049BB133111EB) & MASK64
        return (value ^ (value >> 31)) & MASK64

    def unit(self) -> float:
        return (self.next_u64() >> 11) / float(1 << 53)

    def uniform(self, low: float, high: float) -> float:
        return low + (high - low) * self.unit()

    def int_range(self, low: int, high: int) -> int:
        if high <= low:
            return low
        return low + self.next_u64() % (high - low + 1)

    def choice(self, values):
        if not values:
            raise ContentgenError("generate.choice", "empty choice list")
        return values[self.int_range(0, len(values) - 1)]

    def weighted_index(self, weights: list[int]) -> int:
        total = sum(weights)
        if total <= 0:
            return 0
        ticket = self.next_u64() % total
        for index, weight in enumerate(weights):
            if ticket < weight:
                return index
            ticket -= weight
        return len(weights) - 1


# ---------------------------------------------------------------------------
# Small math helpers
# ---------------------------------------------------------------------------


def q(value: float) -> float:
    """Round generated numbers to a fixed decimal grid for stable text I/O."""
    result = round(float(value), 6)
    return 0.0 if result == 0.0 else result


def vec_sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def vec_cross(a, b):
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def vec_dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def vec_normalize(v):
    length = math.sqrt(vec_dot(v, v))
    if length <= 1e-12:
        return (0.0, 1.0, 0.0)
    return (v[0] / length, v[1] / length, v[2] / length)


# ---------------------------------------------------------------------------
# Procedural grammar: boxes, cylinders, roofs, and foliage cards
# ---------------------------------------------------------------------------


class MeshBuilder:
    def __init__(self):
        self.positions: list[tuple[float, float, float]] = []
        self.normals: list[tuple[float, float, float]] = []
        self.uvs: list[tuple[float, float]] = []
        self.indices: list[int] = []

    def _push(self, position, normal, uv):
        self.positions.append((q(position[0]), q(position[1]), q(position[2])))
        self.normals.append((q(normal[0]), q(normal[1]), q(normal[2])))
        self.uvs.append((q(uv[0]), q(uv[1])))
        return len(self.positions) - 1

    def add_quad(self, p0, p1, p2, p3, normal):
        normal = vec_normalize(normal)
        face = vec_cross(vec_sub(p1, p0), vec_sub(p2, p0))
        points = [p0, p1, p2, p3]
        uvs = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)]
        if vec_dot(face, normal) < 0.0:
            points = [p0, p3, p2, p1]
            uvs = [uvs[0], uvs[3], uvs[2], uvs[1]]
        base = len(self.positions)
        for point, uv in zip(points, uvs):
            self._push(point, normal, uv)
        self.indices.extend([base, base + 1, base + 2, base, base + 2, base + 3])

    def add_triangle(self, p0, p1, p2, normal):
        normal = vec_normalize(normal)
        face = vec_cross(vec_sub(p1, p0), vec_sub(p2, p0))
        points = [p0, p1, p2]
        uvs = [(0.0, 0.0), (1.0, 0.0), (0.5, 1.0)]
        if vec_dot(face, normal) < 0.0:
            points = [p0, p2, p1]
            uvs = [uvs[0], uvs[2], uvs[1]]
        base = len(self.positions)
        for point, uv in zip(points, uvs):
            self._push(point, normal, uv)
        self.indices.extend([base, base + 1, base + 2])

    def bounds(self):
        xs = [point[0] for point in self.positions]
        ys = [point[1] for point in self.positions]
        zs = [point[2] for point in self.positions]
        return [min(xs), min(ys), min(zs)], [max(xs), max(ys), max(zs)]

    def triangle_count(self) -> int:
        return len(self.indices) // 3


def build_box(width: float, height: float, depth: float) -> MeshBuilder:
    mesh = MeshBuilder()
    x = width * 0.5
    z = depth * 0.5
    y0, y1 = 0.0, height
    mesh.add_quad((-x, y0, -z), (-x, y0, z), (x, y0, z), (x, y0, -z), (0.0, -1.0, 0.0))
    mesh.add_quad((-x, y1, -z), (-x, y1, z), (x, y1, z), (x, y1, -z), (0.0, 1.0, 0.0))
    mesh.add_quad((-x, y0, -z), (x, y0, -z), (x, y1, -z), (-x, y1, -z), (0.0, 0.0, -1.0))
    mesh.add_quad((-x, y0, z), (x, y0, z), (x, y1, z), (-x, y1, z), (0.0, 0.0, 1.0))
    mesh.add_quad((-x, y0, z), (-x, y0, -z), (-x, y1, -z), (-x, y1, z), (-1.0, 0.0, 0.0))
    mesh.add_quad((x, y0, z), (x, y0, -z), (x, y1, -z), (x, y1, z), (1.0, 0.0, 0.0))
    return mesh


def build_cylinder(radius: float, height: float, segments: int) -> MeshBuilder:
    mesh = MeshBuilder()
    segments = max(6, min(24, segments))
    ring = []
    for index in range(segments):
        angle = 2.0 * math.pi * index / segments
        ring.append((radius * math.cos(angle), radius * math.sin(angle), angle))
    for index in range(segments):
        x0, z0, a0 = ring[index]
        x1, z1, a1 = ring[(index + 1) % segments]
        normal = ((x0 + x1) * 0.5, 0.0, (z0 + z1) * 0.5)
        mesh.add_quad((x0, 0.0, z0), (x1, 0.0, z1), (x1, height, z1), (x0, height, z0), normal)
    top_center = len(mesh.positions)
    mesh._push((0.0, height, 0.0), (0.0, 1.0, 0.0), (0.5, 0.5))
    top_ring = []
    for index in range(segments):
        angle = 2.0 * math.pi * index / segments
        top_ring.append(
            mesh._push(
                (radius * math.cos(angle), height, radius * math.sin(angle)),
                (0.0, 1.0, 0.0),
                (0.5 + 0.5 * math.cos(angle), 0.5 + 0.5 * math.sin(angle)),
            )
        )
    for index in range(segments):
        mesh.indices.extend(
            [top_center, top_ring[(index + 1) % segments], top_ring[index]]
        )
    bottom_center = len(mesh.positions)
    mesh._push((0.0, 0.0, 0.0), (0.0, -1.0, 0.0), (0.5, 0.5))
    bottom_ring = []
    for index in range(segments):
        angle = 2.0 * math.pi * index / segments
        bottom_ring.append(
            mesh._push(
                (radius * math.cos(angle), 0.0, radius * math.sin(angle)),
                (0.0, -1.0, 0.0),
                (0.5 + 0.5 * math.cos(angle), 0.5 - 0.5 * math.sin(angle)),
            )
        )
    for index in range(segments):
        mesh.indices.extend(
            [bottom_center, bottom_ring[index], bottom_ring[(index + 1) % segments]]
        )
    return mesh


def build_roof(width: float, height: float, depth: float) -> MeshBuilder:
    mesh = MeshBuilder()
    x = width * 0.5
    z = depth * 0.5
    mesh.add_quad((-x, 0.0, -z), (-x, 0.0, z), (x, 0.0, z), (x, 0.0, -z), (0.0, -1.0, 0.0))
    mesh.add_quad((-x, 0.0, -z), (-x, 0.0, z), (0.0, height, z), (0.0, height, -z), (-height, x, 0.0))
    mesh.add_quad((x, 0.0, z), (x, 0.0, -z), (0.0, height, -z), (0.0, height, z), (height, x, 0.0))
    mesh.add_triangle((-x, 0.0, z), (x, 0.0, z), (0.0, height, z), (0.0, 0.0, 1.0))
    mesh.add_triangle((x, 0.0, -z), (-x, 0.0, -z), (0.0, height, -z), (0.0, 0.0, -1.0))
    return mesh


def build_card(width: float, height: float) -> MeshBuilder:
    mesh = MeshBuilder()
    half = width * 0.5
    for index in range(3):
        angle = math.pi * index / 3.0
        dx, dz = math.cos(angle), math.sin(angle)
        p0 = (-dx * half, 0.0, -dz * half)
        p1 = (dx * half, 0.0, dz * half)
        p2 = (dx * half, height, dz * half)
        p3 = (-dx * half, height, -dz * half)
        mesh.add_quad(p0, p1, p2, p3, (-dz, 0.0, dx))
    return mesh


def build_archetype(archetype: str, rng: Rng):
    shape = ARCHETYPE_SHAPE[archetype]
    if shape == "box":
        return build_box(
            rng.uniform(0.4, 1.6), rng.uniform(0.3, 1.8), rng.uniform(0.4, 1.6)
        )
    if shape == "cylinder":
        return build_cylinder(
            rng.uniform(0.16, 0.62),
            rng.uniform(0.6, 2.4),
            rng.choice((8, 10, 12, 16)),
        )
    if shape == "roof":
        return build_roof(
            rng.uniform(1.2, 3.0), rng.uniform(0.4, 1.2), rng.uniform(1.2, 3.0)
        )
    if shape == "card":
        return build_card(rng.uniform(0.6, 1.4), rng.uniform(0.8, 2.0))
    raise ContentgenError("generate.archetype", f"unknown archetype {archetype!r}")


# ---------------------------------------------------------------------------
# glTF and PNG writers
# ---------------------------------------------------------------------------


def pack_f32(values) -> bytes:
    return b"".join(struct.pack("<f", float(value)) for value in values)


def build_gltf(
    name: str,
    mesh: MeshBuilder,
    material_class: str,
    base_color: list[float],
    metallic: float,
    roughness: float,
    double_sided: bool,
) -> tuple[dict, bytes]:
    buffer = bytearray()
    views = []

    def add_view(data: bytes, target: int) -> int:
        while len(buffer) % 4:
            buffer.append(0)
        offset = len(buffer)
        buffer.extend(data)
        views.append(
            {
                "buffer": 0,
                "byteOffset": offset,
                "byteLength": len(data),
                "target": target,
            }
        )
        return len(views) - 1

    position_view = add_view(pack_f32(v for p in mesh.positions for v in p), 34962)
    normal_view = add_view(pack_f32(v for n in mesh.normals for v in n), 34962)
    uv_view = add_view(pack_f32(v for uv in mesh.uvs for v in uv), 34962)
    index_bytes = b"".join(struct.pack("<I", index) for index in mesh.indices)
    index_view = add_view(index_bytes, 34963)

    positions_min, positions_max = mesh.bounds()
    accessors = [
        {
            "bufferView": position_view,
            "componentType": 5126,
            "count": len(mesh.positions),
            "type": "VEC3",
            "min": positions_min,
            "max": positions_max,
        },
        {
            "bufferView": normal_view,
            "componentType": 5126,
            "count": len(mesh.normals),
            "type": "VEC3",
        },
        {
            "bufferView": uv_view,
            "componentType": 5126,
            "count": len(mesh.uvs),
            "type": "VEC2",
        },
        {
            "bufferView": index_view,
            "componentType": 5125,
            "count": len(mesh.indices),
            "type": "SCALAR",
        },
    ]
    gltf = {
        "asset": {"version": "2.0", "generator": "whale contentgen"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": name}],
        "meshes": [
            {
                "name": name,
                "primitives": [
                    {
                        "attributes": {
                            "POSITION": 0,
                            "NORMAL": 1,
                            "TEXCOORD_0": 2,
                        },
                        "indices": 3,
                        "material": 0,
                        "mode": 4,
                    }
                ],
            }
        ],
        "materials": [
            {
                "name": material_class,
                "pbrMetallicRoughness": {
                    "baseColorFactor": base_color,
                    "metallicFactor": metallic,
                    "roughnessFactor": roughness,
                },
                "doubleSided": bool(double_sided),
            }
        ],
        "buffers": [
            {
                "uri": name + ".bin",
                "byteLength": len(buffer),
            }
        ],
        "bufferViews": views,
        "accessors": accessors,
    }
    return gltf, bytes(buffer)


def stored_zlib(data: bytes) -> bytes:
    """A deterministic zlib stream made of stored (uncompressed) deflate blocks."""
    output = bytearray(b"\x78\x01")
    offset = 0
    while offset < len(data):
        chunk = data[offset : offset + 65535]
        offset += len(chunk)
        final = 1 if offset >= len(data) else 0
        output.append(final)
        length = len(chunk)
        output.extend(struct.pack("<HH", length, length ^ 0xFFFF))
        output.extend(chunk)
    # Standard Adler-32: two running sums modulo the largest prime below 2^16.
    s1 = 1
    s2 = 0
    for byte in data:
        s1 = (s1 + byte) % 65521
        s2 = (s2 + s1) % 65521
    output.extend(struct.pack(">I", (s2 << 16) | s1))
    return bytes(output)


def png_chunk(kind: bytes, payload: bytes) -> bytes:
    import binascii

    return (
        struct.pack(">I", len(payload))
        + kind
        + payload
        + struct.pack(">I", binascii.crc32(kind + payload) & 0xFFFFFFFF)
    )


def make_png(width: int, height: int, pixels: bytes) -> bytes:
    raw = bytearray()
    stride = width * 4
    for row in range(height):
        raw.append(0)
        raw.extend(pixels[row * stride : (row + 1) * stride])
    return (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
        + png_chunk(b"IDAT", stored_zlib(bytes(raw)))
        + png_chunk(b"IEND", b"")
    )


def parse_hex_color(text: str) -> list[float]:
    match = HEX_COLOR.match(text)
    if not match:
        raise ContentgenError(
            "brief.color", f"invalid palette color {text!r}", "palette"
        )
    digits = match.group(1)
    if len(digits) == 3:
        digits = "".join(character * 2 for character in digits)
    if len(digits) == 6:
        digits += "ff"
    return [
        int(digits[0:2], 16) / 255.0,
        int(digits[2:4], 16) / 255.0,
        int(digits[4:6], 16) / 255.0,
        int(digits[6:8], 16) / 255.0,
    ]


def texture_pattern(
    texture_class: str, size: int, color: list[float], seed: int
) -> bytes:
    rng = Rng(derive_seed(seed, "texture", texture_class))
    pixels = bytearray(size * size * 4)
    red, green, blue, _alpha = color
    for y in range(size):
        for x in range(size):
            factor = 1.0
            alpha = 255
            if texture_class == "stone":
                row = y // max(1, size // 8)
                offset = (row % 2) * (size // 16)
                mortar = (y % max(1, size // 8)) < 1 or ((x + offset) % max(1, size // 16)) < 1
                factor = (0.62 if mortar else 0.86) + 0.28 * rng.unit()
            elif texture_class == "wood":
                grain = math.sin((x * 0.42) + (y * 0.05) + rng.unit() * 0.5)
                factor = 0.78 + 0.18 * grain + 0.10 * rng.unit()
            elif texture_class == "foliage":
                noise = rng.unit()
                factor = 0.55 + 0.65 * noise
                if rng.unit() < 0.08:
                    factor *= 0.55
            elif texture_class == "metal":
                factor = 0.72 + 0.24 * math.sin((x + y) * 0.55) + 0.08 * rng.unit()
            elif texture_class == "cloth":
                weave = 1.06 if ((x // 2 + y // 2) % 2 == 0) else 0.88
                factor = weave * (0.92 + 0.12 * rng.unit())
            else:  # glass
                factor = 0.86 + 0.18 * (y / max(1, size - 1))
                alpha = 210
            index = (y * size + x) * 4
            pixels[index + 0] = max(0, min(255, int(red * factor * 255.0)))
            pixels[index + 1] = max(0, min(255, int(green * factor * 255.0)))
            pixels[index + 2] = max(0, min(255, int(blue * factor * 255.0)))
            pixels[index + 3] = alpha
    return bytes(pixels)


# ---------------------------------------------------------------------------
# Brief loading and validation
# ---------------------------------------------------------------------------


def read_json(path: Path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        raise ContentgenError("brief.missing", f"missing file {path}", str(path))
    except json.JSONDecodeError as error:
        raise ContentgenError(
            "brief.json", f"invalid JSON in {path}: {error}", str(path)
        )


def is_finite_number(value) -> bool:
    return (
        isinstance(value, (int, float))
        and not isinstance(value, bool)
        and math.isfinite(float(value))
    )


def brief_errors(brief) -> list[dict]:
    errors: list[dict] = []

    def add(code, message, field=None):
        entry = {"code": code, "message": message}
        if field:
            entry["field"] = field
        errors.append(entry)

    if not isinstance(brief, dict):
        add("brief.object", "brief must be a JSON object")
        return errors
    if brief.get("format") != BRIEF_FORMAT:
        add("brief.format", f"expected format {BRIEF_FORMAT!r}", "format")
    if brief.get("version") != BRIEF_VERSION:
        add("brief.version", f"expected version {BRIEF_VERSION}", "version")
    name = brief.get("name")
    if not is_safe_name(name):
        add("brief.name", "name must match [A-Za-z0-9._-]{1,96} and must not contain '..'", "name")
    if not isinstance(brief.get("theme", ""), str) or not brief.get("theme"):
        add("brief.theme", "theme must be a non-empty string", "theme")
    seed = brief.get("seed")
    if not isinstance(seed, int) or isinstance(seed, bool) or seed < 0 or seed > MASK64:
        add("brief.seed", "seed must be an unsigned 64-bit integer", "seed")

    dimensions = brief.get("dimensions")
    if not isinstance(dimensions, dict):
        add("brief.dimensions", "dimensions must be an object", "dimensions")
    else:
        world = dimensions.get("world_size_m")
        cell = dimensions.get("cell_size_m")
        if not is_finite_number(world) or world <= 0:
            add("brief.dimension", "world_size_m must be finite and positive", "dimensions.world_size_m")
        if not is_finite_number(cell) or cell <= 0:
            add("brief.dimension", "cell_size_m must be finite and positive", "dimensions.cell_size_m")
        if is_finite_number(world) and is_finite_number(cell) and cell > 0:
            cells = int(math.floor(float(world) / float(cell)))
            if cells < 1 or cells > 4096:
                add("brief.grid", "grid must be between 1 and 4096 cells per axis", "dimensions")

    palette = brief.get("palette")
    if not isinstance(palette, list) or not palette:
        add("brief.palette", "palette must be a non-empty array", "palette")
    else:
        for index, entry in enumerate(palette):
            if not isinstance(entry, str) or not HEX_COLOR.match(entry):
                add("brief.color", f"palette[{index}] is not #rgb/#rrggbb/#rrggbbaa", "palette")

    classes = brief.get("material_classes")
    if not isinstance(classes, list) or not classes:
        add("brief.material_classes", "material_classes must be a non-empty array", "material_classes")
    else:
        seen = set()
        for index, entry in enumerate(classes):
            if not isinstance(entry, str) or not SAFE_CLASS.match(entry):
                add("brief.material_class", f"material_classes[{index}] is not a class name", "material_classes")
            elif entry not in SUPPORTED_CLASSES:
                add(
                    "material.class",
                    f"unsupported material class {entry!r}; supported: {', '.join(SUPPORTED_CLASSES)}",
                    "material_classes",
                )
            elif entry in seen:
                add("brief.duplicate_class", f"duplicate material class {entry!r}", "material_classes")
            else:
                seen.add(entry)

    counts = brief.get("prop_counts")
    if not isinstance(counts, dict) or not counts:
        add("brief.prop_counts", "prop_counts must be a non-empty object", "prop_counts")
    else:
        for key, value in counts.items():
            if key not in ARCHETYPES:
                add("brief.archetype", f"unknown archetype {key!r}", "prop_counts")
            if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                add("brief.prop_count", f"prop_counts.{key} must be a positive integer", "prop_counts")

    texture_size = brief.get("texture_size", 64)
    if not isinstance(texture_size, int) or isinstance(texture_size, bool) or texture_size < 8:
        add("brief.texture_size", "texture_size must be an integer >= 8", "texture_size")

    placement_count = brief.get("placement_count")
    if placement_count is not None:
        if (
            not isinstance(placement_count, int)
            or isinstance(placement_count, bool)
            or placement_count < 0
            or placement_count > 1_000_000
        ):
            add("brief.placement_count", "placement_count must be 0..1000000", "placement_count")

    budgets = brief.get("budgets", {})
    if not isinstance(budgets, dict):
        add("brief.budgets", "budgets must be an object", "budgets")
    else:
        for key, value in budgets.items():
            if key not in DEFAULT_BUDGETS:
                add("brief.budget_key", f"unknown budget {key!r}", "budgets")
            elif not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                add("brief.budget", f"budgets.{key} must be a positive integer", "budgets")

    return errors


def validate_brief(brief):
    errors = brief_errors(brief)
    if errors:
        first = errors[0]
        raise ContentgenError(
            first["code"], first["message"], first.get("field")
        )
    return brief


def effective_budgets(brief) -> dict:
    result = dict(DEFAULT_BUDGETS)
    result.update(brief.get("budgets", {}))
    return result


# ---------------------------------------------------------------------------
# Bundle generation
# ---------------------------------------------------------------------------


def canonical_bytes(value) -> bytes:
    return json.dumps(
        value, sort_keys=True, separators=(",", ":"), ensure_ascii=True
    ).encode("utf-8")


def bundle_hash(bundle: dict) -> str:
    copy = dict(bundle)
    copy.pop("bundleHash", None)
    return hash128_hex(canonical_bytes(copy))


def safe_source_path(root: Path, relative: str) -> Path:
    if not isinstance(relative, str) or not relative:
        raise ContentgenError("asset.path", "source path is empty", "source")
    if "\\" in relative or ":" in relative or relative.startswith("/"):
        raise ContentgenError(
            "asset.path", f"source path {relative!r} is absolute or uses a separator", "source"
        )
    parts = relative.split("/")
    if any(part in ("", ".", "..") for part in parts):
        raise ContentgenError(
            "asset.path", f"source path {relative!r} escapes the bundle", "source"
        )
    if any(ord(character) < 0x20 for character in relative):
        raise ContentgenError(
            "asset.path", f"source path {relative!r} contains a control character", "source"
        )
    candidate = (root / Path(*parts)).resolve()
    try:
        candidate.relative_to(root.resolve())
    except ValueError:
        raise ContentgenError(
            "asset.path", f"source path {relative!r} escapes the bundle", "source"
        )
    return candidate


def write_json(path: Path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        json.dumps(value, indent=2, sort_keys=True) + "\n",
        encoding="utf-8",
        newline="\n",
    )


def format_f32(value: float) -> str:
    return repr(q(value))


def generate_bundle(
    brief: dict,
    out: Path,
    seed: int | None = None,
    count: int | None = None,
) -> dict:
    validate_brief(brief)
    out = Path(out)
    budgets = effective_budgets(brief)
    effective_seed = int(brief["seed"]) if seed is None else int(seed)
    if effective_seed < 0 or effective_seed > MASK64:
        raise ContentgenError("brief.seed", "seed must fit in 64 bits", "seed")

    classes = list(brief["material_classes"])
    texture_size = int(brief.get("texture_size", 64))
    if texture_size > budgets["max_texture_dimension"]:
        raise ContentgenError(
            "brief.texture_size",
            f"texture_size {texture_size} exceeds max_texture_dimension",
            "texture_size",
        )

    if count is not None:
        if count < len(classes) + 1:
            raise ContentgenError(
                "brief.count",
                f"count must be at least {len(classes) + 1} for {len(classes)} material textures",
                "count",
            )
        mesh_count = int(count) - len(classes)
    else:
        mesh_count = sum(int(value) for value in brief["prop_counts"].values())
    if mesh_count < 1:
        raise ContentgenError("brief.count", "at least one mesh is required", "count")
    if mesh_count + len(classes) > budgets["max_assets"]:
        raise ContentgenError(
            "brief.count", "asset count exceeds max_assets", "count"
        )

    palette = [parse_hex_color(entry) for entry in brief["palette"]]
    materials = []
    for index, texture_class in enumerate(classes):
        color = palette[index % len(palette)]
        default_color, metallic, roughness = CLASS_DEFAULTS[texture_class]
        base_color = color if index < len(palette) else default_color
        materials.append(
            {
                "id": f"mat_{texture_class}",
                "class": texture_class,
                "textureId": f"mat_{texture_class}",
                "baseColor": [q(component) for component in base_color],
                "metallic": q(metallic),
                "roughness": q(roughness),
                "alphaMode": "opaque",
                "doubleSided": texture_class == "foliage",
            }
        )
    material_by_class = {material["class"]: material for material in materials}

    out.mkdir(parents=True, exist_ok=True)
    mesh_dir = out / "source" / "meshes"
    texture_dir = out / "source" / "textures"
    mesh_dir.mkdir(parents=True, exist_ok=True)
    texture_dir.mkdir(parents=True, exist_ok=True)

    assets = []

    # Material textures first: the cooker manifest lists them before meshes so
    # a human can inspect the material table without parsing the bundle.
    for texture_class in classes:
        material = material_by_class[texture_class]
        pixels = texture_pattern(
            texture_class, texture_size, material["baseColor"], effective_seed
        )
        png = make_png(texture_size, texture_size, pixels)
        source_name = f"{texture_class}.png"
        source_path = texture_dir / source_name
        source_path.write_bytes(png)
        assets.append(
            {
                "id": f"mat_{texture_class}",
                "kind": "texture",
                "name": f"mat_{texture_class}",
                "source": f"source/textures/{source_name}",
                "sourceHash": hash128_hex(png),
                "width": texture_size,
                "height": texture_size,
                "bytes": len(png),
                "materialClass": texture_class,
            }
        )

    archetypes = [name for name in ARCHETYPES if name in brief["prop_counts"]]
    weights = [int(brief["prop_counts"][name]) for name in archetypes]
    mesh_assets = []
    for index in range(mesh_count):
        rng = Rng(derive_seed(effective_seed, "mesh", index))
        archetype = archetypes[rng.weighted_index(weights)]
        candidates = [
            cls for cls in ARCHETYPE_CLASSES[archetype] if cls in material_by_class
        ]
        if not candidates:
            candidates = classes
        texture_class = rng.choice(candidates)
        material = material_by_class[texture_class]
        mesh = build_archetype(archetype, rng)
        mesh_min, mesh_max = mesh.bounds()
        if mesh.triangle_count() > budgets["max_triangles"]:
            raise ContentgenError(
                "asset.budget_triangles",
                f"generated {archetype} has {mesh.triangle_count()} triangles above {budgets['max_triangles']}",
                "triangles",
            )
        if len(mesh.positions) > budgets["max_vertices"]:
            raise ContentgenError(
                "asset.budget_vertices",
                f"generated {archetype} has {len(mesh.positions)} vertices above {budgets['max_vertices']}",
                "vertices",
            )
        name = f"prop_{index:03d}"
        gltf, binary = build_gltf(
            name,
            mesh,
            texture_class,
            material["baseColor"],
            material["metallic"],
            material["roughness"],
            material["doubleSided"],
        )
        gltf_path = mesh_dir / f"{name}.gltf"
        bin_path = mesh_dir / f"{name}.bin"
        gltf_path.write_text(
            json.dumps(gltf, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
            newline="\n",
        )
        bin_path.write_bytes(binary)
        source_hash = hash128_hex(gltf_path.read_bytes() + b"\0" + binary)
        asset = {
            "id": name,
            "kind": "mesh",
            "name": name,
            "source": f"source/meshes/{name}.gltf",
            "sourceHash": source_hash,
            "vertexCount": len(mesh.positions),
            "triangleCount": mesh.triangle_count(),
            "bounds": {"min": [q(v) for v in mesh_min], "max": [q(v) for v in mesh_max]},
            "materialClass": texture_class,
            "archetype": archetype,
            "shape": ARCHETYPE_SHAPE[archetype],
        }
        assets.append(asset)
        mesh_assets.append(asset)

    grid_cells = int(
        math.floor(
            float(brief["dimensions"]["world_size_m"])
            / float(brief["dimensions"]["cell_size_m"])
        )
    )
    world_name = brief["name"]
    placement_count = brief.get("placement_count")
    if placement_count is None:
        placement_count = mesh_count
    placements = []
    for index in range(int(placement_count)):
        rng = Rng(derive_seed(effective_seed, "placement", index))
        mesh_asset = mesh_assets[rng.int_range(0, len(mesh_assets) - 1)]
        cell_x = rng.int_range(0, grid_cells - 1)
        cell_z = rng.int_range(0, grid_cells - 1)
        cell_size = float(brief["dimensions"]["cell_size_m"])
        origin_x = float(brief["dimensions"].get("origin_x", 0.0))
        origin_z = float(brief["dimensions"].get("origin_z", 0.0))
        position = (
            q(origin_x + (cell_x + rng.uniform(0.12, 0.88)) * cell_size),
            0.0,
            q(origin_z + (cell_z + rng.uniform(0.12, 0.88)) * cell_size),
        )
        yaw = rng.uniform(0.0, 2.0 * math.pi)
        scale = rng.uniform(0.8, 1.25)
        local_min = mesh_asset["bounds"]["min"]
        local_max = mesh_asset["bounds"]["max"]
        center = (
            (local_min[0] + local_max[0]) * 0.5,
            (local_min[1] + local_max[1]) * 0.5,
            (local_min[2] + local_max[2]) * 0.5,
        )
        half = (
            (local_max[0] - local_min[0]) * 0.5,
            (local_max[1] - local_min[1]) * 0.5,
            (local_max[2] - local_min[2]) * 0.5,
        )
        cosine, sine = math.cos(yaw), math.sin(yaw)
        rotated_center = (
            center[0] * cosine + center[2] * sine,
            center[1],
            -center[0] * sine + center[2] * cosine,
        )
        extent = (
            abs(cosine) * half[0] * scale + abs(sine) * half[2] * scale,
            half[1] * scale,
            abs(sine) * half[0] * scale + abs(cosine) * half[2] * scale,
        )
        center_world = (
            position[0] + rotated_center[0] * scale,
            position[1] + rotated_center[1] * scale,
            position[2] + rotated_center[2] * scale,
        )
        bounds_min = [q(center_world[axis] - extent[axis]) for axis in range(3)]
        bounds_max = [q(center_world[axis] + extent[axis]) for axis in range(3)]
        actor_name = f"{world_name}_{index:03d}"
        guid = make_actor_guid(world_name, actor_name, (cell_x, cell_z))
        placements.append(
            {
                "id": f"actor_{index:03d}",
                "name": actor_name,
                "guid": guid,
                "meshId": mesh_asset["id"],
                "materialClass": mesh_asset["materialClass"],
                "materialId": material_by_class[mesh_asset["materialClass"]]["id"],
                "cell": [cell_x, cell_z],
                "position": list(position),
                "rotationY": q(yaw),
                "scale": q(scale),
                "bounds": {"min": bounds_min, "max": bounds_max},
                "layer": "Default",
                "classId": 0,
            }
        )

    assets.sort(key=lambda entry: (0 if entry["kind"] == "texture" else 1, entry["id"]))
    bundle = {
        "format": BUNDLE_FORMAT,
        "version": BUNDLE_VERSION,
        "name": world_name,
        "seed": effective_seed,
        "briefHash": hash128_hex(canonical_bytes(brief)),
        "brief": brief,
        "budgets": budgets,
        "counts": {
            "assets": len(assets),
            "meshes": mesh_count,
            "textures": len(classes),
            "placements": len(placements),
        },
        "grid": {"cells": grid_cells, "cell_size_m": q(brief["dimensions"]["cell_size_m"])},
        "materials": materials,
        "assets": assets,
        "placements": placements,
        "world": {
            "name": world_name,
            "manifest": "scene.whaleworld",
            "cell_size_m": q(brief["dimensions"]["cell_size_m"]),
            "cells": grid_cells,
            "min_y": -64.0,
            "max_y": 256.0,
        },
    }
    bundle["bundleHash"] = bundle_hash(bundle)

    project_assets = []
    for asset in assets:
        entry = {
            "name": asset["id"],
            "type": asset["kind"],
            "source": asset["source"],
        }
        if asset["kind"] == "texture":
            entry.update({"format": "rgba8", "srgb": True, "mips": 0})
        else:
            entry.update({"meshlets": True})
        project_assets.append(entry)
    project = {
        "package": f"contentgen-{world_name}",
        "platform": "any",
        "profile": "default",
        "assets": project_assets,
    }
    write_json(out / "project.json", project)
    write_json(
        out / "materials.json",
        {
            "format": MATERIALS_FORMAT,
            "version": MATERIALS_VERSION,
            "materials": materials,
        },
    )
    write_json(out / "contentgen.json", bundle)
    (out / "scene.whaleworld").write_text(
        world_manifest(bundle), encoding="utf-8", newline="\n"
    )
    return bundle


def world_manifest(bundle: dict) -> str:
    world = bundle["world"]
    lines = [
        "whale-world 1",
        f"name\t{world['name']}",
        f"cell_size\t{format_f32(world['cell_size_m'])}",
        f"grid\t{int(world['cells'])}\t{int(world['cells'])}",
        "origin\t0.0\t0.0",
        f"vertical\t{format_f32(world['min_y'])}\t{format_f32(world['max_y'])}",
        "layer\tDefault\t0\t1\t1\t1",
    ]
    mesh_by_id = {
        asset["id"]: asset for asset in bundle["assets"] if asset["kind"] == "mesh"
    }
    for placement in bundle["placements"]:
        mesh = mesh_by_id[placement["meshId"]]
        bounds = placement["bounds"]
        fields = [
            "actor",
            placement["guid"],
            str(placement["cell"][0]),
            str(placement["cell"][1]),
            format_f32(bounds["min"][0]),
            format_f32(bounds["min"][1]),
            format_f32(bounds["min"][2]),
            format_f32(bounds["max"][0]),
            format_f32(bounds["max"][1]),
            format_f32(bounds["max"][2]),
            str(placement["classId"]),
            placement["layer"],
            placement["name"],
            f"meshes/{mesh['id']}.kmesh",
            placement["materialId"],
        ]
        lines.append("\t".join(fields))
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------------------
# Validation
# ---------------------------------------------------------------------------


def diag(code: str, message: str, asset=None, field=None, path=None) -> dict:
    entry = {"code": code, "message": message}
    if asset is not None:
        entry["asset"] = asset
    if field is not None:
        entry["field"] = field
    if path is not None:
        entry["path"] = str(path)
    return entry


def read_png_size(path: Path) -> tuple[int, int, int, int]:
    data = path.read_bytes()
    if len(data) < 33 or data[0:8] != b"\x89PNG\r\n\x1a\n":
        raise ContentgenError("texture.png", f"{path} is not a PNG", str(path))
    if data[12:16] != b"IHDR":
        raise ContentgenError("texture.png", f"{path} has no IHDR chunk", str(path))
    width, height = struct.unpack(">II", data[16:24])
    bit_depth, color_type = data[24], data[25]
    if bit_depth != 8 or color_type != 6:
        raise ContentgenError(
            "texture.png", f"{path} must be 8-bit RGBA", str(path)
        )
    return width, height, bit_depth, color_type


def read_accessor_values(
    binary: bytes, accessor: dict, views: list[dict], components: int, component_size: int, fmt: str
):
    view = views[accessor["bufferView"]]
    count = int(accessor["count"])
    stride = int(view.get("byteStride", components * component_size))
    base = int(view.get("byteOffset", 0)) + int(accessor.get("byteOffset", 0))
    values = []
    for index in range(count):
        offset = base + index * stride
        end = offset + components * component_size
        if end > len(binary):
            raise ContentgenError(
                "asset.geometry", "accessor reads past the buffer", "glTF.accessor"
            )
        values.append(struct.unpack_from("<" + fmt * components, binary, offset))
    return values


def validate_mesh_asset(bundle: dict, asset: dict, out: Path, errors: list[dict]):
    budgets = bundle["budgets"]
    asset_id = asset.get("id", "<unknown>")
    if not isinstance(asset.get("vertexCount"), int) or asset.get("vertexCount", 0) <= 0:
        errors.append(diag("asset.vertices", "vertexCount must be positive", asset_id, "vertexCount"))
        return
    if not isinstance(asset.get("triangleCount"), int) or asset.get("triangleCount", 0) <= 0:
        errors.append(diag("asset.triangles", "triangleCount must be positive", asset_id, "triangleCount"))
        return
    if asset["vertexCount"] > budgets["max_vertices"]:
        errors.append(
            diag(
                "asset.budget_vertices",
                f"{asset['vertexCount']} vertices above budget {budgets['max_vertices']}",
                asset_id,
                "vertexCount",
            )
        )
    if asset["triangleCount"] > budgets["max_triangles"]:
        errors.append(
            diag(
                "asset.budget_triangles",
                f"{asset['triangleCount']} triangles above budget {budgets['max_triangles']}",
                asset_id,
                "triangleCount",
            )
        )
    bounds = asset.get("bounds")
    if not isinstance(bounds, dict):
        errors.append(diag("bounds.invalid", "bounds must be an object", asset_id, "bounds"))
        return
    minimum, maximum = bounds.get("min"), bounds.get("max")
    if not (
        isinstance(minimum, list)
        and isinstance(maximum, list)
        and len(minimum) == 3
        and len(maximum) == 3
        and all(is_finite_number(value) for value in minimum + maximum)
    ):
        errors.append(diag("bounds.invalid", "bounds must be finite 3-vectors", asset_id, "bounds"))
        return
    for axis in range(3):
        if minimum[axis] > maximum[axis]:
            errors.append(
                diag("bounds.inverted", "bounds min is greater than max", asset_id, f"bounds.min[{axis}]")
            )
        if maximum[axis] - minimum[axis] <= 0.0:
            errors.append(
                diag("bounds.zero_extent", "bounds has a zero extent", asset_id, f"bounds.{axis}")
            )

    try:
        source = safe_source_path(out, asset.get("source", ""))
    except ContentgenError as error:
        errors.append(diag(error.code, error.message, asset_id, error.field))
        return
    if not source.is_file():
        errors.append(diag("asset.source_missing", f"missing {source}", asset_id, "source", source))
        return
    try:
        gltf = json.loads(source.read_text(encoding="utf-8"))
        buffers = gltf.get("buffers", [])
        views = gltf.get("bufferViews", [])
        accessors = gltf.get("accessors", [])
        meshes = gltf.get("meshes", [])
        nodes = gltf.get("nodes", [])
        if len(buffers) != 1 or not isinstance(buffers[0].get("uri"), str):
            raise ContentgenError("asset.geometry", "mesh glTF needs one external buffer", "buffers")
        bin_path = source.parent / buffers[0]["uri"]
        try:
            bin_path.resolve().relative_to(out.resolve())
        except ValueError:
            raise ContentgenError("asset.path", "glTF buffer escapes the bundle", "buffers")
        binary = bin_path.read_bytes()
        if len(binary) != int(buffers[0].get("byteLength", -1)):
            raise ContentgenError("asset.geometry", "buffer byteLength mismatch", "buffers[0].byteLength")
        actual_hash = hash128_hex(source.read_bytes() + b"\0" + binary)
        if asset.get("sourceHash") != actual_hash:
            raise ContentgenError(
                "asset.hash", "sourceHash does not cover the glTF and its buffer", "sourceHash"
            )
        if not meshes or not nodes:
            raise ContentgenError("asset.geometry", "glTF has no mesh or node", "meshes")
        primitive = meshes[0]["primitives"][0]
        if primitive.get("mode", 4) != 4:
            raise ContentgenError("asset.geometry", "only triangle primitives are supported", "primitive.mode")
        attributes = primitive.get("attributes", {})
        if "POSITION" not in attributes:
            raise ContentgenError("asset.geometry", "primitive has no POSITION", "primitive.attributes")
        position_accessor = accessors[attributes["POSITION"]]
        if position_accessor.get("componentType") != 5126 or position_accessor.get("type") != "VEC3":
            raise ContentgenError("asset.geometry", "POSITION must be float VEC3", "POSITION")
        positions = read_accessor_values(binary, position_accessor, views, 3, 4, "f")
        if len(positions) != asset["vertexCount"]:
            raise ContentgenError(
                "asset.vertices",
                f"glTF has {len(positions)} vertices but the bundle records {asset['vertexCount']}",
                "vertexCount",
            )
        actual_min = [min(point[axis] for point in positions) for axis in range(3)]
        actual_max = [max(point[axis] for point in positions) for axis in range(3)]
        for axis in range(3):
            if not math.isfinite(actual_min[axis]) or not math.isfinite(actual_max[axis]):
                raise ContentgenError("asset.geometry", "POSITION contains a non-finite value", "POSITION")
            if abs(actual_min[axis] - minimum[axis]) > 1.0e-4 or abs(actual_max[axis] - maximum[axis]) > 1.0e-4:
                raise ContentgenError(
                    "asset.bounds",
                    f"bounds[{axis}] does not match the glTF positions",
                    f"bounds.{axis}",
                )
        if "indices" in primitive:
            index_accessor = accessors[primitive["indices"]]
            component = index_accessor.get("componentType")
            if component == 5123:
                indices = read_accessor_values(binary, index_accessor, views, 1, 2, "H")
            elif component == 5125:
                indices = read_accessor_values(binary, index_accessor, views, 1, 4, "I")
            else:
                raise ContentgenError("asset.geometry", "unsupported index component type", "indices")
            indices = [value[0] for value in indices]
            if len(indices) % 3 != 0:
                raise ContentgenError("asset.geometry", "index count is not a multiple of three", "indices")
            if any(index >= len(positions) for index in indices):
                raise ContentgenError("asset.geometry", "index is out of range", "indices")
            if len(indices) // 3 != asset["triangleCount"]:
                raise ContentgenError(
                    "asset.triangles",
                    f"glTF has {len(indices) // 3} triangles but the bundle records {asset['triangleCount']}",
                    "triangleCount",
                )
        else:
            raise ContentgenError("asset.geometry", "primitive has no index accessor", "indices")
        if "NORMAL" in attributes:
            normal_accessor = accessors[attributes["NORMAL"]]
            normals = read_accessor_values(binary, normal_accessor, views, 3, 4, "f")
            if len(normals) != len(positions):
                raise ContentgenError("asset.geometry", "normal count differs from vertex count", "NORMAL")
            if any(not all(math.isfinite(value) for value in normal) for normal in normals):
                raise ContentgenError("asset.geometry", "NORMAL contains a non-finite value", "NORMAL")
        if "TEXCOORD_0" in attributes:
            uv_accessor = accessors[attributes["TEXCOORD_0"]]
            uvs = read_accessor_values(binary, uv_accessor, views, 2, 4, "f")
            if len(uvs) != len(positions):
                raise ContentgenError("asset.geometry", "UV count differs from vertex count", "TEXCOORD_0")
    except ContentgenError as error:
        errors.append(diag(error.code, error.message, asset_id, error.field))
    except (KeyError, IndexError, TypeError, struct.error) as error:
        errors.append(
            diag("asset.geometry", f"malformed glTF: {error}", asset_id, "glTF")
        )


def validate_texture_asset(bundle: dict, asset: dict, out: Path, errors: list[dict]):
    budgets = bundle["budgets"]
    asset_id = asset.get("id", "<unknown>")
    width = asset.get("width")
    height = asset.get("height")
    size_bytes = asset.get("bytes")
    if not isinstance(width, int) or not isinstance(height, int) or width <= 0 or height <= 0:
        errors.append(diag("texture.dimensions", "texture dimensions must be positive", asset_id, "width"))
        return
    if width > budgets["max_texture_dimension"] or height > budgets["max_texture_dimension"]:
        errors.append(
            diag(
                "texture.oversized",
                f"texture {width}x{height} above max_texture_dimension {budgets['max_texture_dimension']}",
                asset_id,
                "width",
            )
        )
    if isinstance(size_bytes, int) and size_bytes > budgets["max_texture_bytes"]:
        errors.append(
            diag(
                "texture.oversized",
                f"texture is {size_bytes} bytes above max_texture_bytes {budgets['max_texture_bytes']}",
                asset_id,
                "bytes",
            )
        )
    try:
        source = safe_source_path(out, asset.get("source", ""))
    except ContentgenError as error:
        errors.append(diag(error.code, error.message, asset_id, error.field))
        return
    if not source.is_file():
        errors.append(diag("texture.missing", f"missing {source}", asset_id, "source", source))
        return
    try:
        png_bytes = source.read_bytes()
        if asset.get("sourceHash") != hash128_hex(png_bytes):
            errors.append(diag("texture.hash", "sourceHash does not cover the PNG", asset_id, "sourceHash"))
        actual_width, actual_height, _, _ = read_png_size(source)
        if actual_width != width or actual_height != height:
            errors.append(
                diag(
                    "texture.dimensions",
                    f"PNG is {actual_width}x{actual_height}, bundle records {width}x{height}",
                    asset_id,
                    "width",
                )
            )
        if actual_width > budgets["max_texture_dimension"] or actual_height > budgets["max_texture_dimension"]:
            errors.append(
                diag("texture.oversized", "PNG exceeds max_texture_dimension", asset_id, "width")
            )
        if source.stat().st_size > budgets["max_texture_bytes"]:
            errors.append(
                diag("texture.oversized", "PNG exceeds max_texture_bytes", asset_id, "bytes")
            )
    except ContentgenError as error:
        errors.append(diag(error.code, error.message, asset_id, error.field, source))


def validate_project(bundle: dict, out: Path, errors: list[dict]):
    path = out / "project.json"
    if not path.is_file():
        errors.append(diag("cook.project_missing", "project.json is missing", None, "project", path))
        return
    try:
        project = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        errors.append(diag("cook.project_json", f"invalid project.json: {error}", None, "project", path))
        return
    assets = {
        asset.get("id"): asset
        for asset in bundle.get("assets", [])
        if isinstance(asset, dict) and isinstance(asset.get("id"), str)
    }
    entries = project.get("assets")
    if not isinstance(entries, list):
        errors.append(diag("cook.project_assets", "project.assets must be an array", None, "assets", path))
        return
    if len(entries) != len(assets):
        errors.append(
            diag(
                "cook.project_count",
                f"project lists {len(entries)} assets, bundle lists {len(assets)}",
                None,
                "assets",
                path,
            )
        )
    for entry in entries:
        name = entry.get("name")
        if name not in assets:
            errors.append(diag("cook.project_asset", f"unknown project asset {name!r}", name, "name", path))
            continue
        asset = assets[name]
        if entry.get("type") != asset["kind"]:
            errors.append(diag("cook.project_type", "project type differs from bundle", name, "type", path))
        if entry.get("source") != asset["source"]:
            errors.append(diag("cook.project_source", "project source differs from bundle", name, "source", path))


def validate_materials(bundle: dict, out: Path, errors: list[dict]):
    path = out / "materials.json"
    if not path.is_file():
        errors.append(diag("material.file_missing", "materials.json is missing", None, "materials", path))
        return
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        errors.append(diag("material.file_json", f"invalid materials.json: {error}", None, "materials", path))
        return
    if data.get("format") != MATERIALS_FORMAT or data.get("version") != MATERIALS_VERSION:
        errors.append(diag("material.file_format", "materials.json format/version mismatch", None, "materials", path))
    if canonical_bytes(data.get("materials")) != canonical_bytes(bundle.get("materials")):
        errors.append(diag("material.file_table", "materials.json differs from the bundle", None, "materials", path))


def validate_world(bundle: dict, out: Path, errors: list[dict]):
    world = bundle.get("world")
    if not isinstance(world, dict):
        errors.append(diag("world.missing", "bundle has no world object", None, "world"))
        return
    path = out / str(world.get("manifest", "scene.whaleworld"))
    if not path.is_file():
        errors.append(diag("world.missing", f"missing {path}", None, "world", path))
        return
    lines = path.read_text(encoding="utf-8").splitlines()
    if not lines or lines[0] != "whale-world 1":
        errors.append(diag("world.format", "unsupported world manifest header", None, None, path))
        return
    fields = {}
    actors = []
    for line in lines[1:]:
        if not line:
            continue
        parts = line.split("\t")
        if parts[0] == "actor":
            actors.append(parts)
        elif len(parts) >= 2:
            fields[parts[0]] = parts[1:]
    try:
        expected_cells = int(world.get("cells"))
    except (TypeError, ValueError):
        errors.append(diag("world.grid", "world cells must be an integer", None, "world.cells", path))
        return
    if fields.get("grid") is None or fields["grid"][:2] != [str(expected_cells), str(expected_cells)]:
        errors.append(diag("world.grid", "world grid does not match the bundle", None, "grid", path))
    if len(actors) != len(bundle["placements"]):
        errors.append(
            diag(
                "world.count",
                f"world has {len(actors)} actors, bundle has {len(bundle['placements'])}",
                None,
                "actors",
                path,
            )
        )
    placements = {placement["name"]: placement for placement in bundle["placements"]}
    seen_guids = set()
    seen_names = set()
    mesh_ids = {asset["id"] for asset in bundle["assets"] if asset["kind"] == "mesh"}
    for actor in actors:
        if len(actor) < 15:
            errors.append(diag("world.field", "actor record is truncated", None, "actor", path))
            continue
        guid, cell_x, cell_z = actor[1], actor[2], actor[3]
        name = actor[12]
        mesh = actor[13]
        if guid in seen_guids:
            errors.append(diag("id.duplicate", f"duplicate actor GUID {guid}", name, "guid", path))
        seen_guids.add(guid)
        if name in seen_names:
            errors.append(diag("id.duplicate", f"duplicate actor name {name}", name, "name", path))
        seen_names.add(name)
        placement = placements.get(name)
        if placement is None:
            errors.append(diag("world.actor", f"unknown actor {name!r}", name, "name", path))
            continue
        if guid != placement["guid"]:
            errors.append(diag("world.guid", "actor GUID differs from the bundle", name, "guid", path))
        if [cell_x, cell_z] != [str(placement["cell"][0]), str(placement["cell"][1])]:
            errors.append(diag("world.cell", "actor cell differs from the bundle", name, "cell", path))
        expected_mesh = f"meshes/{placement['meshId']}.kmesh"
        if mesh != expected_mesh:
            errors.append(diag("world.mesh", f"actor mesh {mesh!r} != {expected_mesh!r}", name, "mesh", path))
        if placement["meshId"] not in mesh_ids:
            errors.append(diag("world.mesh", "actor references an unknown mesh", name, "mesh", path))
        try:
            numbers = [float(value) for value in actor[4:10]]
        except ValueError:
            errors.append(diag("world.bounds", "actor bounds are not numeric", name, "bounds", path))
            continue
        if not all(math.isfinite(value) for value in numbers):
            errors.append(diag("bounds.nonfinite", "actor bounds contain NaN or infinity", name, "bounds", path))
            continue
        for axis in range(3):
            if numbers[axis] > numbers[axis + 3]:
                errors.append(diag("bounds.inverted", "world bounds are inverted", name, f"bounds.min[{axis}]", path))
            if numbers[axis + 3] - numbers[axis] <= 0.0:
                errors.append(diag("bounds.zero_extent", "world bounds have a zero extent", name, f"bounds.{axis}", path))


def validate_bundle(out: Path, count: int | None = None) -> dict:
    out = Path(out)
    errors: list[dict] = []
    bundle_path = out / "contentgen.json"
    if not bundle_path.is_file():
        errors.append(diag("bundle.missing", f"missing {bundle_path}", None, None, bundle_path))
        return {
            "ok": False,
            "assets": 0,
            "meshes": 0,
            "textures": 0,
            "placements": 0,
            "errors": len(errors),
            "diagnostics": errors,
        }
    try:
        bundle = json.loads(bundle_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as error:
        errors.append(diag("bundle.json", f"invalid contentgen.json: {error}", None, None, bundle_path))
        return {
            "ok": False,
            "assets": 0,
            "meshes": 0,
            "textures": 0,
            "placements": 0,
            "errors": len(errors),
            "diagnostics": errors,
        }

    if bundle.get("format") != BUNDLE_FORMAT:
        errors.append(diag("bundle.format", f"expected {BUNDLE_FORMAT!r}", None, "format"))
    if bundle.get("version") != BUNDLE_VERSION:
        errors.append(diag("bundle.version", f"expected version {BUNDLE_VERSION}", None, "version"))
    embedded_brief = bundle.get("brief")
    if isinstance(embedded_brief, dict):
        for error in brief_errors(embedded_brief):
            error.setdefault("path", str(bundle_path))
            errors.append(error)
    else:
        errors.append(diag("bundle.brief", "bundle has no brief", None, "brief"))

    stored_hash = bundle.get("bundleHash")
    if stored_hash != bundle_hash(bundle):
        errors.append(diag("bundle.hash", "bundleHash does not match the bundle", None, "bundleHash"))
    if isinstance(embedded_brief, dict):
        expected_brief_hash = hash128_hex(canonical_bytes(embedded_brief))
        if bundle.get("briefHash") != expected_brief_hash:
            errors.append(diag("brief.hash", "briefHash does not match the embedded brief", None, "briefHash"))

    stored_budgets = bundle.get("budgets")
    budgets = dict(DEFAULT_BUDGETS)
    if not isinstance(stored_budgets, dict):
        errors.append(diag("bundle.budgets", "budgets must be an object", None, "budgets"))
    else:
        for key, value in stored_budgets.items():
            if key not in DEFAULT_BUDGETS or not isinstance(value, int) or value <= 0:
                errors.append(diag("bundle.budget", f"invalid budget {key}", None, "budgets"))
            else:
                budgets[key] = value

    assets = bundle.get("assets")
    if not isinstance(assets, list) or not assets:
        errors.append(diag("bundle.assets", "assets must be a non-empty array", None, "assets"))
        assets = []
    if len(assets) > budgets.get("max_assets", DEFAULT_BUDGETS["max_assets"]):
        errors.append(diag("bundle.count", "asset count above max_assets", None, "assets"))

    ids: dict[str, str] = {}
    folded: dict[str, str] = {}
    mesh_assets = []
    texture_assets = []
    for asset in assets:
        if not isinstance(asset, dict):
            errors.append(diag("asset.object", "asset entry must be an object", None, "assets"))
            continue
        asset_id = asset.get("id")
        label = asset_id if isinstance(asset_id, str) else "<unknown>"
        if not is_safe_name(asset_id):
            errors.append(
                diag("asset.name", "asset id must match [A-Za-z0-9._-]{1,96} and must not contain '..'", label, "id")
            )
        else:
            if asset_id in ids:
                errors.append(diag("id.duplicate", f"duplicate asset id {asset_id!r}", asset_id, "id"))
            ids[asset_id] = asset_id
            folded_id = asset_id.casefold()
            if folded_id in folded and folded[folded_id] != asset_id:
                errors.append(
                    diag(
                        "id.duplicate",
                        f"asset ids {folded[folded_id]!r} and {asset_id!r} collide on case-insensitive filesystems",
                        asset_id,
                        "id",
                    )
                )
            folded[folded_id] = asset_id
        kind = asset.get("kind")
        if kind == "mesh":
            mesh_assets.append(asset)
            validate_mesh_asset(bundle, asset, out, errors)
        elif kind == "texture":
            texture_assets.append(asset)
            validate_texture_asset(bundle, asset, out, errors)
        else:
            errors.append(diag("asset.kind", f"unsupported asset kind {kind!r}", label, "kind"))

    materials = bundle.get("materials")
    known_classes = set()
    known_textures = {asset.get("id") for asset in texture_assets}
    if not isinstance(materials, list) or not materials:
        errors.append(diag("material.missing", "materials must be a non-empty array", None, "materials"))
        materials = []
    material_ids = set()
    for material in materials:
        if not isinstance(material, dict):
            errors.append(diag("material.object", "material must be an object", None, "materials"))
            continue
        material_id = material.get("id")
        label = material_id if isinstance(material_id, str) else "<unknown>"
        if not is_safe_name(material_id):
            errors.append(diag("material.name", "material id must be a safe name", label, "id"))
        if material_id in material_ids:
            errors.append(diag("id.duplicate", f"duplicate material id {material_id!r}", label, "id"))
        material_ids.add(material_id)
        texture_class = material.get("class")
        if texture_class not in SUPPORTED_CLASSES:
            errors.append(
                diag(
                    "material.class",
                    f"unsupported material class {texture_class!r}",
                    label,
                    "class",
                )
            )
        else:
            known_classes.add(texture_class)
        if material.get("textureId") not in known_textures:
            errors.append(diag("material.reference", "material references a missing texture", label, "textureId"))
        color = material.get("baseColor")
        if not (
            isinstance(color, list)
            and len(color) == 4
            and all(is_finite_number(value) and 0.0 <= float(value) <= 1.0 for value in color)
        ):
            errors.append(diag("material.color", "baseColor must be four values in 0..1", label, "baseColor"))
        for key in ("metallic", "roughness"):
            value = material.get(key)
            if not is_finite_number(value) or not 0.0 <= float(value) <= 1.0:
                errors.append(diag("material.range", f"{key} must be in 0..1", label, key))

    for asset in mesh_assets:
        if asset.get("materialClass") not in known_classes:
            errors.append(
                diag(
                    "material.class",
                    "mesh uses an unknown material class",
                    asset.get("id"),
                    "materialClass",
                )
            )
        if asset.get("archetype") not in ARCHETYPES:
            errors.append(
                diag("asset.archetype", "mesh records an unknown archetype", asset.get("id"), "archetype")
            )
    for asset in texture_assets:
        if asset.get("materialClass") not in SUPPORTED_CLASSES:
            errors.append(
                diag(
                    "material.class",
                    "texture records an unsupported material class",
                    asset.get("id"),
                    "materialClass",
                )
            )

    if count is not None and len(assets) != count:
        errors.append(
            diag(
                "bundle.count",
                f"bundle has {len(assets)} assets, expected {count}",
                None,
                "assets",
            )
        )

    placements = bundle.get("placements")
    if not isinstance(placements, list):
        errors.append(diag("actor.placements", "placements must be an array", None, "placements"))
        placements = []
    mesh_ids = {asset.get("id") for asset in mesh_assets}
    try:
        grid_cells = int(bundle.get("world", {}).get("cells", 0) or 0)
    except (TypeError, ValueError):
        errors.append(diag("world.grid", "world cells must be an integer", None, "world.cells"))
        grid_cells = 0
    seen_actors = set()
    seen_guids = set()
    for placement in placements:
        if not isinstance(placement, dict):
            errors.append(diag("actor.object", "placement must be an object", None, "placements"))
            continue
        actor_id = placement.get("id")
        name = placement.get("name")
        label = actor_id if isinstance(actor_id, str) else "<unknown>"
        for value, field in ((actor_id, "id"), (name, "name")):
            if not is_safe_name(value):
                errors.append(
                    diag("actor.name", f"{field} must match [A-Za-z0-9._-]{{1,96}} and must not contain '..'", label, field)
                )
        if isinstance(actor_id, str):
            if actor_id in seen_actors:
                errors.append(diag("id.duplicate", f"duplicate actor id {actor_id!r}", actor_id, "id"))
            seen_actors.add(actor_id)
        guid = placement.get("guid")
        if not isinstance(guid, str) or len(guid) != 32 or any(c not in "0123456789abcdef" for c in guid):
            errors.append(diag("actor.guid", "guid must be 32 lowercase hex characters", label, "guid"))
        else:
            if guid in seen_guids:
                errors.append(diag("id.duplicate", f"duplicate actor GUID {guid}", label, "guid"))
            seen_guids.add(guid)
        if placement.get("meshId") not in mesh_ids:
            errors.append(diag("actor.mesh", "placement references a missing mesh", label, "meshId"))
        if placement.get("materialClass") not in known_classes:
            errors.append(diag("material.class", "placement uses an unknown material class", label, "materialClass"))
        cell = placement.get("cell")
        if not (
            isinstance(cell, list)
            and len(cell) == 2
            and all(isinstance(value, int) and not isinstance(value, bool) for value in cell)
        ):
            errors.append(diag("actor.cell", "cell must be two integers", label, "cell"))
        elif grid_cells and not (0 <= cell[0] < grid_cells and 0 <= cell[1] < grid_cells):
            errors.append(diag("actor.cell", "cell is outside the world grid", label, "cell"))
        if (
            is_safe_name(name)
            and isinstance(cell, list)
            and len(cell) == 2
            and all(isinstance(value, int) and not isinstance(value, bool) for value in cell)
            and isinstance(guid, str)
            and len(guid) == 32
        ):
            expected_guid = make_actor_guid(bundle.get("name", ""), name, (cell[0], cell[1]))
            if guid != expected_guid:
                errors.append(diag("actor.guid", "guid does not match the world/actor/cell tuple", label, "guid"))
        position = placement.get("position")
        if not (
            isinstance(position, list)
            and len(position) == 3
            and all(is_finite_number(value) for value in position)
        ):
            errors.append(diag("transform.nonfinite", "position must be three finite numbers", label, "position"))
        rotation = placement.get("rotationY")
        if not is_finite_number(rotation):
            errors.append(diag("transform.nonfinite", "rotationY must be finite", label, "rotationY"))
        scale = placement.get("scale")
        if not is_finite_number(scale):
            errors.append(diag("transform.nonfinite", "scale must be finite", label, "scale"))
        elif float(scale) <= 0.0:
            errors.append(diag("transform.scale", "scale must be positive", label, "scale"))
        bounds = placement.get("bounds")
        if not isinstance(bounds, dict):
            errors.append(diag("bounds.invalid", "placement bounds must be an object", label, "bounds"))
            continue
        minimum, maximum = bounds.get("min"), bounds.get("max")
        if not (
            isinstance(minimum, list)
            and isinstance(maximum, list)
            and len(minimum) == 3
            and len(maximum) == 3
            and all(is_finite_number(value) for value in minimum + maximum)
        ):
            errors.append(diag("bounds.nonfinite", "placement bounds must be finite", label, "bounds"))
            continue
        for axis in range(3):
            if minimum[axis] > maximum[axis]:
                errors.append(diag("bounds.inverted", "placement bounds are inverted", label, f"bounds.min[{axis}]"))
            if maximum[axis] - minimum[axis] <= 0.0:
                errors.append(diag("bounds.zero_extent", "placement bounds have a zero extent", label, f"bounds.{axis}"))

    validate_project(bundle, out, errors)
    validate_materials(bundle, out, errors)
    validate_world(bundle, out, errors)

    return {
        "ok": not errors,
        "assets": len(assets),
        "meshes": len(mesh_assets),
        "textures": len(texture_assets),
        "placements": len(placements),
        "seed": bundle.get("seed"),
        "bundleHash": bundle.get("bundleHash"),
        "errors": len(errors),
        "diagnostics": errors,
    }


# ---------------------------------------------------------------------------
# Cook gate
# ---------------------------------------------------------------------------


def find_binary(explicit: str | None, name: str, env_name: str) -> Path | None:
    if explicit:
        candidate = Path(explicit)
        if candidate.is_file():
            return candidate
        raise ContentgenError("cook.binary_missing", f"missing {candidate}", "cook-bin")
    from_env = os.environ.get(env_name)
    if from_env:
        candidate = Path(from_env)
        if candidate.is_file():
            return candidate
        raise ContentgenError("cook.binary_missing", f"missing {candidate}", "cook-bin")
    root = Path(__file__).resolve().parents[2]
    names = [name, name + ".exe"]
    for directory in (
        Path.cwd() / "build" / "windows-x64" / "bin",
        root / "build" / "windows-x64" / "bin",
    ):
        for suffix in names:
            candidate = directory / suffix
            if candidate.is_file():
                return candidate
    found = shutil.which(name)
    return Path(found) if found else None


def run_cook_gate(
    out: Path,
    cook_bin: Path | None,
    check_bin: Path | None,
    count: int,
) -> dict:
    out = Path(out)
    started = time.perf_counter()
    validation = validate_bundle(out, count=count)
    if not validation["ok"]:
        return {
            "ok": False,
            "stage": "validate",
            "validation": validation,
            "errors": validation["diagnostics"],
            "diagnostics": validation["diagnostics"],
        }
    if count is None:
        count = validation["assets"]
    if cook_bin is None or not cook_bin.is_file():
        return {
            "ok": False,
            "stage": "cook",
            "diagnostics": [diag("cook.binary_missing", "whale_cook was not found", None, "cook-bin")],
        }
    if check_bin is None or not check_bin.is_file():
        return {
            "ok": False,
            "stage": "cook",
            "diagnostics": [
                diag("cook.reader_missing", "whale_contentgen_check was not found", None, "check-bin")
            ],
        }

    cooked = out / "cooked"
    if cooked.exists():
        shutil.rmtree(cooked)
    repro = out / "cooked.repro"
    if repro.exists():
        shutil.rmtree(repro)

    cook_started = time.perf_counter()
    result = subprocess.run(
        [
            str(cook_bin),
            "--manifest",
            str(out / "project.json"),
            "--out",
            str(cooked),
            "--repro",
        ],
        text=True,
        capture_output=True,
    )
    cook_ms = (time.perf_counter() - cook_started) * 1000.0
    if result.returncode != 0:
        return {
            "ok": False,
            "stage": "cook",
            "cookReturnCode": result.returncode,
            "stdout": result.stdout,
            "stderr": result.stderr,
            "diagnostics": [
                diag(
                    "cook.failed",
                    (result.stderr or result.stdout or "whale_cook failed").strip(),
                    None,
                    "cook",
                )
            ],
        }
    manifest_hash = None
    output_hash = None
    for line in result.stdout.splitlines():
        if line.startswith("manifest hash:"):
            manifest_hash = line.split(":", 1)[1].strip()
        elif line.startswith("output hash:"):
            output_hash = line.split(":", 1)[1].strip()
    if "repro: deterministic" not in result.stdout:
        return {
            "ok": False,
            "stage": "cook",
            "stdout": result.stdout,
            "stderr": result.stderr,
            "diagnostics": [diag("cook.repro", "whale_cook did not report a deterministic repro", None, "cook")],
        }

    reader_started = time.perf_counter()
    reader = subprocess.run(
        [
            str(check_bin),
            "--cooked",
            str(cooked),
            "--world",
            str(out / "scene.whaleworld"),
            "--expect-assets",
            str(count),
            "--expect-actors",
            str(validation["placements"]),
            "--json",
        ],
        text=True,
        capture_output=True,
    )
    reader_ms = (time.perf_counter() - reader_started) * 1000.0
    reader_json = None
    if reader.stdout.strip():
        try:
            reader_json = json.loads(reader.stdout)
        except json.JSONDecodeError:
            reader_json = {"ok": False, "error": "reader returned invalid JSON"}
    if reader.returncode != 0 or not reader_json or not reader_json.get("ok"):
        return {
            "ok": False,
            "stage": "reader",
            "readerReturnCode": reader.returncode,
            "reader": reader_json,
            "stdout": reader.stdout,
            "stderr": reader.stderr,
            "diagnostics": [
                diag(
                    "cook.reader",
                    (reader.stderr or reader.stdout or "cooked reader failed").strip(),
                    None,
                    "reader",
                )
            ],
        }

    return {
        "ok": True,
        "stage": "complete",
        "assets": validation["assets"],
        "meshes": validation["meshes"],
        "textures": validation["textures"],
        "placements": validation["placements"],
        "seed": validation["seed"],
        "bundleHash": validation["bundleHash"],
        "manifestHash": manifest_hash,
        "outputHash": output_hash,
        "cookedDir": str(cooked),
        "reader": reader_json,
        "cookMs": round(cook_ms, 1),
        "readerMs": round(reader_ms, 1),
        "totalMs": round((time.perf_counter() - started) * 1000.0, 1),
    }


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def print_result(result: dict, as_json: bool):
    if as_json:
        print(json.dumps(result, indent=2, sort_keys=True))
        return
    if result.get("ok"):
        print(
            "ok: assets={assets} meshes={meshes} textures={textures} placements={placements}".format(
                **result
            )
        )
        for key in ("seed", "bundleHash", "manifestHash", "outputHash", "cookMs", "readerMs"):
            if result.get(key) is not None:
                print(f"{key}: {result[key]}")
        return
    for error in result.get("diagnostics", []):
        location = []
        if error.get("asset"):
            location.append(f"asset={error['asset']}")
        if error.get("field"):
            location.append(f"field={error['field']}")
        prefix = f"[{error.get('code', 'error')}]"
        if location:
            prefix += " " + " ".join(location)
        print(f"{prefix}: {error.get('message', '')}", file=sys.stderr)


def command_generate(args) -> dict:
    brief = read_json(Path(args.brief))
    out = Path(args.out)
    try:
        bundle = generate_bundle(brief, out, seed=args.seed, count=args.count)
    except ContentgenError as error:
        return {
            "ok": False,
            "diagnostics": [diag(error.code, error.message, None, error.field)],
        }
    validation = validate_bundle(out, count=args.count)
    validation["ok"] = not validation["diagnostics"]
    validation["bundleHash"] = bundle["bundleHash"]
    return validation


def command_validate(args) -> dict:
    result = validate_bundle(Path(args.out), count=args.count)
    if args.brief:
        try:
            source_brief = read_json(Path(args.brief))
        except ContentgenError as error:
            result["diagnostics"].append(diag(error.code, error.message, None, error.field))
            result["ok"] = False
            result["errors"] = len(result["diagnostics"])
            return result
        bundle_path = Path(args.out) / "contentgen.json"
        if bundle_path.is_file():
            try:
                bundle = json.loads(bundle_path.read_text(encoding="utf-8"))
                if bundle.get("briefHash") != hash128_hex(canonical_bytes(source_brief)):
                    result["diagnostics"].append(
                        diag("brief.mismatch", "bundle was generated from a different brief", None, "briefHash")
                    )
                    result["ok"] = False
                    result["errors"] = len(result["diagnostics"])
            except json.JSONDecodeError:
                pass
    return result


def command_cook(args) -> dict:
    out = Path(args.out)
    if not (out / "contentgen.json").is_file():
        if not args.brief:
            return {
                "ok": False,
                "diagnostics": [diag("bundle.missing", f"missing {out / 'contentgen.json'}", None, None)],
            }
        brief = read_json(Path(args.brief))
        try:
            generate_bundle(brief, out, seed=args.seed, count=args.count)
        except ContentgenError as error:
            return {"ok": False, "diagnostics": [diag(error.code, error.message, None, error.field)]}
    cook_bin = find_binary(args.cook_bin, "whale_cook", "WHALE_COOK")
    check_bin = find_binary(args.check_bin, "whale_contentgen_check", "WHALE_CONTENTGEN_CHECK")
    return run_cook_gate(out, cook_bin, check_bin, args.count)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="contentgen",
        description="Deterministic offline prop and scene generator for whale.",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    def common(subparser):
        subparser.add_argument("--brief", help="versioned contentgen brief (JSON)")
        subparser.add_argument("--seed", type=int, help="override the brief seed")
        subparser.add_argument("--out", required=True, help="generated bundle directory")
        subparser.add_argument("--count", type=int, help="total cooked asset count")
        subparser.add_argument("--json", action="store_true", help="print machine-readable JSON")

    generate = subparsers.add_parser("generate", help="generate a bundle from a brief")
    common(generate)
    generate.set_defaults(func=command_generate)

    validate = subparsers.add_parser("validate", help="validate an existing bundle")
    common(validate)
    validate.set_defaults(func=command_validate)

    cook = subparsers.add_parser("cook", help="validate, cook, and read the cooked products")
    common(cook)
    cook.add_argument("--cook-bin", help="path to whale_cook")
    cook.add_argument("--check-bin", help="path to whale_contentgen_check")
    cook.set_defaults(func=command_cook)
    return parser


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.command in ("generate", "cook") and not args.brief and not (
        Path(args.out) / "contentgen.json"
    ).is_file():
        parser.error("--brief is required when the bundle does not exist")
    try:
        result = args.func(args)
    except ContentgenError as error:
        result = {"ok": False, "diagnostics": [diag(error.code, error.message, None, error.field)]}
    except OSError as error:
        result = {"ok": False, "diagnostics": [diag("io.error", str(error), None, None)]}
    print_result(result, args.json)
    return 0 if result.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())

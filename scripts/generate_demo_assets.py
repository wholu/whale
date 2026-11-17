#!/usr/bin/env python3
"""Generate the self-authored M14 courtyard demo assets.

Everything written here is procedural: geometry, PNG textures, glTF/GLB
containers, layout and manifest. No file under resources/ is read or copied.
The output is deterministic (fixed seed 1407, no timestamps, sorted JSON):
running the script twice produces byte-identical files.

    python scripts/generate_demo_assets.py

Output (assets/demo/):
    courtyard.gltf/.bin    ground, four arched walls, stone trim, blue inlays
    column.gltf/.bin       one 5 m fluted-profile column (instanced 6x)
    crate.gltf/.bin        0.8 m painted crate (instanced 8x)
    sphere_metal.gltf/.bin 0.5 m-radius polished metal sphere (instanced 3x)
    sphere_stone.gltf/.bin 0.5 m-radius stone sphere (instanced 3x)
    statue.gltf/.bin       bronze figure on a stone plinth
    scene.json             placement, materials, lights, cameras, colliders
    manifest.json          SHA-256, byte size and triangle count per file
    stone_floor.png        512x512 sRGB
    brick_wall.png         512x512 sRGB
    dark_metal.png         256x256 sRGB
    accent_blue.png        256x256 sRGB

Style: warm limestone + terracotta brick + dark bronze with a cobalt accent.
Conventions: right-handed, Y-up, metres, +Z forward, ground at y = 0.
Every glTF is one mesh in one node with one primitive per material (32-bit
indices, POSITION/NORMAL/TEXCOORD_0/TANGENT), matching whale::asset::load_gltf.
"""

from __future__ import annotations

import hashlib
import json
import math
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "assets" / "demo"
SEED = 1407
GENERATOR = "whale M14 procedural demo asset generator"

# ---------------------------------------------------------------------------
# Small vector helpers (tuples of floats, no external dependencies).
# ---------------------------------------------------------------------------


def v_add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def v_sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def v_mul(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def v_dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def v_cross(a, b):
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def v_len(a):
    return math.sqrt(v_dot(a, a))


def v_norm(a):
    length = v_len(a)
    if length < 1.0e-12:
        return (0.0, 1.0, 0.0)
    return v_mul(a, 1.0 / length)


# ---------------------------------------------------------------------------
# Mesh construction.
# ---------------------------------------------------------------------------


class Part:
    """One material submesh with flat or smooth per-vertex attributes."""

    __slots__ = ("material", "pos", "nrm", "uv", "idx")

    def __init__(self, material: str):
        self.material = material
        self.pos: list[tuple[float, float, float]] = []
        self.nrm: list[tuple[float, float, float]] = []
        self.uv: list[tuple[float, float]] = []
        self.idx: list[int] = []

    def vert(self, position, normal, uv) -> int:
        self.pos.append(position)
        self.nrm.append(normal)
        self.uv.append(uv)
        return len(self.pos) - 1

    def quad(self, corners, normal, uvs) -> None:
        base = len(self.pos)
        for position, uv in zip(corners, uvs):
            self.vert(position, normal, uv)
        self.idx.extend((base, base + 1, base + 2, base, base + 2, base + 3))

    def tri(self, corners, normal, uvs) -> None:
        base = len(self.pos)
        for position, uv in zip(corners, uvs):
            self.vert(position, normal, uv)
        self.idx.extend((base, base + 1, base + 2))

    def append_transformed(self, other: "Part", yaw: float, translate) -> None:
        cos_y, sin_y = math.cos(yaw), math.sin(yaw)

        def rotate(point):
            x, y, z = point
            return (x * cos_y + z * sin_y, y, -x * sin_y + z * cos_y)

        offset = len(self.pos)
        for position, normal, uv in zip(other.pos, other.nrm, other.uv):
            rotated = rotate(position)
            self.pos.append((rotated[0] + translate[0],
                             rotated[1] + translate[1],
                             rotated[2] + translate[2]))
            self.nrm.append(rotate(normal))
            self.uv.append(uv)
        self.idx.extend(index + offset for index in other.idx)


UNIT_AXES = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))


def add_box(part: Part, center, size, uv_scale=(1.0, 1.0), axes=None) -> None:
    """Axis-aligned or oriented box; UVs are world-projections in metres."""
    ax, ay, az = axes if axes is not None else UNIT_AXES
    basis = (ax, ay, az)
    half = (size[0] * 0.5, size[1] * 0.5, size[2] * 0.5)
    for axis in range(3):
        for sign in (1.0, -1.0):
            normal = v_mul(basis[axis], sign)
            u_dir = basis[(axis + 1) % 3]
            v_dir = v_cross(normal, u_dir)
            hu = half[(axis + 1) % 3]
            hv = half[(axis + 2) % 3]
            h_axis = half[axis]
            base = v_add(center, v_mul(normal, h_axis))
            corners = []
            uvs = []
            for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                corner = v_add(base, v_add(v_mul(u_dir, su * hu), v_mul(v_dir, sv * hv)))
                corners.append(corner)
                uvs.append((v_dot(corner, u_dir) * uv_scale[0], v_dot(corner, v_dir) * uv_scale[1]))
            part.quad(corners, normal, uvs)


def add_lathe(part: Part, profile, segments, uv_scale=(1.0, 1.0), caps=True,
              smooth=True) -> None:
    """Revolve a bottom-to-top (radius, y) profile around the Y axis.

    The texture repeats every 1/uv_scale metres. Smooth normals average the
    neighbouring profile segments; caps use their own flat-normal vertices.
    """
    rings = []
    stride = segments + 1

    segment_normals = []
    for index in range(len(profile) - 1):
        r0, y0 = profile[index]
        r1, y1 = profile[index + 1]
        dr, dy = r1 - r0, y1 - y0
        length = math.hypot(dr, dy)
        if length < 1.0e-9:
            segment_normals.append((1.0, 0.0))
        else:
            segment_normals.append((dy / length, -dr / length))

    point_normals = []
    for index in range(len(profile)):
        if not smooth:
            right = segment_normals[min(index, len(segment_normals) - 1)]
            point_normals.append(right)
        elif index == 0:
            point_normals.append(segment_normals[0])
        elif index == len(profile) - 1:
            point_normals.append(segment_normals[-1])
        else:
            nr = segment_normals[index - 1][0] + segment_normals[index][0]
            ny = segment_normals[index - 1][1] + segment_normals[index][1]
            length = math.hypot(nr, ny)
            point_normals.append((nr / length, ny / length))

    for point_index, (radius, y) in enumerate(profile):
        nr, ny = point_normals[point_index]
        ring = []
        for step in range(stride):
            theta = 2.0 * math.pi * step / segments
            cos_t, sin_t = math.cos(theta), math.sin(theta)
            position = (radius * cos_t, y, radius * sin_t)
            normal = (nr * cos_t, ny, nr * sin_t)
            u = theta * radius * uv_scale[0]
            v = y * uv_scale[1]
            ring.append(part.vert(position, normal, (u, v)))
        rings.append(ring)

    for ring_index in range(len(rings) - 1):
        lower = rings[ring_index]
        upper = rings[ring_index + 1]
        for step in range(segments):
            a = lower[step]
            b = upper[step]
            c = upper[step + 1]
            d = lower[step + 1]
            part.idx.extend((a, b, c, a, c, d))

    if not caps:
        return

    if profile[0][0] > 1.0e-6:
        radius, y = profile[0]
        center = part.vert((0.0, y, 0.0), (0.0, -1.0, 0.0), (0.0, 0.0))
        rim = []
        for step in range(stride):
            theta = 2.0 * math.pi * step / segments
            position = (radius * math.cos(theta), y, radius * math.sin(theta))
            uv = (position[0] * uv_scale[0], position[2] * uv_scale[1])
            rim.append(part.vert(position, (0.0, -1.0, 0.0), uv))
        for step in range(segments):
            part.idx.extend((center, rim[step], rim[step + 1]))

    if profile[-1][0] > 1.0e-6:
        radius, y = profile[-1]
        center = part.vert((0.0, y, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0))
        rim = []
        for step in range(stride):
            theta = 2.0 * math.pi * step / segments
            position = (radius * math.cos(theta), y, radius * math.sin(theta))
            uv = (position[0] * uv_scale[0], position[2] * uv_scale[1])
            rim.append(part.vert(position, (0.0, 1.0, 0.0), uv))
        for step in range(segments):
            part.idx.extend((center, rim[step + 1], rim[step]))


def add_cylinder(part: Part, p0, p1, radius0, radius1, segments, uv_scale=(1.0, 1.0)) -> None:
    """General capped cylinder/cone from p0 to p1."""
    axis = v_norm(v_sub(p1, p0))
    length = v_len(v_sub(p1, p0))
    helper = (0.0, 1.0, 0.0) if abs(axis[1]) < 0.9 else (1.0, 0.0, 0.0)
    u_dir = v_norm(v_cross(helper, axis))
    v_dir = v_cross(axis, u_dir)
    dr = (radius1 - radius0) / max(length, 1.0e-9)
    mean_radius = (radius0 + radius1) * 0.5

    lower, upper = [], []
    for step in range(segments + 1):
        theta = 2.0 * math.pi * step / segments
        radial = v_add(v_mul(u_dir, math.cos(theta)), v_mul(v_dir, math.sin(theta)))
        normal = v_norm(v_sub(radial, v_mul(axis, dr)))
        u_coord = theta * mean_radius * uv_scale[0]
        lower.append(part.vert(v_add(p0, v_mul(radial, radius0)), normal,
                               (u_coord, 0.0)))
        upper.append(part.vert(v_add(p1, v_mul(radial, radius1)), normal,
                               (u_coord, length * uv_scale[1])))

    # The tangent convention here is (u, v) with u x v = axis, so increasing
    # theta runs clockwise around the axis; wind the quad the other way.
    for step in range(segments):
        a, b = lower[step], lower[step + 1]
        c, d = upper[step + 1], upper[step]
        part.idx.extend((a, b, c, a, c, d))

    def cap(center, direction, ring_radius):
        center_index = part.vert(center, direction,
                                 (v_dot(center, u_dir) * uv_scale[0],
                                  v_dot(center, v_dir) * uv_scale[1]))
        rim = []
        for step in range(segments + 1):
            theta = 2.0 * math.pi * step / segments
            radial = v_add(v_mul(u_dir, math.cos(theta)), v_mul(v_dir, math.sin(theta)))
            position = v_add(center, v_mul(radial, ring_radius))
            rim.append(part.vert(position, direction,
                                 (v_dot(position, u_dir) * uv_scale[0],
                                  v_dot(position, v_dir) * uv_scale[1])))
        for step in range(segments):
            if v_dot(direction, axis) > 0.0:
                part.idx.extend((center_index, rim[step], rim[step + 1]))
            else:
                part.idx.extend((center_index, rim[step + 1], rim[step]))

    cap(p0, v_mul(axis, -1.0), radius0)
    cap(p1, axis, radius1)


def add_sphere(part: Part, center, radius, segments=48, rings=24, uv_scale=(1.0, 1.0)) -> None:
    stride = segments + 1
    grid = []
    for ring in range(rings + 1):
        phi = math.pi * ring / rings
        sin_phi, cos_phi = math.sin(phi), math.cos(phi)
        row = []
        for step in range(stride):
            theta = 2.0 * math.pi * step / segments
            normal = (sin_phi * math.cos(theta), cos_phi, sin_phi * math.sin(theta))
            position = v_add(center, v_mul(normal, radius))
            uv = (theta * radius * uv_scale[0], phi * radius * uv_scale[1])
            row.append(part.vert(position, normal, uv))
        grid.append(row)

    for ring in range(rings):
        for step in range(segments):
            a = grid[ring][step]
            b = grid[ring][step + 1]
            c = grid[ring + 1][step + 1]
            d = grid[ring + 1][step]
            part.idx.extend((a, b, c, a, c, d))


# ---------------------------------------------------------------------------
# Textures: deterministic value-noise, written as un-timestamped PNGs.
# ---------------------------------------------------------------------------


def hash32(x: int, y: int, seed: int) -> int:
    value = (x * 0x9E3779B1 + y * 0x85EBCA77 + seed * 0xC2B2AE3D) & 0xFFFFFFFF
    value ^= value >> 15
    value = (value * 0x2545F491) & 0xFFFFFFFF
    value ^= value >> 13
    value = (value * 0x27D4EB2F) & 0xFFFFFFFF
    value ^= value >> 16
    return value


def rand01(x: int, y: int, seed: int) -> float:
    return hash32(x, y, seed) / 4294967295.0


class TileNoise:
    """Tileable 4-octave value noise sampled in [0, 1)."""

    def __init__(self, seed: int):
        self.layers = []
        for period, amplitude in ((8, 0.50), (16, 0.25), (32, 0.15), (64, 0.10)):
            grid = [[rand01(x, y, seed + period * 7919) for y in range(period)]
                    for x in range(period)]
            self.layers.append((period, amplitude, grid))
        self.total = sum(amplitude for _, amplitude, _ in self.layers)

    def sample(self, u: float, v: float) -> float:
        result = 0.0
        for period, amplitude, grid in self.layers:
            x = u * period
            y = v * period
            x0 = int(math.floor(x))
            y0 = int(math.floor(y))
            fx = x - x0
            fy = y - y0
            fx = fx * fx * (3.0 - 2.0 * fx)
            fy = fy * fy * (3.0 - 2.0 * fy)
            x0 %= period
            y0 %= period
            x1 = (x0 + 1) % period
            y1 = (y0 + 1) % period
            a = grid[x0][y0]
            b = grid[x1][y0]
            c = grid[x0][y1]
            d = grid[x1][y1]
            lower = a + (b - a) * fx
            upper = c + (d - c) * fx
            result += amplitude * (lower + (upper - lower) * fy)
        return result / self.total


def png_chunk(tag: bytes, data: bytes) -> bytes:
    return (struct.pack(">I", len(data)) + tag + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))


def write_png(path: Path, width: int, height: int, pixels: bytes, channels: int = 3) -> None:
    color_type = {1: 0, 2: 4, 3: 2, 4: 6}[channels]
    stride = width * channels
    raw = bytearray()
    for row in range(height):
        raw.append(0)
        raw.extend(pixels[row * stride:(row + 1) * stride])
    header = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n"
           + png_chunk(b"IHDR", header)
           + png_chunk(b"IDAT", zlib.compress(bytes(raw), 9))
           + png_chunk(b"IEND", b""))
    path.write_bytes(png)


def stone_pixels(size: int = 512) -> bytes:
    noise_a = TileNoise(SEED + 11)
    noise_b = TileNoise(SEED + 29)
    cells = 4
    cell = size // cells
    mortar = 5
    pixels = bytearray(size * size * 3)
    offset = 0
    for y in range(size):
        for x in range(size):
            cell_x, cell_y = x // cell, y // cell
            local_x, local_y = x % cell, y % cell
            edge = min(local_x, cell - 1 - local_x, local_y, cell - 1 - local_y)
            grain = (noise_a.sample(x / size, y / size) - 0.5) * 20.0
            stain = (noise_b.sample(x / size, y / size) - 0.5) * 10.0
            if edge < mortar:
                value = 118.0 + grain * 0.7 + stain * 0.5
                red, green, blue = value * 1.00, value * 0.93, value * 0.82
            else:
                tint = rand01(cell_x, cell_y, SEED + 101)
                red = 188.0 + tint * 20.0
                green = 174.0 + tint * 16.0
                blue = 148.0 + tint * 14.0
                nx = (local_x - (cell - 1) * 0.5) / (cell * 0.5)
                ny = (local_y - (cell - 1) * 0.5) / (cell * 0.5)
                dome = 1.0 - 0.14 * (nx * nx + ny * ny)
                chip = 0.0
                if edge < mortar + 8:
                    chip_noise = rand01(x // 2, y // 2, SEED + 211)
                    if chip_noise > 0.72:
                        chip = -18.0 * (1.0 - (edge - mortar) / 8.0)
                red = red * dome + grain + chip
                green = green * dome + grain + chip
                blue = blue * dome + grain * 0.9 + chip
            pixels[offset + 0] = max(0, min(255, int(red)))
            pixels[offset + 1] = max(0, min(255, int(green)))
            pixels[offset + 2] = max(0, min(255, int(blue)))
            offset += 3
    return bytes(pixels)


def brick_pixels(size: int = 512) -> bytes:
    noise_a = TileNoise(SEED + 41)
    noise_b = TileNoise(SEED + 59)
    rows = 8
    row_height = size // rows
    brick_width = size // 8
    mortar = 4
    pixels = bytearray(size * size * 3)
    offset = 0
    for y in range(size):
        row = y // row_height
        local_y = y % row_height
        shift = brick_width // 2 if row % 2 else 0
        for x in range(size):
            shifted = (x + shift) % size
            column = shifted // brick_width
            local_x = shifted % brick_width
            edge = min(local_x, brick_width - 1 - local_x,
                       local_y, row_height - 1 - local_y)
            grain = (noise_a.sample(x / size, y / size) - 0.5) * 22.0
            weather = noise_b.sample(x / size * 2.0, y / size * 0.5)
            if edge < mortar:
                value = 141.0 + (grain * 0.6) + (weather - 0.5) * 14.0
                red, green, blue = value * 1.00, value * 0.94, value * 0.84
            else:
                variation = rand01(column, row, SEED + 307)
                red = 158.0 + variation * 34.0
                green = 82.0 + variation * 24.0
                blue = 58.0 + variation * 18.0
                if rand01(column * 3 + 1, row * 5 + 2, SEED + 401) > 0.93:
                    red, green, blue = red * 0.72, green * 0.72, blue * 0.74
                vertical = local_y / row_height
                shade = 1.06 - 0.18 * vertical
                red = red * shade + grain + (weather - 0.5) * 16.0
                green = green * shade + grain * 0.9 + (weather - 0.5) * 12.0
                blue = blue * shade + grain * 0.8 + (weather - 0.5) * 8.0
            pixels[offset + 0] = max(0, min(255, int(red)))
            pixels[offset + 1] = max(0, min(255, int(green)))
            pixels[offset + 2] = max(0, min(255, int(blue)))
            offset += 3
    return bytes(pixels)


def metal_pixels(size: int = 256) -> bytes:
    noise_a = TileNoise(SEED + 71)
    noise_b = TileNoise(SEED + 89)
    pixels = bytearray(size * size * 3)
    offset = 0
    for y in range(size):
        for x in range(size):
            brush = noise_a.sample(x / size * 3.0, y / size * 48.0)
            patch = noise_b.sample(x / size * 2.0, y / size * 2.0)
            fine = rand01(x, y, SEED + 503) - 0.5
            value = 58.0 + (brush - 0.5) * 26.0 + (patch - 0.5) * 14.0 + fine * 7.0
            pixels[offset + 0] = max(0, min(255, int(value * 0.96)))
            pixels[offset + 1] = max(0, min(255, int(value * 1.00)))
            pixels[offset + 2] = max(0, min(255, int(value * 1.10)))
            offset += 3
    return bytes(pixels)


def accent_pixels(size: int = 256) -> bytes:
    noise_a = TileNoise(SEED + 113)
    noise_b = TileNoise(SEED + 131)
    pixels = bytearray(size * size * 3)
    offset = 0
    for y in range(size):
        for x in range(size):
            mottle = noise_a.sample(x / size, y / size)
            wear = noise_b.sample(x / size * 3.0, y / size * 3.0)
            fine = rand01(x, y, SEED + 607) - 0.5
            red = 58.0 + (mottle - 0.5) * 22.0 + fine * 5.0
            green = 104.0 + (mottle - 0.5) * 20.0 + fine * 5.0
            blue = 172.0 + (mottle - 0.5) * 18.0 + fine * 5.0
            if wear < 0.30:
                red = red * 0.82 + 18.0
                green = green * 0.82 + 20.0
                blue = blue * 0.82 + 22.0
            if y % 64 < 2:
                red *= 0.92
                green *= 0.92
                blue *= 0.92
            pixels[offset + 0] = max(0, min(255, int(red)))
            pixels[offset + 1] = max(0, min(255, int(green)))
            pixels[offset + 2] = max(0, min(255, int(blue)))
            offset += 3
    return bytes(pixels)


# ---------------------------------------------------------------------------
# Material definitions (shared by every glTF).
# ---------------------------------------------------------------------------

MATERIALS = {
    "stone_floor": {
        "name": "stone_floor",
        "texture": "stone_floor.png",
        "metallic": 0.0,
        "roughness": 0.78,
    },
    "brick_wall": {
        "name": "brick_wall",
        "texture": "brick_wall.png",
        "metallic": 0.0,
        "roughness": 0.86,
    },
    "dark_metal": {
        "name": "dark_metal",
        "texture": "dark_metal.png",
        "metallic": 0.92,
        "roughness": 0.32,
    },
    "accent_blue": {
        "name": "accent_blue",
        "texture": "accent_blue.png",
        "metallic": 0.05,
        "roughness": 0.46,
    },
}


# ---------------------------------------------------------------------------
# Courtyard architecture: 40 x 40 m, four 4 m walls with central arches.
# ---------------------------------------------------------------------------

WALL_HALF_LENGTH = 20.0
WALL_HEIGHT = 4.0
WALL_THICKNESS = 0.4
ARCH_HALF_WIDTH = 1.6
ARCH_SPRING = 2.2
ARCH_RADIUS = 1.6
ARCH_APEX = ARCH_SPRING + ARCH_RADIUS
ARC_SEGMENTS = 16


def build_wall_local() -> tuple[Part, Part, Part]:
    brick = Part("brick_wall")
    stone = Part("stone_floor")
    accent = Part("accent_blue")

    half_length = WALL_HALF_LENGTH
    height = WALL_HEIGHT
    half_t = WALL_THICKNESS * 0.5
    radius = ARCH_RADIUS
    spring = ARCH_SPRING
    apex = ARCH_APEX
    z_front, z_back = half_t, -half_t
    brick_uv = (0.5, 1.0)

    block_length = half_length - radius
    add_box(brick, (-(radius + half_length) * 0.5, height * 0.5, 0.0),
            (block_length, height, WALL_THICKNESS), brick_uv)
    add_box(brick, ((radius + half_length) * 0.5, height * 0.5, 0.0),
            (block_length, height, WALL_THICKNESS), brick_uv)
    add_box(brick, (0.0, (apex + height) * 0.5, 0.0),
            (2.0 * radius, height - apex, WALL_THICKNESS), brick_uv)

    # Spandrels above the semicircular arch, front (+Z) and back (-Z) faces.
    for index in range(ARC_SEGMENTS):
        theta0 = math.pi * index / ARC_SEGMENTS
        theta1 = math.pi * (index + 1) / ARC_SEGMENTS
        x0, y0 = radius * math.cos(theta0), spring + radius * math.sin(theta0)
        x1, y1 = radius * math.cos(theta1), spring + radius * math.sin(theta1)

        brick.quad(
            [(x0, y0, z_front), (x0, apex, z_front), (x1, apex, z_front), (x1, y1, z_front)],
            (0.0, 0.0, 1.0),
            [(x0 * 0.5, y0), (x0 * 0.5, apex), (x1 * 0.5, apex), (x1 * 0.5, y1)],
        )
        brick.quad(
            [(x0, y0, z_back), (x1, y1, z_back), (x1, apex, z_back), (x0, apex, z_back)],
            (0.0, 0.0, -1.0),
            [(x0 * 0.5, -y0), (x1 * 0.5, -y1), (x1 * 0.5, -apex), (x0 * 0.5, -apex)],
        )

        # Curved intrados (underside of the arch), stone voussoir surface.
        mid = 0.5 * (theta0 + theta1)
        inward = (-math.cos(mid), -math.sin(mid), 0.0)
        stone.quad(
            [(x0, y0, z_front), (x1, y1, z_front), (x1, y1, z_back), (x0, y0, z_back)],
            inward,
            [(theta0 * radius, z_front + half_t), (theta1 * radius, z_front + half_t),
             (theta1 * radius, 0.0), (theta0 * radius, 0.0)],
        )

        # Raised semicircular stone band on both wall faces.
        outer0 = radius + 0.24
        ox0, oy0 = outer0 * math.cos(theta0), spring + outer0 * math.sin(theta0)
        ox1, oy1 = outer0 * math.cos(theta1), spring + outer0 * math.sin(theta1)
        stone.quad(
            [(x0, y0, z_front + 0.006), (ox0, oy0, z_front + 0.006),
             (ox1, oy1, z_front + 0.006), (x1, y1, z_front + 0.006)],
            (0.0, 0.0, 1.0),
            [(x0 * 0.5, y0 * 0.5), (ox0 * 0.5, oy0 * 0.5),
             (ox1 * 0.5, oy1 * 0.5), (x1 * 0.5, y1 * 0.5)],
        )
        stone.quad(
            [(x0, y0, z_back - 0.006), (x1, y1, z_back - 0.006),
             (ox1, oy1, z_back - 0.006), (ox0, oy0, z_back - 0.006)],
            (0.0, 0.0, -1.0),
            [(x0 * 0.5, -y0 * 0.5), (x1 * 0.5, -y1 * 0.5),
             (ox1 * 0.5, -oy1 * 0.5), (ox0 * 0.5, -oy0 * 0.5)],
        )

    # Jamb faces inside the opening.
    stone.quad(
        [(radius, spring, z_front), (radius, spring, z_back),
         (radius, 0.0, z_back), (radius, 0.0, z_front)],
        (-1.0, 0.0, 0.0),
        [(z_front + half_t, spring), (0.0, spring), (0.0, 0.0), (z_front + half_t, 0.0)],
    )
    stone.quad(
        [(-radius, spring, z_back), (-radius, spring, z_front),
         (-radius, 0.0, z_front), (-radius, 0.0, z_back)],
        (1.0, 0.0, 0.0),
        [(0.0, spring), (z_front + half_t, spring), (z_front + half_t, 0.0), (0.0, 0.0)],
    )

    # Vertical stone jambs on both faces.
    for sign in (1.0, -1.0):
        for face in (1.0, -1.0):
            add_box(stone, (sign * (radius + 0.12), spring * 0.5, face * (half_t + 0.015)),
                    (0.24, spring, 0.03), (0.5, 0.5))

    # Plinth (split at the gate) and cornice.
    for sign in (1.0, -1.0):
        add_box(stone, (sign * (radius + half_length) * 0.5, 0.15, 0.0),
                (block_length, 0.30, WALL_THICKNESS + 0.28), (0.5, 0.5))
    add_box(stone, (0.0, height + 0.09, 0.0),
            (2.0 * half_length, 0.18, WALL_THICKNESS + 0.22), (0.5, 0.5))

    # Cobalt ceramic plaques on both faces of the solid blocks.
    for sign in (1.0, -1.0):
        for face in (1.0, -1.0):
            z = face * (half_t + 0.008)
            if face > 0.0:
                corners = [(sign * 6.2 - 0.55, 2.25, z), (sign * 6.2 + 0.55, 2.25, z),
                           (sign * 6.2 + 0.55, 2.80, z), (sign * 6.2 - 0.55, 2.80, z)]
            else:
                corners = [(sign * 6.2 + 0.55, 2.25, z), (sign * 6.2 - 0.55, 2.25, z),
                           (sign * 6.2 - 0.55, 2.80, z), (sign * 6.2 + 0.55, 2.80, z)]
            accent.quad(corners, (0.0, 0.0, face),
                        [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)])

    return brick, stone, accent


def build_courtyard() -> list[Part]:
    stone = Part("stone_floor")
    brick = Part("brick_wall")
    accent = Part("accent_blue")

    # Paved ground: slightly larger than the 40 m wall footprint so the wall
    # plinth and cornice never overhang an open edge. Tiles every 4 m.
    add_box(stone, (0.0, -0.05, 0.0), (41.0, 0.10, 41.0), (0.25, 0.25))

    # Four walls, each an independent arched wall segment.
    wall_brick, wall_stone, wall_accent = build_wall_local()
    placements = [
        (0.0, (0.0, 0.0, 20.0)),
        (math.pi * 0.5, (20.0, 0.0, 0.0)),
        (math.pi, (0.0, 0.0, -20.0)),
        (math.pi * 1.5, (-20.0, 0.0, 0.0)),
    ]
    for yaw, translate in placements:
        brick.append_transformed(wall_brick, yaw, translate)
        stone.append_transformed(wall_stone, yaw, translate)
        accent.append_transformed(wall_accent, yaw, translate)

    # Accent inlay ring at the centre of the courtyard.
    inner, outer = 2.85, 3.15
    segments = 64
    for index in range(segments):
        theta0 = 2.0 * math.pi * index / segments
        theta1 = 2.0 * math.pi * (index + 1) / segments
        p0 = (inner * math.cos(theta0), 0.006, inner * math.sin(theta0))
        p1 = (inner * math.cos(theta1), 0.006, inner * math.sin(theta1))
        p2 = (outer * math.cos(theta1), 0.006, outer * math.sin(theta1))
        p3 = (outer * math.cos(theta0), 0.006, outer * math.sin(theta0))
        accent.quad([p0, p1, p2, p3], (0.0, 1.0, 0.0),
                    [(p0[0] * 0.5, p0[2] * 0.5), (p1[0] * 0.5, p1[2] * 0.5),
                     (p2[0] * 0.5, p2[2] * 0.5), (p3[0] * 0.5, p3[2] * 0.5)])

    return [stone, brick, accent]


# ---------------------------------------------------------------------------
# Column: 5 m, stone, with a cobalt band under the capital.
# ---------------------------------------------------------------------------


def build_column() -> list[Part]:
    stone = Part("stone_floor")
    accent = Part("accent_blue")

    add_box(stone, (0.0, 0.08, 0.0), (0.74, 0.16, 0.74), (1.25, 1.25))
    add_lathe(stone, [(0.30, 0.16), (0.31, 0.20), (0.35, 0.25), (0.35, 0.31),
                      (0.27, 0.35), (0.26, 0.38)], 24, (1.25, 1.25))
    add_lathe(stone, [(0.24, 0.38), (0.245, 1.40), (0.24, 2.50), (0.225, 3.50),
                      (0.215, 4.25), (0.24, 4.42)], 32, (1.25, 1.25))
    add_lathe(stone, [(0.24, 4.42), (0.255, 4.46), (0.255, 4.54), (0.225, 4.56)],
              24, (1.25, 1.25))
    add_lathe(accent, [(0.256, 4.56), (0.258, 4.62)], 24, (1.25, 1.25))
    add_lathe(stone, [(0.225, 4.62), (0.30, 4.72), (0.36, 4.82), (0.38, 4.88)],
              24, (1.25, 1.25))
    add_box(stone, (0.0, 4.94, 0.0), (0.82, 0.12, 0.82), (1.25, 1.25))

    return [stone, accent]


# ---------------------------------------------------------------------------
# Crate: 0.8 m painted body with dark metal frame and diagonal braces.
# ---------------------------------------------------------------------------


def build_crate() -> list[Part]:
    accent = Part("accent_blue")
    metal = Part("dark_metal")

    add_box(accent, (0.0, 0.0, 0.0), (0.72, 0.72, 0.72), (1.25, 1.25))

    for sx in (-1.0, 1.0):
        for sz in (-1.0, 1.0):
            add_box(metal, (sx * 0.36, 0.0, sz * 0.36), (0.08, 0.76, 0.08), (2.0, 2.0))

    for sy in (-1.0, 1.0):
        for sz in (-1.0, 1.0):
            add_box(metal, (0.0, sy * 0.34, sz * 0.36), (0.80, 0.07, 0.08), (2.0, 2.0))
        for sx in (-1.0, 1.0):
            add_box(metal, (sx * 0.36, sy * 0.34, 0.0), (0.08, 0.07, 0.80), (2.0, 2.0))

    diagonal = math.sqrt(0.5)
    for face in (-1.0, 1.0):
        for direction in (-1.0, 1.0):
            d = (diagonal, diagonal * direction, 0.0)
            p = (-diagonal * direction, diagonal, 0.0)
            add_box(metal, (0.0, 0.0, face * 0.382), (0.98, 0.06, 0.028),
                    (2.0, 2.0), axes=(d, p, (0.0, 0.0, 1.0)))

    for z in (-0.24, 0.0, 0.24):
        add_box(metal, (0.0, 0.382, z), (0.82, 0.035, 0.20), (2.0, 2.0))

    return [accent, metal]


# ---------------------------------------------------------------------------
# Spheres: one file per material so instancing stays one draw per material.
# ---------------------------------------------------------------------------


def build_sphere(material: str) -> list[Part]:
    part = Part(material)
    add_sphere(part, (0.0, 0.0, 0.0), 0.5, 64, 32, (1.6, 1.6))
    return [part]


# ---------------------------------------------------------------------------
# Statue: bronze figure with a staff on a limestone plinth.
# ---------------------------------------------------------------------------


def build_statue() -> list[Part]:
    stone = Part("stone_floor")
    metal = Part("dark_metal")
    accent = Part("accent_blue")

    add_box(stone, (0.0, 0.09, 0.0), (2.20, 0.18, 2.20), (0.5, 0.5))
    add_box(stone, (0.0, 0.27, 0.0), (1.80, 0.18, 1.80), (0.5, 0.5))
    add_box(stone, (0.0, 0.71, 0.0), (1.10, 0.70, 1.10), (0.5, 0.5))
    add_lathe(stone, [(0.55, 1.06), (0.60, 1.10), (0.60, 1.16), (0.52, 1.20)],
              24, (0.5, 0.5))

    add_lathe(metal, [(0.40, 1.18), (0.38, 1.30), (0.34, 1.52), (0.30, 1.76),
                      (0.27, 2.00), (0.25, 2.12)], 24, (1.6, 1.6))
    add_lathe(metal, [(0.25, 2.12), (0.30, 2.24), (0.31, 2.42), (0.28, 2.62),
                      (0.20, 2.76), (0.16, 2.84)], 24, (1.6, 1.6))
    add_lathe(metal, [(0.20, 2.86), (0.34, 2.78), (0.40, 2.60), (0.38, 2.48)],
              24, (1.6, 1.6))
    add_cylinder(metal, (0.0, 2.84, 0.0), (0.0, 2.94, 0.0), 0.085, 0.08, 12, (1.6, 1.6))
    add_sphere(metal, (0.0, 3.06, 0.02), 0.18, 28, 16, (1.6, 1.6))

    for side in (-1.0, 1.0):
        shoulder = (side * 0.30, 2.72, 0.02)
        elbow = (side * 0.37, 2.36, 0.10)
        hand = (side * 0.41, 2.02, 0.18)
        add_cylinder(metal, shoulder, elbow, 0.075, 0.062, 12, (1.6, 1.6))
        add_cylinder(metal, elbow, hand, 0.062, 0.05, 12, (1.6, 1.6))
        add_sphere(metal, hand, 0.075, 12, 8, (1.6, 1.6))

    add_lathe(accent, [(0.305, 2.10), (0.315, 2.16), (0.315, 2.24), (0.30, 2.30)],
              24, (1.6, 1.6))

    add_cylinder(metal, (0.45, 1.14, 0.24), (0.45, 3.30, 0.24), 0.030, 0.026, 12, (1.6, 1.6))
    add_sphere(metal, (0.45, 3.34, 0.24), 0.09, 16, 10, (1.6, 1.6))

    return [stone, metal, accent]


# ---------------------------------------------------------------------------
# glTF writer.
# ---------------------------------------------------------------------------


def compute_tangents(part: Part) -> list[tuple[float, float, float, float]]:
    count = len(part.pos)
    tangent_sum = [[0.0, 0.0, 0.0] for _ in range(count)]
    bitangent_sum = [[0.0, 0.0, 0.0] for _ in range(count)]

    for triangle in range(0, len(part.idx), 3):
        ia, ib, ic = part.idx[triangle:triangle + 3]
        p0, p1, p2 = part.pos[ia], part.pos[ib], part.pos[ic]
        uv0, uv1, uv2 = part.uv[ia], part.uv[ib], part.uv[ic]
        edge1 = v_sub(p1, p0)
        edge2 = v_sub(p2, p0)
        duv1 = (uv1[0] - uv0[0], uv1[1] - uv0[1])
        duv2 = (uv2[0] - uv0[0], uv2[1] - uv0[1])
        determinant = duv1[0] * duv2[1] - duv2[0] * duv1[1]
        if abs(determinant) < 1.0e-12:
            continue
        inverse = 1.0 / determinant
        tangent = v_mul(v_sub(v_mul(edge1, duv2[1]), v_mul(edge2, duv1[1])), inverse)
        bitangent = v_mul(v_sub(v_mul(edge2, duv1[0]), v_mul(edge1, duv2[0])), inverse)
        for index in (ia, ib, ic):
            for component in range(3):
                tangent_sum[index][component] += tangent[component]
                bitangent_sum[index][component] += bitangent[component]

    result = []
    for index in range(count):
        normal = v_norm(part.nrm[index])
        tangent = tuple(tangent_sum[index])
        tangent = v_sub(tangent, v_mul(normal, v_dot(normal, tangent)))
        if v_len(tangent) < 1.0e-9:
            helper = (0.0, 1.0, 0.0) if abs(normal[1]) < 0.9 else (1.0, 0.0, 0.0)
            tangent = v_norm(v_cross(helper, normal))
        tangent = v_norm(tangent)
        bitangent = tuple(bitangent_sum[index])
        handedness = -1.0 if v_dot(v_cross(normal, tangent), bitangent) < 0.0 else 1.0
        result.append((tangent[0], tangent[1], tangent[2], handedness))
    return result


def f32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


class BufferWriter:
    def __init__(self):
        self.blob = bytearray()
        self.views = []
        self.accessors = []

    def align(self, alignment: int = 4) -> None:
        while len(self.blob) % alignment:
            self.blob.append(0)

    def add_view(self, data: bytes, target: int | None = None) -> int:
        self.align(4)
        view = {"buffer": 0, "byteOffset": len(self.blob), "byteLength": len(data)}
        if target is not None:
            view["target"] = target
        self.blob.extend(data)
        self.views.append(view)
        return len(self.views) - 1

    def add_accessor(self, view: int, component_type: int, count: int, kind: str,
                     minimum=None, maximum=None) -> int:
        accessor = {
            "bufferView": view,
            "componentType": component_type,
            "count": count,
            "type": kind,
        }
        if minimum is not None:
            accessor["min"] = minimum
        if maximum is not None:
            accessor["max"] = maximum
        self.accessors.append(accessor)
        return len(self.accessors) - 1


def pack_floats(values) -> bytes:
    flat = [component for value in values for component in value]
    return struct.pack("<%df" % len(flat), *flat)


def write_gltf(name: str, parts: list[Part], material_order: list[str],
               texture_order: list[str]) -> dict:
    writer = BufferWriter()
    primitives = []
    mesh_triangles = 0
    mesh_vertices = 0

    material_index = {key: index for index, key in enumerate(material_order)}
    texture_index = {key: index for index, key in enumerate(texture_order)}

    for part in parts:
        if not part.idx:
            raise RuntimeError(f"{name}: material '{part.material}' has no triangles")
        if part.material not in material_index:
            raise RuntimeError(f"{name}: unregistered material '{part.material}'")

        tangents = compute_tangents(part)
        vertex_count = len(part.pos)
        index_count = len(part.idx)
        if index_count % 3 != 0:
            raise RuntimeError(f"{name}: index count is not a multiple of three")

        position_view = writer.add_view(pack_floats(part.pos), 34962)
        normal_view = writer.add_view(pack_floats(part.nrm), 34962)
        uv_view = writer.add_view(pack_floats(part.uv), 34962)
        tangent_view = writer.add_view(pack_floats(tangents), 34962)
        index_data = struct.pack("<%dI" % index_count, *part.idx)
        index_view = writer.add_view(index_data, 34963)

        rounded_positions = [(f32(p[0]), f32(p[1]), f32(p[2])) for p in part.pos]
        minimum = [min(p[axis] for p in rounded_positions) for axis in range(3)]
        maximum = [max(p[axis] for p in rounded_positions) for axis in range(3)]

        position_accessor = writer.add_accessor(position_view, 5126, vertex_count, "VEC3",
                                                minimum, maximum)
        normal_accessor = writer.add_accessor(normal_view, 5126, vertex_count, "VEC3")
        uv_accessor = writer.add_accessor(uv_view, 5126, vertex_count, "VEC2")
        tangent_accessor = writer.add_accessor(tangent_view, 5126, vertex_count, "VEC4")
        index_accessor = writer.add_accessor(index_view, 5125, index_count, "SCALAR")

        primitives.append({
            "attributes": {
                "POSITION": position_accessor,
                "NORMAL": normal_accessor,
                "TEXCOORD_0": uv_accessor,
                "TANGENT": tangent_accessor,
            },
            "indices": index_accessor,
            "material": material_index[part.material],
            "mode": 4,
        })
        mesh_triangles += index_count // 3
        mesh_vertices += vertex_count

    writer.align(4)

    materials = []
    for key in material_order:
        definition = MATERIALS[key]
        materials.append({
            "name": definition["name"],
            "pbrMetallicRoughness": {
                "baseColorFactor": [1.0, 1.0, 1.0, 1.0],
                "baseColorTexture": {"index": texture_index[definition["texture"]]},
                "metallicFactor": definition["metallic"],
                "roughnessFactor": definition["roughness"],
            },
            "doubleSided": False,
        })

    images = [{"uri": texture, "mimeType": "image/png"} for texture in texture_order]
    textures = [{"sampler": 0, "source": index} for index in range(len(texture_order))]

    gltf = {
        "asset": {
            "version": "2.0",
            "generator": GENERATOR,
            "extras": {
                "license": "CC0-1.0",
                "provenance": "original procedural work, generated, no third-party source",
                "seed": SEED,
            },
        },
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": name, "mesh": 0}],
        "meshes": [{"name": name, "primitives": primitives}],
        "materials": materials,
        "textures": textures,
        "samplers": [{
            "magFilter": 9729,
            "minFilter": 9987,
            "wrapS": 10497,
            "wrapT": 10497,
        }],
        "images": images,
        "buffers": [{"uri": f"{name}.bin", "byteLength": len(writer.blob)}],
        "bufferViews": writer.views,
        "accessors": writer.accessors,
    }

    (OUT_DIR / f"{name}.bin").write_bytes(bytes(writer.blob))
    gltf_bytes = (json.dumps(gltf, indent=2) + "\n").encode("utf-8")
    (OUT_DIR / f"{name}.gltf").write_bytes(gltf_bytes)

    return {
        "file": f"{name}.gltf",
        "buffer": f"{name}.bin",
        "vertices": mesh_vertices,
        "triangles": mesh_triangles,
        "primitives": [
            {"index": index, "material": part.material,
             "triangles": len(part.idx) // 3}
            for index, part in enumerate(parts)
        ],
    }


# ---------------------------------------------------------------------------
# Scene layout.
# ---------------------------------------------------------------------------


def quat_y(degrees: float) -> list[float]:
    half = math.radians(degrees) * 0.5
    return [0.0, round(math.sin(half), 8), 0.0, round(math.cos(half), 8)]


def transform(translation, yaw_degrees: float = 0.0, scale=1.0) -> dict:
    scale_value = [scale, scale, scale] if isinstance(scale, (int, float)) else list(scale)
    return {
        "translation": [round(value, 6) for value in translation],
        "rotation": quat_y(yaw_degrees),
        "scale": [round(value, 6) for value in scale_value],
    }


def build_scene(mesh_info: dict) -> dict:
    entities = []

    # Architecture is baked in courtyard.gltf; one entity per material submesh.
    for primitive, material, label in (
        (0, "stone_floor", "Architecture/Stonework"),
        (1, "brick_wall", "Architecture/Walls"),
        (2, "accent_blue", "Architecture/Inlays"),
    ):
        entities.append({
            "name": label,
            "group": "Architecture",
            "mesh": "courtyard.gltf",
            "primitive": primitive,
            "primitives": [primitive],
            "material": material,
            "transform": transform((0.0, 0.0, 0.0)),
            "rigid_body": {"type": "static"},
        })

    column_x = (-12.5, -7.5, -2.5, 2.5, 7.5, 12.5)
    for index, x in enumerate(column_x, start=1):
        entities.append({
            "name": f"Colonnade/Column_{index:02d}",
            "group": "Colonnade",
            "mesh": "column.gltf",
            "primitive": 0,
            "primitives": [0, 1],
            "material": "stone_floor",
            "transform": transform((x, 0.0, -16.5)),
            "rigid_body": {
                "type": "box",
                "half_extents": [0.40, 2.50, 0.40],
                "offset": [0.0, 2.50, 0.0],
                "motion": "static",
            },
        })

    entities.append({
        "name": "Statue/Bronze_Figure",
        "group": "Statue",
        "mesh": "statue.gltf",
        "primitive": 1,
        "primitives": [0, 1, 2],
        "material": "dark_metal",
        "transform": transform((0.0, 0.0, -6.0), 0.0),
        "rigid_body": {
            "type": "box",
            "half_extents": [1.10, 1.65, 1.10],
            "offset": [0.0, 1.65, 0.0],
            "motion": "static",
        },
    })

    crates = (
        (10.00, 0.40, 14.00, 15.0),
        (10.86, 0.40, 14.16, -8.0),
        (10.40, 1.20, 14.06, 22.0),
        (-11.20, 0.40, 13.20, -20.0),
        (-10.34, 0.40, 13.90, 5.0),
        (12.50, 0.40, 7.00, 35.0),
        (-13.00, 0.40, 3.00, -12.0),
        (8.50, 0.40, 3.50, 48.0),
    )
    for index, (x, y, z, yaw) in enumerate(crates, start=1):
        entities.append({
            "name": f"Dynamics/Crate_{index:02d}",
            "group": "Dynamics",
            "mesh": "crate.gltf",
            "primitive": 0,
            "primitives": [0, 1],
            "material": "accent_blue",
            "transform": transform((x, y, z), yaw),
            "rigid_body": {
                "type": "box",
                "half_extents": [0.40, 0.40, 0.40],
                "motion": "dynamic",
                "mass": 18.0,
                "friction": 0.6,
                "restitution": 0.05,
            },
        })

    spheres = (
        ("Sphere_01", "sphere_metal.gltf", "dark_metal", 0.50, 2.40, 2.00),
        ("Sphere_02", "sphere_stone.gltf", "stone_floor", 0.70, -2.80, 3.50),
        ("Sphere_03", "sphere_metal.gltf", "dark_metal", 0.90, 4.80, 5.80),
        ("Sphere_04", "sphere_stone.gltf", "stone_floor", 1.20, -5.50, 1.80),
        ("Sphere_05", "sphere_metal.gltf", "dark_metal", 1.00, 7.00, -2.50),
        ("Sphere_06", "sphere_stone.gltf", "stone_floor", 0.60, -7.50, -3.00),
    )
    for name, mesh, material, diameter, x, z in spheres:
        if diameter < 0.5 or diameter > 1.2:
            raise RuntimeError(f"{name}: diameter {diameter} outside the 0.5-1.2 m range")
        radius = diameter * 0.5
        entities.append({
            "name": f"Dynamics/{name}",
            "group": "Dynamics",
            "mesh": mesh,
            "primitive": 0,
            "primitives": [0],
            "material": material,
            "transform": transform((x, radius, z), 0.0, diameter),
            "rigid_body": {
                "type": "sphere",
                "radius": round(radius, 6),
                "motion": "dynamic",
                "mass": round(4.0 / 3.0 * math.pi * radius ** 3 * 260.0, 3),
                "friction": 0.45,
                "restitution": 0.25 if "metal" in mesh else 0.10,
            },
        })

    scene = {
        "schema": "whale.m14.demo-scene/1",
        "generator": GENERATOR,
        "seed": SEED,
        "license": "CC0-1.0",
        "provenance": "original procedural work, no third-party assets",
        "units": "meters",
        "coordinate_system": {
            "handedness": "right",
            "up": "+Y",
            "forward": "+Z",
        },
        "bounds": {
            "min": [-20.5, 0.0, -20.5],
            "max": [20.5, 5.0, 20.5],
        },
        "ground_y": 0.0,
        "assets": {
            "courtyard.gltf": {
                "triangles": mesh_info["courtyard"]["triangles"],
                "primitives": mesh_info["courtyard"]["primitives"],
            },
            "column.gltf": {
                "triangles": mesh_info["column"]["triangles"],
                "primitives": mesh_info["column"]["primitives"],
            },
            "crate.gltf": {
                "triangles": mesh_info["crate"]["triangles"],
                "primitives": mesh_info["crate"]["primitives"],
            },
            "sphere_metal.gltf": {
                "triangles": mesh_info["sphere_metal"]["triangles"],
                "primitives": mesh_info["sphere_metal"]["primitives"],
            },
            "sphere_stone.gltf": {
                "triangles": mesh_info["sphere_stone"]["triangles"],
                "primitives": mesh_info["sphere_stone"]["primitives"],
            },
            "statue.gltf": {
                "triangles": mesh_info["statue"]["triangles"],
                "primitives": mesh_info["statue"]["primitives"],
            },
        },
        "materials": {
            key: {
                "base_color_texture": definition["texture"],
                "metallic": definition["metallic"],
                "roughness": definition["roughness"],
                "alpha_mode": "OPAQUE",
            }
            for key, definition in MATERIALS.items()
        },
        "entities": entities,
        "lights": [
            {
                "name": "Lighting/Sun",
                "type": "directional",
                "direction": [0.350544, 0.620963, 0.701088],
                "color": [1.0, 0.96, 0.90],
                "intensity": 3.0,
                "casts_shadows": True,
            },
            {
                "name": "Lighting/Lamp_West",
                "type": "point",
                "position": [-8.0, 3.60, -17.0],
                "color": [1.0, 0.55, 0.28],
                "intensity": 6.0,
                "range": 6.0,
                "casts_shadows": False,
            },
            {
                "name": "Lighting/Lamp_East",
                "type": "point",
                "position": [8.0, 3.60, -17.0],
                "color": [1.0, 0.55, 0.28],
                "intensity": 6.0,
                "range": 6.0,
                "casts_shadows": False,
            },
        ],
        "sky": {
            "mode": "procedural",
            "zenith_color": [0.18, 0.34, 0.62],
            "horizon_color": [0.72, 0.76, 0.80],
            "sun_disk_color": [1.0, 0.86, 0.70],
            "sun_direction": [0.350544, 0.620963, 0.701088],
        },
        "cameras": [
            {
                "name": "Cameras/Establishing",
                "position": [0.0, 9.0, 15.5],
                "target": [0.0, 1.2, -2.0],
                "fov_degrees": 50.0,
            },
            {
                "name": "Cameras/Gate",
                "position": [2.8, 1.7, 8.0],
                "target": [0.0, 1.5, 20.0],
                "fov_degrees": 55.0,
            },
            {
                "name": "Cameras/Colonnade",
                "position": [8.0, 1.8, 4.0],
                "target": [-2.0, 2.1, -16.0],
                "fov_degrees": 45.0,
            },
            {
                "name": "Cameras/Materials",
                "position": [6.0, 2.2, 7.0],
                "target": [0.5, 0.9, 1.5],
                "fov_degrees": 40.0,
            },
        ],
        "spawn": {
            "position": [0.0, 0.05, 12.0],
            "yaw_degrees": 180.0,
        },
    }
    return scene


def scene_triangle_total(mesh_info: dict, scene: dict) -> int:
    """Triangles drawn by the layout, counting instanced entities once each.

    An entity selects submeshes via its primitive list, so architecture split
    across three entities of courtyard.gltf is not counted three times.
    """
    total = 0
    for entity in scene["entities"]:
        info = mesh_info[Path(entity["mesh"]).stem]
        total += sum(info["primitives"][index]["triangles"]
                     for index in entity["primitives"])
    return total


# ---------------------------------------------------------------------------
# Main.
# ---------------------------------------------------------------------------


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def main() -> int:
    OUT_DIR.mkdir(parents=True, exist_ok=True)

    write_png(OUT_DIR / "stone_floor.png", 512, 512, stone_pixels(512))
    write_png(OUT_DIR / "brick_wall.png", 512, 512, brick_pixels(512))
    write_png(OUT_DIR / "dark_metal.png", 256, 256, metal_pixels(256))
    write_png(OUT_DIR / "accent_blue.png", 256, 256, accent_pixels(256))

    mesh_info = {}
    mesh_specs = [
        ("courtyard", build_courtyard, ["stone_floor", "brick_wall", "accent_blue"],
         ["stone_floor.png", "brick_wall.png", "accent_blue.png"]),
        ("column", build_column, ["stone_floor", "accent_blue"],
         ["stone_floor.png", "accent_blue.png"]),
        ("crate", build_crate, ["accent_blue", "dark_metal"],
         ["accent_blue.png", "dark_metal.png"]),
        ("sphere_metal", lambda: build_sphere("dark_metal"), ["dark_metal"],
         ["dark_metal.png"]),
        ("sphere_stone", lambda: build_sphere("stone_floor"), ["stone_floor"],
         ["stone_floor.png"]),
        ("statue", build_statue, ["stone_floor", "dark_metal", "accent_blue"],
         ["stone_floor.png", "dark_metal.png", "accent_blue.png"]),
    ]

    for name, builder, materials, textures in mesh_specs:
        parts = builder()
        mesh_info[name] = write_gltf(name, parts, materials, textures)

    scene = build_scene(mesh_info)
    (OUT_DIR / "scene.json").write_bytes((json.dumps(scene, indent=2) + "\n").encode("utf-8"))

    generated = sorted(
        path for path in OUT_DIR.iterdir()
        if path.is_file() and path.name != "manifest.json"
    )
    total_bytes = sum(path.stat().st_size for path in generated)
    unique_triangles = sum(info["triangles"] for info in mesh_info.values())
    scene_triangles = scene_triangle_total(mesh_info, scene)

    manifest = {
        "generator": "scripts/generate_demo_assets.py",
        "seed": SEED,
        "license": "CC0-1.0",
        "units": "meters",
        "coordinate_system": {"handedness": "right", "up": "+Y", "forward": "+Z"},
        "files": [
            {
                "path": path.name,
                "bytes": path.stat().st_size,
                "sha256": sha256_file(path),
            }
            for path in generated
        ],
        "meshes": {
            name: {
                "file": info["file"],
                "buffer": info["buffer"],
                "vertices": info["vertices"],
                "triangles": info["triangles"],
                "primitives": info["primitives"],
            }
            for name, info in mesh_info.items()
        },
        "scene": {
            "file": "scene.json",
            "entities": len(scene["entities"]),
            "instanced_triangles": scene_triangles,
        },
        "totals": {
            "bytes": total_bytes,
            "unique_mesh_triangles": unique_triangles,
            "scene_triangles": scene_triangles,
        },
    }
    (OUT_DIR / "manifest.json").write_bytes((json.dumps(manifest, indent=2) + "\n").encode("utf-8"))

    print(f"wrote {len(generated) + 1} files to {OUT_DIR}")
    print(f"  unique mesh triangles: {unique_triangles}")
    print(f"  scene triangles (with instances): {scene_triangles}")
    print(f"  total bytes: {total_bytes + (OUT_DIR / 'manifest.json').stat().st_size}")
    for name, info in mesh_info.items():
        print(f"  {name:14s} {info['triangles']:6d} tris  {info['vertices']:6d} verts")
    for path in generated + [OUT_DIR / "manifest.json"]:
        print(f"  {path.name:24s} {path.stat().st_size:8d}  {sha256_file(path)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

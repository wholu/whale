#!/usr/bin/env python3
"""Export the neutral same-scene benchmark as a self-contained glTF 2.0 file.

The geometry, transforms and materials mirror the `--scene neutral` branch in
samples/pbr/main.cpp. Keep the constants below in sync with that branch:

  * six UV spheres, radius 0.5, x = (i - 2.5) * 1.25, y = 0.55, z = 0
    metallic = i / 5, roughness = 0.12 + 0.76 * (i / 5)
  * three 1.2 m boxes at (-4.3, 0.6, 0.6), (4.3, 0.6, 0.6), (0.0, 0.6, -3.8)
  * 60 x 60 m checker floor (10 x 10 UV tiles), roughness 0.38
  * fixed camera at (0, 2.4, 8.0), yaw 0, pitch -0.16 rad, 55 deg vertical FOV
  * sun at 10:00, latitude 35 deg, equinox

The glTF embeds its buffer and the checker PNG as data URIs, so a single file can be
loaded by any glTF 2.0 runtime. The script also writes scene.json, the small set of
lighting/exposure values the Godot capture script needs; both files are generated.

No engine-specific formats are used outside the glTF `extras` block, which carries
the source values for documentation and tooling only.
"""

from __future__ import annotations

import argparse
import base64
import json
import math
import struct
from pathlib import Path

# --- neutral scene constants (mirror samples/pbr/main.cpp) -------------------
SPHERE_SEGMENTS = 48
SPHERE_RINGS = 24
SPHERE_RADIUS = 0.5
SPHERE_COUNT = 6
SPHERE_SPACING = 1.25
SPHERE_Y = 0.55
BOX_HALF_EXTENT = 0.6
BOX_POSITIONS = [(-4.3, 0.6, 0.6), (4.3, 0.6, 0.6), (0.0, 0.6, -3.8)]
BOX_COLORS = [(0.72, 0.16, 0.14), (0.18, 0.55, 0.24), (0.16, 0.28, 0.72)]
FLOOR_HALF_EXTENT = 2100.0
FLOOR_UV_TILES = 700.0
FLOOR_COLOR = 0.95
FLOOR_ROUGHNESS = 0.38
SPHERE_COLOR = 0.92
CAMERA_POSITION = (0.0, 2.4, 8.0)
CAMERA_YAW = 0.0
CAMERA_PITCH = -0.16
CAMERA_FOV_Y_DEGREES = 55.0
CAMERA_NEAR = 0.1
CAMERA_FAR = 2000.0
SUN_HOURS = 10.0
SUN_LATITUDE_DEGREES = 35.0
SUN_DECLINATION_DEGREES = 0.0

# Atmosphere constants copied from engine/renderer/include/whale/renderer/Atmosphere.h.
ATMOSPHERE = {
    "bottom_radius_km": 6360.0,
    "top_radius_km": 6420.0,
    "rayleigh_scattering": (5.802e-3, 13.558e-3, 33.100e-3),
    "rayleigh_scale_height_km": 8.0,
    "mie_scattering": (3.996e-3, 3.996e-3, 3.996e-3),
    "mie_extinction": (4.440e-3, 4.440e-3, 4.440e-3),
    "mie_scale_height_km": 1.2,
    "ozone_absorption": (0.650e-3, 1.881e-3, 0.085e-3),
    "ozone_center_km": 25.0,
    "ozone_half_width_km": 15.0,
}


def clamp(value: float, low: float, high: float) -> float:
    return max(low, min(high, value))


def smoothstep(edge0: float, edge1: float, x: float) -> float:
    if edge0 == edge1:
        return 0.0 if x < edge0 else 1.0
    t = clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def normalize(v: tuple[float, float, float]) -> tuple[float, float, float]:
    length = math.sqrt(sum(c * c for c in v))
    if length <= 1e-12:
        return (0.0, 0.0, 0.0)
    return tuple(c / length for c in v)  # type: ignore[return-value]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def scale(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def quat_from_columns(x_axis, y_axis, z_axis) -> list[float]:
    """Return a glTF quaternion [x, y, z, w] for a rotation matrix of column basis vectors."""
    m00, m01, m02 = x_axis[0], y_axis[0], z_axis[0]
    m10, m11, m12 = x_axis[1], y_axis[1], z_axis[1]
    m20, m21, m22 = x_axis[2], y_axis[2], z_axis[2]
    trace = m00 + m11 + m22
    if trace > 0.0:
        s = math.sqrt(trace + 1.0) * 2.0
        w = 0.25 * s
        x = (m21 - m12) / s
        y = (m02 - m20) / s
        z = (m10 - m01) / s
    elif m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2.0
        w = (m21 - m12) / s
        x = 0.25 * s
        y = (m01 + m10) / s
        z = (m02 + m20) / s
    elif m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2.0
        w = (m02 - m20) / s
        x = (m01 + m10) / s
        y = 0.25 * s
        z = (m12 + m21) / s
    else:
        s = math.sqrt(1.0 + m22 - m00 - m11) * 2.0
        w = (m10 - m01) / s
        x = (m02 + m20) / s
        y = (m12 + m21) / s
        z = 0.25 * s
    return [x, y, z, w]


def basis_from_forward(forward) -> list[float]:
    """Rotation whose local -Z is `forward` (glTF cameras look down -Z)."""
    z_axis = normalize(scale(forward, -1.0))
    x_axis = normalize(cross((0.0, 1.0, 0.0), z_axis))
    if x_axis == (0.0, 0.0, 0.0):
        x_axis = (1.0, 0.0, 0.0)
    y_axis = cross(z_axis, x_axis)
    return quat_from_columns(x_axis, y_axis, z_axis)


def basis_from_local_z(z_axis) -> list[float]:
    """Rotation whose local +Z is `z_axis` (glTF lights point down local -Z)."""
    z_axis = normalize(z_axis)
    x_axis = normalize(cross((0.0, 1.0, 0.0), z_axis))
    if x_axis == (0.0, 0.0, 0.0):
        x_axis = (1.0, 0.0, 0.0)
    y_axis = cross(z_axis, x_axis)
    return quat_from_columns(x_axis, y_axis, z_axis)


def time_of_day() -> dict:
    """Mirror of renderer::TimeOfDay::evaluate() at 10:00, latitude 35, equinox."""
    latitude = math.radians(SUN_LATITUDE_DEGREES)
    declination = math.radians(SUN_DECLINATION_DEGREES)
    hour_angle = (SUN_HOURS - 12.0) * (math.pi / 12.0)
    sin_elevation = math.sin(latitude) * math.sin(declination) + math.cos(latitude) * math.cos(
        declination
    ) * math.cos(hour_angle)
    elevation = math.asin(clamp(sin_elevation, -1.0, 1.0))
    cos_elevation = math.cos(elevation)
    if cos_elevation > 1e-5:
        sin_azimuth = -math.sin(hour_angle) * math.cos(declination) / cos_elevation
        cos_azimuth = (math.sin(declination) - sin_elevation * math.sin(latitude)) / max(
            cos_elevation * math.cos(latitude), 1e-5
        )
        azimuth = math.atan2(sin_azimuth, cos_azimuth)
    else:
        azimuth = math.pi if hour_angle < 0.0 else 0.0
    direction = (
        math.sin(azimuth) * cos_elevation,
        sin_elevation,
        -math.cos(azimuth) * cos_elevation,
    )
    color = transmittance_to_top(0.002, direction[1], 48)
    lum = color[0] * 0.2126 + color[1] * 0.7152 + color[2] * 0.0722
    above_horizon = smoothstep(-0.06, 0.10, direction[1])
    height_shape = 0.35 + 0.65 * clamp(direction[1] * 1.4, 0.0, 1.0)
    transmission_shape = 0.40 + 0.60 * lum
    illuminance = 20.0 * above_horizon * height_shape * transmission_shape
    direct_intensity = 2.8 * smoothstep(-0.06, 0.30, direction[1]) * transmission_shape
    ev100 = math.log2(max(illuminance, 0.25) / 18.0)
    exposure = 1.0 / math.exp2(ev100)  # 1.2 / (1.2 * 2^ev100)
    return {
        "hours": SUN_HOURS,
        "latitude_degrees": SUN_LATITUDE_DEGREES,
        "declination_degrees": SUN_DECLINATION_DEGREES,
        "direction": list(direction),
        "color": list(color),
        "illuminance": illuminance,
        "direct_intensity": direct_intensity,
        "elevation_degrees": math.degrees(elevation),
        "azimuth_degrees": math.degrees(azimuth) % 360.0,
        "ev100": ev100,
        "exposure": exposure,
    }


def sample_medium(height_km: float):
    height = max(height_km, 0.0)
    density_rayleigh = math.exp(-height / ATMOSPHERE["rayleigh_scale_height_km"])
    density_mie = math.exp(-height / ATMOSPHERE["mie_scale_height_km"])
    ozone_distance = abs(height - ATMOSPHERE["ozone_center_km"]) / ATMOSPHERE[
        "ozone_half_width_km"
    ]
    density_ozone = max(0.0, 1.0 - ozone_distance)
    rayleigh = tuple(c * density_rayleigh for c in ATMOSPHERE["rayleigh_scattering"])
    mie = tuple(c * density_mie for c in ATMOSPHERE["mie_scattering"])
    scattering = tuple(rayleigh[i] + mie[i] for i in range(3))
    extinction = tuple(
        scattering[i]
        + ATMOSPHERE["mie_extinction"][i] * density_mie
        + ATMOSPHERE["ozone_absorption"][i] * density_ozone
        for i in range(3)
    )
    return extinction


def transmittance_to_top(height_km: float, mu: float, steps: int):
    bottom = ATMOSPHERE["bottom_radius_km"]
    top = ATMOSPHERE["top_radius_km"]
    r = bottom + max(height_km, 0.0)
    b = r * mu
    c = r * r - bottom * bottom
    ground_disc = b * b - c
    if ground_disc >= 0.0:
        root = math.sqrt(ground_disc)
        near_root = -b - root
        far_root = -b + root
        if near_root > 0.0 or far_root > 0.0:
            return (0.0, 0.0, 0.0)
    c = r * r - top * top
    disc = b * b - c
    if disc < 0.0:
        return (0.0, 0.0, 0.0)
    distance = max(-b + math.sqrt(disc), 0.0)
    if distance <= 0.0:
        return (0.0, 0.0, 0.0)
    optical = [0.0, 0.0, 0.0]
    previous = 0.0
    for index in range(max(steps, 1)):
        u1 = (index + 1) / max(steps, 1)
        t1 = distance * u1 * u1
        dt = t1 - previous
        mid = 0.5 * (previous + t1)
        radial_sq = r * r + mid * mid + 2.0 * r * mid * mu
        height = max(math.sqrt(max(radial_sq, 0.0)) - bottom, 0.0)
        extinction = sample_medium(height)
        for channel in range(3):
            optical[channel] += extinction[channel] * dt
        previous = t1
    return tuple(math.exp(-value) for value in optical)


def build_sphere():
    vertices = []
    indices = []
    for ring in range(SPHERE_RINGS + 1):
        v = ring / SPHERE_RINGS
        phi = v * math.pi
        for segment in range(SPHERE_SEGMENTS + 1):
            u = segment / SPHERE_SEGMENTS
            theta = u * 2.0 * math.pi
            sin_phi = math.sin(phi)
            normal = (sin_phi * math.cos(theta), math.cos(phi), sin_phi * math.sin(theta))
            position = tuple(c * SPHERE_RADIUS for c in normal)
            vertices.append((position, normal, (u, v)))
    for ring in range(SPHERE_RINGS):
        for segment in range(SPHERE_SEGMENTS):
            a = ring * (SPHERE_SEGMENTS + 1) + segment
            b = a + SPHERE_SEGMENTS + 1
            # glTF front faces are counter-clockwise; reverse the sample's Vulkan winding.
            indices.extend((a, a + 1, b, a + 1, b + 1, b))
    return vertices, indices


def build_box():
    h = BOX_HALF_EXTENT
    faces = [
        ((0.0, 0.0, 1.0), [(-h, -h, h), (h, -h, h), (h, h, h), (-h, h, h)]),
        ((0.0, 0.0, -1.0), [(h, -h, -h), (-h, -h, -h), (-h, h, -h), (h, h, -h)]),
        ((1.0, 0.0, 0.0), [(h, -h, h), (h, -h, -h), (h, h, -h), (h, h, h)]),
        ((-1.0, 0.0, 0.0), [(-h, -h, -h), (-h, -h, h), (-h, h, h), (-h, h, -h)]),
        ((0.0, 1.0, 0.0), [(-h, h, h), (h, h, h), (h, h, -h), (-h, h, -h)]),
        ((0.0, -1.0, 0.0), [(-h, -h, -h), (h, -h, -h), (h, -h, h), (-h, -h, h)]),
    ]
    vertices = []
    indices = []
    for normal, corners in faces:
        base = len(vertices)
        for corner, position in enumerate(corners):
            u = 1.0 if corner in (1, 2) else 0.0
            v = 1.0 if corner >= 2 else 0.0
            vertices.append((position, normal, (u, v)))
        indices.extend((base, base + 1, base + 2, base, base + 2, base + 3))
    return vertices, indices


def build_plane():
    h = FLOOR_HALF_EXTENT
    uv = FLOOR_UV_TILES
    normal = (0.0, 1.0, 0.0)
    vertices = [
        ((-h, 0.0, -h), normal, (0.0, 0.0)),
        ((-h, 0.0, h), normal, (0.0, uv)),
        ((h, 0.0, h), normal, (uv, uv)),
        ((h, 0.0, -h), normal, (uv, 0.0)),
    ]
    indices = [0, 1, 2, 0, 2, 3]
    return vertices, indices


class BufferBuilder:
    def __init__(self):
        self.data = bytearray()
        self.views = []

    def add_view(self, payload: bytes, target: int) -> int:
        while len(self.data) % 4 != 0:
            self.data.append(0)
        offset = len(self.data)
        self.data.extend(payload)
        self.views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(payload), "target": target})
        return len(self.views) - 1


def add_mesh(gltf, buffers: BufferBuilder, vertices, indices, material: int, name: str) -> int:
    positions = b"".join(struct.pack("<3f", *v[0]) for v in vertices)
    normals = b"".join(struct.pack("<3f", *v[1]) for v in vertices)
    uvs = b"".join(struct.pack("<2f", *v[2]) for v in vertices)
    index_data = b"".join(struct.pack("<I", i) for i in indices)

    position_view = buffers.add_view(positions, 34962)
    normal_view = buffers.add_view(normals, 34962)
    uv_view = buffers.add_view(uvs, 34962)
    index_view = buffers.add_view(index_data, 34963)

    mins = [min(v[0][i] for v in vertices) for i in range(3)]
    maxs = [max(v[0][i] for v in vertices) for i in range(3)]
    position_accessor = len(gltf["accessors"])
    gltf["accessors"].append(
        {
            "bufferView": position_view,
            "componentType": 5126,
            "count": len(vertices),
            "type": "VEC3",
            "min": mins,
            "max": maxs,
        }
    )
    normal_accessor = len(gltf["accessors"])
    gltf["accessors"].append(
        {"bufferView": normal_view, "componentType": 5126, "count": len(vertices), "type": "VEC3"}
    )
    uv_accessor = len(gltf["accessors"])
    gltf["accessors"].append(
        {"bufferView": uv_view, "componentType": 5126, "count": len(vertices), "type": "VEC2"}
    )
    index_accessor = len(gltf["accessors"])
    gltf["accessors"].append(
        {"bufferView": index_view, "componentType": 5125, "count": len(indices), "type": "SCALAR"}
    )

    gltf["meshes"].append(
        {
            "name": name,
            "primitives": [
                {
                    "attributes": {
                        "POSITION": position_accessor,
                        "NORMAL": normal_accessor,
                        "TEXCOORD_0": uv_accessor,
                    },
                    "indices": index_accessor,
                    "material": material,
                }
            ],
        }
    )
    return len(gltf["meshes"]) - 1


def pbr_material(name: str, color, metallic: float, roughness: float, texture: int | None = None) -> dict:
    pbr = {
        "baseColorFactor": [color, color, color, 1.0] if isinstance(color, float) else [*color, 1.0],
        "metallicFactor": metallic,
        "roughnessFactor": roughness,
    }
    if texture is not None:
        pbr["baseColorTexture"] = {"index": texture}
    return {"name": name, "pbrMetallicRoughness": pbr, "doubleSided": False}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    root = Path(__file__).resolve().parents[2]
    parser.add_argument("--out", default=str(root / "tools" / "same-scene" / "neutral-scene.gltf"))
    parser.add_argument("--scene-json", default=str(root / "tools" / "same-scene" / "scene.json"))
    parser.add_argument("--checker", default=str(root / "assets" / "checker.png"))
    args = parser.parse_args()

    checker = Path(args.checker)
    if not checker.is_file():
        raise SystemExit(f"checker texture not found: {checker}")

    sun = time_of_day()

    gltf = {
        "asset": {"version": "2.0", "generator": "whale same-scene exporter"},
        "extensionsUsed": ["KHR_lights_punctual"],
        "scene": 0,
        "scenes": [{"name": "whale_neutral", "nodes": []}],
        "nodes": [],
        "meshes": [],
        "materials": [],
        "accessors": [],
        "bufferViews": [],
        "buffers": [],
        "images": [],
        "samplers": [],
        "textures": [],
        "cameras": [],
        "extensions": {"KHR_lights_punctual": {"lights": []}},
    }
    buffers = BufferBuilder()

    checker_bytes = checker.read_bytes()
    gltf["images"].append(
        {
            "name": "checker",
            "mimeType": "image/png",
            "uri": "data:image/png;base64," + base64.b64encode(checker_bytes).decode("ascii"),
        }
    )
    gltf["samplers"].append(
        {"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}
    )
    gltf["textures"].append({"sampler": 0, "source": 0})

    floor_material = len(gltf["materials"])
    gltf["materials"].append(
        pbr_material("whale_neutral_floor", FLOOR_COLOR, 0.0, FLOOR_ROUGHNESS, texture=0)
    )
    sphere_materials = []
    for index in range(SPHERE_COUNT):
        t = index / (SPHERE_COUNT - 1)
        sphere_materials.append(len(gltf["materials"]))
        gltf["materials"].append(
            pbr_material(f"whale_neutral_sphere_{index}", SPHERE_COLOR, t, 0.12 + 0.76 * t)
        )
    box_materials = []
    for index, color in enumerate(BOX_COLORS):
        box_materials.append(len(gltf["materials"]))
        gltf["materials"].append(pbr_material(f"whale_neutral_box_{index}", color, 0.0, 0.55))

    sphere_vertices, sphere_indices = build_sphere()
    box_vertices, box_indices = build_box()
    plane_vertices, plane_indices = build_plane()

    # Floor node.
    floor_mesh = add_mesh(gltf, buffers, plane_vertices, plane_indices, floor_material, "whale_neutral_floor")
    gltf["nodes"].append({"name": "whale_neutral_floor", "mesh": floor_mesh})
    gltf["scenes"][0]["nodes"].append(len(gltf["nodes"]) - 1)

    for index in range(SPHERE_COUNT):
        mesh = add_mesh(
            gltf,
            buffers,
            sphere_vertices,
            sphere_indices,
            sphere_materials[index],
            f"whale_neutral_sphere_{index}",
        )
        x = (index - 2.5) * SPHERE_SPACING
        gltf["nodes"].append(
            {"name": f"whale_neutral_sphere_{index}", "mesh": mesh, "translation": [x, SPHERE_Y, 0.0]}
        )
        gltf["scenes"][0]["nodes"].append(len(gltf["nodes"]) - 1)

    for index, position in enumerate(BOX_POSITIONS):
        mesh = add_mesh(
            gltf, buffers, box_vertices, box_indices, box_materials[index], f"whale_neutral_box_{index}"
        )
        gltf["nodes"].append(
            {"name": f"whale_neutral_box_{index}", "mesh": mesh, "translation": list(position)}
        )
        gltf["scenes"][0]["nodes"].append(len(gltf["nodes"]) - 1)

    # Camera node: glTF cameras look down local -Z.
    forward = (
        math.sin(CAMERA_YAW) * math.cos(CAMERA_PITCH),
        math.sin(CAMERA_PITCH),
        -math.cos(CAMERA_YAW) * math.cos(CAMERA_PITCH),
    )
    gltf["cameras"].append(
        {
            "name": "whale_neutral_camera",
            "type": "perspective",
            "perspective": {
                "yfov": math.radians(CAMERA_FOV_Y_DEGREES),
                "znear": CAMERA_NEAR,
                "zfar": CAMERA_FAR,
                "aspectRatio": 16.0 / 9.0,
            },
        }
    )
    gltf["nodes"].append(
        {
            "name": "whale_neutral_camera",
            "camera": 0,
            "translation": list(CAMERA_POSITION),
            "rotation": basis_from_forward(forward),
        }
    )
    gltf["scenes"][0]["nodes"].append(len(gltf["nodes"]) - 1)

    # Directional sun. glTF lights emit along local -Z, so +Z points at the sun.
    gltf["extensions"]["KHR_lights_punctual"]["lights"].append(
        {
            "name": "whale_neutral_sun",
            "type": "directional",
            "color": list(sun["color"]),
            "intensity": sun["direct_intensity"],
        }
    )
    gltf["nodes"].append(
        {
            "name": "whale_neutral_sun",
            "rotation": basis_from_local_z(sun["direction"]),
            "extensions": {"KHR_lights_punctual": {"light": 0}},
        }
    )
    gltf["scenes"][0]["nodes"].append(len(gltf["nodes"]) - 1)

    gltf["scenes"][0]["extras"] = {
        "whale_neutral_scene": 1,
        "camera": {
            "position": list(CAMERA_POSITION),
            "forward": list(forward),
            "fov_y_degrees": CAMERA_FOV_Y_DEGREES,
            "near": CAMERA_NEAR,
            "far": CAMERA_FAR,
        },
        "sun": sun,
        "floor_uv_tiles": FLOOR_UV_TILES,
        "sphere_count": SPHERE_COUNT,
        "box_count": 3,
    }

    while len(buffers.data) % 4 != 0:
        buffers.data.append(0)
    gltf["buffers"].append(
        {
            "byteLength": len(buffers.data),
            "uri": "data:application/octet-stream;base64,"
            + base64.b64encode(bytes(buffers.data)).decode("ascii"),
        }
    )
    gltf["bufferViews"] = buffers.views

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(gltf, indent=2) + "\n", encoding="utf-8", newline="\n")

    scene = {
        "schema": 1,
        "scene": "neutral",
        "camera": gltf["scenes"][0]["extras"]["camera"],
        "sun": sun,
        "tonemap": {
            "operator": "aces",
            "exposure": sun["exposure"],
            "white_point": 1.0,
        },
        "sky": {
            "top_color": [0.20, 0.36, 0.70],
            "horizon_color": [0.62, 0.72, 0.86],
            "ground_bottom_color": [0.16, 0.15, 0.14],
            "ground_horizon_color": [0.62, 0.72, 0.86],
            "sun_angle_max_degrees": 20.0,
            "sun_curve": 0.15,
        },
    }
    scene_path = Path(args.scene_json)
    scene_path.parent.mkdir(parents=True, exist_ok=True)
    scene_path.write_text(json.dumps(scene, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(
        f"wrote {out} ({out.stat().st_size} bytes) and {scene_path}; "
        f"sun elev {sun['elevation_degrees']:.2f} deg, EV100 {sun['ev100']:.3f}, "
        f"exposure {sun['exposure']:.3f}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

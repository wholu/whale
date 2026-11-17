#!/usr/bin/env python3
"""Validate the self-authored M14 demo assets.

Checks, for every assets/demo/*.gltf:
  * JSON parses and declares glTF 2.0;
  * buffers load and bufferViews stay inside them;
  * every accessor (used or not) stays inside its bufferView;
  * indices are 32-bit, their count is a multiple of three, and every index
    stays inside the POSITION accessor;
  * POSITION/NORMAL/TEXCOORD_0/TANGENT exist with matching counts;
  * each triangle's winding agrees with its vertex normals;
  * material base-colour textures resolve to existing PNGs <= 1024x1024;
  * one mesh, one node, one triangle primitive per material.

It also checks scene.json (references, transforms, colliders, required counts),
manifest.json (SHA-256 and byte size of every generated file), and the total
asset size (10 MiB limit).

    python scripts/validate_demo_assets.py

Exit status 0 = pass, 1 = at least one failure.
"""

from __future__ import annotations

import hashlib
import json
import math
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ASSET_DIR = ROOT / "assets" / "demo"
LIMIT_BYTES = 10 * 1024 * 1024
MAX_TEXTURE = 1024

COMPONENT_BYTES = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
COMPONENT_NAMES = {5120: "i8", 5121: "u8", 5122: "i16", 5123: "u16",
                   5125: "u32", 5126: "f32"}
TYPE_COMPONENTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4,
                   "MAT2": 4, "MAT3": 9, "MAT4": 16}

EXPECTED_MESHES = {
    "courtyard.gltf", "column.gltf", "crate.gltf",
    "sphere_metal.gltf", "sphere_stone.gltf", "statue.gltf",
}


class Report:
    def __init__(self) -> None:
        self.errors: list[str] = []
        self.lines: list[str] = []

    def ok(self, message: str) -> None:
        self.lines.append(f"[ok]   {message}")

    def fail(self, message: str) -> None:
        self.errors.append(message)
        self.lines.append(f"[fail] {message}")

    def check(self, condition: bool, message: str, quiet: bool = False) -> bool:
        if condition:
            if not quiet:
                self.ok(message)
        else:
            self.fail(message)
        return condition


def load_json(path: Path, report: Report):
    try:
        return json.loads(path.read_bytes().decode("utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        report.fail(f"{path.name}: cannot parse JSON ({error})")
        return None


def png_size(path: Path) -> tuple[int, int] | None:
    try:
        data = path.read_bytes()
    except OSError:
        return None
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        return None
    width, height = struct.unpack(">II", data[16:24])
    return width, height


def read_indices(accessor: dict, view: dict, buffers: list[bytes]) -> list[int]:
    component = accessor["componentType"]
    size = COMPONENT_BYTES[component]
    count = accessor["count"]
    stride = view.get("byteStride", size)
    start = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    buffer = buffers[view["buffer"]]
    codes = {1: "B", 2: "H", 4: "I"}[size]
    return [struct.unpack_from("<" + codes, buffer, start + index * stride)[0]
            for index in range(count)]


def read_floats(accessor: dict, view: dict, buffers: list[bytes], components: int):
    count = accessor["count"]
    element_size = 4 * components
    stride = view.get("byteStride", element_size)
    start = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
    buffer = buffers[view["buffer"]]
    values = []
    for index in range(count):
        values.append(struct.unpack_from("<" + "f" * components, buffer,
                                         start + index * stride))
    return values


def validate_gltf(path: Path, report: Report) -> dict | None:
    data = load_json(path, report)
    if data is None:
        return None

    name = path.name
    if not report.check(data.get("asset", {}).get("version") == "2.0",
                        f"{name}: asset.version is 2.0"):
        return None

    buffers_json = data.get("buffers", [])
    if not report.check(len(buffers_json) == 1, f"{name}: exactly one buffer"):
        return None

    buffers = []
    for buffer in buffers_json:
        uri = buffer.get("uri", "")
        if uri.startswith(("http://", "https://")) or ".." in Path(uri).parts:
            report.fail(f"{name}: buffer URI must stay inside the asset directory ({uri})")
            return None
        buffer_path = path.parent / uri
        if not report.check(buffer_path.is_file(), f"{name}: buffer {uri} exists"):
            return None
        payload = buffer_path.read_bytes()
        if not report.check(len(payload) >= buffer.get("byteLength", 0),
                            f"{name}: buffer {uri} is at least byteLength bytes"):
            return None
        buffers.append(payload)

    views = data.get("bufferViews", [])
    for index, view in enumerate(views):
        buffer_index = view.get("buffer", 0)
        start = view.get("byteOffset", 0)
        length = view.get("byteLength", 0)
        if not report.check(0 <= buffer_index < len(buffers),
                            f"{name}: bufferView[{index}] references a valid buffer",
                            quiet=True):
            continue
        report.check(start >= 0 and length >= 0 and start + length <= len(buffers[buffer_index]),
                     f"{name}: bufferView[{index}] inside buffer ({start}+{length})",
                     quiet=True)

    accessors = data.get("accessors", [])
    for index, accessor in enumerate(accessors):
        view_index = accessor.get("bufferView")
        if view_index is None:
            report.fail(f"{name}: accessor[{index}] has no bufferView (sparse is unsupported)")
            continue
        if not report.check(0 <= view_index < len(views),
                            f"{name}: accessor[{index}] references a valid bufferView",
                            quiet=True):
            continue
        view = views[view_index]
        component = accessor.get("componentType")
        kind = accessor.get("type")
        if component not in COMPONENT_BYTES or kind not in TYPE_COMPONENTS:
            report.fail(f"{name}: accessor[{index}] has an unsupported format")
            continue
        components = TYPE_COMPONENTS[kind]
        element_size = COMPONENT_BYTES[component] * components
        stride = view.get("byteStride", element_size)
        count = accessor.get("count", 0)
        accessor_offset = accessor.get("byteOffset", 0)
        last = accessor_offset + (count - 1) * stride + element_size if count > 0 else 0
        within = (0 <= accessor_offset <= view.get("byteLength", 0)
                  and last <= view.get("byteLength", 0)
                  and stride >= element_size)
        report.check(within,
                     f"{name}: accessor[{index}] {kind} x{count} inside bufferView "
                     f"({accessor_offset}+{last}/{view.get('byteLength', 0)})",
                     quiet=True)

    report.check(len(data.get("meshes", [])) == 1, f"{name}: one mesh (engine loader)")
    report.check(len(data.get("nodes", [])) == 1, f"{name}: one node (engine loader)")

    materials = data.get("materials", [])
    textures = data.get("textures", [])
    images = data.get("images", [])
    material_names = []
    for index, material in enumerate(materials):
        pbr = material.get("pbrMetallicRoughness", {})
        if "metallicFactor" not in pbr or "roughnessFactor" not in pbr:
            report.fail(f"{name}: material[{index}] needs constant metallic/roughness")
        material_names.append(material.get("name", f"material_{index}"))

    referenced_images = set()
    for index, material in enumerate(materials):
        view = material.get("pbrMetallicRoughness", {}).get("baseColorTexture")
        if view is None:
            report.fail(f"{name}: material[{index}] has no base colour texture")
            continue
        texture_index = view.get("index", -1)
        if not report.check(0 <= texture_index < len(textures),
                            f"{name}: material[{index}] texture index valid", quiet=True):
            continue
        source = textures[texture_index].get("source", -1)
        if not report.check(0 <= source < len(images),
                            f"{name}: material[{index}] image index valid", quiet=True):
            continue
        uri = images[source].get("uri", "")
        if uri.startswith(("http://", "https://")) or ".." in Path(uri).parts:
            report.fail(f"{name}: image URI must stay inside the asset directory ({uri})")
            continue
        image_path = path.parent / uri
        if not report.check(image_path.is_file(), f"{name}: image {uri} exists", quiet=True):
            continue
        size = png_size(image_path)
        if not report.check(size is not None, f"{name}: image {uri} is a PNG", quiet=True):
            continue
        width, height = size
        report.check(0 < width <= MAX_TEXTURE and 0 < height <= MAX_TEXTURE,
                     f"{name}: image {uri} is {width}x{height} (<= {MAX_TEXTURE})",
                     quiet=True)
        referenced_images.add(source)

    mesh = data["meshes"][0]
    primitives = mesh.get("primitives", [])
    report.check(len(primitives) > 0, f"{name}: mesh has primitives")

    triangles = 0
    vertices = 0
    reversed_faces = 0
    degenerate = 0
    for primitive_index, primitive in enumerate(primitives):
        attributes = primitive.get("attributes", {})
        required = {"POSITION": "VEC3", "NORMAL": "VEC3",
                    "TEXCOORD_0": "VEC2", "TANGENT": "VEC4"}
        missing = [key for key in required if key not in attributes]
        if not report.check(not missing,
                            f"{name}: primitive[{primitive_index}] has POSITION/NORMAL/"
                            f"TEXCOORD_0/TANGENT", quiet=True):
            continue
        position_index = attributes["POSITION"]
        position_accessor = accessors[position_index]
        vertex_count = position_accessor["count"]
        vertices = max(vertices, vertex_count)
        for key, expected_type in required.items():
            accessor = accessors[attributes[key]]
            report.check(accessor.get("type") == expected_type,
                         f"{name}: primitive[{primitive_index}] {key} is {expected_type}",
                         quiet=True)
            report.check(accessor.get("count") == vertex_count,
                         f"{name}: primitive[{primitive_index}] {key} count matches POSITION",
                         quiet=True)

        index_accessor = accessors[primitive["indices"]]
        report.check(index_accessor.get("componentType") == 5125,
                     f"{name}: primitive[{primitive_index}] uses 32-bit indices",
                     quiet=True)
        report.check(index_accessor.get("count", 0) % 3 == 0,
                     f"{name}: primitive[{primitive_index}] index count is a multiple of 3",
                     quiet=True)

        material_index = primitive.get("material", -1)
        report.check(0 <= material_index < len(materials),
                     f"{name}: primitive[{primitive_index}] material index valid",
                     quiet=True)
        report.check(primitive.get("mode", 4) == 4,
                     f"{name}: primitive[{primitive_index}] is TRIANGLES", quiet=True)

        view = views[index_accessor["bufferView"]]
        indices = read_indices(index_accessor, view, buffers)
        if indices and report.check(max(indices) < vertex_count,
                                    f"{name}: primitive[{primitive_index}] indices in range "
                                    f"(max {max(indices)} < {vertex_count})"):
            if min(indices) < 0:
                report.fail(f"{name}: primitive[{primitive_index}] has a negative index")

        positions_accessor = accessors[position_index]
        positions = read_floats(positions_accessor, views[positions_accessor["bufferView"]],
                                buffers, 3)
        normals_accessor = accessors[attributes["NORMAL"]]
        normals = read_floats(normals_accessor, views[normals_accessor["bufferView"]],
                              buffers, 3)

        for triangle in range(0, len(indices) - 2, 3):
            ia, ib, ic = indices[triangle], indices[triangle + 1], indices[triangle + 2]
            pa, pb, pc = positions[ia], positions[ib], positions[ic]
            e1 = (pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2])
            e2 = (pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2])
            face = (e1[1] * e2[2] - e1[2] * e2[1],
                    e1[2] * e2[0] - e1[0] * e2[2],
                    e1[0] * e2[1] - e1[1] * e2[0])
            length = math.sqrt(face[0] ** 2 + face[1] ** 2 + face[2] ** 2)
            if length < 1.0e-10:
                degenerate += 1
                continue
            average = (normals[ia][0] + normals[ib][0] + normals[ic][0],
                       normals[ia][1] + normals[ib][1] + normals[ic][1],
                       normals[ia][2] + normals[ib][2] + normals[ic][2])
            if face[0] * average[0] + face[1] * average[1] + face[2] * average[2] <= 0.0:
                reversed_faces += 1
        triangles += len(indices) // 3

    report.check(reversed_faces == 0,
                 f"{name}: winding matches normals ({reversed_faces} reversed, "
                 f"{degenerate} degenerate)")
    report.check(triangles > 0, f"{name}: triangle count {triangles}")
    report.ok(f"{name}: {vertices} vertices, {triangles} triangles, "
              f"{len(materials)} materials, {len(referenced_images)} textures")

    return {
        "mesh": name,
        "vertices": vertices,
        "triangles": triangles,
        "materials": material_names,
        "primitive_materials": [
            material_names[primitive.get("material", 0)]
            for primitive in primitives
        ],
        "texture_count": len(referenced_images),
    }


def validate_scene(scene: dict, mesh_details: dict, report: Report) -> int:
    report.check(scene.get("units") == "meters", "scene.json: units are metres")
    system = scene.get("coordinate_system", {})
    report.check(system.get("handedness") == "right"
                 and system.get("up") == "+Y" and system.get("forward") == "+Z",
                 "scene.json: right-handed, Y-up, +Z forward")

    assets = scene.get("assets", {})
    for mesh in EXPECTED_MESHES:
        report.check(mesh in assets, f"scene.json: references {mesh}")

    entities = scene.get("entities", [])
    names = [entity.get("name") for entity in entities]
    report.check(len(names) == len(set(names)), "scene.json: entity names are unique")

    counts = {"column.gltf": 0, "crate.gltf": 0, "sphere_metal.gltf": 0,
              "sphere_stone.gltf": 0, "statue.gltf": 0}

    for entity in entities:
        entity_name = entity.get("name", "<unnamed>")
        mesh = entity.get("mesh")
        if not report.check(mesh in mesh_details,
                            f"scene.json: {entity_name} mesh exists ({mesh})",
                            quiet=True):
            continue
        details = mesh_details[mesh]
        primitives = entity.get("primitives", [])
        report.check(len(primitives) > 0
                     and all(0 <= index < len(details["primitive_materials"])
                             for index in primitives),
                     f"scene.json: {entity_name} primitive indices valid", quiet=True)
        report.check(entity.get("primitive") in primitives,
                     f"scene.json: {entity_name} primary primitive is in the list",
                     quiet=True)
        material = entity.get("material")
        report.check(material in details["materials"],
                     f"scene.json: {entity_name} material {material} exists in {mesh}",
                     quiet=True)

        transform = entity.get("transform", {})
        translation = transform.get("translation", [])
        rotation = transform.get("rotation", [])
        scale = transform.get("scale", [])
        report.check(len(translation) == 3 and all(isinstance(v, (int, float))
                                                   for v in translation),
                     f"scene.json: {entity_name} translation is 3 numbers", quiet=True)
        report.check(len(rotation) == 4
                     and abs(sum(v * v for v in rotation) - 1.0) < 1.0e-3,
                     f"scene.json: {entity_name} rotation is a unit quaternion", quiet=True)
        report.check(len(scale) == 3 and all(v > 0.0 for v in scale),
                     f"scene.json: {entity_name} scale is positive", quiet=True)
        if entity_name.startswith("Dynamics/Sphere"):
            report.check(0.5 <= max(scale) <= 1.2,
                         f"scene.json: {entity_name} diameter {max(scale):.2f} m "
                         f"is within 0.5-1.2 m", quiet=True)

        body = entity.get("rigid_body")
        if body is not None:
            shape = body.get("type")
            report.check(shape in {"static", "box", "sphere"},
                         f"scene.json: {entity_name} rigid_body shape is static/box/sphere",
                         quiet=True)
            if shape == "box":
                half = body.get("half_extents", [])
                report.check(len(half) == 3 and all(v > 0.0 for v in half),
                             f"scene.json: {entity_name} box half extents are positive",
                             quiet=True)
            if shape == "sphere":
                report.check(body.get("radius", 0.0) > 0.0,
                             f"scene.json: {entity_name} sphere radius is positive",
                             quiet=True)
            if body.get("motion") == "dynamic":
                report.check(body.get("mass", 0.0) > 0.0,
                             f"scene.json: {entity_name} dynamic body has mass", quiet=True)

        if mesh in counts:
            counts[mesh] += 1

    report.check(counts["column.gltf"] == 6,
                 f"scene.json: 6 columns ({counts['column.gltf']})")
    report.check(counts["crate.gltf"] == 8,
                 f"scene.json: 8 crates ({counts['crate.gltf']})")
    spheres = counts["sphere_metal.gltf"] + counts["sphere_stone.gltf"]
    report.check(spheres == 6, f"scene.json: 6 spheres ({spheres})")
    report.check(counts["statue.gltf"] == 1,
                 f"scene.json: 1 statue ({counts['statue.gltf']})")

    lights = scene.get("lights", [])
    report.check(any(light.get("type") == "directional" for light in lights),
                 "scene.json: has a directional sun")
    report.check(sum(1 for light in lights if light.get("type") == "point") >= 1,
                 "scene.json: has at least one accent point light")
    for light in lights:
        if light.get("type") == "directional":
            direction = light.get("direction", [0.0, 0.0, 0.0])
            length = math.sqrt(sum(value * value for value in direction))
            report.check(abs(length - 1.0) < 1.0e-3,
                         "scene.json: sun direction is normalized")

    cameras = scene.get("cameras", [])
    report.check(len(cameras) >= 3, f"scene.json: camera hints ({len(cameras)})")
    for camera in cameras:
        report.check(len(camera.get("position", [])) == 3
                     and len(camera.get("target", [])) == 3,
                     f"scene.json: {camera.get('name')} has position and target")
        report.check(0.0 < camera.get("fov_degrees", 0.0) < 180.0,
                     f"scene.json: {camera.get('name')} FOV is valid")

    total = 0
    for entity in entities:
        details = mesh_details[entity["mesh"]]
        total += sum(details["triangle_counts"][index]
                     for index in entity["primitives"])
    report.check(20_000 <= total <= 80_000,
                 f"scene.json: {total} instanced triangles (20k-80k budget)")
    return total


def validate_manifest(report: Report) -> None:
    manifest = load_json(ASSET_DIR / "manifest.json", report)
    if manifest is None:
        return
    entries = manifest.get("files", [])
    listed = set()
    hash_failures = 0
    for entry in entries:
        name = entry.get("path", "")
        listed.add(name)
        path = ASSET_DIR / name
        if not report.check(path.is_file(), f"manifest: {name} exists", quiet=True):
            continue
        payload = path.read_bytes()
        if not report.check(len(payload) == entry.get("bytes"),
                            f"manifest: {name} byte size matches", quiet=True):
            hash_failures += 1
        if not report.check(hashlib.sha256(payload).hexdigest() == entry.get("sha256"),
                            f"manifest: {name} SHA-256 matches", quiet=True):
            hash_failures += 1
    on_disk = {path.name for path in ASSET_DIR.iterdir()
               if path.is_file() and path.name != "manifest.json"}
    report.check(listed == on_disk,
                 f"manifest: lists every generated file ({len(listed)} entries)",
                 quiet=True)
    report.ok(f"manifest: {len(entries)} files hashed, {hash_failures} mismatches")
    total_listed = sum((ASSET_DIR / name).stat().st_size for name in listed
                       if (ASSET_DIR / name).is_file())
    report.check(manifest.get("totals", {}).get("bytes", -1) == total_listed,
                 "manifest: total byte count matches", quiet=True)


def main() -> int:
    report = Report()
    print("M14 demo asset validation")
    print(f"directory: {ASSET_DIR}")

    gltf_paths = sorted(ASSET_DIR.glob("*.gltf"))
    present = {path.name for path in gltf_paths}
    report.check(present == EXPECTED_MESHES,
                 f"glTF set is complete ({len(present)} files)")

    mesh_details = {}
    for path in gltf_paths:
        detail = validate_gltf(path, report)
        if detail is not None:
            detail["triangle_counts"] = detail.get("triangle_counts", [])
            mesh_details[path.name] = detail

    # Fill per-primitive triangle counts from the accessors for the scene total.
    for path in gltf_paths:
        detail = mesh_details.get(path.name)
        if detail is None:
            continue
        data = json.loads(path.read_bytes().decode("utf-8"))
        counts = []
        for primitive in data["meshes"][0]["primitives"]:
            accessor = data["accessors"][primitive["indices"]]
            counts.append(accessor["count"] // 3)
        detail["triangle_counts"] = counts

    scene = load_json(ASSET_DIR / "scene.json", report)
    scene_triangles = 0
    if scene is not None:
        scene_triangles = validate_scene(scene, mesh_details, report)

    all_materials = set()
    for detail in mesh_details.values():
        all_materials.update(detail["materials"])
    report.check(len(all_materials) == 4,
                 f"shared material palette has 4 materials ({sorted(all_materials)})")

    validate_manifest(report)

    total_bytes = sum(path.stat().st_size for path in ASSET_DIR.iterdir() if path.is_file())
    report.check(total_bytes <= LIMIT_BYTES,
                 f"total size {total_bytes / (1024 * 1024):.2f} MiB (<= 10 MiB)")

    for line in report.lines:
        print(line)
    print()
    if report.errors:
        print(f"FAIL: {len(report.errors)} problem(s)")
        return 1
    unique = sum(detail["triangles"] for detail in mesh_details.values())
    entity_count = len(scene.get("entities", [])) if scene is not None else 0
    print(f"PASS: {len(mesh_details)} glTF meshes, {entity_count} entities, "
          f"{scene_triangles} instanced triangles, {unique} unique triangles, "
          f"{total_bytes} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

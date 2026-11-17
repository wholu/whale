"""Generate a self-authored low-poly rigged character for the M10 sample.

The output is deliberately boring glTF: one mesh with boxes rigidly weighted to
15 bones, inverse bind matrices, and two looping clips (idle, walk). No external
assets are involved. Run from the repository root:

    python scripts/generate_character_gltf.py
"""

from __future__ import annotations

import json
import math
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ASSET_DIR = ROOT / "assets"
GLTF_PATH = ASSET_DIR / "character.gltf"
BIN_PATH = ASSET_DIR / "character.bin"


def quat_x(angle: float) -> list[float]:
    half = angle * 0.5
    return [math.sin(half), 0.0, 0.0, math.cos(half)]


def quat_y(angle: float) -> list[float]:
    half = angle * 0.5
    return [0.0, math.sin(half), 0.0, math.cos(half)]


def quat_z(angle: float) -> list[float]:
    half = angle * 0.5
    return [0.0, 0.0, math.sin(half), math.cos(half)]


def quat_mul(a: list[float], b: list[float]) -> list[float]:
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return [
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ]


# name, parent, world bind position
BONES = [
    ("hips", -1, (0.0, 1.05, 0.0)),
    ("spine", 0, (0.0, 1.25, 0.0)),
    ("head", 1, (0.0, 1.62, 0.0)),
    ("upper_arm_l", 1, (0.28, 1.45, 0.0)),
    ("lower_arm_l", 3, (0.28, 1.15, 0.0)),
    ("hand_l", 4, (0.28, 0.88, 0.0)),
    ("upper_arm_r", 1, (-0.28, 1.45, 0.0)),
    ("lower_arm_r", 6, (-0.28, 1.15, 0.0)),
    ("hand_r", 7, (-0.28, 0.88, 0.0)),
    ("thigh_l", 0, (0.12, 0.98, 0.0)),
    ("calf_l", 9, (0.12, 0.55, 0.0)),
    ("foot_l", 10, (0.12, 0.12, 0.0)),
    ("thigh_r", 0, (-0.12, 0.98, 0.0)),
    ("calf_r", 12, (-0.12, 0.55, 0.0)),
    ("foot_r", 13, (-0.12, 0.12, 0.0)),
]

# bone name -> (box center, half extents)
BOXES = {
    "hips": ((0.0, 1.05, 0.0), (0.22, 0.10, 0.14)),
    "spine": ((0.0, 1.30, 0.0), (0.20, 0.17, 0.13)),
    "head": ((0.0, 1.68, 0.0), (0.14, 0.14, 0.14)),
    "upper_arm_l": ((0.28, 1.30, 0.0), (0.055, 0.15, 0.055)),
    "lower_arm_l": ((0.28, 1.015, 0.0), (0.048, 0.135, 0.048)),
    "hand_l": ((0.28, 0.815, 0.0), (0.06, 0.075, 0.05)),
    "upper_arm_r": ((-0.28, 1.30, 0.0), (0.055, 0.15, 0.055)),
    "lower_arm_r": ((-0.28, 1.015, 0.0), (0.048, 0.135, 0.048)),
    "hand_r": ((-0.28, 0.815, 0.0), (0.06, 0.075, 0.05)),
    "thigh_l": ((0.12, 0.765, 0.0), (0.075, 0.215, 0.075)),
    "calf_l": ((0.12, 0.335, 0.0), (0.06, 0.215, 0.06)),
    "foot_l": ((0.12, 0.07, 0.06), (0.07, 0.07, 0.14)),
    "thigh_r": ((-0.12, 0.765, 0.0), (0.075, 0.215, 0.075)),
    "calf_r": ((-0.12, 0.335, 0.0), (0.06, 0.215, 0.06)),
    "foot_r": ((-0.12, 0.07, 0.06), (0.07, 0.07, 0.14)),
}

FACES = [
    ((0.0, 0.0, 1.0), [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]),
    ((0.0, 0.0, -1.0), [(1, -1, -1), (-1, -1, -1), (-1, 1, -1), (1, 1, -1)]),
    ((1.0, 0.0, 0.0), [(1, -1, 1), (1, -1, -1), (1, 1, -1), (1, 1, 1)]),
    ((-1.0, 0.0, 0.0), [(-1, -1, -1), (-1, -1, 1), (-1, 1, 1), (-1, 1, -1)]),
    ((0.0, 1.0, 0.0), [(-1, 1, 1), (1, 1, 1), (1, 1, -1), (-1, 1, -1)]),
    ((0.0, -1.0, 0.0), [(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)]),
]

BONE_INDEX = {name: index for index, (name, _, _) in enumerate(BONES)}
MESH_NODE = len(BONES)

positions: list[float] = []
normals: list[float] = []
uvs: list[float] = []
joints: list[float] = []
weights: list[float] = []
indices: list[int] = []

for bone_name, _, _ in BONES:
    center, half = BOXES[bone_name]
    bone = BONE_INDEX[bone_name]
    for normal, corners in FACES:
        base = len(positions) // 3
        for corner in corners:
            positions.extend(
                [
                    center[0] + corner[0] * half[0],
                    center[1] + corner[1] * half[1],
                    center[2] + corner[2] * half[2],
                ]
            )
            normals.extend(normal)
            uvs.extend([1.0 if corner[0] > 0 else 0.0, 1.0 if corner[1] > 0 else 0.0])
            joints.extend([float(bone), 0.0, 0.0, 0.0])
            weights.extend([1.0, 0.0, 0.0, 0.0])
        indices.extend([base, base + 2, base + 1, base, base + 3, base + 2])

inverse_binds: list[float] = []
for _, _, position in BONES:
    inverse_binds.extend(
        [
            1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0,
            -position[0], -position[1], -position[2], 1.0,
        ]
    )


def rotation_keys(name: str, angles: list[float], axis: str) -> list[list[float]]:
    quat = {"x": quat_x, "y": quat_y, "z": quat_z}[axis]
    return [quat(angle) for angle in angles]


CLIPS = [
    (
        "idle_loop",
        2.0,
        {
            "hips": {"translation": [(0.0, 1.05 + dy, 0.0) for dy in (0.0, 0.012, 0.0, -0.012, 0.0)]},
            "spine": {"rotation_z": [0.0, 0.03, 0.0, -0.03, 0.0]},
            "head": {"rotation_z": [0.0, -0.03, 0.0, 0.03, 0.0]},
            "upper_arm_l": {"rotation_x": [0.0, 0.06, 0.0, -0.06, 0.0]},
            "upper_arm_r": {"rotation_x": [0.0, -0.06, 0.0, 0.06, 0.0]},
        },
    ),
    (
        "walk_loop",
        1.0,
        {
            "hips": {"translation": [(0.0, 1.05 + dy, 0.0) for dy in (0.0, 0.025, 0.0, 0.025, 0.0)]},
            "spine": {"rotation_y": [0.0, 0.05, 0.0, -0.05, 0.0]},
            "thigh_l": {"rotation_x": [0.45, 0.0, -0.45, 0.0, 0.45]},
            "thigh_r": {"rotation_x": [-0.45, 0.0, 0.45, 0.0, -0.45]},
            "calf_l": {"rotation_x": [0.08, 0.55, 0.08, 0.18, 0.08]},
            "calf_r": {"rotation_x": [0.08, 0.18, 0.08, 0.55, 0.08]},
            "upper_arm_l": {"rotation_x": [-0.40, 0.0, 0.40, 0.0, -0.40]},
            "upper_arm_r": {"rotation_x": [0.40, 0.0, -0.40, 0.0, 0.40]},
            "lower_arm_l": {"rotation_x": [0.20, 0.35, 0.20, 0.10, 0.20]},
            "lower_arm_r": {"rotation_x": [0.20, 0.10, 0.20, 0.35, 0.20]},
        },
    ),
]

blob = bytearray()
buffer_views: list[dict] = []
accessors: list[dict] = []


def align(data: bytearray, alignment: int = 4) -> None:
    while len(data) % alignment:
        data.append(0)


def add_view(data: bytes, target: int | None = None) -> int:
    align(blob)
    view = {"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)}
    if target is not None:
        view["target"] = target
    blob.extend(data)
    buffer_views.append(view)
    return len(buffer_views) - 1


def add_accessor(view: int, component_type: int, count: int, kind: str, *, minmax=None, normalized=False) -> int:
    accessor = {
        "bufferView": view,
        "componentType": component_type,
        "count": count,
        "type": kind,
    }
    if normalized:
        accessor["normalized"] = True
    if minmax is not None:
        accessor["min"] = minmax[0]
        accessor["max"] = minmax[1]
    accessors.append(accessor)
    return len(accessors) - 1


position_view = add_view(struct.pack(f"<{len(positions)}f", *positions), 34962)
normal_view = add_view(struct.pack(f"<{len(normals)}f", *normals), 34962)
uv_view = add_view(struct.pack(f"<{len(uvs)}f", *uvs), 34962)
joint_view = add_view(
    struct.pack(f"<{len(joints)}H", *[int(value) for value in joints]), 34962
)
weight_view = add_view(struct.pack(f"<{len(weights)}f", *weights), 34962)
index_view = add_view(struct.pack(f"<{len(indices)}H", *indices), 34963)
inverse_bind_view = add_view(struct.pack(f"<{len(inverse_binds)}f", *inverse_binds))

vertex_count = len(positions) // 3
position_accessor = add_accessor(
    position_view,
    5126,
    vertex_count,
    "VEC3",
    minmax=(
        [min(positions[i::3]) for i in range(3)],
        [max(positions[i::3]) for i in range(3)],
    ),
)
normal_accessor = add_accessor(normal_view, 5126, vertex_count, "VEC3")
uv_accessor = add_accessor(uv_view, 5126, vertex_count, "VEC2")
joint_accessor = add_accessor(joint_view, 5123, vertex_count, "VEC4")
weight_accessor = add_accessor(weight_view, 5126, vertex_count, "VEC4")
index_accessor = add_accessor(index_view, 5123, len(indices), "SCALAR")
inverse_bind_accessor = add_accessor(inverse_bind_view, 5126, len(BONES), "MAT4")

animations = []
for clip_name, duration, channels in CLIPS:
    keys = 5
    times = [duration * index / (keys - 1) for index in range(keys)]
    time_view = add_view(struct.pack(f"<{keys}f", *times))
    time_accessor = add_accessor(time_view, 5126, keys, "SCALAR", minmax=([times[0]], [times[-1]]))

    samplers = []
    gltf_channels = []
    for bone_name, paths in channels.items():
        node = BONE_INDEX[bone_name]
        for path_key, values in paths.items():
            if path_key == "translation":
                flat = [component for value in values for component in value]
                output_view = add_view(struct.pack(f"<{len(flat)}f", *flat))
                output_accessor = add_accessor(output_view, 5126, len(values), "VEC3")
                path = "translation"
            else:
                axis = path_key.rsplit("_", 1)[1]
                rotations = rotation_keys(bone_name, values, axis)
                flat = [component for value in rotations for component in value]
                output_view = add_view(struct.pack(f"<{len(flat)}f", *flat))
                output_accessor = add_accessor(output_view, 5126, len(rotations), "VEC4")
                path = "rotation"
            samplers.append({"input": time_accessor, "output": output_accessor, "interpolation": "LINEAR"})
            gltf_channels.append(
                {"sampler": len(samplers) - 1, "target": {"node": node, "path": path}}
            )
    animations.append({"name": clip_name, "channels": gltf_channels, "samplers": samplers})

nodes = []
for index, (name, parent, position) in enumerate(BONES):
    node = {"name": name, "translation": list(position) if parent < 0 else [
        position[0] - BONES[parent][2][0],
        position[1] - BONES[parent][2][1],
        position[2] - BONES[parent][2][2],
    ]}
    nodes.append(node)
for index, (_, parent, _) in enumerate(BONES):
    if parent >= 0:
        nodes[parent].setdefault("children", []).append(index)

nodes.append({"name": "character_mesh", "mesh": 0, "skin": 0})

gltf = {
    "asset": {"version": "2.0", "generator": "whale M10 procedural character"},
    "scene": 0,
    "scenes": [{"nodes": [0, MESH_NODE]}],
    "nodes": nodes,
    "meshes": [
        {
            "name": "character",
            "primitives": [
                {
                    "attributes": {
                        "POSITION": position_accessor,
                        "NORMAL": normal_accessor,
                        "TEXCOORD_0": uv_accessor,
                        "JOINTS_0": joint_accessor,
                        "WEIGHTS_0": weight_accessor,
                    },
                    "indices": index_accessor,
                    "material": 0,
                }
            ],
        }
    ],
    "skins": [
        {
            "name": "character_skin",
            "joints": list(range(len(BONES))),
            "skeleton": 0,
            "inverseBindMatrices": inverse_bind_accessor,
        }
    ],
    "materials": [
        {
            "name": "character_body",
            "pbrMetallicRoughness": {
                "baseColorFactor": [0.86, 0.90, 0.98, 1.0],
                "metallicFactor": 0.0,
                "roughnessFactor": 0.50,
            },
        }
    ],
    "animations": animations,
    "buffers": [{"uri": BIN_PATH.name, "byteLength": len(blob)}],
    "bufferViews": buffer_views,
    "accessors": accessors,
}

ASSET_DIR.mkdir(parents=True, exist_ok=True)
BIN_PATH.write_bytes(blob)
GLTF_PATH.write_text(json.dumps(gltf, indent=2) + "\n", encoding="utf-8")
print(f"wrote {GLTF_PATH} ({GLTF_PATH.stat().st_size} bytes)")
print(f"wrote {BIN_PATH} ({BIN_PATH.stat().st_size} bytes, {vertex_count} vertices)")

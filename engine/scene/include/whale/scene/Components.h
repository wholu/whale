#pragma once

#include "whale/math/Mat4.h"
#include "whale/math/Transform.h"
#include "whale/math/Vec.h"
#include "whale/scene/RenderPacket.h"

#include <string>

namespace whale {

// Authored local transform plus cached matrices. The parent link lives in
// Hierarchy, never here. Direct writes to `local` are forbidden: use
// TransformSystem::set_local (or mark_transform_dirty after a patch) so the
// local matrix and dirty queue stay coherent. Matrices and flags are not
// serialized.
struct TransformComponent {
    Transform local{};
    Mat4 local_matrix = Mat4::identity();
    Mat4 world_matrix = Mat4::identity();
    bool local_dirty = true;
    bool world_dirty = true;
};

struct NameComponent {
    std::string name;
};

struct VisibleTag {};
struct HiddenTag {};

// R4 deferred decal. Graphics-independent authoring data; the renderer converts it to
// renderer::DecalDesc at extraction time (see docs/decal.md). The local Z axis of the entity
// transform is the projection axis, so a floor decal is rotated -90 degrees about X.
struct DecalComponent {
    // Full box extent in metres along the entity's local axes.
    Vec3 size{1.0f, 1.0f, 1.0f};
    // 0 = box, 1 = sphere (inscribed ellipsoid of the same size).
    u32 volume = 0;
    // rgb = linear tint, a = opacity.
    Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    // Atlas cell in UV space: xy = offset, zw = scale. The default fills the whole atlas.
    Vec2 atlas_offset{0.0f, 0.0f};
    Vec2 atlas_scale{1.0f, 1.0f};
    f32 roughness = 0.55f;
    f32 metallic = 0.0f;
    f32 normal_strength = 1.0f;
    f32 max_distance = 60.0f;
    f32 fade_distance = 12.0f;
    u32 sort_order = 0;
    bool visible = true;
};

} // namespace whale

#pragma once

#include "whale/cloth/Cloth.h"

namespace whale::cloth {

// Procedural rectangular garment used by the sample and tests. The top rows
// are pinned to the upper joint; the body of the garment blends from the upper
// joint to the lower joint and hands over to free simulation over `blend_rows`.
struct CapeDesc {
    u32 columns = 100;
    u32 rows = 50;
    f32 width = 0.95f;
    f32 length = 1.30f;
    Vec3 top_center{0.0f, 1.56f, -0.17f};
    Vec3 right{1.0f, 0.0f, 0.0f};
    Vec3 down{0.0f, -1.0f, 0.0f};

    u32 pinned_rows = 1;
    u32 upper_joint = 0;
    u32 lower_joint = 0;
    // Number of rows below the pins over which the animation blend falls from
    // 1 to 0. Larger values make the top of the cape follow the pose more.
    f32 blend_rows = 7.0f;
};

// Builds a cape patch with a triangle list, UVs, a pin mask, and skin weights.
// Returns an empty ClothDesc when columns or rows are below 2.
[[nodiscard]] ClothDesc make_cape(const CapeDesc& desc);

// Builds a capsule proxy from two palette-transformed bind points (for example
// hips and head). Returns false when the palette is too short or degenerate.
[[nodiscard]] bool make_character_capsule(std::span<const Mat4> palette, u32 joint_a,
                                          const Vec3& bind_a, u32 joint_b, const Vec3& bind_b,
                                          f32 radius, Collider& out);

} // namespace whale::cloth

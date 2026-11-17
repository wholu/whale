#include "strata/StrataSwRaster.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>

namespace whale::renderer::strata {
namespace {

struct ScreenVertex {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f; // NDC depth
    f32 w = 1.0f; // clip-space w, used by the perspective-correct resolve
};

[[nodiscard]] f32 edge_function(const ScreenVertex& a, const ScreenVertex& b, f32 px, f32 py) {
    return (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
}

// Screen space grows down, so a top edge runs left-to-right and a left edge runs upwards.
[[nodiscard]] bool is_top_left(const ScreenVertex& a, const ScreenVertex& b) {
    const f32 dx = b.x - a.x;
    const f32 dy = b.y - a.y;
    return dy < 0.0f || (dy == 0.0f && dx > 0.0f);
}

[[nodiscard]] bool inside_edge(f32 edge, const ScreenVertex& a, const ScreenVertex& b) {
    if (edge > 0.0f) {
        return true;
    }
    if (edge < 0.0f) {
        return false;
    }
    return is_top_left(a, b);
}

// A backface triangle keeps its original attribute order; its signed area is negative.
// Flip the edge and endpoints so the same top-left rule applies instead of treating
// every interior sample as a centroid fallback.
[[nodiscard]] bool inside_edge_signed(f32 edge, f32 area, const ScreenVertex& a, const ScreenVertex& b) {
    if (area > 0.0f) {
        return inside_edge(edge, a, b);
    }
    return inside_edge(-edge, b, a);
}

void write_pixel(StrataSwImage& image, u32 x, u32 y, u32 depth, u32 triangle_id, u32 cluster_id) {
    const usize index = static_cast<usize>(y) * image.width + x;
    const u64 key = strata_sw_pack_key(depth, triangle_id);
    if (key >= image.keys[index]) {
        return;
    }
    image.keys[index] = key;
    image.cluster[index] = cluster_id + 1u;
}

[[nodiscard]] Vec3 normalize_or(const Vec3& value, const Vec3& fallback) {
    const f32 squared = length_squared(value);
    if (!(squared > 1.0e-20f) || !std::isfinite(squared)) {
        return fallback;
    }
    return value / std::sqrt(squared);
}

[[nodiscard]] u32 hash_color(u32 value) {
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

[[nodiscard]] f32 srgb_to_linear(f32 value) {
    return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

// gbuffer.frag falls back to this axis when the interpolated tangent is degenerate.
[[nodiscard]] Vec3 orthogonal_tangent(const Vec3& normal) {
    const Vec3 axis = std::abs(normal.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    return normalize_or(cross(axis, normal), {1.0f, 0.0f, 0.0f});
}

// Builds the blended skin matrix for one corner, or returns false when the triangle is not
// skinned or the selected palette is missing/out of range. The joint clamp, accumulation order and
// padded-identity rule are shared by positions and the normal/tangent helpers, so the attribute
// half of the vertex stage cannot drift from the position half. `previous` selects the previous
// palette and reuses the current one when prev_skin_palette is kStrataSwNoSkinPalette, exactly like
// strata_sw_skin_position().
[[nodiscard]] bool skin_matrix(const StrataSwTriangle& triangle, u32 corner,
                               std::span<const StrataSwSkinPalette> palettes, bool previous, Mat4& out) {
    if ((triangle.flags & kStrataSwTriangleSkinned) == 0u) {
        return false;
    }
    u32 palette_index = triangle.skin_palette;
    if (previous && triangle.prev_skin_palette != kStrataSwNoSkinPalette) {
        palette_index = triangle.prev_skin_palette;
    }
    if (palette_index >= palettes.size()) {
        return false;
    }
    const StrataSwSkinPalette& palette = palettes[palette_index];
    const Vec4 joints = triangle.skin_joints[corner];
    const Vec4 weights = triangle.skin_weights[corner];
    out = Mat4::zero();
    const auto accumulate = [&](f32 joint, f32 weight) {
 // `static_cast<i32>` is undefined for NaN and for values outside the int range,
 // so clamp in float space first. A non-finite joint reads index 0 deterministically
 // instead of relying on undefined behaviour.
        const f32 limit = static_cast<f32>(kStrataSwMaxSkinBones - 1u);
        const f32 rounded = std::isfinite(joint) ? std::clamp(joint + 0.5f, 0.0f, limit) : 0.0f;
        const u32 index = static_cast<u32>(rounded);
 // Entries past the live bone count are identity, like the padded mesh palette.
 // A palette with bone_count == 0 therefore contributes an identity blend scaled
 // by the weight sum, not a short-circuit to the bind position.
        const Mat4 bone =
            index < palette.bone_count ? palette.bones[static_cast<usize>(index)] : Mat4::identity();
        for (u32 element = 0; element < 16u; ++element) {
            out.m[element] += bone.m[element] * weight;
        }
    };
 // Same accumulation order and index clamp as whale_skin_matrix() in skinning.glsl.
    accumulate(joints.x, weights.x);
    accumulate(joints.y, weights.y);
    accumulate(joints.z, weights.z);
    accumulate(joints.w, weights.w);
    return true;
}

} // namespace

Vec4 strata_sw_sample_texture(const StrataSwTexture& texture, Vec2 uv) {
    if (!texture.valid() || !std::isfinite(uv.x) || !std::isfinite(uv.y)) {
        return {1.0f, 1.0f, 1.0f, 1.0f};
    }
 // Repeat addressing, matching the pass sampler. Reducing the fraction before scaling keeps
 // hostile finite UVs out of the integer conversion while preserving the wrapped texel.
    const f32 u = uv.x - std::floor(uv.x);
    const f32 v = uv.y - std::floor(uv.y);
    const f32 width = static_cast<f32>(texture.width);
    const f32 height = static_cast<f32>(texture.height);
    const f32 x = u * width - 0.5f;
    const f32 y = v * height - 0.5f;
    const f32 x0f = std::floor(x);
    const f32 y0f = std::floor(y);
    const f32 tx = x - x0f;
    const f32 ty = y - y0f;
    const i32 width_i = static_cast<i32>(texture.width);
    const i32 height_i = static_cast<i32>(texture.height);
    const auto wrap = [](i32 value, i32 size) {
        const i32 mod = value % size;
        return mod < 0 ? mod + size : mod;
    };
    const auto fetch = [&](i32 ix, i32 iy) -> Vec4 {
        const usize offset =
            (static_cast<usize>(wrap(iy, height_i)) * texture.width + static_cast<usize>(wrap(ix, width_i))) *
            4u;
        Vec4 value{static_cast<f32>(texture.rgba[offset + 0u]) / 255.0f,
                   static_cast<f32>(texture.rgba[offset + 1u]) / 255.0f,
                   static_cast<f32>(texture.rgba[offset + 2u]) / 255.0f,
                   static_cast<f32>(texture.rgba[offset + 3u]) / 255.0f};
        if (texture.format == StrataSwTextureFormat::Rgba8Srgb) {
 // Vulkan's Texel Decode step converts each sRGB texel to linear before Texel
 // Filtering, so decode per texel and interpolate linear values.
            value.x = srgb_to_linear(value.x);
            value.y = srgb_to_linear(value.y);
            value.z = srgb_to_linear(value.z);
        }
        return value;
    };
    const i32 x0 = static_cast<i32>(x0f);
    const i32 y0 = static_cast<i32>(y0f);
    const Vec4 c00 = fetch(x0, y0);
    const Vec4 c10 = fetch(x0 + 1, y0);
    const Vec4 c01 = fetch(x0, y0 + 1);
    const Vec4 c11 = fetch(x0 + 1, y0 + 1);
    const auto lerp_channel = [tx, ty](f32 a, f32 b, f32 c, f32 d) {
        const f32 top = a + (b - a) * tx;
        const f32 bottom = c + (d - c) * tx;
        return top + (bottom - top) * ty;
    };
    return {lerp_channel(c00.x, c10.x, c01.x, c11.x), lerp_channel(c00.y, c10.y, c01.y, c11.y),
            lerp_channel(c00.z, c10.z, c01.z, c11.z), lerp_channel(c00.w, c10.w, c01.w, c11.w)};
}

bool strata_sw_alpha_test(const StrataSwMaterial& material, std::span<const StrataSwTexture> textures,
                          Vec2 uv) {
    if ((material.flags & kStrataSwMaterialAlphaMask) == 0u) {
        return true;
    }
    if (material.alpha_texture == kStrataSwNoTexture || material.alpha_texture >= textures.size() ||
        !textures[material.alpha_texture].valid()) {
 // A missing mask is opaque, never a missing or black pixel.
        return true;
    }
    const Vec2 transformed = {uv.x * material.uv_transform.z + material.uv_transform.x,
                              uv.y * material.uv_transform.w + material.uv_transform.y};
    const f32 alpha =
        strata_sw_sample_texture(textures[material.alpha_texture], transformed).w * material.base_color.w;
 // pbr.frag discards only when `base.a < alpha_cutoff`; NaN therefore keeps the fragment.
    return !(alpha < material.alpha_cutoff);
}

StrataSwSkinPalette StrataSwSkinPalette::identity() {
    StrataSwSkinPalette palette;
    for (Mat4& bone : palette.bones) {
        bone = Mat4::identity();
    }
    palette.bone_count = 0;
    return palette;
}

std::vector<u32> strata_sw_build_skin_index_table(std::span<const StrataSwTriangle> triangles,
                                                  u32* record_count) {
    std::vector<u32> indices(triangles.size(), kStrataSwNoSkinRecord);
    u32 compact = 0u;
    for (usize index = 0; index < triangles.size(); ++index) {
        if ((triangles[index].flags & (kStrataSwTriangleSkinned | kStrataSwTriangleWorldPositionOffset)) ==
            0u) {
            continue;
        }
        indices[index] = compact;
        ++compact;
    }
    if (record_count != nullptr) {
 *record_count = compact;
    }
    return indices;
}

std::vector<u32> strata_sw_build_per_item_skin_index_table(
    std::span<const StrataSwTriangle> triangles, bool has_previous_view, u32* record_count) {
 // One record cannot hold a whole item's worth of corners: the 432-byte record stores three
 // bind positions/joints/weights/WPO corners, and the raster's depth dispatch writes the three
 // resolved clip positions back into that same slot. Two triangles of one item with different
 // corners therefore cannot share a record — a concurrent write race would leave one triangle
 // reading the other's clip positions. Group by (item, full skin-input payload) instead: that
 // is the exact set of fields uploaded into a record, with the previous frame collapsed the
 // same way set_triangles() collapses it. Equal keys mean the two triangles resolve to
 // bit-identical clip positions, so sharing the slot (and the benign identical write) is safe.
    std::vector<u32> indices(triangles.size(), kStrataSwNoSkinRecord);
    std::unordered_map<std::string, u32> slots;
    const auto append_bytes = [](std::string& key, const void* value, usize bytes) {
        key.append(static_cast<const char*>(value), bytes);
    };
    for (usize index = 0; index < triangles.size(); ++index) {
        const StrataSwTriangle& triangle = triangles[index];
        if ((triangle.flags & (kStrataSwTriangleSkinned | kStrataSwTriangleWorldPositionOffset)) ==
            0u) {
            continue; // static: no record, sentinel side entry
        }
        const bool uses_previous =
            has_previous_view && (triangle.flags & kStrataSwTrianglePreviousPosition) != 0u;
        std::string key;
 // Item / cluster first, so two items with coincidentally identical geometry never share.
        append_bytes(key, &triangle.cluster_id, sizeof(triangle.cluster_id));
        append_bytes(key, &triangle.flags, sizeof(triangle.flags));
        append_bytes(key, &triangle.skin_palette, sizeof(triangle.skin_palette));
        const u32 effective_prev_palette =
            uses_previous ? triangle.prev_skin_palette : triangle.skin_palette;
        append_bytes(key, &effective_prev_palette, sizeof(effective_prev_palette));
        append_bytes(key, triangle.position, sizeof(triangle.position));
        for (u32 corner = 0u; corner < 3u; ++corner) {
            const Vec3 previous =
                uses_previous ? triangle.prev_position[corner] : triangle.position[corner];
            append_bytes(key, &previous, sizeof(previous));
        }
        append_bytes(key, triangle.skin_joints, sizeof(triangle.skin_joints));
        append_bytes(key, triangle.skin_weights, sizeof(triangle.skin_weights));
        append_bytes(key, &triangle.wpo_offset, sizeof(triangle.wpo_offset));
        const Vec3 previous_wpo = uses_previous ? triangle.wpo_prev_offset : triangle.wpo_offset;
        append_bytes(key, &previous_wpo, sizeof(previous_wpo));
        append_bytes(key, triangle.wpo_corner, sizeof(triangle.wpo_corner));
        for (u32 corner = 0u; corner < 3u; ++corner) {
            const Vec3 previous_corner =
                uses_previous ? triangle.wpo_prev_corner[corner] : triangle.wpo_corner[corner];
            append_bytes(key, &previous_corner, sizeof(previous_corner));
        }
 // std::string equality compares every byte, so there is no hash-collision false sharing.
        const auto [it, inserted] = slots.emplace(std::move(key), static_cast<u32>(slots.size()));
        indices[index] = it->second;
        (void)inserted;
    }
    if (record_count != nullptr) {
 *record_count = static_cast<u32>(slots.size());
    }
    return indices;
}

Vec3 strata_sw_skin_position(const StrataSwTriangle& triangle, u32 corner,
                             std::span<const StrataSwSkinPalette> palettes, bool previous) {
    const bool skinned = (triangle.flags & kStrataSwTriangleSkinned) != 0u;
    const bool world_offset = (triangle.flags & kStrataSwTriangleWorldPositionOffset) != 0u;
    const bool has_previous = (triangle.flags & kStrataSwTrianglePreviousPosition) != 0u;
    if (!skinned && !world_offset) {
 // The pre-skinning static contract, byte-for-byte: the current corner, or the caller's
 // previous corner when the triangle flagged one.
        return previous && has_previous ? triangle.prev_position[corner] : triangle.position[corner];
    }
    if (previous && !has_previous) {
 // A skinned/WPO primitive without a previous flag is static in time.
        return strata_sw_skin_position(triangle, corner, palettes, false);
    }

 // The previous frame skins the previous vertex position, exactly like the mesh path's
 // prev_model * local_position. `prev_position` is in the same space as `position`: world for a
 // static triangle and bind space for a skinned one.
    Vec3 result = previous ? triangle.prev_position[corner] : triangle.position[corner];
    if (skinned) {
        Mat4 skin = Mat4::zero();
        if (skin_matrix(triangle, corner, palettes, previous, skin)) {
            result = (skin * Vec4(result, 1.0f)).xyz();
        }
 // A missing or out-of-range palette leaves the vertex position unchanged.
    }
    if (world_offset) {
        result += (previous ? triangle.wpo_prev_offset : triangle.wpo_offset) +
                  (previous ? triangle.wpo_prev_corner[corner] : triangle.wpo_corner[corner]);
    }
    return result;
}

namespace {

// The unique affine map that takes the triangle's bind corners to its deformed corners:
// J * (b_i - b_0) = (d_i - d_0), i = 1, 2, with the third basis axis carried by the triangle
// normal. It is the triangle's position Jacobian, so the inverse-transpose (cofactor) deforms a
// normal and J deforms a tangent. For a single bone or an identical per-corner blend this is the
// blended 3x3 exactly; for differing per-corner influences it is the affine map that matches all
// three deformed vertices, i.e. the best affine tangent of the surface over this triangle.
struct TriangleJacobian {
 // Columns, matching the engine's column-vector convention (v' = J * v).
    Vec3 column[3];
};

[[nodiscard]] bool finite_vec3(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// Uses orthonormal edge frames so the 3x3 map is built from length ratios rather than a general
// inverse. That stays well conditioned for a subpixel triangle: only an exactly collinear bind or
// deformed triangle (or a non-finite input) is rejected.
[[nodiscard]] bool triangle_deformation_jacobian(const StrataSwTriangle& triangle,
                                                 std::span<const StrataSwSkinPalette> palettes, bool previous,
                                                 TriangleJacobian& out) {
    const bool previous_frame = previous && (triangle.flags & kStrataSwTrianglePreviousPosition) != 0u;
    Vec3 bind[3];
    Vec3 deformed[3];
    for (u32 corner = 0; corner < 3u; ++corner) {
        bind[corner] = previous_frame ? triangle.prev_position[corner] : triangle.position[corner];
        deformed[corner] = strata_sw_skin_position(triangle, corner, palettes, previous);
        if (!finite_vec3(bind[corner]) || !finite_vec3(deformed[corner])) {
            return false;
        }
    }
    constexpr f32 kMinEdge = 1.0e-6f;
    const Vec3 e1 = bind[1] - bind[0];
    const Vec3 e2 = bind[2] - bind[0];
    const Vec3 f1 = deformed[1] - deformed[0];
    const Vec3 f2 = deformed[2] - deformed[0];
    const f32 bind_length = length(e1);
    const f32 deformed_length = length(f1);
    if (!(bind_length > kMinEdge) || !(deformed_length > kMinEdge) || !std::isfinite(bind_length) ||
        !std::isfinite(deformed_length)) {
        return false;
    }
    const Vec3 bind_u = e1 / bind_length;
    const Vec3 deformed_u = f1 / deformed_length;
    const Vec3 bind_perp = e2 - bind_u * dot(e2, bind_u);
    const Vec3 deformed_perp = f2 - deformed_u * dot(f2, deformed_u);
    const f32 bind_height = length(bind_perp);
    const f32 deformed_height = length(deformed_perp);
    if (!(bind_height > kMinEdge) || !(deformed_height > kMinEdge) || !std::isfinite(bind_height) ||
        !std::isfinite(deformed_height)) {
        return false;
    }
    const Vec3 bind_v = bind_perp / bind_height;
    const Vec3 deformed_v = deformed_perp / deformed_height;
    const Vec3 bind_n = cross(bind_u, bind_v);
    const Vec3 deformed_n = cross(deformed_u, deformed_v);
    const f32 along = dot(e2, bind_u);
    const f32 deformed_along = dot(f2, deformed_u);
    const f32 scale_u = deformed_length / bind_length;
    const f32 shear = (deformed_along - scale_u * along) / bind_height;
    const f32 scale_v = deformed_height / bind_height;
    const f32 scale_n = (deformed_length * deformed_height) / (bind_length * bind_height);
    if (!(scale_u > 0.0f) || !(scale_v > 0.0f) || !(scale_n > 0.0f) || !std::isfinite(scale_u) ||
        !std::isfinite(shear) || !std::isfinite(scale_v) || !std::isfinite(scale_n)) {
        return false;
    }
 // J = D * S * B^T, with B/D the bind/deformed orthonormal edge frames and S the scale/shear
 // map. Building the world-space columns explicitly (rather than assuming B is the world
 // basis) keeps the handedness of each frame correct for any triangle orientation.
    const Vec3 scaled_bind[3] = {deformed_u * scale_u, deformed_u * shear + deformed_v * scale_v,
                                 deformed_n * scale_n};
    const Vec3 bind_frame[3] = {bind_u, bind_v, bind_n};
    TriangleJacobian jacobian;
    for (u32 column = 0; column < 3u; ++column) {
        const auto component = [column](const Vec3& value) {
            return column == 0u ? value.x : (column == 1u ? value.y : value.z);
        };
        jacobian.column[column] = scaled_bind[0] * component(bind_frame[0]) +
                                  scaled_bind[1] * component(bind_frame[1]) +
                                  scaled_bind[2] * component(bind_frame[2]);
    }
    for (const Vec3& column : jacobian.column) {
        if (!finite_vec3(column)) {
            return false;
        }
    }
    out = jacobian;
    return true;
}

[[nodiscard]] Vec3 apply_jacobian(const TriangleJacobian& jacobian, const Vec3& value) {
    return jacobian.column[0] * value.x + jacobian.column[1] * value.y + jacobian.column[2] * value.z;
}

// cofactor(J) = det(J) * inverse-transpose(J). Its columns are the cross products of the other
// two columns, so it needs no determinant division and stays finite for a singular J.
[[nodiscard]] Vec3 apply_cofactor(const TriangleJacobian& jacobian, const Vec3& value) {
    const Vec3 c0 = cross(jacobian.column[1], jacobian.column[2]);
    const Vec3 c1 = cross(jacobian.column[2], jacobian.column[0]);
    const Vec3 c2 = cross(jacobian.column[0], jacobian.column[1]);
    return c0 * value.x + c1 * value.y + c2 * value.z;
}

[[nodiscard]] bool has_wpo_corner_variation(const StrataSwTriangle& triangle, bool previous) {
    const bool previous_frame = previous && (triangle.flags & kStrataSwTrianglePreviousPosition) != 0u;
    const Vec3* corner = previous_frame ? triangle.wpo_prev_corner : triangle.wpo_corner;
    for (u32 index = 0; index < 3u; ++index) {
        if (corner[index].x != 0.0f || corner[index].y != 0.0f || corner[index].z != 0.0f) {
            return true;
        }
    }
    return false;
}

} // namespace

Vec3 strata_sw_skin_normal(const StrataSwTriangle& triangle, u32 corner,
                           std::span<const StrataSwSkinPalette> palettes, bool previous) {
    const Vec3 bind = triangle.normal[corner];
    const bool skinned = (triangle.flags & kStrataSwTriangleSkinned) != 0u;
    const bool world_offset = (triangle.flags & kStrataSwTriangleWorldPositionOffset) != 0u;
    if (!skinned && !world_offset) {
 // Static triangles keep the recorded world-space bytes byte-for-byte.
        return bind;
    }
    Mat4 skin = Mat4::zero();
    const bool has_skin = skin_matrix(triangle, corner, palettes, previous, skin);
    if ((!has_skin || !skinned) && (!world_offset || !has_wpo_corner_variation(triangle, previous))) {
 // Constant WPO (and a skinned triangle with no usable palette) is a translation: the
 // deformation gradient is identity, so the recorded bytes are already final.
        return bind;
    }

 // Triangle-space deformation gradient from the three deformed corners. For a constant or
 // affine WPO field this is exact: J maps the bind triangle onto the deformed triangle and
 // cofactor(J) is the inverse-transpose normal direction.
    TriangleJacobian jacobian;
    if (triangle_deformation_jacobian(triangle, palettes, previous, jacobian)) {
        return normalize_or(apply_cofactor(jacobian, bind), normalize_or(bind, {0.0f, 0.0f, 1.0f}));
    }
    if (!has_skin) {
        return bind;
    }

 // Degenerate triangle fallback: the per-corner blended basis, which is the pre-Jacobian rule
 // and still gives a finite, normalized direction.
    const f32 a00 = skin.m[0];
    const f32 a01 = skin.m[4];
    const f32 a02 = skin.m[8];
    const f32 a10 = skin.m[1];
    const f32 a11 = skin.m[5];
    const f32 a12 = skin.m[9];
    const f32 a20 = skin.m[2];
    const f32 a21 = skin.m[6];
    const f32 a22 = skin.m[10];
    const Vec3 cofactor[3] = {{a11 * a22 - a12 * a21, a02 * a21 - a01 * a22, a01 * a12 - a02 * a11},
                              {a12 * a20 - a10 * a22, a00 * a22 - a02 * a20, a02 * a10 - a00 * a12},
                              {a10 * a21 - a11 * a20, a01 * a20 - a00 * a21, a00 * a11 - a01 * a10}};
    const Vec3 deformed = cofactor[0] * bind.x + cofactor[1] * bind.y + cofactor[2] * bind.z;
    return normalize_or(deformed, normalize_or(bind, {0.0f, 0.0f, 1.0f}));
}

Vec4 strata_sw_skin_tangent(const StrataSwTriangle& triangle, u32 corner,
                            std::span<const StrataSwSkinPalette> palettes, bool previous) {
    const Vec4 bind = triangle.tangent[corner];
    const bool skinned = (triangle.flags & kStrataSwTriangleSkinned) != 0u;
    const bool world_offset = (triangle.flags & kStrataSwTriangleWorldPositionOffset) != 0u;
    if (!skinned && !world_offset) {
        return bind;
    }
    Mat4 skin = Mat4::zero();
    const bool has_skin = skin_matrix(triangle, corner, palettes, previous, skin);
    if ((!has_skin || !skinned) && (!world_offset || !has_wpo_corner_variation(triangle, previous))) {
        return bind;
    }

 // A tangent is a surface direction, so it follows J rather than the inverse transpose. For a
 // uniform skin basis J equals A, which is exactly pbr.vert's mat3(skin) * in_tangent.xyz.
    const Vec3 fallback = normalize_or(bind.xyz(), {0.0f, 0.0f, 0.0f});
    TriangleJacobian jacobian;
    if (triangle_deformation_jacobian(triangle, palettes, previous, jacobian)) {
        return {normalize_or(apply_jacobian(jacobian, bind.xyz()), fallback), bind.w};
    }
    if (!has_skin) {
        return {fallback, bind.w};
    }
    const Vec3 deformed = (skin * Vec4(bind.xyz(), 0.0f)).xyz();
 // A zero xyz survives as zero and the resolve's orthogonal-tangent fallback replaces it.
    return {normalize_or(deformed, fallback), bind.w};
}

StrataSwImage strata_sw_clear_image(u32 width, u32 height) {
    StrataSwImage image;
    if (width == 0u || height == 0u) {
        return image;
    }
    image.width = width;
    image.height = height;
    const usize pixels = static_cast<usize>(width) * height;
    image.keys.assign(pixels, strata_sw_empty_key());
    image.cluster.assign(pixels, 0u);
    image.stats.bytes = static_cast<u64>(pixels) * (sizeof(u64) + sizeof(u32));
    return image;
}

StrataSwImage strata_sw_rasterize_cpu(std::span<const StrataSwTriangle> triangles, const StrataSwView& view,
                                      std::span<const StrataSwMaterial> materials,
                                      std::span<const StrataSwTexture> textures,
                                      std::span<const StrataSwSkinPalette> skin_palettes) {
    StrataSwImage image = strata_sw_clear_image(view.width, view.height);
    if (!image.valid()) {
        return image;
    }
    image.stats.triangles = static_cast<u32>(triangles.size());
    const f32 width = static_cast<f32>(view.width);
    const f32 height = static_cast<f32>(view.height);

    for (usize triangle_index = 0; triangle_index < triangles.size(); ++triangle_index) {
        const StrataSwTriangle& triangle = triangles[triangle_index];
        const u32 triangle_id = static_cast<u32>(triangle_index) + 1u;
        const StrataSwMaterial* material =
            triangle.material_id < materials.size() ? &materials[triangle.material_id] : nullptr;
 // Fast path: an opaque material never samples a texture and keeps the byte-identical
 // fill/depth/tie arithmetic of the pre-alpha-mask raster.
        const bool alpha_tested = material != nullptr && (material->flags & kStrataSwMaterialAlphaMask) != 0u;
        ScreenVertex vertex[3];
        bool clipped = false;
        for (u32 corner = 0; corner < 3u; ++corner) {
            const Vec3 position = strata_sw_skin_position(triangle, corner, skin_palettes, false);
            const Vec4 clip = view.view_projection * Vec4(position, 1.0f);
            if (!(clip.w > 1.0e-6f) || !std::isfinite(clip.x) || !std::isfinite(clip.y) ||
                !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
                clipped = true;
                break;
            }
            const f32 inv_w = 1.0f / clip.w;
            const f32 ndc_x = clip.x * inv_w;
            const f32 ndc_y = clip.y * inv_w;
            ScreenVertex& out = vertex[corner];
            out.x = (ndc_x * 0.5f + 0.5f) * width;
            out.y = (0.5f - ndc_y * 0.5f) * height;
            out.z = std::clamp(clip.z * inv_w, 0.0f, 1.0f);
            out.w = clip.w;
        }
        if (clipped) {
            ++image.stats.culled;
            ++image.stats.clipped;
            continue;
        }
 // A finite clip position can still project to a huge or non-finite screen coordinate,
 // which would make the pixel-bound casts undefined. This is not a near-plane clip, so it
 // is counted separately instead of inflating `clipped` on huge-screen scenes.
        constexpr f32 kMaxScreenExtent = 1.0e7f;
        bool invalid_screen = false;
        for (u32 corner = 0; corner < 3u; ++corner) {
            if (!std::isfinite(vertex[corner].x) || !std::isfinite(vertex[corner].y) ||
                std::fabs(vertex[corner].x) > kMaxScreenExtent ||
                std::fabs(vertex[corner].y) > kMaxScreenExtent) {
                invalid_screen = true;
                break;
            }
        }
        if (invalid_screen) {
            ++image.stats.culled;
            ++image.stats.invalid;
            continue;
        }

        f32 area = edge_function(vertex[0], vertex[1], vertex[2].x, vertex[2].y);
        if (area == 0.0f || !std::isfinite(area)) {
            ++image.stats.culled;
            continue;
        }
        if (area < 0.0f) {
            const bool double_sided = (triangle.flags & kStrataSwTriangleDoubleSided) != 0u;
            if (view.backface_cull && !double_sided) {
                ++image.stats.culled;
                continue;
            }
 // Keep the original vertex order and let inside_edge_signed handle the negative
 // area. Swapping here made the raster's edge arithmetic differ in floating point
 // from the resolve, which uses the unswapped record, so a boundary pixel could be
 // rasterised and then resolved as a centroid fallback.
        }

        const f32 min_x = std::min({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 max_x = std::max({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 min_y = std::min({vertex[0].y, vertex[1].y, vertex[2].y});
        const f32 max_y = std::max({vertex[0].y, vertex[1].y, vertex[2].y});
        const i32 min_pixel_x = std::max(0, static_cast<i32>(std::floor(min_x)));
        const i32 min_pixel_y = std::max(0, static_cast<i32>(std::floor(min_y)));
        const i32 max_pixel_x =
            std::min(static_cast<i32>(view.width) - 1, static_cast<i32>(std::ceil(max_x)) - 1);
        const i32 max_pixel_y =
            std::min(static_cast<i32>(view.height) - 1, static_cast<i32>(std::ceil(max_y)) - 1);

        const f32 inv_area = 1.0f / area;
 // The alpha test reuses the resolve's exact perspective-correct weights, so the raster and
 // the GBuffer resolve attribute the same UV (and therefore the same texel) to a pixel.
        const auto alpha_keep = [&](const f32 bary[3]) {
            const f32 weight[3] = {bary[0] / vertex[0].w, bary[1] / vertex[1].w, bary[2] / vertex[2].w};
            const f32 weight_sum = weight[0] + weight[1] + weight[2];
            if (!(weight_sum > 0.0f) || !std::isfinite(weight_sum)) {
                return true;
            }
            const f32 lambda[3] = {weight[0] / weight_sum, weight[1] / weight_sum, weight[2] / weight_sum};
            Vec2 uv{0.0f, 0.0f};
            for (u32 corner = 0; corner < 3u; ++corner) {
                uv += triangle.uv[corner] * lambda[corner];
            }
            return strata_sw_alpha_test(*material, textures, uv);
        };
        bool hit = false;
        if (min_pixel_x <= max_pixel_x && min_pixel_y <= max_pixel_y) {
            for (i32 py = min_pixel_y; py <= max_pixel_y; ++py) {
                const f32 sample_y = static_cast<f32>(py) + 0.5f;
                for (i32 px = min_pixel_x; px <= max_pixel_x; ++px) {
                    const f32 sample_x = static_cast<f32>(px) + 0.5f;
                    ++image.stats.pixels_tested;
                    const f32 e0 = edge_function(vertex[1], vertex[2], sample_x, sample_y);
                    const f32 e1 = edge_function(vertex[2], vertex[0], sample_x, sample_y);
                    const f32 e2 = edge_function(vertex[0], vertex[1], sample_x, sample_y);
                    if (!inside_edge_signed(e0, area, vertex[1], vertex[2]) ||
                        !inside_edge_signed(e1, area, vertex[2], vertex[0]) ||
                        !inside_edge_signed(e2, area, vertex[0], vertex[1])) {
                        continue;
                    }
 // Geometric coverage, decided before the alpha test: the centroid fallback
 // probes a different pixel and must not resurrect a centre the mask cut.
                    hit = true;
                    if (alpha_tested) {
                        const f32 bary[3] = {e0 * inv_area, e1 * inv_area, e2 * inv_area};
                        if (!alpha_keep(bary)) {
                            ++image.stats.alpha_discarded;
                            continue;
                        }
                    }
                    const f32 depth = (e0 * vertex[0].z + e1 * vertex[1].z + e2 * vertex[2].z) * inv_area;
                    write_pixel(image, static_cast<u32>(px), static_cast<u32>(py),
                                strata_sw_quantize_depth(depth), triangle_id, triangle.cluster_id);
                }
            }
        }

        if (!hit && view.subpixel_fallback) {
            const f32 centroid_x = (vertex[0].x + vertex[1].x + vertex[2].x) / 3.0f;
            const f32 centroid_y = (vertex[0].y + vertex[1].y + vertex[2].y) / 3.0f;
            const i32 px = static_cast<i32>(std::floor(centroid_x));
            const i32 py = static_cast<i32>(std::floor(centroid_y));
            if (px >= 0 && py >= 0 && px < static_cast<i32>(view.width) &&
                py < static_cast<i32>(view.height)) {
                const f32 bary[3] = {1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f};
                if (alpha_tested && !alpha_keep(bary)) {
 // A fully cut-out sub-pixel triangle produces no fragment at all. The counter
 // tracks pixel-centre samples, so the fallback probe is not counted.
                } else {
                    const f32 depth = (vertex[0].z + vertex[1].z + vertex[2].z) / 3.0f;
                    write_pixel(image, static_cast<u32>(px), static_cast<u32>(py),
                                strata_sw_quantize_depth(depth), triangle_id, triangle.cluster_id);
                    ++image.stats.subpixel;
                }
            }
        }
    }

    for (u64 key : image.keys) {
        if (key != strata_sw_empty_key()) {
            ++image.stats.covered;
        }
    }
    return image;
}

StrataSwBlendMode strata_sw_material_blend_mode(const StrataSwMaterial& material) {
    switch (material.blend_mode) {
    case static_cast<u32>(StrataSwBlendMode::Masked):
        return StrataSwBlendMode::Masked;
    case static_cast<u32>(StrataSwBlendMode::Translucent):
        return StrataSwBlendMode::Translucent;
    case static_cast<u32>(StrataSwBlendMode::Opaque):
    default:
 // v1 semantics: an authored alpha-mask flag is still a cutout even though the caller never
 // set an explicit blend mode. This keeps every existing material unchanged.
        return (material.flags & kStrataSwMaterialAlphaMask) != 0u ? StrataSwBlendMode::Masked
                                                                   : StrataSwBlendMode::Opaque;
    }
}

StrataSwComposite strata_sw_clear_composite(u32 width, u32 height) {
    StrataSwComposite result;
    if (width == 0u || height == 0u) {
        return result;
    }
    result.width = width;
    result.height = height;
    result.pixels.assign(static_cast<usize>(width) * height, StrataSwCompositePixel{});
    return result;
}

StrataSwComposite strata_sw_composite_transparent_cpu(
    std::span<const StrataSwTriangle> triangles, std::span<const StrataSwMaterial> materials,
    const StrataSwView& view, std::span<const StrataSwTexture> textures,
    std::span<const StrataSwSkinPalette> skin_palettes) {
    StrataSwComposite result = strata_sw_clear_composite(view.width, view.height);
    if (!result.valid()) {
        return result;
    }
    result.stats.triangles = static_cast<u32>(triangles.size());
    const f32 width = static_cast<f32>(view.width);
    const f32 height = static_cast<f32>(view.height);
    constexpr f32 kInvDepthMax = 1.0f / static_cast<f32>(kStrataSwDepthMax);

 // One rasterised, alpha-tested fragment. Per-pixel lists are kept so translucent fragments can
 // be ordered after every triangle has been submitted (submission order is deliberately NOT the
 // draw order). The sub-pixel centroid fallback of the visibility raster is not modelled here:
 // a triangle smaller than one pixel centre contributes no composite fragment.
    struct Fragment {
        u32 qdepth = 0u;
        u32 triangle_id = 0u;
        Vec4 color{0.0f, 0.0f, 0.0f, 0.0f};
        StrataSwBlendMode blend = StrataSwBlendMode::Opaque;
    };
 // "Nearer" follows the visibility raster's smaller-key rule: smaller quantised depth wins, and
 // a depth tie goes to the smaller triangle id.
    const auto nearer = [](const Fragment& a, const Fragment& b) {
        return a.qdepth < b.qdepth || (a.qdepth == b.qdepth && a.triangle_id < b.triangle_id);
    };
    std::vector<std::vector<Fragment>> per_pixel(result.pixels.size());
    std::vector<bool> used_materials(materials.size(), false);

    const StrataSwMaterial default_material;

    for (usize triangle_index = 0; triangle_index < triangles.size(); ++triangle_index) {
        const StrataSwTriangle& triangle = triangles[triangle_index];
        const u32 triangle_id = static_cast<u32>(triangle_index) + 1u;
 // Bindless-style lookup: the uploaded table size is the only authority. An OOB id cannot
 // index the span; it falls back to the default opaque material and is counted.
        const u32 resolved = strata_sw_resolve_material_index(
            triangle.material_id, static_cast<u32>(materials.size()));
        if (resolved == kStrataSwNoMaterial) {
            ++result.stats.oob_material_fallbacks;
        } else if (!used_materials[resolved]) {
            used_materials[resolved] = true;
            ++result.stats.used_materials;
        }
        const StrataSwMaterial& material =
            resolved == kStrataSwNoMaterial ? default_material : materials[resolved];
        const StrataSwBlendMode blend = strata_sw_material_blend_mode(material);
        const bool translucent = blend == StrataSwBlendMode::Translucent;

        ScreenVertex vertex[3];
        bool clipped = false;
        for (u32 corner = 0u; corner < 3u; ++corner) {
            const Vec3 position = strata_sw_skin_position(triangle, corner, skin_palettes, false);
            const Vec4 clip = view.view_projection * Vec4(position, 1.0f);
            if (!(clip.w > 1.0e-6f) || !std::isfinite(clip.x) || !std::isfinite(clip.y) ||
                !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
                clipped = true;
                break;
            }
            const f32 inv_w = 1.0f / clip.w;
            ScreenVertex& out = vertex[corner];
            out.x = (clip.x * inv_w * 0.5f + 0.5f) * width;
            out.y = (0.5f - clip.y * inv_w * 0.5f) * height;
            out.z = std::clamp(clip.z * inv_w, 0.0f, 1.0f);
            out.w = clip.w;
        }
        if (clipped) {
            continue;
        }

        const f32 area = edge_function(vertex[0], vertex[1], vertex[2].x, vertex[2].y);
        if (area == 0.0f || !std::isfinite(area)) {
            continue;
        }
        if (area < 0.0f) {
            const bool double_sided = (triangle.flags & kStrataSwTriangleDoubleSided) != 0u;
            if (view.backface_cull && !double_sided) {
                continue;
            }
        }

        const f32 min_x = std::min({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 max_x = std::max({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 min_y = std::min({vertex[0].y, vertex[1].y, vertex[2].y});
        const f32 max_y = std::max({vertex[0].y, vertex[1].y, vertex[2].y});
        const i32 min_pixel_x = std::max(0, static_cast<i32>(std::floor(min_x)));
        const i32 min_pixel_y = std::max(0, static_cast<i32>(std::floor(min_y)));
        const i32 max_pixel_x =
            std::min(static_cast<i32>(view.width) - 1, static_cast<i32>(std::ceil(max_x)) - 1);
        const i32 max_pixel_y =
            std::min(static_cast<i32>(view.height) - 1, static_cast<i32>(std::ceil(max_y)) - 1);
        if (min_pixel_x > max_pixel_x || min_pixel_y > max_pixel_y) {
            continue;
        }

        const f32 inv_area = 1.0f / area;
        for (i32 py = min_pixel_y; py <= max_pixel_y; ++py) {
            const f32 sample_y = static_cast<f32>(py) + 0.5f;
            for (i32 px = min_pixel_x; px <= max_pixel_x; ++px) {
                const f32 sample_x = static_cast<f32>(px) + 0.5f;
                const f32 e0 = edge_function(vertex[1], vertex[2], sample_x, sample_y);
                const f32 e1 = edge_function(vertex[2], vertex[0], sample_x, sample_y);
                const f32 e2 = edge_function(vertex[0], vertex[1], sample_x, sample_y);
                if (!inside_edge_signed(e0, area, vertex[1], vertex[2]) ||
                    !inside_edge_signed(e1, area, vertex[2], vertex[0]) ||
                    !inside_edge_signed(e2, area, vertex[0], vertex[1])) {
                    continue;
                }
                const f32 bary[3] = {e0 * inv_area, e1 * inv_area, e2 * inv_area};
 // Perspective-correct interpolation, identical to the GBuffer resolve.
                const f32 weight[3] = {bary[0] / vertex[0].w, bary[1] / vertex[1].w,
                                       bary[2] / vertex[2].w};
                const f32 weight_sum = weight[0] + weight[1] + weight[2];
                if (!(weight_sum > 0.0f) || !std::isfinite(weight_sum)) {
                    continue;
                }
                const f32 lambda[3] = {weight[0] / weight_sum, weight[1] / weight_sum,
                                       weight[2] / weight_sum};
                Vec2 uv{0.0f, 0.0f};
                for (u32 corner = 0u; corner < 3u; ++corner) {
                    uv += triangle.uv[corner] * lambda[corner];
                }
                const Vec2 transformed = {uv.x * material.uv_transform.z + material.uv_transform.x,
                                          uv.y * material.uv_transform.w + material.uv_transform.y};

                Vec4 color = material.base_color;
                const u32 albedo_slot = strata_sw_resolve_material_index(
                    material.albedo_texture, static_cast<u32>(textures.size()));
                if (albedo_slot != kStrataSwNoMaterial && textures[albedo_slot].valid()) {
                    const Vec4 sample = strata_sw_sample_texture(textures[albedo_slot], transformed);
                    color = {material.base_color.x * sample.x, material.base_color.y * sample.y,
                             material.base_color.z * sample.z, material.base_color.w * sample.w};
                }

                if (blend == StrataSwBlendMode::Masked) {
                    f32 alpha = color.w;
                    const u32 alpha_slot = strata_sw_resolve_material_index(
                        material.alpha_texture, static_cast<u32>(textures.size()));
                    if (alpha_slot != kStrataSwNoMaterial && textures[alpha_slot].valid()) {
                        alpha = strata_sw_sample_texture(textures[alpha_slot], transformed).w *
                                material.base_color.w;
                    }
                    if (alpha < material.alpha_cutoff) {
                        ++result.stats.alpha_discarded;
                        continue;
                    }
                }

                Fragment fragment;
                fragment.qdepth = strata_sw_quantize_depth(
                    (e0 * vertex[0].z + e1 * vertex[1].z + e2 * vertex[2].z) * inv_area);
                fragment.triangle_id = triangle_id;
                fragment.color = color;
                fragment.blend = blend;
                if (translucent) {
                    ++result.stats.transparent_fragments;
                } else {
                    ++result.stats.opaque_fragments;
                }
                per_pixel[static_cast<usize>(py) * view.width + static_cast<u32>(px)]
                    .push_back(fragment);
            }
        }
    }

    for (usize index = 0; index < per_pixel.size(); ++index) {
        const std::vector<Fragment>& fragments = per_pixel[index];
        if (fragments.empty()) {
            continue;
        }
 // Opaque/masked background: nearest wins, same key/tie rule as the visibility raster.
        const Fragment* background = nullptr;
        for (const Fragment& fragment : fragments) {
            if (fragment.blend != StrataSwBlendMode::Translucent &&
                (background == nullptr || nearer(fragment, *background))) {
                background = &fragment;
            }
        }
        Vec4 composite{0.0f, 0.0f, 0.0f, 0.0f};
        const Fragment* top = nullptr;
        if (background != nullptr) {
            composite = background->color;
            top = background;
        }
 // Translucent fragments strictly in front of the opaque background, sorted far-to-near.
        std::vector<const Fragment*> ordered;
        for (const Fragment& fragment : fragments) {
            if (fragment.blend != StrataSwBlendMode::Translucent) {
                continue;
            }
            if (background != nullptr && !nearer(fragment, *background)) {
                continue; // behind (or tied with) the opaque winner: depth-rejected
            }
            if (top == nullptr || nearer(fragment, *top)) {
                top = &fragment;
            }
            ordered.push_back(&fragment);
        }
        std::sort(ordered.begin(), ordered.end(), [](const Fragment* a, const Fragment* b) {
 // Back-to-front: farther depth first; on a tie the larger id goes first so the v1
 // tie winner (smaller id) is drawn last and ends on top.
            if (a->qdepth != b->qdepth) {
                return a->qdepth > b->qdepth;
            }
            return a->triangle_id > b->triangle_id;
        });
        for (const Fragment* fragment : ordered) {
            const f32 src_a = std::clamp(fragment->color.w, 0.0f, 1.0f);
            composite.x = fragment->color.x * src_a + composite.x * (1.0f - src_a);
            composite.y = fragment->color.y * src_a + composite.y * (1.0f - src_a);
            composite.z = fragment->color.z * src_a + composite.z * (1.0f - src_a);
            composite.w = src_a + composite.w * (1.0f - src_a);
        }
        StrataSwCompositePixel& pixel = result.pixels[index];
        pixel.color = composite;
        if (top != nullptr) {
            pixel.top_triangle = top->triangle_id;
            pixel.depth = static_cast<f32>(top->qdepth) * kInvDepthMax;
            ++result.stats.covered;
        }
    }
    return result;
}

namespace {

// Fixed-point mirrors of shaders/glsl/include/strata_sw_oit.glsl. Q16.16 keeps the software
// device's u32 atomics deterministic; all four sums are order independent until saturation.
constexpr f32 kOitFixedScale = 65536.0f;
constexpr f32 kOitUintMaxAsFloat = 4294967296.0f; // float(0xFFFFFFFFu), exactly 2^32

[[nodiscard]] u32 oit_to_fixed(f32 value) {
    if (!(value > 0.0f)) {
        return 0u;
    }
    const f32 scaled = value * kOitFixedScale;
    if (scaled >= kOitUintMaxAsFloat) {
        return 0xFFFFFFFFu;
    }
    return static_cast<u32>(scaled + 0.5f);
}

void oit_add_fixed(std::vector<u32>& accum, u32 index, u32 delta, u32& overflows) {
    if (delta == 0u) {
        return;
    }
    const u32 before = accum[index];
    accum[index] = before + delta; // unsigned wrap is defined; the saturate repairs it
    if (before > 0xFFFFFFFFu - delta) {
        accum[index] = 0xFFFFFFFFu;
        ++overflows;
    }
}

// The per-pixel opaque background gather: the CPU half of the device gather in
// shaders/glsl/include/strata_sw_oit.glsl. The OIT permutations composite their
// layers over the nearest opaque/masked fragment rather than the caller's flat
// colour, so the opaque geometry is part of the OIT pass's own output - exactly
// what the source-over compositor already computes and what the reference's OIT resolve reads
// from its base pass.
//
// The key packs the 15-bit quantised depth in the high bits and the 16-bit triangle
// index in the low bits, so ONE comparison decides both the nearest fragment and the
// tie-break; the device side does the same with a single atomicMin on the same key,
// and bit 31 stays clear so the all-ones empty value can never collide with a real
// fragment. An empty key means no opaque fragment reached this pixel, and the resolve
// falls back to the caller's colour. Triangle indices past 65535 clamp to 65535,
// which makes those indices tie - recorded rather than hidden.
//
// The colour is the material base colour of the fragment the key NAMES, resolved
// through the clamped index, which is exactly what the device resolve reads back from
// the material table. Storing the fragment's own colour instead would not be
// reproducible on the device: a plain store cannot be ordered against another
// workgroup's atomicMin, so a loser's colour could land last.
constexpr u32 kOitBackgroundKeyEmpty = 0xFFFFFFFFu;
constexpr u32 kOitBackgroundKeyShift = 16u;
constexpr u32 kOitBackgroundKeyDepthBits = 9u; // 24-bit quantised depth -> 15 bits

[[nodiscard]] u32 oit_pack_rgba8(const Vec4& color);

// The same key packing the device uses, so both sides decide the winner identically.
[[nodiscard]] constexpr u32 oit_pack_background_key(u32 quantised_depth, u32 triangle_index) {
    return ((quantised_depth >> kOitBackgroundKeyDepthBits) << kOitBackgroundKeyShift) |
           std::min(triangle_index, 0xFFFFu);
}

// The colour the device resolve reconstructs for a gathered key: the clamped winning
// index's triangle, the material it names, and that material's clamped base colour -
// or the host default's white where the triangle names no material. Both CPU
// composite loops gather through this so the two sides describe the same rule.
[[nodiscard]] Vec4 oit_gathered_colour(std::span<const StrataSwTriangle> triangles,
                                      std::span<const StrataSwMaterial> materials, u32 key);

class OitBackgroundGather {
    public:
        void reset(usize pixels) {
            keys_.assign(pixels, kOitBackgroundKeyEmpty);
            colours_.assign(pixels, 0u);
        }

        void add(usize pixel, u32 key, const Vec4& colour) {
            if (key < keys_[pixel]) {
                keys_[pixel] = key;
                colours_[pixel] = oit_pack_rgba8(colour);
            }
        }

        [[nodiscard]] bool present(usize pixel) const {
            return keys_[pixel] != kOitBackgroundKeyEmpty;
        }

        [[nodiscard]] Vec4 colour_at(usize pixel) const {
            const u32 word = colours_[pixel];
            return {static_cast<f32>(word & 0xFFu) / 255.0f,
                    static_cast<f32>((word >> 8u) & 0xFFu) / 255.0f,
                    static_cast<f32>((word >> 16u) & 0xFFu) / 255.0f,
                    static_cast<f32>((word >> 24u) & 0xFFu) / 255.0f};
        }

    private:
        std::vector<u32> keys_;
        std::vector<u32> colours_;
    };

[[nodiscard]] u32 oit_pack_rgba8(const Vec4& color) {
    const auto byte = [](f32 value) -> u32 {
        return static_cast<u32>(std::floor(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f));
    };
    return byte(color.x) | (byte(color.y) << 8u) | (byte(color.z) << 16u) | (byte(color.w) << 24u);
}

Vec4 oit_gathered_colour(std::span<const StrataSwTriangle> triangles,
                         std::span<const StrataSwMaterial> materials, u32 key) {
    const u32 clamped = key & 0xFFFFu;
    if (clamped >= triangles.size()) {
        return {1.0f, 1.0f, 1.0f, 1.0f}; // a stale key from a frame with more triangles
    }
    const u32 resolved = strata_sw_resolve_material_index(triangles[clamped].material_id,
                                                          static_cast<u32>(materials.size()));
    if (resolved == kStrataSwNoMaterial) {
        return {1.0f, 1.0f, 1.0f, 1.0f}; // the host's default material is white
    }
    const Vec4& base = materials[resolved].base_color;
    return {std::clamp(base.x, 0.0f, 1.0f), std::clamp(base.y, 0.0f, 1.0f),
            std::clamp(base.z, 0.0f, 1.0f), std::clamp(base.w, 0.0f, 1.0f)};
}

} // namespace

StrataSwOitTarget strata_sw_composite_weighted_blended_cpu(
    std::span<const StrataSwTriangle> triangles, std::span<const StrataSwMaterial> materials,
    std::span<const StrataSwTexture> textures, const StrataSwView& view,
    const StrataSwOitConfig& config) {
    StrataSwOitTarget result;
    if (view.width == 0u || view.height == 0u) {
        return result;
    }
    result.width = view.width;
    result.height = view.height;
    const u32 pixel_count = view.width * view.height;
    result.pixels_rgba8.assign(pixel_count, 0u);

 // Five fixed-point words per pixel plus the two global counters, exactly like the GPU accum
 // buffer. The resolve at the end consumes these words and clears them for the next frame.
    std::vector<u32> accum(static_cast<usize>(pixel_count) * 5u + 2u, 0u);
 // The per-pixel opaque background gather: the CPU half of the device gather.
    OitBackgroundGather background;
    background.reset(pixel_count);
    const u32 fragment_slot = pixel_count * 5u;
    const u32 overflow_slot = fragment_slot + 1u;
    u32 fragments = 0u;
    u32 overflows = 0u;

    const f32 width = static_cast<f32>(view.width);
    const f32 height = static_cast<f32>(view.height);
    const StrataSwMaterial default_material;

 // Layer colour for one pixel centre, and whether the fragment survives the material's
 // alpha mask. Untextured (an empty texture table) this is the per-triangle constant
 // base colour with no mask test, byte-identical to the pre-textured oracle.
    const auto layer_color = [&textures](const StrataSwMaterial& material, const Vec4& base,
                                         const Vec2& uv, Vec4& shaded) -> bool {
        shaded = base;
        if (textures.empty()) {
            return true;
        }
        const Vec2 transformed = {uv.x * material.uv_transform.z + material.uv_transform.x,
                                  uv.y * material.uv_transform.w + material.uv_transform.y};
        const u32 albedo_slot = strata_sw_resolve_material_index(
            material.albedo_texture, static_cast<u32>(textures.size()));
        if (albedo_slot != kStrataSwNoMaterial && textures[static_cast<usize>(albedo_slot)].valid()) {
            const Vec4 sample = strata_sw_sample_texture(textures[static_cast<usize>(albedo_slot)],
                                                          transformed);
            shaded = {std::clamp(base.x * sample.x, 0.0f, 1.0f),
                      std::clamp(base.y * sample.y, 0.0f, 1.0f),
                      std::clamp(base.z * sample.z, 0.0f, 1.0f),
                      std::clamp(base.w * sample.w, 0.0f, 1.0f)};
        }
 // The same predicate the accumulation shader reads (the MaterialFlag bit on
 // meta.x, which the pass uploads verbatim as StrataSwMaterial::flags), so a
 // masked layer cannot disagree between the two paths.
        const bool masked = (material.flags & kStrataSwMaterialAlphaMask) != 0u;
        if (!masked) {
            return true;
        }
        f32 alpha = shaded.w;
        const u32 alpha_slot = strata_sw_resolve_material_index(
            material.alpha_texture, static_cast<u32>(textures.size()));
        if (alpha_slot != kStrataSwNoMaterial && textures[static_cast<usize>(alpha_slot)].valid()) {
            alpha = strata_sw_sample_texture(textures[static_cast<usize>(alpha_slot)], transformed).w *
                    std::clamp(material.base_color.w, 0.0f, 1.0f);
        }
 // A NaN alpha keeps the fragment, because a NaN comparison is false.
        return !(alpha < material.alpha_cutoff);
    };

    const auto add_fragment = [&](u32 pixel_index, const Vec4& color, bool additive, f32 z) {
        const f32 z01 = static_cast<f32>(strata_sw_quantize_depth(z)) /
                        static_cast<f32>(kStrataSwDepthMax);
        const f32 weight = additive ? 1.0f : std::clamp(
            std::pow(std::max(config.depth_start, 0.0f) / std::max(z01, 1.0e-6f), config.exponent),
            config.weight_floor, 1.0f);
        const u32 weight_fixed = additive ? static_cast<u32>(kOitFixedScale) : oit_to_fixed(weight);
        const u32 base = pixel_index * 5u;
        const f32 aw = color.w * static_cast<f32>(weight_fixed);
        oit_add_fixed(accum, base + 0u, static_cast<u32>(color.x * aw + 0.5f), overflows);
        oit_add_fixed(accum, base + 1u, static_cast<u32>(color.y * aw + 0.5f), overflows);
        oit_add_fixed(accum, base + 2u, static_cast<u32>(color.z * aw + 0.5f), overflows);
        oit_add_fixed(accum, base + 3u, static_cast<u32>(aw + 0.5f), overflows);
        const f32 reveal =
            additive ? 0.0f : -std::log(std::max(1.0f - color.w, 1.0e-8f));
        oit_add_fixed(accum, base + 4u, oit_to_fixed(reveal), overflows);
        ++fragments;
    };

    for (usize triangle_index = 0; triangle_index < triangles.size(); ++triangle_index) {
        const StrataSwTriangle& triangle = triangles[triangle_index];
        const u32 resolved = strata_sw_resolve_material_index(
            triangle.material_id, static_cast<u32>(materials.size()));
        const StrataSwMaterial& material =
            resolved == kStrataSwNoMaterial ? default_material : materials[resolved];
 // The opaque/transparent split,

 // opaque or masked triangle is the BACKGROUND the resolve composites over,
 // gathered per pixel by the same nearest-wins rule the source-over
 // compositor uses for its background. The default material is opaque, so a
 // submission that never set blend_mode is a background.
        const bool layer = strata_sw_material_is_oit_layer(material);
        Vec4 color = {std::clamp(material.base_color.x, 0.0f, 1.0f),
                      std::clamp(material.base_color.y, 0.0f, 1.0f),
                      std::clamp(material.base_color.z, 0.0f, 1.0f),
                      std::clamp(material.base_color.w, 0.0f, 1.0f)};
        const bool additive = (material.reserved1 & kStrataSwMaterialOitAdditive) != 0u;
        const bool textured = !textures.empty();


        ScreenVertex vertex[3];
// Layer colour for one pixel centre. Untextured this is the per-triangle
 // constant, so the accumulation below sees the same bytes as before.
        const auto shaded_color = [&material, &textured, &layer_color, &color, &vertex,
                                   &triangle](const f32 bary[3], Vec4& shaded) -> bool {
            shaded = color;
            if (!textured) {
                return true;
            }
            const f32 weight[3] = {bary[0] / vertex[0].w, bary[1] / vertex[1].w,
                                   bary[2] / vertex[2].w};
            const f32 weight_sum = weight[0] + weight[1] + weight[2];
            Vec2 uv{0.0f, 0.0f};
            if (weight_sum > 0.0f && std::isfinite(weight_sum)) {
                const f32 lambda[3] = {weight[0] / weight_sum, weight[1] / weight_sum,
                                       weight[2] / weight_sum};
                for (u32 corner = 0; corner < 3u; ++corner) {
                    uv.x += triangle.uv[corner].x * lambda[corner];
                    uv.y += triangle.uv[corner].y * lambda[corner];
                }
            }
            return layer_color(material, color, uv, shaded);
        };

        bool clipped = false;
        for (u32 corner = 0u; corner < 3u; ++corner) {
 // The OIT subset is static-only: skinned/WPO triangles fall back to their baked
 // positions, the same bytes the GPU record carries in this subset.
            const Vec4 clip = view.view_projection * Vec4(triangle.position[corner], 1.0f);
            if (!(clip.w > 1.0e-6f) || !std::isfinite(clip.x) || !std::isfinite(clip.y) ||
                !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
                clipped = true;
                break;
            }
            const f32 inv_w = 1.0f / clip.w;
            const f32 ndc_x = clip.x * inv_w;
            const f32 ndc_y = clip.y * inv_w;
            vertex[corner].x = (ndc_x * 0.5f + 0.5f) * width;
            vertex[corner].y = (0.5f - ndc_y * 0.5f) * height;
            vertex[corner].z = std::clamp(clip.z * inv_w, 0.0f, 1.0f);
            vertex[corner].w = clip.w;
        }
        if (clipped) {
            continue;
        }
        const f32 area = edge_function(vertex[0], vertex[1], vertex[2].x, vertex[2].y);
        if (area == 0.0f || !std::isfinite(area)) {
            continue;
        }
        if (area < 0.0f && view.backface_cull &&
            (triangle.flags & kStrataSwTriangleDoubleSided) == 0u) {
            continue;
        }

        const f32 min_x = std::min({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 max_x = std::max({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 min_y = std::min({vertex[0].y, vertex[1].y, vertex[2].y});
        const f32 max_y = std::max({vertex[0].y, vertex[1].y, vertex[2].y});
        const i32 min_pixel_x = std::max(0, static_cast<i32>(std::floor(min_x)));
        const i32 min_pixel_y = std::max(0, static_cast<i32>(std::floor(min_y)));
        const i32 max_pixel_x =
            std::min(static_cast<i32>(view.width) - 1, static_cast<i32>(std::ceil(max_x)) - 1);
        const i32 max_pixel_y =
            std::min(static_cast<i32>(view.height) - 1, static_cast<i32>(std::ceil(max_y)) - 1);
        const f32 inv_area = 1.0f / area;
        bool hit = false;
        if (min_pixel_x <= max_pixel_x && min_pixel_y <= max_pixel_y) {
            for (i32 py = min_pixel_y; py <= max_pixel_y; ++py) {
                const f32 sample_y = static_cast<f32>(py) + 0.5f;
                for (i32 px = min_pixel_x; px <= max_pixel_x; ++px) {
                    const f32 sample_x = static_cast<f32>(px) + 0.5f;
                    const f32 e0 = edge_function(vertex[1], vertex[2], sample_x, sample_y);
                    const f32 e1 = edge_function(vertex[2], vertex[0], sample_x, sample_y);
                    const f32 e2 = edge_function(vertex[0], vertex[1], sample_x, sample_y);
                    if (!inside_edge_signed(e0, area, vertex[1], vertex[2]) ||
                        !inside_edge_signed(e1, area, vertex[2], vertex[0]) ||
                        !inside_edge_signed(e2, area, vertex[0], vertex[1])) {
                        continue;
                    }
                    hit = true;
                    const f32 z =
                        (e0 * vertex[0].z + e1 * vertex[1].z + e2 * vertex[2].z) * inv_area;
                    const f32 bary[3] = {e0 * inv_area, e1 * inv_area, e2 * inv_area};
                    Vec4 shaded = color;
                    if (!shaded_color(bary, shaded)) {
                        continue; // masked out at this pixel centre
                    }
                    if (!layer) {
 // The nearest opaque fragment is this pixel's background. The
 // colour is the one the device resolve reconstructs from the
 // key, not this fragment's own, so both sides agree.
                        const u32 key = oit_pack_background_key(
                            strata_sw_quantize_depth(z), static_cast<u32>(triangle_index));
                        background.add(static_cast<u32>(py) * view.width +
                                           static_cast<u32>(px),
                                       key,
                                       oit_gathered_colour(triangles, materials, key));
                        continue;
                    }
                    add_fragment(static_cast<u32>(py) * view.width + static_cast<u32>(px), shaded,
                                 additive, z);
                }
            }
        }
        if (!hit) {
            const f32 centroid_x = (vertex[0].x + vertex[1].x + vertex[2].x) / 3.0f;
            const f32 centroid_y = (vertex[0].y + vertex[1].y + vertex[2].y) / 3.0f;
            const i32 px = static_cast<i32>(std::floor(centroid_x));
            const i32 py = static_cast<i32>(std::floor(centroid_y));
            if (px >= 0 && py >= 0 && px < static_cast<i32>(view.width) &&
                py < static_cast<i32>(view.height)) {
                const f32 z = (vertex[0].z + vertex[1].z + vertex[2].z) / 3.0f;
 // The centroid fallback uses barycentrics of exactly 1/3, the same rule the
 // accumulation shader documents.
                const f32 bary[3] = {1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f};
                Vec4 shaded = color;
                if (shaded_color(bary, shaded)) {
                    if (!layer) {
 // The nearest opaque fragment is this pixel's background. The
 // colour is the one the device resolve reconstructs from the
 // key, which is the clamped index's material, not this
 // fragment's own, so both sides agree.
                        const u32 key = oit_pack_background_key(
                            strata_sw_quantize_depth(z), static_cast<u32>(triangle_index));
                        background.add(static_cast<u32>(py) * view.width +
                                           static_cast<u32>(px),
                                       key, oit_gathered_colour(triangles, materials, key));
                    } else {
                        add_fragment(static_cast<u32>(py) * view.width + static_cast<u32>(px), shaded,
                                     additive, z);
                    }
                }
            }
        }
    }

    accum[fragment_slot] = fragments;
    accum[overflow_slot] = overflows;
    for (u32 pixel = 0u; pixel < pixel_count; ++pixel) {
        const u32 base = pixel * 5u;
        const f32 norm = static_cast<f32>(accum[base + 3u]) / kOitFixedScale;
        const f32 transmittance =
            std::exp(-static_cast<f32>(accum[base + 4u]) / kOitFixedScale);
 // The opaque background this pixel gathered, or the caller's colour where the
 // opaque geometry did not reach.
        Vec4 background_colour = config.background;
        if (background.present(pixel)) {
            background_colour = background.colour_at(pixel);
        }
        Vec4 color = background_colour;
        if (norm > 0.0f) {
            const Vec3 weighted = {static_cast<f32>(accum[base + 0u]) / kOitFixedScale / norm,
                                   static_cast<f32>(accum[base + 1u]) / kOitFixedScale / norm,
                                   static_cast<f32>(accum[base + 2u]) / kOitFixedScale / norm};
            color.x = weighted.x * (1.0f - transmittance) + background_colour.x * transmittance;
            color.y = weighted.y * (1.0f - transmittance) + background_colour.y * transmittance;
            color.z = weighted.z * (1.0f - transmittance) + background_colour.z * transmittance;
        }
        color.w = (1.0f - transmittance) + background_colour.w * transmittance;
 // Opt-in alpha inversion,
 // ): the alpha is replaced with 1 - alpha, RGB unchanged.
        if (config.invert_alpha) {
            color.w = 1.0f - color.w;
        }
        result.pixels_rgba8[pixel] = oit_pack_rgba8(color);
    }
    result.stats.accumulated_fragments = fragments;
    result.stats.overflow_saturates = overflows;
    return result;
}

// Exact-ordering weighted-free variant of the OIT path, and the CPU counterpart of
// the device permutation in shaders/glsl/strata_sw_oit_exact_{accum,resolve}.comp.
// Every submitted triangle contributes one translucent layer, collected in a
// per-pixel list, sorted far-to-near (farther quantised depth first, then the larger
// triangle id first so the smaller id ends on top) and composited back-to-front
// source-over over `config.background`. The opaque/translucent split of the
// source-over compositor above is deliberately absent: this permutation composites
// exactly what is submitted, which is what the device permutation can see too.
StrataSwOitTarget strata_sw_composite_exact_order_cpu(
    std::span<const StrataSwTriangle> triangles, std::span<const StrataSwMaterial> materials,
    std::span<const StrataSwTexture> textures, const StrataSwView& view,
    const StrataSwOitConfig& config) {
    StrataSwOitTarget result;
    if (view.width == 0u || view.height == 0u) {
        return result;
    }
    result.width = view.width;
    result.height = view.height;
    const u32 pixel_count = view.width * view.height;
    result.pixels_rgba8.assign(static_cast<usize>(pixel_count), 0u);

 // One quantised depth, one 1-based triangle id and one straight RGBA colour per
 // layer. The list capacity mirrors the device store's kOitExactCapacity, and a
 // submission past it is counted and dropped by both sides.
    constexpr u32 kExactCapacity = 8u;
    struct Layer {
        u32 qdepth = 0u;
        u32 triangle_id = 0u;
        Vec4 color{0.0f, 0.0f, 0.0f, 0.0f};
    };
    std::vector<std::vector<Layer>> per_pixel(static_cast<usize>(pixel_count));
 // The per-pixel opaque background gather: the CPU half of the device gather.
    OitBackgroundGather background;
    background.reset(pixel_count);
    u32 fragments = 0u;
    u32 dropped = 0u;

    const f32 width = static_cast<f32>(view.width);
    const f32 height = static_cast<f32>(view.height);
    const StrataSwMaterial default_material;

    const auto shade = [&textures](const StrataSwMaterial& material, const Vec4& base, const Vec2& uv,
                                   Vec4& shaded) -> bool {
        shaded = base;
        if (textures.empty()) {
            return true;
        }
        const Vec2 transformed = {uv.x * material.uv_transform.z + material.uv_transform.x,
                                  uv.y * material.uv_transform.w + material.uv_transform.y};
        const u32 albedo_slot = strata_sw_resolve_material_index(
            material.albedo_texture, static_cast<u32>(textures.size()));
        if (albedo_slot != kStrataSwNoMaterial && textures[static_cast<usize>(albedo_slot)].valid()) {
            const Vec4 sample = strata_sw_sample_texture(textures[static_cast<usize>(albedo_slot)],
                                                          transformed);
            shaded = {std::clamp(base.x * sample.x, 0.0f, 1.0f),
                      std::clamp(base.y * sample.y, 0.0f, 1.0f),
                      std::clamp(base.z * sample.z, 0.0f, 1.0f),
                      std::clamp(base.w * sample.w, 0.0f, 1.0f)};
        }
        if ((material.flags & kStrataSwMaterialAlphaMask) == 0u) {
            return true;
        }
        f32 alpha = shaded.w;
        const u32 alpha_slot = strata_sw_resolve_material_index(
            material.alpha_texture, static_cast<u32>(textures.size()));
        if (alpha_slot != kStrataSwNoMaterial && textures[static_cast<usize>(alpha_slot)].valid()) {
            alpha = strata_sw_sample_texture(textures[static_cast<usize>(alpha_slot)], transformed).w *
                    std::clamp(material.base_color.w, 0.0f, 1.0f);
        }
 // A NaN alpha keeps the fragment, because a NaN comparison is false.
        return !(alpha < material.alpha_cutoff);
    };

    for (usize triangle_index = 0; triangle_index < triangles.size(); ++triangle_index) {
        const StrataSwTriangle& triangle = triangles[triangle_index];
        const u32 triangle_id = static_cast<u32>(triangle_index) + 1u;
        const u32 resolved = strata_sw_resolve_material_index(
            triangle.material_id, static_cast<u32>(materials.size()));
        const StrataSwMaterial& material =
            resolved == kStrataSwNoMaterial ? default_material : materials[resolved];
 // The opaque/transparent split,

 // masked triangle is the BACKGROUND the resolve composites over, gathered
 // per pixel below by the same nearest-wins rule the source-over compositor
 // uses for its background.
        const bool layer = strata_sw_material_is_oit_layer(material);
        const Vec4 base = {std::clamp(material.base_color.x, 0.0f, 1.0f),
                           std::clamp(material.base_color.y, 0.0f, 1.0f),
                           std::clamp(material.base_color.z, 0.0f, 1.0f),
                           std::clamp(material.base_color.w, 0.0f, 1.0f)};

        ScreenVertex vertex[3];
        bool clipped = false;
        for (u32 corner = 0u; corner < 3u; ++corner) {
 // The OIT subset is static-only: skinned/WPO triangles fall back to their
 // baked positions, the same bytes the device permutation carries.
            const Vec4 clip = view.view_projection * Vec4(triangle.position[corner], 1.0f);
            if (!(clip.w > 1.0e-6f) || !std::isfinite(clip.x) || !std::isfinite(clip.y) ||
                !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
                clipped = true;
                break;
            }
            const f32 inv_w = 1.0f / clip.w;
            const f32 ndc_x = clip.x * inv_w;
            const f32 ndc_y = clip.y * inv_w;
            vertex[corner].x = (ndc_x * 0.5f + 0.5f) * width;
            vertex[corner].y = (0.5f - ndc_y * 0.5f) * height;
            vertex[corner].z = std::clamp(clip.z * inv_w, 0.0f, 1.0f);
            vertex[corner].w = clip.w;
        }
        if (clipped) {
            continue;
        }
        const f32 area = edge_function(vertex[0], vertex[1], vertex[2].x, vertex[2].y);
        if (area == 0.0f || !std::isfinite(area)) {
            continue;
        }
        if (area < 0.0f && view.backface_cull &&
            (triangle.flags & kStrataSwTriangleDoubleSided) == 0u) {
            continue;
        }

        const f32 min_x = std::min({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 max_x = std::max({vertex[0].x, vertex[1].x, vertex[2].x});
        const f32 min_y = std::min({vertex[0].y, vertex[1].y, vertex[2].y});
        const f32 max_y = std::max({vertex[0].y, vertex[1].y, vertex[2].y});
        const i32 min_pixel_x = std::max(0, static_cast<i32>(std::floor(min_x)));
        const i32 min_pixel_y = std::max(0, static_cast<i32>(std::floor(min_y)));
        const i32 max_pixel_x =
            std::min(static_cast<i32>(view.width) - 1, static_cast<i32>(std::ceil(max_x)) - 1);
        const i32 max_pixel_y =
            std::min(static_cast<i32>(view.height) - 1, static_cast<i32>(std::ceil(max_y)) - 1);
        const f32 inv_area = 1.0f / area;
        if (min_pixel_x <= max_pixel_x && min_pixel_y <= max_pixel_y) {
            for (i32 py = min_pixel_y; py <= max_pixel_y; ++py) {
                const f32 sample_y = static_cast<f32>(py) + 0.5f;
                for (i32 px = min_pixel_x; px <= max_pixel_x; ++px) {
                    const f32 sample_x = static_cast<f32>(px) + 0.5f;
                    const f32 e0 = edge_function(vertex[1], vertex[2], sample_x, sample_y);
                    const f32 e1 = edge_function(vertex[2], vertex[0], sample_x, sample_y);
                    const f32 e2 = edge_function(vertex[0], vertex[1], sample_x, sample_y);
                    if (!inside_edge_signed(e0, area, vertex[1], vertex[2]) ||
                        !inside_edge_signed(e1, area, vertex[2], vertex[0]) ||
                        !inside_edge_signed(e2, area, vertex[0], vertex[1])) {
                        continue;
                    }
                    const f32 z =
                        (e0 * vertex[0].z + e1 * vertex[1].z + e2 * vertex[2].z) * inv_area;
                    const u32 qdepth = strata_sw_quantize_depth(z);
                    const f32 bary[3] = {e0 * inv_area, e1 * inv_area, e2 * inv_area};
                    const f32 weight[3] = {bary[0] / vertex[0].w, bary[1] / vertex[1].w,
                                           bary[2] / vertex[2].w};
                    const f32 weight_sum = weight[0] + weight[1] + weight[2];
                    Vec2 uv{0.0f, 0.0f};
                    if (weight_sum > 0.0f && std::isfinite(weight_sum)) {
                        const f32 lambda[3] = {weight[0] / weight_sum, weight[1] / weight_sum,
                                               weight[2] / weight_sum};
                        for (u32 corner = 0; corner < 3u; ++corner) {
                            uv.x += triangle.uv[corner].x * lambda[corner];
                            uv.y += triangle.uv[corner].y * lambda[corner];
                        }
                    }
                    Vec4 shaded = base;
                    if (!shade(material, base, uv, shaded)) {
                        continue; // masked out at this pixel centre: not counted, both sides
                    }
 // An opaque or masked fragment is the background instead of a layer: it is
 // gathered and it is neither counted nor stored.
                    if (!layer) {
 // The nearest opaque fragment is this pixel's background; the
 // colour is the one the device resolve reconstructs from the
 // key, which is the clamped index's material, not this
 // fragment's own, so both sides agree.
                        const u32 key = oit_pack_background_key(
                            qdepth, static_cast<u32>(triangle_index));
                        background.add(static_cast<usize>(py) * view.width +
                                           static_cast<u32>(px),
                                       key, oit_gathered_colour(triangles, materials, key));
                        continue;
                    }
 // Every fragment that survives the mask is counted, stored or dropped,
 // exactly as the device permutation counts it after its mask check.
                    ++fragments;
                    std::vector<Layer>& list =
                        per_pixel[static_cast<usize>(py) * view.width + static_cast<u32>(px)];
                    if (list.size() >= kExactCapacity) {
                        ++dropped; // past the capacity: counted and dropped, both sides
                        continue;
                    }
                    Layer layer;
                    layer.qdepth = qdepth;
                    layer.triangle_id = triangle_id;
                    layer.color = shaded;
                    list.push_back(layer);
                }
            }
        }
    }

    for (u32 pixel = 0u; pixel < pixel_count; ++pixel) {
        std::vector<Layer>& list = per_pixel[static_cast<usize>(pixel)];
        std::sort(list.begin(), list.end(), [](const Layer& a, const Layer& b) {
 // Back-to-front: farther depth first; on a tie the larger id goes first so
 // the smaller id is drawn last and ends on top.
            if (a.qdepth != b.qdepth) {
                return a.qdepth > b.qdepth;
            }
            return a.triangle_id > b.triangle_id;
        });
 // The opaque background this pixel gathered, or the caller's colour where the
 // opaque geometry did not reach.
        Vec4 color = background.present(pixel) ? background.colour_at(pixel) : config.background;
        for (const Layer& layer : list) {
            const f32 src_a = std::clamp(layer.color.w, 0.0f, 1.0f);
            color.x = layer.color.x * src_a + color.x * (1.0f - src_a);
            color.y = layer.color.y * src_a + color.y * (1.0f - src_a);
            color.z = layer.color.z * src_a + color.z * (1.0f - src_a);
            color.w = src_a + color.w * (1.0f - src_a);
        }
 // Opt-in alpha inversion,
 // ): the alpha is replaced with 1 - alpha, RGB unchanged.
        if (config.invert_alpha) {
            color.w = 1.0f - color.w;
        }
        result.pixels_rgba8[pixel] = oit_pack_rgba8(color);
    }
    result.stats.accumulated_fragments = fragments;
    result.stats.overflow_saturates = dropped;
    return result;
}

StrataSwGbuffer strata_sw_resolve_gbuffer_cpu(const StrataSwImage& image,
                                              std::span<const StrataSwTriangle> triangles,
                                              std::span<const StrataSwMaterial> materials,
                                              const StrataSwView& view,
                                              std::span<const StrataSwTexture> textures,
                                              std::span<const StrataSwSkinPalette> skin_palettes) {
    StrataSwGbuffer result;
    result.width = image.width;
    result.height = image.height;
    if (!image.valid() || image.width != view.width || image.height != view.height) {
        return result;
    }
    const usize pixels = static_cast<usize>(image.width) * image.height;
    result.pixels.assign(pixels, StrataSwGbufferPixel{});
    result.stats.pixels = static_cast<u32>(pixels);

    const StrataSwMaterial default_material{};
    const f32 width = static_cast<f32>(image.width);
    const f32 height = static_cast<f32>(image.height);
    constexpr f32 kInvDepthMax = 1.0f / static_cast<f32>(kStrataSwDepthMax);

 // Corner attributes depend only on the triangle, not on the pixel. Cache them against the
 // current triangle id so the triangle-space Jacobian is built once per contiguous run of
 // covered pixels instead of once per fragment.
    u32 cached_triangle_id = 0u;
    Vec3 cached_normal[3];
    Vec4 cached_tangent[3];

    for (u32 y = 0; y < image.height; ++y) {
        for (u32 x = 0; x < image.width; ++x) {
            const usize index = static_cast<usize>(y) * image.width + x;
            const u64 key = image.key_at(x, y);
            const u32 triangle_id = strata_sw_key_triangle(key);
            if (triangle_id == 0u) {
                ++result.stats.empty;
                continue;
            }
            if (triangle_id > triangles.size()) {
 // The key is not empty but names no submitted triangle. Leaving the cleared
 // values is the documented fallback; stale bytes are never interpreted.
                ++result.stats.missing_triangle;
                continue;
            }
            const StrataSwTriangle& triangle = triangles[triangle_id - 1u];
            if (cached_triangle_id != triangle_id) {
                cached_triangle_id = triangle_id;
                for (u32 corner = 0; corner < 3u; ++corner) {
                    cached_normal[corner] = strata_sw_skin_normal(triangle, corner, skin_palettes, false);
                    cached_tangent[corner] = strata_sw_skin_tangent(triangle, corner, skin_palettes, false);
                }
            }

            ScreenVertex vertex[3];
            bool invalid = false;
            for (u32 corner = 0; corner < 3u; ++corner) {
                const Vec3 position = strata_sw_skin_position(triangle, corner, skin_palettes, false);
                const Vec4 clip = view.view_projection * Vec4(position, 1.0f);
                if (!(clip.w > 1.0e-6f) || !std::isfinite(clip.x) || !std::isfinite(clip.y) ||
                    !std::isfinite(clip.z) || !std::isfinite(clip.w)) {
                    invalid = true;
                    break;
                }
                const f32 inv_w = 1.0f / clip.w;
                ScreenVertex& out = vertex[corner];
                out.x = (clip.x * inv_w * 0.5f + 0.5f) * width;
                out.y = (0.5f - clip.y * inv_w * 0.5f) * height;
                out.z = std::clamp(clip.z * inv_w, 0.0f, 1.0f);
                out.w = clip.w;
            }
            if (invalid) {
                ++result.stats.missing_triangle;
                continue;
            }

            const f32 area = edge_function(vertex[0], vertex[1], vertex[2].x, vertex[2].y);
            if (area == 0.0f || !std::isfinite(area)) {
                ++result.stats.missing_triangle;
                continue;
            }

            const f32 sample_x = static_cast<f32>(x) + 0.5f;
            const f32 sample_y = static_cast<f32>(y) + 0.5f;
            const f32 e0 = edge_function(vertex[1], vertex[2], sample_x, sample_y);
            const f32 e1 = edge_function(vertex[2], vertex[0], sample_x, sample_y);
            const f32 e2 = edge_function(vertex[0], vertex[1], sample_x, sample_y);
            const bool inside = inside_edge_signed(e0, area, vertex[1], vertex[2]) &&
                                inside_edge_signed(e1, area, vertex[2], vertex[0]) &&
                                inside_edge_signed(e2, area, vertex[0], vertex[1]);

            f32 bary[3];
            if (inside) {
                const f32 inv_area = 1.0f / area;
                bary[0] = e0 * inv_area;
                bary[1] = e1 * inv_area;
                bary[2] = e2 * inv_area;
            } else {
 // The only way a triangle owns a pixel whose centre is outside it is the
 // documented centroid fallback. The centroid barycentrics are exactly 1/3.
                bary[0] = bary[1] = bary[2] = 1.0f / 3.0f;
                ++result.stats.subpixel;
            }

 // Perspective-correct interpolation: screen barycentrics divided by clip w.
            const f32 weight[3] = {bary[0] / vertex[0].w, bary[1] / vertex[1].w, bary[2] / vertex[2].w};
            const f32 weight_sum = weight[0] + weight[1] + weight[2];
            if (!(weight_sum > 0.0f) || !std::isfinite(weight_sum)) {
                ++result.stats.missing_triangle;
                continue;
            }
            const f32 lambda[3] = {weight[0] / weight_sum, weight[1] / weight_sum, weight[2] / weight_sum};

            Vec3 normal{0.0f, 0.0f, 0.0f};
            Vec3 tangent{0.0f, 0.0f, 0.0f};
            f32 handedness = 0.0f;
            Vec2 uv{0.0f, 0.0f};
            for (u32 corner = 0; corner < 3u; ++corner) {
 // Static triangles return the recorded bytes unchanged, so their interpolation
 // stays bit-identical to the pre-skin resolve.
                normal += cached_normal[corner] * lambda[corner];
                tangent += cached_tangent[corner].xyz() * lambda[corner];
                handedness += cached_tangent[corner].w * lambda[corner];
                uv += triangle.uv[corner] * lambda[corner];
            }
            normal = normalize_or(normal, {0.0f, 0.0f, 1.0f});
            if (length_squared(tangent) < 1.0e-8f) {
                tangent = orthogonal_tangent(normal);
            } else {
                tangent = normalize_or(tangent, {1.0f, 0.0f, 0.0f});
            }

            const bool front_facing = area > 0.0f;
            const StrataSwMaterial* material = nullptr;
            if (triangle.material_id < materials.size()) {
                material = &materials[triangle.material_id];
            } else {
                material = &default_material;
                ++result.stats.missing_material;
            }
            if (!front_facing && (material->flags & kStrataSwMaterialDoubleSided) != 0u) {
                normal = -normal;
                tangent = -tangent;
                ++result.stats.backface;
            }

            const Vec2 transformed_uv = {uv.x * material->uv_transform.z + material->uv_transform.x,
                                         uv.y * material->uv_transform.w + material->uv_transform.y};

 // Texture fetches in gbuffer.frag order: base colour, ORM, then the normal map.
            const auto texture_at = [&](u32 index) -> const StrataSwTexture* {
                if (index == kStrataSwNoTexture || index >= textures.size()) {
                    return nullptr;
                }
                return textures[index].valid() ? &textures[index] : nullptr;
            };
            const bool wants_normal = (material->flags & kStrataSwMaterialNormalMap) != 0u;
            const bool wants_occlusion = (material->flags & kStrataSwMaterialOcclusion) != 0u;
            const StrataSwTexture* albedo_texture = texture_at(material->albedo_texture);
            const StrataSwTexture* normal_texture =
                wants_normal ? texture_at(material->normal_texture) : nullptr;
            const StrataSwTexture* orm_texture = texture_at(material->orm_texture);

            Vec4 base = material->base_color;
            if (albedo_texture != nullptr) {
                const Vec4 sample = strata_sw_sample_texture(*albedo_texture, transformed_uv);
                base = {material->base_color.x * sample.x, material->base_color.y * sample.y,
                        material->base_color.z * sample.z, material->base_color.w * sample.w};
            } else {
                ++result.stats.missing_albedo;
            }

            if (wants_normal && normal_texture == nullptr) {
                ++result.stats.missing_normal;
            }
            if (normal_texture != nullptr) {
                const Vec4 sample = strata_sw_sample_texture(*normal_texture, transformed_uv);
                Vec3 n{sample.x * 2.0f - 1.0f, sample.y * 2.0f - 1.0f, sample.z * 2.0f - 1.0f};
                n.x *= material->normal_scale;
                n.y *= material->normal_scale;
                const f32 planar = n.x * n.x + n.y * n.y;
                n.z = std::sqrt(std::max(1.0f - planar, 0.0f));
                const Vec3 bitangent = cross(normal, tangent) * (handedness < 0.0f ? -1.0f : 1.0f);
                const Vec3 reconstructed{tangent.x * n.x + bitangent.x * n.y + normal.x * n.z,
                                         tangent.y * n.x + bitangent.y * n.y + normal.y * n.z,
                                         tangent.z * n.x + bitangent.z * n.y + normal.z * n.z};
                normal = normalize_or(reconstructed, normal);
            }

            f32 roughness = 0.0f;
            f32 metallic = 0.0f;
            f32 ao = 1.0f;
            if (orm_texture != nullptr) {
                const Vec4 orm = strata_sw_sample_texture(*orm_texture, transformed_uv);
                roughness = std::clamp(material->params.y * orm.y, 0.0f, 1.0f);
                metallic = std::clamp(material->params.x * orm.z, 0.0f, 1.0f);
                if (wants_occlusion) {
                    ao = std::clamp(1.0f + material->occlusion_strength * (orm.x - 1.0f), 0.0f, 1.0f);
                }
            } else {
 // Constant factors for the missing map. gbuffer.frag samples a white ORM
 // fallback, so an absent ORM map gives AO 1.0, never a constant override.
                roughness = std::clamp(material->params.y, 0.0f, 1.0f);
                metallic = std::clamp(material->params.x, 0.0f, 1.0f);
                ao = 1.0f;
                ++result.stats.missing_orm;
            }
            if (albedo_texture != nullptr || orm_texture != nullptr || normal_texture != nullptr) {
                ++result.stats.textured;
            }

            StrataSwGbufferPixel& pixel = result.pixels[index];
            pixel.albedo = {base.x, base.y, base.z, base.w};
            pixel.normal = {normal.x, normal.y, normal.z, front_facing ? 1.0f : 0.0f};
            u32 packed_flags = material->gbuffer_flags & 0xffu;
            if ((material->flags & kStrataSwMaterialNoShadow) != 0u) {
 // gbuffer.frag writes bit 0 of the packed byte for "do not receive shadows";
 // the material flag must reach that byte, not just the Strata-side hint.
                packed_flags |= 1u;
            }
            const f32 flags = static_cast<f32>(packed_flags) / 255.0f;
            pixel.material = {roughness, metallic, ao, flags};
            pixel.depth = static_cast<f32>(strata_sw_key_depth(key)) * kInvDepthMax;
            pixel.velocity = {0.0f, 0.0f};
            if (view.has_previous_view) {
 // pbr.vert evaluates velocity per vertex and the rasteriser interpolates it.
 // Both NDC sets are projective functions of the same local vertex, so the
 // perspective weights make this exact at the fragment.
                Vec2 corner_velocity[3];
                bool velocity_valid = true;
                for (u32 corner = 0; corner < 3u; ++corner) {
                    const Vec3 current_position =
                        strata_sw_skin_position(triangle, corner, skin_palettes, false);
                    const Vec4 current_clip = view.view_projection * Vec4(current_position, 1.0f);
                    const Vec3 previous_position =
                        strata_sw_skin_position(triangle, corner, skin_palettes, true);
                    const Vec4 previous_clip = view.prev_view_projection * Vec4(previous_position, 1.0f);
                    if (!(current_clip.w > 1.0e-5f) || !(previous_clip.w > 1.0e-5f)) {
                        velocity_valid = false;
                        break;
                    }
                    const Vec2 current_ndc = {current_clip.x / current_clip.w,
                                              current_clip.y / current_clip.w};
                    const Vec2 previous_ndc = {previous_clip.x / previous_clip.w,
                                               previous_clip.y / previous_clip.w};
                    const Vec2 delta = current_ndc - previous_ndc;
                    corner_velocity[corner] = {delta.x * 0.5f, delta.y * -0.5f};
                }
                if (velocity_valid) {
                    pixel.velocity = corner_velocity[0] * lambda[0] + corner_velocity[1] * lambda[1] +
                                     corner_velocity[2] * lambda[2];
                }
            }
            ++result.stats.covered;
        }
    }
    return result;
}

namespace {

[[nodiscard]] u16 load_index_u16(const u8* bytes) {
    return static_cast<u16>(bytes[0]) | static_cast<u16>(bytes[1]) << 8u;
}

[[nodiscard]] u32 load_index_u32(const u8* bytes) {
    return static_cast<u32>(bytes[0]) | static_cast<u32>(bytes[1]) << 8u | static_cast<u32>(bytes[2]) << 16u |
           static_cast<u32>(bytes[3]) << 24u;
}

void set_page_error(std::string* error, const char* message) {
    if (error != nullptr) {
 *error = message;
    }
}

} // namespace

bool strata_sw_append_geometry_pages(const asset::StrataAsset& asset, std::span<const u32> page_ids,
                                     const Mat4& model, std::span<const StrataSwMaterial> materials,
                                     std::vector<StrataSwTriangle>& out, StrataSwGeometryStats* stats,
                                     std::string* error, const Mat4* prev_model) {
 // Decode into a local list and append once at the end. A page that fails halfway through the
 // request therefore leaves the caller's `out` byte-identical instead of holding a prefix.
    std::vector<StrataSwTriangle> decoded;
    StrataSwGeometryStats local_stats{};
    const auto fail = [&](const char* message) {
        set_page_error(error, message);
        if (stats != nullptr) {
 *stats = local_stats;
        }
        return false;
    };
    if (!asset.has_geometry()) {
        return fail("Strata asset has no geometry pages");
    }
    if (asset.geometry_cluster_offsets.size() < asset.clusters.size()) {
        return fail("Strata asset has no per-cluster page index base");
    }
    const Mat4 normal_matrix = model.inverse().transposed();
    const Mat4 previous_model = prev_model != nullptr ? *prev_model : model;
    const bool has_previous_model = prev_model != nullptr;
    for (const u32 page_id : page_ids) {
        if (page_id >= asset.geometry_pages.size() || page_id >= asset.pages.size()) {
            ++local_stats.missing_pages;
            return fail("Strata geometry page id is out of range");
        }
        std::vector<asset::StrataDecodedVertex> vertices;
        if (!asset::decode_strata_geometry_page(asset, page_id, vertices, error)) {
            if (stats != nullptr) {
 *stats = local_stats;
            }
            return false;
        }
        const asset::StrataGeometryPage& directory = asset.geometry_pages[page_id];
        if (directory.data_offset > asset.geometry_data.size() ||
            directory.data_bytes < asset::kStrataGeometryHeaderSize ||
            directory.data_bytes > asset.geometry_data.size() - directory.data_offset) {
            return fail("Strata geometry page range is invalid");
        }
        asset::StrataGeometryPageHeader header;
        std::memcpy(&header, asset.geometry_data.data() + directory.data_offset, sizeof(header));
        if (header.index_offset > directory.data_bytes ||
            header.index_count >
                (directory.data_bytes - header.index_offset) / (header.index_width == 2u ? 2u : 4u)) {
            return fail("Strata geometry page index range is invalid");
        }
        const u8* page_base = asset.geometry_data.data() + directory.data_offset;
 // The page may carry an optional per-vertex skin stream. When present and
 // in range, the bridge emits bind-space triangles with influences so the
 // rasterizer can skin them with the caller's palette instead of freezing
 // them to the bind pose.
        const bool skinned_page = header.skin_offset != 0u && header.skin_offset <= directory.data_bytes &&
                                  static_cast<u64>(header.vertex_count) * asset::kStrataGeometrySkinStride <=
                                      directory.data_bytes - header.skin_offset;
        const u8* skin_base = skinned_page ? page_base + header.skin_offset : nullptr;
        const u8* indices = page_base + header.index_offset;
        const auto page_index = [&](u32 index) -> u32 {
            if (header.index_width == 2u) {
                return load_index_u16(indices + static_cast<usize>(index) * 2u);
            }
            return load_index_u32(indices + static_cast<usize>(index) * 4u);
        };

        const asset::StrataPage& page = asset.pages[page_id];
        for (u32 local_cluster = 0; local_cluster < page.cluster_count; ++local_cluster) {
            const u32 cluster_index = page.first_cluster + local_cluster;
            if (cluster_index >= asset.clusters.size()) {
                return fail("Strata geometry cluster is out of range");
            }
            const asset::StrataCluster& cluster = asset.clusters[cluster_index];
            const u32 base = asset.geometry_cluster_offsets[cluster_index];
            const u32 count = cluster.index_count;
            if (count == 0u || base > header.index_count || count > header.index_count - base) {
                return fail("Strata geometry cluster index range is invalid");
            }
            const StrataSwMaterial* material =
                cluster.material_index < materials.size() ? &materials[cluster.material_index] : nullptr;
            for (u32 first = 0; first + 2u < count; first += 3u) {
                const u32 index[3] = {page_index(base + first), page_index(base + first + 1u),
                                      page_index(base + first + 2u)};
                bool valid = true;
                for (u32 corner = 0; corner < 3u; ++corner) {
                    if (index[corner] >= vertices.size()) {
                        valid = false;
                        break;
                    }
                }
                if (!valid) {
                    ++local_stats.skipped_triangles;
                    continue;
                }
                asset::StrataDecodedSkin skins[3];
                bool all_skinned = skinned_page;
                if (all_skinned) {
                    for (u32 corner = 0; corner < 3u; ++corner) {
                        if (index[corner] >= header.vertex_count ||
                            !asset::decode_strata_skin(header,
                                                       skin_base + static_cast<usize>(index[corner]) *
                                                                       asset::kStrataGeometrySkinStride,
                                                       skins[corner]) ||
                            skins[corner].weight_sum() <= 0.0f) {
                            all_skinned = false;
                            break;
                        }
                    }
                }
                StrataSwTriangle triangle;
                for (u32 corner = 0; corner < 3u; ++corner) {
                    const asset::StrataDecodedVertex& source = vertices[index[corner]];
                    if (all_skinned) {
 // Bind space: the rasterizer applies the palette before
 // the model matrix, as the page vertex stage does.
                        triangle.position[corner] = source.position;
                        triangle.prev_position[corner] = source.position;
                        triangle.normal[corner] = normalize_or(source.normal, {0.0f, 0.0f, 1.0f});
                        triangle.tangent[corner] = {1.0f, 0.0f, 0.0f, source.tangent_sign};
                        triangle.skin_joints[corner] = Vec4{static_cast<f32>(skins[corner].joints[0]),
                                                            static_cast<f32>(skins[corner].joints[1]),
                                                            static_cast<f32>(skins[corner].joints[2]),
                                                            static_cast<f32>(skins[corner].joints[3])};
                        triangle.skin_weights[corner] =
                            Vec4{skins[corner].weights[0], skins[corner].weights[1], skins[corner].weights[2],
                                 skins[corner].weights[3]};
                    } else {
                        triangle.position[corner] = (model * Vec4(source.position, 1.0f)).xyz();
                        triangle.prev_position[corner] = (previous_model * Vec4(source.position, 1.0f)).xyz();
                        Vec3 world_normal = normal_matrix.transform_direction(source.normal);
                        triangle.normal[corner] = normalize_or(world_normal, {0.0f, 0.0f, 1.0f});
                        const Vec3 tangent_source{1.0f, 0.0f, 0.0f};
                        Vec3 world_tangent = model.transform_direction(tangent_source);
                        world_tangent = normalize_or(world_tangent, {1.0f, 0.0f, 0.0f});
                        triangle.tangent[corner] = {world_tangent.x, world_tangent.y, world_tangent.z,
                                                    source.tangent_sign};
                    }
                    triangle.uv[corner] = source.uv;
                }
                triangle.cluster_id = cluster_index;
                triangle.color = 0x00FFFFFFu;
                triangle.flags =
                    (material != nullptr && (material->flags & kStrataSwMaterialDoubleSided) != 0u)
                        ? kStrataSwTriangleDoubleSided
                        : 0u;
                if (has_previous_model) {
                    triangle.flags |= kStrataSwTrianglePreviousPosition;
                }
                if (all_skinned) {
                    triangle.flags |= kStrataSwTriangleSkinned;
                    ++local_stats.skinned_triangles;
                }
                triangle.material_id = cluster.material_index;
                decoded.push_back(triangle);
                ++local_stats.triangles;
            }
        }
        ++local_stats.pages;
    }
    out.insert(out.end(), decoded.begin(), decoded.end());
    if (stats != nullptr) {
 *stats = local_stats;
    }
    return true;
}

std::vector<StrataSwTriangle> strata_sw_synthetic_scene(u32 cells_x, u32 cells_y, u32 layers,
                                                        u32 triangles_per_cluster) {
    std::vector<StrataSwTriangle> triangles;
    if (cells_x == 0u || cells_y == 0u || layers == 0u) {
        return triangles;
    }
    const u32 safe_cluster = std::max(triangles_per_cluster, 1u);
    const f32 cell_width = 2.0f / static_cast<f32>(cells_x);
    const f32 cell_height = 2.0f / static_cast<f32>(cells_y);
    for (u32 layer = 0; layer < layers; ++layer) {
 // Clip-space z must be in [0, 1] for the identity view-projection used by the preview;
 // negative values all clamp to 0 and erase the depth layering the scene is meant to show.
        const f32 depth_base = 0.15f + 0.16f * static_cast<f32>(layer);
        for (u32 y = 0; y < cells_y; ++y) {
            for (u32 x = 0; x < cells_x; ++x) {
                const f32 x0 = -1.0f + static_cast<f32>(x) * cell_width;
                const f32 y0 = 1.0f - static_cast<f32>(y) * cell_height;
                const f32 x1 = x0 + cell_width;
                const f32 y1 = y0 - cell_height;
 // Y up clip space. This order maps to a positive screen-space area and is
 // therefore a front face under the documented winding rule.
                const f32 z00 = depth_base + 0.02f * std::sin(static_cast<f32>(x) * 0.35f) +
                                0.015f * std::cos(static_cast<f32>(y) * 0.27f);
                const f32 z10 = depth_base + 0.02f * std::sin(static_cast<f32>(x + 1u) * 0.35f) +
                                0.015f * std::cos(static_cast<f32>(y) * 0.27f);
                const f32 z01 = depth_base + 0.02f * std::sin(static_cast<f32>(x) * 0.35f) +
                                0.015f * std::cos(static_cast<f32>(y + 1u) * 0.27f);
                const u32 cell = layer * cells_x * cells_y + y * cells_x + x;
                const u32 cluster = cell / safe_cluster;
 // Keep every cluster above a small floor so the debug preview never has a
 // pure-black tile that reads as missing data in a captured image.
                const u32 colour =
                    hash_color(cluster * 2654435761u + layer * 97u + 0x9E3779B9u) | 0x00303030u;

                StrataSwTriangle first;
                first.position[0] = {x0, y0, z00};
                first.position[1] = {x1, y1, z10 + z01 - z00};
                first.position[2] = {x0, y1, z01};
                first.cluster_id = cluster;
                first.color = colour & 0x00FFFFFFu;
                triangles.push_back(first);

                StrataSwTriangle second;
                second.position[0] = {x0, y0, z00};
                second.position[1] = {x1, y0, z10};
                second.position[2] = {x1, y1, z10 + z01 - z00};
                second.cluster_id = cluster;
                second.color = (colour ^ 0x0055AAu) & 0x00FFFFFFu;
                triangles.push_back(second);

 // A deeper sliver under the quad: it must lose the depth test everywhere the
 // quad covers and may still appear on the shared diagonal through the
 // top-left rule. It gives the synthetic preview visible depth layering.
                if ((cell % 7u) == 0u) {
                    StrataSwTriangle sliver;
                    sliver.position[0] = {x0 + cell_width * 0.15f, y1 + cell_height * 0.15f, z00 + 0.08f};
                    sliver.position[1] = {(x0 + x1) * 0.5f, y0 - cell_height * 0.25f, z01 + 0.08f};
                    sliver.position[2] = {x1 - cell_width * 0.15f, y1 + cell_height * 0.15f, z10 + 0.08f};
                    sliver.cluster_id = cluster + 1u;
                    sliver.color = (colour ^ 0x00AA55u) & 0x00FFFFFFu;
                    triangles.push_back(sliver);
                }
            }
        }
    }
    return triangles;
}

} // namespace whale::renderer::strata

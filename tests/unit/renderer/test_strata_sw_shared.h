#pragma once

// Shared private helpers for the two Strata software-raster test translation units
// (test_strata_sw.cpp and test_strata_sw_gpu.cpp).
//
// The project split policy (docs/design/module-layout.md): a shared private helper lives in one
// internal header placed next to the sources, is never installed, and is defined in exactly one
// translation unit. Both test units are translation units of the same whale_tests executable, so
// the definitions below are marked `inline`: one definition across the pair, no duplicate symbol
// at link time, and no unused-function warning in the unit that does not call a given helper.
//
// This header carries no test logic: it is the helper block the split moved out of
// test_strata_sw.cpp, verbatim.

#include "whale/asset/Strata.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/PbrMath.h"
#include "strata/StrataSwRaster.h"
#include "test_paths.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

// The helpers are spelled exactly as they were in test_strata_sw.cpp, which relied on the test
// pair's `using namespace` lines; keep them here so this header is self-contained.
using namespace whale;
using namespace whale::renderer::strata;

// Builds a clip-space triangle whose rasterised pixel coordinates are the requested screen
// coordinates under an identity view-projection.
inline StrataSwTriangle screen_triangle(Vec2 a, Vec2 b, Vec2 c, f32 depth, u32 cluster, u32 colour = 0) {
    const auto to_clip = [](Vec2 point, f32 z) -> Vec3 {
        return {point.x, point.y, z};
    };
    StrataSwTriangle triangle;
    triangle.position[0] = to_clip(a, depth);
    triangle.position[1] = to_clip(b, depth);
    triangle.position[2] = to_clip(c, depth);
    triangle.cluster_id = cluster;
    triangle.color = colour;
    return triangle;
}

// Screen -> clip for an identity projection. Note the Y flip: screen Y grows down, clip Y up.
inline Vec2 screen_point(f32 x, f32 y, f32 width, f32 height) {
    return {2.0f * x / width - 1.0f, 1.0f - 2.0f * y / height};
}

inline StrataSwTriangle screen_triangle_px(f32 ax, f32 ay, f32 bx, f32 by, f32 cx, f32 cy, f32 width,
                                    f32 height, f32 depth, u32 cluster, u32 colour = 0) {
    return screen_triangle(screen_point(ax, ay, width, height),
                           screen_point(bx, by, width, height),
                           screen_point(cx, cy, width, height), depth, cluster, colour);
}

inline f32 half_to_float(u16 value) {
    const u32 sign = static_cast<u32>(value >> 15u) << 31u;
    const u32 exponent = (value >> 10u) & 0x1fu;
    const u32 mantissa = value & 0x3ffu;
    u32 bits = 0;
    if (exponent == 0u) {
        if (mantissa == 0u) {
            bits = sign;
        } else {
            u32 normalized = mantissa;
            u32 shift = 0;
            while ((normalized & 0x400u) == 0u) {
                normalized <<= 1u;
                ++shift;
            }
            normalized &= 0x3ffu;
            bits = sign | ((127u - 15u - shift) << 23u) | (normalized << 13u);
        }
    } else if (exponent == 0x1fu) {
        bits = sign | 0x7f800000u | (mantissa << 13u);
    } else {
        bits = sign | ((exponent + 112u) << 23u) | (mantissa << 13u);
    }
    return std::bit_cast<f32>(bits);
}

inline std::vector<u8> read_effect_spirv(const char* filename) {
    const std::filesystem::path path =
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / filename;
#else
        std::filesystem::path("shaders") / filename;
#endif
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        std::printf("    missing shader: %s\n", path.string().c_str());
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<whale::u8> data(static_cast<whale::usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

// Collect every OpDecorate ArrayStride literal in a SPIR-V module. The stride is where a std430
// layout bug shows up: `vec3 pad` after a float aligns to 16 and turns the 96-byte material record
// into a 112-byte array element while the C++ upload stays 96.
inline std::vector<u32> spirv_array_strides(const std::vector<u8>& code) {
    std::vector<u32> strides;
    if (code.size() < 20u || code.size() % 4u != 0u) {
        return strides;
    }
    const auto word_at = [&code](usize index) {
        u32 value = 0;
        std::memcpy(&value, code.data() + index * 4u, sizeof(value));
        return value;
    };
    // Header is 5 words.
    const usize count = code.size() / 4u;
    usize index = 5u;
    while (index < count) {
        const u32 instruction = word_at(index);
        const u32 word_count = instruction >> 16u;
        const u32 opcode = instruction & 0xFFFFu;
        if (word_count == 0u || index + word_count > count) {
            break;
        }
        constexpr u32 kOpDecorate = 71u;
        constexpr u32 kDecorationArrayStride = 6u;
        if (opcode == kOpDecorate && word_count >= 4u &&
            word_at(index + 2u) == kDecorationArrayStride) {
            strides.push_back(word_at(index + 3u));
        }
        index += word_count;
    }
    return strides;
}

// Independent mesh-path GBuffer reference for the deterministic parity tests. It rasterises the
// same triangles with an exact float depth buffer, then evaluates gbuffer_surface() (the CPU
// mirror of gbuffer.frag) at the winning pixel. It does not read the visibility image.
inline StrataSwGbuffer mesh_gbuffer_reference(std::span<const StrataSwTriangle> triangles,
                                       std::span<const StrataSwMaterial> materials,
                                       const StrataSwView& view,
                                       std::span<const StrataSwTexture> textures = {}) {
    StrataSwGbuffer result;
    result.width = view.width;
    result.height = view.height;
    const usize pixels = static_cast<usize>(view.width) * view.height;
    result.pixels.assign(pixels, StrataSwGbufferPixel{});
    std::vector<f32> depth(pixels, 1.0f);
    std::vector<u32> ids(pixels, 0u);

    const auto project = [&](const Vec3& position) -> Vec4 {
        return view.view_projection * Vec4(position, 1.0f);
    };
    for (usize triangle_index = 0; triangle_index < triangles.size(); ++triangle_index) {
        const StrataSwTriangle& triangle = triangles[triangle_index];
        const u32 id = static_cast<u32>(triangle_index) + 1u;
        Vec4 clip[3];
        Vec2 screen[3];
        bool invalid = false;
        for (u32 corner = 0; corner < 3u; ++corner) {
            clip[corner] = project(triangle.position[corner]);
            if (!(clip[corner].w > 1.0e-6f)) {
                invalid = true;
                break;
            }
            screen[corner] = {(clip[corner].x / clip[corner].w * 0.5f + 0.5f) *
                                  static_cast<f32>(view.width),
                              (0.5f - clip[corner].y / clip[corner].w * 0.5f) *
                                  static_cast<f32>(view.height)};
        }
        if (invalid) {
            continue;
        }
        const auto edge = [](Vec2 a, Vec2 b, Vec2 p) {
            return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        };
        // The mesh path is hardware-rasterised with the top-left rule; the oracle must use
        // the same fill convention or a single triangle's edge pixels disagree by one row.
        const auto top_left = [](Vec2 a, Vec2 b) {
            const f32 dx = b.x - a.x;
            const f32 dy = b.y - a.y;
            return dy < 0.0f || (dy == 0.0f && dx > 0.0f);
        };
        const auto inside = [&](f32 e, Vec2 a, Vec2 b) {
            if (e > 0.0f) {
                return true;
            }
            if (e < 0.0f) {
                return false;
            }
            return top_left(a, b);
        };
        const f32 area = edge(screen[0], screen[1], screen[2]);
        if (area == 0.0f) {
            continue;
        }
        if (area < 0.0f) {
            std::swap(screen[1], screen[2]);
            std::swap(clip[1], clip[2]);
        }
        const f32 signed_area = std::abs(area);
        const i32 min_x = std::max(0, static_cast<i32>(std::floor(
                                          std::min({screen[0].x, screen[1].x, screen[2].x}))));
        const i32 min_y = std::max(0, static_cast<i32>(std::floor(
                                          std::min({screen[0].y, screen[1].y, screen[2].y}))));
        const i32 max_x = std::min(static_cast<i32>(view.width) - 1,
                                   static_cast<i32>(std::ceil(
                                       std::max({screen[0].x, screen[1].x, screen[2].x}))) - 1);
        const i32 max_y = std::min(static_cast<i32>(view.height) - 1,
                                   static_cast<i32>(std::ceil(
                                       std::max({screen[0].y, screen[1].y, screen[2].y}))) - 1);
        for (i32 py = min_y; py <= max_y; ++py) {
            for (i32 px = min_x; px <= max_x; ++px) {
                const Vec2 sample{static_cast<f32>(px) + 0.5f, static_cast<f32>(py) + 0.5f};
                const f32 e0 = edge(screen[1], screen[2], sample);
                const f32 e1 = edge(screen[2], screen[0], sample);
                const f32 e2 = edge(screen[0], screen[1], sample);
                if (!inside(e0, screen[1], screen[2]) || !inside(e1, screen[2], screen[0]) ||
                    !inside(e2, screen[0], screen[1])) {
                    continue;
                }
                const f32 z = (e0 * (clip[0].z / clip[0].w) +
                               e1 * (clip[1].z / clip[1].w) +
                               e2 * (clip[2].z / clip[2].w)) /
                              signed_area;
                const usize index = static_cast<usize>(py) * view.width +
                                    static_cast<usize>(px);
                if (z < depth[index] || (z == depth[index] && id < ids[index])) {
                    depth[index] = z;
                    ids[index] = id;
                }
            }
        }
    }

    for (u32 y = 0; y < view.height; ++y) {
        for (u32 x = 0; x < view.width; ++x) {
            const usize index = static_cast<usize>(y) * view.width + x;
            if (ids[index] == 0u) {
                continue;
            }
            const StrataSwTriangle& triangle = triangles[ids[index] - 1u];
            Vec4 clip[3];
            Vec2 screen[3];
            bool invalid = false;
            for (u32 corner = 0; corner < 3u; ++corner) {
                clip[corner] = project(triangle.position[corner]);
                if (!(clip[corner].w > 1.0e-6f)) {
                    invalid = true;
                    break;
                }
                screen[corner] = {(clip[corner].x / clip[corner].w * 0.5f + 0.5f) *
                                      static_cast<f32>(view.width),
                                  (0.5f - clip[corner].y / clip[corner].w * 0.5f) *
                                      static_cast<f32>(view.height)};
            }
            if (invalid) {
                continue;
            }
            const auto edge = [](Vec2 a, Vec2 b, Vec2 p) {
                return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
            };
            const f32 area = edge(screen[0], screen[1], screen[2]);
            if (area == 0.0f) {
                continue;
            }
            const Vec2 sample{static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f};
            const f32 e0 = edge(screen[1], screen[2], sample);
            const f32 e1 = edge(screen[2], screen[0], sample);
            const f32 e2 = edge(screen[0], screen[1], sample);
            const f32 inv_area = 1.0f / area;
            const f32 weight[3] = {e0 * inv_area / clip[0].w,
                                   e1 * inv_area / clip[1].w,
                                   e2 * inv_area / clip[2].w};
            const f32 sum = weight[0] + weight[1] + weight[2];
            if (!(std::abs(sum) > 0.0f)) {
                continue;
            }
            const f32 lambda[3] = {weight[0] / sum, weight[1] / sum, weight[2] / sum};
            Vec3 normal{0.0f, 0.0f, 0.0f};
            Vec3 tangent{0.0f, 0.0f, 0.0f};
            f32 handedness = 0.0f;
            Vec2 uv{0.0f, 0.0f};
            for (u32 corner = 0; corner < 3u; ++corner) {
                normal += triangle.normal[corner] * lambda[corner];
                tangent += triangle.tangent[corner].xyz() * lambda[corner];
                handedness += triangle.tangent[corner].w * lambda[corner];
                uv += triangle.uv[corner] * lambda[corner];
            }
            normal = normalize(normal);
            if (length_squared(tangent) < 1.0e-8f) {
                const Vec3 axis = std::abs(normal.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f}
                                                            : Vec3{1.0f, 0.0f, 0.0f};
                tangent = normalize(cross(axis, normal));
            } else {
                tangent = normalize(tangent);
            }

            const StrataSwMaterial* material =
                triangle.material_id < materials.size() ? &materials[triangle.material_id]
                                                        : nullptr;
            const StrataSwMaterial fallback;
            const StrataSwMaterial& source = material != nullptr ? *material : fallback;
            const bool front_facing = area > 0.0f;
            if (!front_facing && (source.flags & kStrataSwMaterialDoubleSided) != 0u) {
                normal = -normal;
                tangent = -tangent;
            }
            const auto texture_at = [&](u32 index) -> const StrataSwTexture* {
                if (index == kStrataSwNoTexture || index >= textures.size()) {
                    return nullptr;
                }
                return textures[index].valid() ? &textures[index] : nullptr;
            };
            const Vec2 transformed_uv = {
                uv.x * source.uv_transform.z + source.uv_transform.x,
                uv.y * source.uv_transform.w + source.uv_transform.y};
            const StrataSwTexture* albedo_texture = texture_at(source.albedo_texture);
            const StrataSwTexture* orm_texture = texture_at(source.orm_texture);
            const StrataSwTexture* normal_texture =
                (source.flags & kStrataSwMaterialNormalMap) != 0u
                    ? texture_at(source.normal_texture)
                    : nullptr;
            const Vec4 base_texture =
                albedo_texture != nullptr
                    ? strata_sw_sample_texture(*albedo_texture, transformed_uv)
                    : Vec4{1.0f, 1.0f, 1.0f, 1.0f};
            const Vec4 orm = orm_texture != nullptr
                                 ? strata_sw_sample_texture(*orm_texture, transformed_uv)
                                 : Vec4{1.0f, 1.0f, 1.0f, 1.0f};
            if (normal_texture != nullptr) {
                const Vec4 sample =
                    strata_sw_sample_texture(*normal_texture, transformed_uv);
                Vec3 n{sample.x * 2.0f - 1.0f, sample.y * 2.0f - 1.0f,
                       sample.z * 2.0f - 1.0f};
                n.x *= source.normal_scale;
                n.y *= source.normal_scale;
                n.z = std::sqrt(std::max(1.0f - n.x * n.x - n.y * n.y, 0.0f));
                const Vec3 bitangent =
                    cross(normal, tangent) * (handedness < 0.0f ? -1.0f : 1.0f);
                normal = normalize(Vec3{tangent.x * n.x + bitangent.x * n.y + normal.x * n.z,
                                        tangent.y * n.x + bitangent.y * n.y + normal.y * n.z,
                                        tangent.z * n.x + bitangent.z * n.y + normal.z * n.z});
            }

            renderer::MaterialUniforms uniforms;
            uniforms.normal_matrix = Mat4::identity();
            uniforms.base_color = source.base_color;
            uniforms.params = {source.params.x, source.params.y, source.normal_scale,
                               source.occlusion_strength};
            uniforms.flags = (source.gbuffer_flags & 1u) != 0u
                                 ? renderer::MaterialFlagNoShadow
                                 : 0u;
            if ((source.flags & kStrataSwMaterialNormalMap) != 0u) {
                uniforms.flags |= renderer::MaterialFlagNormalMap;
            }
            if ((source.flags & kStrataSwMaterialOcclusion) != 0u) {
                uniforms.flags |= renderer::MaterialFlagOcclusion;
            }
            const renderer::GBufferAttributes surface = renderer::gbuffer_surface(
                uniforms, normal, orm, base_texture);
            StrataSwGbufferPixel& pixel = result.pixels[index];
            pixel.albedo = {surface.albedo.x, surface.albedo.y, surface.albedo.z,
                            surface.opacity};
            pixel.normal = {surface.world_normal.x, surface.world_normal.y,
                            surface.world_normal.z, front_facing ? 1.0f : 0.0f};
            pixel.material = {surface.roughness, surface.metallic, surface.ao,
                              static_cast<f32>(surface.flags & 0xffu) / 255.0f};
            pixel.depth = depth[index];
            if (view.has_previous_view) {
                // pbr.vert writes per-vertex velocity and the rasteriser interpolates it, so the
                // mesh reference does the same instead of re-evaluating at the fragment point.
                Vec2 corner_velocity[3];
                bool velocity_valid = true;
                for (u32 corner = 0; corner < 3u; ++corner) {
                    Vec3 previous_position =
                        (triangle.flags & kStrataSwTrianglePreviousPosition) != 0u
                            ? triangle.prev_position[corner]
                            : triangle.position[corner];
                    const Vec4 current_clip =
                        view.view_projection * Vec4(triangle.position[corner], 1.0f);
                    const Vec4 previous_clip =
                        view.prev_view_projection * Vec4(previous_position, 1.0f);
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
                    pixel.velocity = corner_velocity[0] * lambda[0] +
                                     corner_velocity[1] * lambda[1] +
                                     corner_velocity[2] * lambda[2];
                }
            }
        }
    }
    return result;
}

// Small deterministic CPU textures for the visibility-resolve parity tests. Albedo is sRGB,
// normal and ORM are UNORM, matching the GPU fixture. Smooth fields keep bilinear sampling
// differences between the CPU reference and the rasteriser below the comparison bounds.
inline std::array<StrataSwTexture, 3> make_test_textures() {
    constexpr u32 kSize = 16u;
    std::array<StrataSwTexture, 3> textures;
    textures[0].width = textures[1].width = textures[2].width = kSize;
    textures[0].height = textures[1].height = textures[2].height = kSize;
    textures[0].format = StrataSwTextureFormat::Rgba8Srgb;
    textures[1].format = StrataSwTextureFormat::Rgba8Unorm;
    textures[2].format = StrataSwTextureFormat::Rgba8Unorm;
    for (StrataSwTexture& texture : textures) {
        texture.rgba.assign(static_cast<usize>(kSize) * kSize * 4u, 0u);
    }
    const auto encode = [](f32 value) {
        return static_cast<u8>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = 0; x < kSize; ++x) {
            const usize offset = (static_cast<usize>(y) * kSize + x) * 4u;
            const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(kSize);
            const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(kSize);
            textures[0].rgba[offset + 0u] = encode(0.20f + 0.70f * u);
            textures[0].rgba[offset + 1u] = encode(0.15f + 0.55f * v);
            textures[0].rgba[offset + 2u] = encode(0.10f + 0.40f * (0.5f + 0.5f * (u - v)));
            textures[0].rgba[offset + 3u] = 255u;

            const f32 nx = 0.40f * (u * 2.0f - 1.0f);
            const f32 ny = 0.40f * (v * 2.0f - 1.0f);
            const f32 nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f));
            textures[1].rgba[offset + 0u] = encode(nx * 0.5f + 0.5f);
            textures[1].rgba[offset + 1u] = encode(ny * 0.5f + 0.5f);
            textures[1].rgba[offset + 2u] = encode(nz * 0.5f + 0.5f);
            textures[1].rgba[offset + 3u] = 255u;

            textures[2].rgba[offset + 0u] = encode(0.60f + 0.40f * v);
            textures[2].rgba[offset + 1u] = encode(0.20f + 0.75f * u);
            textures[2].rgba[offset + 2u] = encode(0.10f + 0.60f * (1.0f - u));
            textures[2].rgba[offset + 3u] = 255u;
        }
    }
    return textures;
}

inline asset::CookedMesh make_quad_mesh(const Vec3& origin, u32 material_index) {    asset::CookedMesh mesh;
    const Vec3 corners[4] = {
        origin,
        origin + Vec3{1.0f, 0.0f, 0.0f},
        origin + Vec3{0.0f, 1.0f, 0.0f},
        origin + Vec3{1.0f, 1.0f, 0.0f},
    };
    for (u32 corner = 0; corner < 4; ++corner) {
        asset::MeshVertex vertex;
        vertex.position = corners[corner];
        vertex.normal = {0.0f, 0.0f, 1.0f};
        vertex.uv = {corner == 1 || corner == 2 ? 1.0f : 0.0f, corner >= 2 ? 1.0f : 0.0f};
        mesh.vertices.push_back(vertex);
    }
    // Screen space grows down, so this order is a front face under the documented rule.
    mesh.indices = {0u, 2u, 1u, 2u, 3u, 1u};
    mesh.submeshes.push_back(asset::CookedSubmesh{0u, 6u, material_index, 0u});
    mesh.bounds_min = origin;
    mesh.bounds_max = origin + Vec3{1.0f, 1.0f, 0.0f};
    asset::CookedMeshLod lod;
    lod.first_vertex = 0;
    lod.vertex_count = 4;
    lod.first_index = 0;
    lod.index_count = 6;
    lod.first_submesh = 0;
    lod.submesh_count = 1;
    lod.screen_size = 1.0f;
    mesh.lods = {lod};
    return mesh;
}

// Alpha-mask payload whose left half is fully cut and whose right half is fully opaque, with no
// filtering ramp (the step lands between the middle texels). Sampling is bilinear at mip 0, so
// a 4-texel row gives a 0..1 ramp across the two middle texels; the CPU and GPU agree on it.
inline StrataSwTexture make_half_alpha_texture(u32 size = 4u) {
    StrataSwTexture texture;
    texture.width = size;
    texture.height = size;
    texture.format = StrataSwTextureFormat::Rgba8Unorm;
    texture.rgba.assign(static_cast<usize>(size) * size * 4u, 255u);
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            const usize offset = (static_cast<usize>(y) * size + x) * 4u;
            const u8 alpha = x + 1u > size / 2u ? 255u : 0u;
            texture.rgba[offset + 0u] = 255u;
            texture.rgba[offset + 1u] = 255u;
            texture.rgba[offset + 2u] = 255u;
            texture.rgba[offset + 3u] = alpha;
        }
    }
    return texture;
}

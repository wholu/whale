#pragma once

// Shared helpers for the Strata geometry-page GPU test translation units, split out of
// tests/unit/renderer/test_strata_pages_gpu.cpp by the module-layout split lane.
//
// One internal header next to the sources, never installed. The anonymous-namespace
// helper block moved here verbatim with its definitions marked `inline`: one definition
// across the units, and no unit warns about a helper it does not call.

#include "strata/StrataCuller.h"
#include "strata/StrataPageDraw.h"
#include "strata/StrataPageTable.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/VirtualTexture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer::strata;

namespace {

inline asset::CookedMeshLod append_grid(asset::CookedMesh& mesh, u32 resolution, f32 error, f32 screen_size) {
    const u32 first_vertex = static_cast<u32>(mesh.vertices.size());
    const u32 first_index = static_cast<u32>(mesh.indices.size());
    const u32 first_submesh = static_cast<u32>(mesh.submeshes.size());
    for (u32 y = 0; y <= resolution; ++y) {
        for (u32 x = 0; x <= resolution; ++x) {
            asset::MeshVertex vertex;
            vertex.position = {static_cast<f32>(x) / static_cast<f32>(resolution),
                               static_cast<f32>(y) / static_cast<f32>(resolution), 0.0f};
            vertex.normal = {0.0f, 0.0f, 1.0f};
            mesh.vertices.push_back(vertex);
        }
    }
    const u32 stride = resolution + 1;
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            const u32 v0 = first_vertex + y * stride + x;
            const u32 v1 = v0 + 1;
            const u32 v2 = v0 + stride;
            const u32 v3 = v2 + 1;
            mesh.indices.insert(mesh.indices.end(), {v0, v2, v1, v1, v2, v3});
        }
    }
    mesh.submeshes.push_back(
        asset::CookedSubmesh{first_index, static_cast<u32>(mesh.indices.size()) - first_index, 0, 0});

    asset::CookedMeshLod lod;
    lod.first_vertex = first_vertex;
    lod.vertex_count = static_cast<u32>(mesh.vertices.size()) - first_vertex;
    lod.first_index = first_index;
    lod.index_count = static_cast<u32>(mesh.indices.size()) - first_index;
    lod.first_submesh = first_submesh;
    lod.submesh_count = 1;
    lod.screen_size = screen_size;
    lod.geometric_error = error;
    mesh.lods.push_back(lod);
    return lod;
}

inline asset::CookedMesh make_lod_grid() {
    asset::CookedMesh mesh;
    append_grid(mesh, 64, 0.0f, 1.0f);
    append_grid(mesh, 32, 0.005f, 0.5f);
    append_grid(mesh, 16, 0.02f, 0.25f);
    append_grid(mesh, 8, 0.08f, 0.125f);
    append_grid(mesh, 4, 0.20f, 0.0625f);
    mesh.bounds_min = {0.0f, 0.0f, 0.0f};
    mesh.bounds_max = {1.0f, 1.0f, 0.0f};
    return mesh;
}

inline asset::StrataBuildOptions make_build_options() {
    asset::StrataBuildOptions options;
    options.clusters_per_page = 16;
    return options;
}

// Same LOD grid with a UV range that makes the 64x64 GBuffer readback select a
// known virtual-texture mip: 0.25 -> mip 0, 0.5 -> mip 1, 1.0 -> packed tail.
inline asset::CookedMesh make_vtex_grid(f32 uv_scale) {
    asset::CookedMesh mesh = make_lod_grid();
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.uv = {vertex.position.x * uv_scale, vertex.position.y * uv_scale};
    }
    return mesh;
}

// Same LOD grid with UVs covering the base-color alpha gradient below.
inline asset::CookedMesh make_alpha_grid() {
    asset::CookedMesh mesh = make_lod_grid();
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.uv = {vertex.position.x, vertex.position.y};
    }
    return mesh;
}

// Tightly packed RGBA8 base-color map whose alpha is a horizontal 0..1 ramp.
// The RGB constant keeps the albedo channel comparable; the ramp makes two
// cutoffs select visibly different coverage.
inline std::vector<u8> make_alpha_texels(u32 size) {
    std::vector<u8> texels(static_cast<usize>(size) * size * 4u);
    const u32 denominator = size > 1u ? size - 1u : 1u;
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            const usize index = (static_cast<usize>(y) * size + x) * 4u;
            texels[index + 0u] = 200u;
            texels[index + 1u] = 120u;
            texels[index + 2u] = 80u;
            texels[index + 3u] = static_cast<u8>((x * 255u) / denominator);
        }
    }
    return texels;
}

// Tightly packed RGBA8 base-color map whose alpha carries four diamond holes
// with a wide, smooth edge. The wide ramp keeps the sampled alpha gradient
// gentle, so the sub-texel position difference between the flat and the paged
// cutout cannot move a cutoff boundary across a pixel centre.
inline std::vector<u8> make_alpha_hole_texels(u32 size) {
    std::vector<u8> texels(static_cast<usize>(size) * size * 4u);
    constexpr f32 kInner = 0.05f;
    constexpr f32 kOuter = 0.25f;
    const auto hole_alpha = [](f32 u, f32 v) {
        f32 value = 1.0f;
        for (u32 column = 0; column < 2u; ++column) {
            for (u32 row = 0; row < 2u; ++row) {
                const f32 center_u = (static_cast<f32>(column) + 0.5f) / 2.0f;
                const f32 center_v = (static_cast<f32>(row) + 0.5f) / 2.0f;
                const f32 distance = std::fabs(u - center_u) + std::fabs(v - center_v);
                value = std::min(value, std::clamp((distance - kInner) / (kOuter - kInner), 0.0f, 1.0f));
            }
        }
        return value;
    };
    for (u32 y = 0; y < size; ++y) {
        for (u32 x = 0; x < size; ++x) {
            const usize index = (static_cast<usize>(y) * size + x) * 4u;
            const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(size);
            const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(size);
            texels[index + 0u] = 200u;
            texels[index + 1u] = 120u;
            texels[index + 2u] = 80u;
            texels[index + 3u] =
                static_cast<u8>(std::lround(std::clamp(hole_alpha(u, v), 0.0f, 1.0f) * 255.0f));
        }
    }
    return texels;
}

inline asset::CookedTexture make_bc7_texture(u32 width, u32 height, u32 seed) {
    asset::CookedTexture texture;
    texture.format = asset::TextureFormat::Bc7;
    texture.width = width;
    texture.height = height;
    texture.flags = asset::kTextureFlagSrgb;
    texture.alpha_mode = asset::TextureAlphaMode::Opaque;
    const u32 mips = asset::texture_mip_count(width, height);
    for (u32 level = 0; level < mips; ++level) {
        const u32 mip_width = std::max(1u, width >> level);
        const u32 mip_height = std::max(1u, height >> level);
        asset::CookedTextureMip mip;
        mip.width = mip_width;
        mip.height = mip_height;
        u64 size = 0;
        if (!asset::texture_mip_size(asset::TextureFormat::Bc7, mip_width, mip_height, size)) {
            return texture;
        }
        mip.row_pitch = static_cast<u32>(asset::texture_row_pitch(asset::TextureFormat::Bc7, mip_width));
        mip.bytes.resize(static_cast<usize>(size));
        for (usize index = 0; index < mip.bytes.size(); ++index) {
            seed = seed * 1664525u + 1013904223u;
            mip.bytes[index] = static_cast<u8>(seed >> 24);
        }
        texture.mips.push_back(std::move(mip));
    }
    return texture;
}

inline asset::VtexBuildResult build_vtex_product(u32 width, u32 height, u32 seed) {
    const asset::CookedTexture source = make_bc7_texture(width, height, seed);
    asset::VtexBuildResult result;
    std::string error;
    const bool built = asset::build_virtual_texture(source, result, &error);
    if (!built) {
        std::printf("    virtual texture build failed: %s\n", error.c_str());
    }
    CHECK(built);
    return result;
}

// Runs the real feedback pass for a synthetic plane and lets the shared
// VirtualTexture residency ingest the requests through its normal two-frame
// ring. The first frame requests mip 0, the second mip 1, so the parity draw
// sees direct pages at two mips plus the preloaded packed tail.
inline bool seed_vtex_pages(whale_gpu_test::GpuContext& gpu, renderer::VirtualTexture& vtex,
                            u32 screen_size) {
    rhi::Device& device = gpu.device();
    rhi::TextureDesc depth_desc;
    depth_desc.width = screen_size;
    depth_desc.height = screen_size;
    depth_desc.format = rhi::TextureFormat::Depth32Float;
    depth_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    depth_desc.name = "strata_vtex_feedback_depth";
    auto depth = device.create_texture(depth_desc);
    if (depth == nullptr) {
        return false;
    }
    const u64 depth_bytes = static_cast<u64>(screen_size) * screen_size * sizeof(f32);
    std::vector<f32> depth_values(static_cast<usize>(screen_size) * screen_size, 0.1f);
    auto depth_staging = device.create_buffer(depth_values.data(), depth_bytes, rhi::BufferUsage::Staging);
    if (depth_staging == nullptr || !device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*depth, rhi::TextureLayout::TransferDst);
            commands.copy_buffer_to_texture(*depth_staging, *depth, 0, 0, 0, 0, screen_size, screen_size,
                                            screen_size * sizeof(f32));
            commands.transition(*depth, rhi::TextureLayout::ShaderRead);
        })) {
        return false;
    }

    // inv_view_projection = identity maps NDC.xy straight to the plane's UV.
    std::array<f32, 28> view_params{};
    view_params[0] = 1.0f;
    view_params[5] = 1.0f;
    view_params[10] = 1.0f;
    view_params[15] = 1.0f;
    auto view_buffer =
        device.create_buffer(view_params.data(), sizeof(view_params), rhi::BufferUsage::Uniform);
    if (view_buffer == nullptr) {
        return false;
    }

    renderer::VtexFeedbackPlane plane;
    plane.origin = {0.0f, 0.0f, 0.0f};
    plane.axis_u = {1.0f, 0.0f, 0.0f};
    plane.axis_v = {0.0f, 1.0f, 0.0f};
    plane.normal = {0.0f, 0.0f, 1.0f};
    plane.uv_min = {0.0f, 0.0f};
    plane.uv_max = {1.0f, 1.0f};

    // Alternate the plane mapping so even frames request mip 0 and odd frames request mip 1.
    // Eight frames cover a three-slot readback ring and repeat both requests, so a single
    // missed staging read cannot leave only the packed tail resident.
    for (u32 frame_index = 0; frame_index < 8; ++frame_index) {
        if (!device.begin_frame()) {
            return false;
        }
        const u64 frame = device.frame_index();
        renderer::FrameGraph graph(device);
        graph.set_backbuffer(device.backbuffer());
        const renderer::TextureHandle depth_handle = graph.import_texture(*depth);
        if (vtex.add_feedback_pass(graph, depth_handle, plane, screen_size, screen_size) == nullptr) {
            device.end_frame();
            return false;
        }
        // Odd frames double the plane mapping so the feedback derivative selects mip 1.
        view_params[0] = (frame_index % 2u) == 0u ? 1.0f : 2.0f;
        view_params[5] = view_params[0];
        view_buffer->write(view_params.data(), sizeof(view_params));
        vtex.begin_frame(frame, depth.get(), view_buffer.get());
        vtex.record_uploads(device.command_list(), frame);
        graph.compile();
        graph.execute(device.command_list());
        device.end_frame();
    }
    device.wait_idle();
    return true;
}

// Two-bone fixture for the skinned page parity draw. The flat path uses the
// authored tangent (1,0,0,1), which is exactly the page path's derived tangent
// for a +Z normal, so the comparison isolates the skin blend rather than the
// tangent reconstruction.
inline asset::CookedMesh make_skinned_grid() {
    asset::CookedMesh mesh = make_lod_grid();
    mesh.skinned = true;
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.joints = {0.0f, 1.0f, 0.0f, 0.0f};
        vertex.weights = {0.5f, 0.5f, 0.0f, 0.0f};
    }
    return mesh;
}

// The same two-bone fixture with the cutout UVs, so the paged and the flat
// draw sample the same alpha map at the same place.
inline asset::CookedMesh make_skinned_alpha_grid() {
    asset::CookedMesh mesh = make_skinned_grid();
    for (asset::MeshVertex& vertex : mesh.vertices) {
        vertex.uv = {vertex.position.x, vertex.position.y};
    }
    return mesh;
}

inline std::vector<Mat4> make_skin_palette() {
    std::vector<Mat4> palette(renderer::kMaxSkinBones, Mat4::identity());
    palette[0] = Mat4::rotation_x(0.35f);
    palette[1] = Mat4::translation({0.15f, 0.05f, 0.0f});
    return palette;
}

inline asset::StrataView make_view(f32 error_px) {
    asset::StrataView view;
    const Vec3 eye{0.5f, 0.5f, 3.0f};
    const Vec3 target{0.5f, 0.5f, 0.0f};
    view.view_projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f) *
                           Mat4::look_at_rh(eye, target, Vec3{0.0f, 1.0f, 0.0f});
    view.eye = eye;
    view.forward = normalize(target - eye);
    view.viewport_height = 720.0f;
    view.tan_half_fov_y = std::tan(1.0471976f * 0.5f);
    view.near_plane = 0.1f;
    view.error_px = error_px;
    return view;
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
    std::vector<u8> data(static_cast<whale::usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

inline u32 count_root_pages(const asset::StrataAsset& strata) {
    u32 roots = 0;
    for (const asset::StrataPage& page : strata.pages) {
        if ((page.flags & asset::kStrataPageFlagRoot) != 0u) {
            ++roots;
        }
    }
    return roots;
}

[[nodiscard]] inline f32 from_half(u16 half) {
    const u32 sign = static_cast<u32>(half & 0x8000u) << 16;
    const u32 exponent = (half >> 10) & 0x1fu;
    u32 mantissa = half & 0x3ffu;
    u32 bits = 0;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {
            u32 normal_exponent = 127u - 15u + 1u;
            while ((mantissa & 0x400u) == 0) {
                mantissa <<= 1;
                --normal_exponent;
            }
            mantissa &= 0x3ffu;
            bits = sign | (normal_exponent << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7f800000u | (mantissa << 13);
    } else {
        bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
    }
    return std::bit_cast<f32>(bits);
}

// std140 camera block shared by pbr.vert and strata_geometry.vert.
struct CameraBlock {
    alignas(16) Mat4 view;
    alignas(16) Mat4 projection;
    alignas(16) Mat4 view_projection;
    alignas(16) Mat4 prev_view_projection;
    alignas(16) Mat4 view_projection_unjittered;
    alignas(16) Vec4 position_exposure;
};
static_assert(sizeof(CameraBlock) == 336);

struct PageGbufferTargets {
    std::unique_ptr<rhi::Texture> albedo;
    std::unique_ptr<rhi::Texture> normal;
    std::unique_ptr<rhi::Texture> material;
    std::unique_ptr<rhi::Texture> velocity;
    std::unique_ptr<rhi::Texture> depth;
    std::unique_ptr<rhi::Buffer> albedo_read;
    std::unique_ptr<rhi::Buffer> normal_read;
    std::unique_ptr<rhi::Buffer> material_read;
    std::unique_ptr<rhi::Buffer> velocity_read;
    std::unique_ptr<rhi::Buffer> depth_read;
};

inline PageGbufferTargets make_page_targets(rhi::Device& device, u32 width, u32 height) {
    PageGbufferTargets targets;
    const auto make_color = [&](rhi::TextureFormat format, const char* name) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = format;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc;
        desc.name = name;
        return device.create_texture(desc);
    };
    targets.albedo = make_color(rhi::TextureFormat::Rgba8Srgb, "strata_page_albedo");
    targets.normal = make_color(rhi::TextureFormat::Rgba16Float, "strata_page_normal");
    targets.material = make_color(rhi::TextureFormat::Rgba8Unorm, "strata_page_material");
    targets.velocity = make_color(rhi::TextureFormat::Rg16Float, "strata_page_velocity");
    rhi::TextureDesc depth_desc;
    depth_desc.width = width;
    depth_desc.height = height;
    depth_desc.format = rhi::TextureFormat::Depth32Float;
    depth_desc.usage = rhi::TextureUsage::DepthAttachment | rhi::TextureUsage::TransferSrc;
    depth_desc.name = "strata_page_depth";
    targets.depth = device.create_texture(depth_desc);
    const u64 albedo_bytes = static_cast<u64>(width) * height * 4u;
    const u64 normal_bytes = static_cast<u64>(width) * height * 8u;
    const u64 velocity_bytes = static_cast<u64>(width) * height * 4u;
    const u64 depth_bytes = static_cast<u64>(width) * height * 4u;
    targets.albedo_read = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    targets.normal_read = device.create_buffer(nullptr, normal_bytes, rhi::BufferUsage::Staging);
    targets.material_read = device.create_buffer(nullptr, albedo_bytes, rhi::BufferUsage::Staging);
    targets.velocity_read = device.create_buffer(nullptr, velocity_bytes, rhi::BufferUsage::Staging);
    targets.depth_read = device.create_buffer(nullptr, depth_bytes, rhi::BufferUsage::Staging);
    return targets;
}

struct PageGbufferSample {
    f32 depth = 1.0f;
    Vec3 normal{};
    u8 albedo[4] = {};
    u8 material[4] = {};
    Vec2 velocity{};
};

inline void read_page_targets(PageGbufferTargets& targets, u32 width, u32 height,
                              std::vector<PageGbufferSample>& out) {
    const usize pixels = static_cast<usize>(width) * height;
    std::vector<f32> depth(pixels);
    std::vector<u16> normal(pixels * 4u);
    std::vector<u8> albedo(pixels * 4u);
    std::vector<u8> material(pixels * 4u);
    std::vector<u16> velocity(pixels * 2u);
    REQUIRE(targets.depth_read->read(depth.data(), depth.size() * sizeof(f32)));
    REQUIRE(targets.normal_read->read(normal.data(), normal.size() * sizeof(u16)));
    REQUIRE(targets.albedo_read->read(albedo.data(), albedo.size()));
    REQUIRE(targets.material_read->read(material.data(), material.size()));
    REQUIRE(targets.velocity_read->read(velocity.data(), velocity.size() * sizeof(u16)));
    out.resize(pixels);
    for (usize pixel = 0; pixel < pixels; ++pixel) {
        PageGbufferSample& sample = out[pixel];
        sample.depth = depth[pixel];
        sample.normal = normalize(Vec3{from_half(normal[pixel * 4u + 0u]), from_half(normal[pixel * 4u + 1u]),
                                       from_half(normal[pixel * 4u + 2u])});
        for (u32 channel = 0; channel < 4u; ++channel) {
            sample.albedo[channel] = albedo[pixel * 4u + channel];
            sample.material[channel] = material[pixel * 4u + channel];
        }
        sample.velocity = {from_half(velocity[pixel * 2u + 0u]), from_half(velocity[pixel * 2u + 1u])};
    }
}

// Optional real alpha texture for the cutout parity path. `texels` is tightly
// packed RGBA8 `width * height`; the helper uploads it as the material's base
// color map and enables the flat ALPHA_MASK fragment module on both draws.
struct AlphaParity {
    const u8* texels = nullptr;
    u32 width = 0u;
    u32 height = 0u;
    f32 cutoff = 0.5f;
};

// Renders one frame through the flat indexed GBuffer draw and one through the Strata
// page GBuffer draw on the same cull set, then compares every covered interior pixel.
// The skinned variant uses pbr_skinned.vert for the flat reference and the SKINNING
// permutation of strata_geometry.vert for the page draw, both sharing the real set-1
// binding-5 palette. When `vtex` is non-null both paths use gbuffer_vtex.frag and bind the
// same runtime descriptor set at set 2, so only the geometry source differs. When `alpha`
// is non-null both paths use the unchanged gbuffer_alpha.frag cutout module and the same
// base-color alpha slot, so a skinned cutout compares the flat skinned cutout draw with
// the paged skinned cutout draw.
inline void run_page_gbuffer_parity(whale_gpu_test::GpuContext& gpu, const asset::StrataAsset& strata,
                                    const asset::CookedMesh& mesh, bool root_only, const char* label,
                                    bool skinned = false, std::span<const Mat4> palette = {},
                                    renderer::VirtualTexture* vtex = nullptr,
                                    const AlphaParity* alpha = nullptr,
                                    std::span<const Mat4> prev_palette = {},
                                    std::optional<Vec2> expected_page_velocity = {}) {
    rhi::Device& device = gpu.device();
    constexpr u32 kWidth = 64;
    constexpr u32 kHeight = 64;

    const std::vector<u8> cull_spirv = whale_gpu_test::read_test_spirv("strata_cull.comp.spv");
    const std::vector<u8> args_spirv = whale_gpu_test::read_test_spirv("strata_geometry_args.comp.spv");
    const std::vector<u8> flat_vertex =
        whale_gpu_test::read_test_spirv(skinned ? "pbr_skinned.vert.spv" : "pbr.vert.spv");
    const std::vector<u8> page_vertex = whale_gpu_test::read_test_spirv(
        !prev_palette.empty() ? "strata_geometry_prev_palette.vert.spv"
                              : (skinned ? "strata_geometry_skinned.vert.spv" : "strata_geometry.vert.spv"));
    const std::vector<u8> gbuffer_fragment = whale_gpu_test::read_test_spirv(
        alpha != nullptr ? "gbuffer_alpha.frag.spv"
                         : (vtex != nullptr ? "gbuffer_vtex.frag.spv" : "gbuffer.frag.spv"));
    REQUIRE(!cull_spirv.empty());
    REQUIRE(!args_spirv.empty());
    REQUIRE(!flat_vertex.empty());
    REQUIRE(!page_vertex.empty());
    REQUIRE(!gbuffer_fragment.empty());
    if (alpha != nullptr) {
        REQUIRE(alpha->texels != nullptr);
        REQUIRE(alpha->width > 0u);
        REQUIRE(alpha->height > 0u);
    }
    if (vtex != nullptr) {
        REQUIRE(vtex->descriptor_set() != nullptr);
        REQUIRE(vtex->descriptor_set_layout() != nullptr);
    }
    if (skinned) {
        REQUIRE(strata.has_skin());
        REQUIRE(palette.size() == renderer::kMaxSkinBones);
    }

    const u32 geometry_stride = [&] {
        u32 maximum = 0u;
        for (const asset::StrataGeometryPage& geometry : strata.geometry_pages) {
            maximum = std::max(maximum, (geometry.data_bytes + asset::kStrataGeometrySlotAlignment - 1u) &
                                            ~(asset::kStrataGeometrySlotAlignment - 1u));
        }
        return maximum;
    }();
    const u32 root_pages = count_root_pages(strata);
    REQUIRE(root_pages > 0u);

    StrataCullerDesc desc;
    desc.clusters = strata.clusters;
    desc.compute_spirv = cull_spirv;
    desc.pages = strata.pages;
    desc.geometry_pages = strata.geometry_pages;
    desc.geometry_data = strata.geometry_data;
    desc.geometry_cluster_offsets = strata.geometry_cluster_offsets;
    desc.geometry_args_spirv = args_spirv;
    desc.page_budget_bytes =
        root_only
            ? static_cast<u64>(root_pages) * (strata.pages.front().page_stride + geometry_stride)
            : static_cast<u64>(strata.pages.size()) * (strata.pages.front().page_stride + geometry_stride);
    StrataCuller culler(device, desc);
    REQUIRE(culler.valid());
    REQUIRE(culler.pages_enabled());
    REQUIRE(culler.geometry_pages_enabled());

    const asset::StrataView view = make_view(root_only ? 0.01f : 2.0f);
    bool recorded = false;
    REQUIRE(device.submit_immediate(
        [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
    REQUIRE(recorded);
    if (!root_only) {
        REQUIRE(culler.page_streamer()->flush_uploads());
        recorded = false;
        REQUIRE(device.submit_immediate(
            [&](rhi::CommandList& commands) { recorded = culler.record(commands, view, 0); }));
        REQUIRE(recorded);
        CHECK(culler.page_stats().resident_pages == strata.pages.size());
    } else {
        CHECK(culler.page_stats().resident_pages == root_pages);
        CHECK(culler.page_stats().fallback_clusters > 0u);
    }

    u32 visible_count = 0;
    std::vector<u32> visible(culler.capacity());
    std::vector<u32> args(culler.capacity() * 5u);
    REQUIRE(culler.readback(visible_count, visible, args));
    REQUIRE(visible_count > 0u);

    // Flat index stream over exactly the clusters the page draw selected. For the
    // root-only case these are the coarser ancestor pages the cull shader substituted,
    // so the comparison still uses one cull set.
    std::vector<u32> flat_indices;
    for (u32 index = 0; index < visible_count; ++index) {
        const u32 cluster_id = visible[index];
        REQUIRE(cluster_id < strata.clusters.size());
        const asset::StrataCluster& cluster = strata.clusters[cluster_id];
        REQUIRE(cluster.first_index + cluster.index_count <= mesh.indices.size());
        flat_indices.insert(flat_indices.end(), mesh.indices.begin() + cluster.first_index,
                            mesh.indices.begin() + cluster.first_index + cluster.index_count);
    }
    REQUIRE(!flat_indices.empty());

    auto vertex_buffer = device.create_buffer(
        mesh.vertices.data(), mesh.vertices.size() * sizeof(asset::MeshVertex), rhi::BufferUsage::Vertex);
    auto index_buffer =
        device.create_buffer(flat_indices.data(), flat_indices.size() * sizeof(u32), rhi::BufferUsage::Index);
    REQUIRE(vertex_buffer != nullptr);
    REQUIRE(index_buffer != nullptr);

    const Vec3 eye{0.5f, 0.5f, 3.0f};
    const Vec3 target{0.5f, 0.5f, 0.0f};
    const Mat4 view_matrix = Mat4::look_at_rh(eye, target, Vec3{0.0f, 1.0f, 0.0f});
    const Mat4 projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f);
    CameraBlock camera{};
    camera.view = view_matrix;
    camera.projection = projection;
    camera.view_projection = projection * view_matrix;
    camera.prev_view_projection =
        projection * Mat4::look_at_rh(eye + Vec3{0.02f, 0.0f, 0.0f}, target, Vec3{0.0f, 1.0f, 0.0f});
    camera.view_projection_unjittered = camera.view_projection;
    camera.position_exposure = {eye.x, eye.y, eye.z, 1.0f};
    auto camera_buffer = device.create_buffer(&camera, sizeof(camera), rhi::BufferUsage::Uniform);
    REQUIRE(camera_buffer != nullptr);

    renderer::MaterialUniforms material{};
    material.model = Mat4::identity();
    material.normal_matrix = Mat4::identity();
    material.prev_model = Mat4::translation({0.0f, 0.0f, 0.0f});
    material.base_color = {0.8f, 0.6f, 0.4f, 1.0f};
    material.params = {0.55f, 0.35f, 1.0f, 0.75f};
    material.flags = static_cast<u32>(renderer::MaterialFlagOcclusion);
    if (alpha != nullptr) {
        material.alpha_cutoff = alpha->cutoff;
        material.flags |= renderer::MaterialFlagAlphaMask;
    }
    auto material_buffer = device.create_buffer(&material, sizeof(material), rhi::BufferUsage::Uniform);
    REQUIRE(material_buffer != nullptr);

    // The page and flat skinned modules both read the 128-matrix palette at
    // set 1 binding 5. Static draws bind an identity palette so the descriptor
    // set stays complete even though the static module never reads it.
    std::vector<Mat4> palette_storage(renderer::kMaxSkinBones, Mat4::identity());
    for (usize index = 0; index < palette.size() && index < palette_storage.size(); ++index) {
        palette_storage[index] = palette[index];
    }
    auto palette_buffer = device.create_buffer(palette_storage.data(), palette_storage.size() * sizeof(Mat4),
                                               rhi::BufferUsage::Uniform);
    REQUIRE(palette_buffer != nullptr);

    // v2: the previous-palette permutation reads a second palette at binding 7.
    std::unique_ptr<rhi::Buffer> prev_palette_buffer;
    if (!prev_palette.empty()) {
        REQUIRE(prev_palette.size() == renderer::kMaxSkinBones);
        prev_palette_buffer = device.create_buffer(prev_palette.data(), prev_palette.size() * sizeof(Mat4),
                                                   rhi::BufferUsage::Uniform);
        REQUIRE(prev_palette_buffer != nullptr);
    }

    // One tightly packed RGBA8 base-color texture (1x1 for the opaque paths, a
    // real alpha gradient for the cutout parity path) plus 1x1 normal/ORM maps.
    const auto make_texture = [&](rhi::TextureFormat format, const u8* texels, u32 width, u32 height,
                                  const char* name) -> std::unique_ptr<rhi::Texture> {
        rhi::TextureDesc texture_desc;
        texture_desc.width = width;
        texture_desc.height = height;
        texture_desc.format = format;
        texture_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
        texture_desc.name = name;
        auto texture = device.create_texture(texture_desc);
        const u64 bytes = static_cast<u64>(width) * height * 4u;
        auto staging = device.create_buffer(texels, bytes, rhi::BufferUsage::Staging);
        if (texture == nullptr || staging == nullptr) {
            return nullptr;
        }
        if (!device.submit_immediate([&](rhi::CommandList& commands) {
                commands.transition(*texture, rhi::TextureLayout::TransferDst);
                commands.copy_buffer_to_texture(*staging, *texture, 0, 0, 0, 0, width, height, width * 4u);
                commands.transition(*texture, rhi::TextureLayout::ShaderRead);
            })) {
            return nullptr;
        }
        return texture;
    };
    const u8 white[4] = {255, 255, 255, 255};
    const u8 flat_normal[4] = {128, 128, 255, 255};
    const u8 orm[4] = {255, 200, 160, 255};
    auto albedo_texture =
        alpha != nullptr
            ? make_texture(rhi::TextureFormat::Rgba8Srgb, alpha->texels, alpha->width, alpha->height,
                           "strata_page_alpha_tex")
            : make_texture(rhi::TextureFormat::Rgba8Srgb, white, 1u, 1u, "strata_page_albedo_tex");
    auto normal_texture =
        make_texture(rhi::TextureFormat::Rgba8Unorm, flat_normal, 1u, 1u, "strata_page_normal_tex");
    auto orm_texture = make_texture(rhi::TextureFormat::Rgba8Unorm, orm, 1u, 1u, "strata_page_orm_tex");
    REQUIRE(albedo_texture != nullptr);
    REQUIRE(normal_texture != nullptr);
    REQUIRE(orm_texture != nullptr);

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = true;
    sampler_desc.mip_linear = true;
    auto sampler = device.create_sampler(sampler_desc);
    REQUIRE(sampler != nullptr);

    const rhi::DescriptorBinding camera_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };
    auto camera_layout = device.create_descriptor_set_layout(camera_bindings);
    std::vector<rhi::DescriptorBinding> material_bindings = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex},
    };
    if (!prev_palette.empty()) {
        material_bindings.push_back({7, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Vertex});
    }
    auto material_layout = device.create_descriptor_set_layout(material_bindings);
    auto empty_layout = device.create_descriptor_set_layout(std::span<const rhi::DescriptorBinding>());
    REQUIRE(camera_layout != nullptr);
    REQUIRE(material_layout != nullptr);
    REQUIRE(empty_layout != nullptr);
    auto camera_set = device.create_descriptor_set(*camera_layout);
    auto material_set = device.create_descriptor_set(*material_layout);
    REQUIRE(camera_set != nullptr);
    REQUIRE(material_set != nullptr);
    camera_set->write_uniform_buffer(0, *camera_buffer, sizeof(camera));
    material_set->write_uniform_buffer(0, *material_buffer, sizeof(material));
    material_set->write_combined_image_sampler(1, *albedo_texture, *sampler);
    material_set->write_combined_image_sampler(2, *normal_texture, *sampler);
    material_set->write_combined_image_sampler(3, *orm_texture, *sampler);
    material_set->write_uniform_buffer(5, *palette_buffer,
                                       static_cast<u64>(palette_storage.size() * sizeof(Mat4)));
    if (prev_palette_buffer != nullptr) {
        material_set->write_uniform_buffer(7, *prev_palette_buffer,
                                           static_cast<u64>(prev_palette.size() * sizeof(Mat4)));
    }

    PageGbufferTargets targets = make_page_targets(device, kWidth, kHeight);
    REQUIRE(targets.albedo != nullptr);
    REQUIRE(targets.normal != nullptr);
    REQUIRE(targets.material != nullptr);
    REQUIRE(targets.velocity != nullptr);
    REQUIRE(targets.depth != nullptr);
    REQUIRE(targets.albedo_read != nullptr);
    REQUIRE(targets.normal_read != nullptr);
    REQUIRE(targets.material_read != nullptr);
    REQUIRE(targets.velocity_read != nullptr);
    REQUIRE(targets.depth_read != nullptr);

    std::vector<rhi::VertexAttribute> attributes = {
        rhi::VertexAttribute{0, static_cast<u32>(offsetof(asset::MeshVertex, position)),
                             rhi::VertexFormat::Float3},
        rhi::VertexAttribute{1, static_cast<u32>(offsetof(asset::MeshVertex, normal)),
                             rhi::VertexFormat::Float3},
        rhi::VertexAttribute{2, static_cast<u32>(offsetof(asset::MeshVertex, uv)), rhi::VertexFormat::Float2},
        rhi::VertexAttribute{3, static_cast<u32>(offsetof(asset::MeshVertex, tangent)),
                             rhi::VertexFormat::Float4},
    };
    if (skinned) {
        attributes.push_back(rhi::VertexAttribute{4, static_cast<u32>(offsetof(asset::MeshVertex, joints)),
                                                  rhi::VertexFormat::Float4});
        attributes.push_back(rhi::VertexAttribute{5, static_cast<u32>(offsetof(asset::MeshVertex, weights)),
                                                  rhi::VertexFormat::Float4});
    }
    std::vector<const rhi::DescriptorSetLayout*> flat_layouts = {camera_layout.get(), material_layout.get()};
    if (vtex != nullptr) {
        flat_layouts.push_back(vtex->descriptor_set_layout());
    }
    rhi::PipelineDesc flat_desc;
    flat_desc.vertex_spirv = flat_vertex;
    flat_desc.fragment_spirv = gbuffer_fragment;
    flat_desc.attributes = attributes;
    flat_desc.descriptor_layouts =
        std::span<const rhi::DescriptorSetLayout*>(flat_layouts.data(), flat_layouts.size());
    flat_desc.vertex_stride = sizeof(asset::MeshVertex);
    flat_desc.depth_test = true;
    flat_desc.depth_write = true;
    flat_desc.cull_back_faces = true;
    flat_desc.use_swapchain_format = false;
    flat_desc.color_format = renderer::GBufferFormats::kAlbedo;
    flat_desc.color_format1 = renderer::GBufferFormats::kNormal;
    flat_desc.color_format2 = renderer::GBufferFormats::kMaterial;
    flat_desc.color_format3 = renderer::GBufferFormats::kVelocity;
    flat_desc.color_attachment_count = renderer::GBufferFormats::kColorTargetCount;
    flat_desc.depth_attachment = true;
    flat_desc.front_face_clockwise = true;
    auto flat_pipeline = device.create_pipeline(flat_desc);
    REQUIRE(flat_pipeline != nullptr);

    const rhi::DescriptorSetLayout* page_set2 =
        vtex != nullptr ? vtex->descriptor_set_layout() : empty_layout.get();
    const rhi::DescriptorSetLayout* page_layouts[] = {
        camera_layout.get(), material_layout.get(), page_set2,          empty_layout.get(),
        empty_layout.get(),  empty_layout.get(),    empty_layout.get(), &culler.geometry_descriptor_layout()};
    rhi::PipelineDesc page_desc;
    page_desc.vertex_spirv = page_vertex;
    page_desc.fragment_spirv = gbuffer_fragment;
    page_desc.descriptor_layouts = page_layouts;
    page_desc.vertex_stride = 0;
    page_desc.depth_test = true;
    page_desc.depth_write = true;
    page_desc.cull_back_faces = true;
    page_desc.use_swapchain_format = false;
    page_desc.color_format = renderer::GBufferFormats::kAlbedo;
    page_desc.color_format1 = renderer::GBufferFormats::kNormal;
    page_desc.color_format2 = renderer::GBufferFormats::kMaterial;
    page_desc.color_format3 = renderer::GBufferFormats::kVelocity;
    page_desc.color_attachment_count = renderer::GBufferFormats::kColorTargetCount;
    page_desc.depth_attachment = true;
    page_desc.front_face_clockwise = true;
    page_desc.push_constant_size = 16;
    auto page_pipeline = device.create_pipeline(page_desc);
    REQUIRE(page_pipeline != nullptr);

    const auto render = [&](bool page) {
        const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*targets.albedo, rhi::TextureLayout::ColorAttachment);
            commands.transition(*targets.normal, rhi::TextureLayout::ColorAttachment);
            commands.transition(*targets.material, rhi::TextureLayout::ColorAttachment);
            commands.transition(*targets.velocity, rhi::TextureLayout::ColorAttachment);
            commands.transition(*targets.depth, rhi::TextureLayout::DepthAttachment);
            rhi::Texture* colors[4] = {targets.albedo.get(), targets.normal.get(), targets.material.get(),
                                       targets.velocity.get()};
            commands.begin_rendering_mrt(std::span<rhi::Texture* const>(colors, 4u), targets.depth.get(),
                                         false, rhi::ClearColor{0.0f, 0.0f, 0.0f, 0.0f}, false, 1.0f);
            commands.set_viewport(0.0f, static_cast<f32>(kHeight), static_cast<f32>(kWidth),
                                  -static_cast<f32>(kHeight));
            commands.set_scissor(0, 0, kWidth, kHeight);
            if (page) {
                commands.bind_pipeline(*page_pipeline);
                commands.bind_descriptor_set(0, *camera_set);
                commands.bind_descriptor_set(1, *material_set);
                if (vtex != nullptr) {
                    commands.bind_descriptor_set(2, *vtex->descriptor_set());
                }
                commands.bind_descriptor_set(7, culler.geometry_descriptor_set(device.frame_index()));
                const std::array<u32, 4> push = {culler.geometry_stride() / 4u,
                                                 asset::kStrataMaxClusterTriangles * 3u, 0u, 0u};
                commands.push_constants(push.data(), static_cast<u32>(sizeof(push)));
                commands.draw_indirect(culler.geometry_args_buffer(), 0, 1);
            } else {
                commands.bind_pipeline(*flat_pipeline);
                commands.bind_descriptor_set(0, *camera_set);
                commands.bind_descriptor_set(1, *material_set);
                if (vtex != nullptr) {
                    commands.bind_descriptor_set(2, *vtex->descriptor_set());
                }
                commands.bind_vertex_buffer(*vertex_buffer);
                commands.bind_index_buffer(*index_buffer);
                commands.draw_indexed(static_cast<u32>(flat_indices.size()));
            }
            commands.end_rendering();

            const auto copy_out = [&](rhi::Texture& texture, rhi::Buffer& readback) {
                commands.transition(texture, rhi::TextureLayout::TransferSrc);
                commands.copy_texture_to_buffer(texture, readback);
                commands.buffer_barrier(readback, rhi::BufferAccess::TransferWrite,
                                        rhi::BufferAccess::HostRead);
            };
            copy_out(*targets.albedo, *targets.albedo_read);
            copy_out(*targets.normal, *targets.normal_read);
            copy_out(*targets.material, *targets.material_read);
            copy_out(*targets.velocity, *targets.velocity_read);
            copy_out(*targets.depth, *targets.depth_read);
        });
        if (!submitted) {
            return std::vector<PageGbufferSample>{};
        }
        std::vector<PageGbufferSample> samples;
        read_page_targets(targets, kWidth, kHeight, samples);
        return samples;
    };

    const std::vector<PageGbufferSample> flat = render(false);
    const std::vector<PageGbufferSample> page = render(true);
    REQUIRE(!flat.empty());
    REQUIRE(flat.size() == page.size());

    // Interior mask: both paths cover the pixel and neither has a background neighbour.
    // The page positions are quantized, so silhouette pixels may legitimately move by a
    // fraction of a texel; the interior is where the channel values must match.
    const auto covered = [&](const std::vector<PageGbufferSample>& samples, u32 x, u32 y) {
        return samples[static_cast<usize>(y) * kWidth + x].depth < 1.0f;
    };
    // Coverage is a first-class parity channel for a cutout: a page draw that
    // shaded a discarded texel would still pass the channel comparison below
    // because that pixel is skipped by the interior mask.
    u32 coverage_mismatch = 0;
    u32 flat_covered_pixels = 0;
    u32 page_covered_pixels = 0;
    for (u32 y = 1; y + 1 < kHeight; ++y) {
        for (u32 x = 1; x + 1 < kWidth; ++x) {
            const bool flat_hit = covered(flat, x, y);
            const bool page_hit = covered(page, x, y);
            flat_covered_pixels += flat_hit ? 1u : 0u;
            page_covered_pixels += page_hit ? 1u : 0u;
            coverage_mismatch += flat_hit != page_hit ? 1u : 0u;
        }
    }
    const u32 interior_pixels = (kWidth - 2u) * (kHeight - 2u);
    const u32 flat_cut_pixels = interior_pixels - flat_covered_pixels;
    const u32 page_cut_pixels = interior_pixels - page_covered_pixels;
    u32 compared = 0;
    f64 max_depth = 0.0;
    f64 max_albedo = 0.0;
    f64 max_material = 0.0;
    f64 max_velocity = 0.0;
    f64 min_normal_dot = 1.0;
    for (u32 y = 1; y + 1 < kHeight; ++y) {
        for (u32 x = 1; x + 1 < kWidth; ++x) {
            bool interior = true;
            for (i32 dy = -1; dy <= 1 && interior; ++dy) {
                for (i32 dx = -1; dx <= 1; ++dx) {
                    const u32 sx = static_cast<u32>(static_cast<i32>(x) + dx);
                    const u32 sy = static_cast<u32>(static_cast<i32>(y) + dy);
                    if (!covered(flat, sx, sy) || !covered(page, sx, sy)) {
                        interior = false;
                        break;
                    }
                }
            }
            if (!interior) {
                continue;
            }
            const PageGbufferSample& a = flat[static_cast<usize>(y) * kWidth + x];
            const PageGbufferSample& b = page[static_cast<usize>(y) * kWidth + x];
            ++compared;
            max_depth = std::max(max_depth, std::fabs(static_cast<f64>(a.depth - b.depth)));
            min_normal_dot = std::min(min_normal_dot, static_cast<f64>(dot(a.normal, b.normal)));
            for (u32 channel = 0; channel < 4u; ++channel) {
                max_albedo = std::max(max_albedo, std::fabs(static_cast<f64>(a.albedo[channel]) -
                                                            static_cast<f64>(b.albedo[channel])));
                max_material = std::max(max_material, std::fabs(static_cast<f64>(a.material[channel]) -
                                                                static_cast<f64>(b.material[channel])));
                if (channel < 2u) {
                    const f64 av =
                        expected_page_velocity.has_value()
                            ? (channel == 0u ? expected_page_velocity->x : expected_page_velocity->y)
                            : (channel == 0u ? a.velocity.x : a.velocity.y);
                    const f64 bv = channel == 0u ? b.velocity.x : b.velocity.y;
                    max_velocity = std::max(max_velocity, std::fabs(av - bv));
                }
            }
        }
    }
    std::printf("    %s page GBuffer %s: %u compared, depth %.3e, normal dot %.7f, "
                "albedo %.3e, material %.3e, velocity %.3e, coverage %u "
                "(cut %u/%u)\n",
                label, root_only ? "fallback" : "parity", compared, max_depth, min_normal_dot, max_albedo,
                max_material, max_velocity, coverage_mismatch, flat_cut_pixels, page_cut_pixels);
    CHECK(compared > 0u);
    CHECK(max_depth <= 2.0e-3);
    CHECK(min_normal_dot >= 0.999);
    CHECK(max_albedo <= 2.0);
    CHECK(max_material <= 2.0);
    CHECK(max_velocity <= 5.0e-4);
    if (alpha != nullptr) {
        CHECK(flat_cut_pixels > 0u);
        CHECK(page_cut_pixels > 0u);
        CHECK(coverage_mismatch == 0u);
        // The discarded pixel count is a first-class channel: the paged cutout must
        // throw away exactly the pixels the flat cutout throws away.
        CHECK(flat_cut_pixels == page_cut_pixels);
    }
}

} // namespace

#include "PbrStrataAb.h"

#include "PbrMeshes.h"
#include "whale/asset/Strata.h"
#include "whale/core/Config.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>

namespace whale::pbr_sample {

StrataSwAbTextureSet make_strata_sw_ab_textures(whale::rhi::Device& device,
                                                TextureStore& store) {
    using whale::renderer::strata::StrataSwTexture;
    using whale::renderer::strata::StrataSwTextureFormat;
    constexpr whale::u32 kSize = 256u;
    constexpr whale::f32 kTau = 6.2831853f;
    StrataSwAbTextureSet set;
    set.cpu.resize(4u);

    const auto encode = [](whale::f32 value) {
        return static_cast<whale::u8>(
            std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    const auto allocate = [&](whale::usize index, StrataSwTextureFormat format) -> StrataSwTexture& {
        StrataSwTexture& texture = set.cpu[index];
        texture.width = kSize;
        texture.height = kSize;
        texture.format = format;
        texture.rgba.assign(static_cast<whale::usize>(kSize) * kSize * 4u, 0u);
        return texture;
    };
    const auto upload = [&](const StrataSwTexture& source, const char* name) {
        whale::rhi::TextureDesc desc;
        desc.width = source.width;
        desc.height = source.height;
        desc.format = source.format == StrataSwTextureFormat::Rgba8Srgb
                          ? whale::rhi::TextureFormat::Rgba8Srgb
                          : whale::rhi::TextureFormat::Rgba8Unorm;
        desc.usage = whale::rhi::TextureUsage::Sampled | whale::rhi::TextureUsage::TransferDst;
        desc.name = name;
        return store.add(device, desc, source.rgba.data(), source.rgba.size());
    };

    StrataSwTexture& albedo = allocate(0u, StrataSwTextureFormat::Rgba8Srgb);
    StrataSwTexture& normal = allocate(1u, StrataSwTextureFormat::Rgba8Unorm);
    StrataSwTexture& orm = allocate(2u, StrataSwTextureFormat::Rgba8Unorm);
    StrataSwTexture& alpha = allocate(3u, StrataSwTextureFormat::Rgba8Unorm);
    // Six rounded diamond holes in UV space (three columns, two rows). The edge is a smooth ramp
    // over a few texels so the mesh rasteriser and the visibility raster sample the same alpha
    // away from the one-pixel cutoff boundary instead of racing a hard step.
    constexpr whale::f32 kHoleRadius = 0.070f;
    constexpr whale::f32 kHoleEdge = 0.012f;
    const auto hole_alpha = [](whale::f32 u, whale::f32 v) {
        whale::f32 alpha_value = 1.0f;
        for (whale::u32 column = 0; column < 3u; ++column) {
            for (whale::u32 row = 0; row < 2u; ++row) {
                const whale::f32 cu = (static_cast<whale::f32>(column) + 0.5f) / 3.0f;
                const whale::f32 cv = (static_cast<whale::f32>(row) + 0.5f) / 2.0f;
                const whale::f32 distance =
                    std::fabs(u - cu) + std::fabs(v - cv); // diamond metric
                alpha_value = std::min(alpha_value,
                                       std::clamp((distance - kHoleRadius) / kHoleEdge, 0.0f, 1.0f));
            }
        }
        return alpha_value;
    };
    for (whale::u32 y = 0; y < kSize; ++y) {
        for (whale::u32 x = 0; x < kSize; ++x) {
            const whale::usize offset = (static_cast<whale::usize>(y) * kSize + x) * 4u;
            const whale::f32 u = (static_cast<whale::f32>(x) + 0.5f) / kSize;
            const whale::f32 v = (static_cast<whale::f32>(y) + 0.5f) / kSize;
            const whale::u8 mask = encode(hole_alpha(u, v));

            // Albedo: smooth warm gradient with low-frequency ripples. Smooth fields keep the
            // mesh/visibility A/B stable where the two rasterisers differ by a fraction of a
            // texel; hard checker edges would amplify that sub-texel difference.
            const whale::f32 stripe = 0.5f + 0.5f * std::sin((u * 3.0f + v * 1.5f) * kTau);
            const whale::f32 ripple = 0.5f + 0.5f * std::cos((v * 2.0f - u) * kTau);
            albedo.rgba[offset + 0u] = encode(0.25f + 0.65f * stripe);
            albedo.rgba[offset + 1u] = encode(0.18f + 0.50f * ripple);
            albedo.rgba[offset + 2u] = encode(0.12f + 0.35f * (0.5f + 0.5f *
                                                             std::sin((u + 2.0f * v) * kTau)));
            albedo.rgba[offset + 3u] = mask;

            // Normal: a low-frequency two-axis ripple encoded at +Z.
            const whale::f32 nx = 0.35f * std::sin(u * kTau * 2.0f);
            const whale::f32 ny = 0.35f * std::cos(v * kTau * 2.0f);
            const whale::f32 nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.0f));
            normal.rgba[offset + 0u] = encode(nx * 0.5f + 0.5f);
            normal.rgba[offset + 1u] = encode(ny * 0.5f + 0.5f);
            normal.rgba[offset + 2u] = encode(nz * 0.5f + 0.5f);
            normal.rgba[offset + 3u] = 255u;

            // ORM: smooth AO, roughness and metallic fields.
            const whale::f32 ao = 0.65f + 0.35f * (0.5f + 0.5f * std::sin((2.0f * u + v) * kTau));
            const whale::f32 roughness = 0.20f + 0.70f * u;
            const whale::f32 metallic =
                0.05f + 0.50f * (0.5f + 0.5f * std::cos((u + v) * kTau));
            orm.rgba[offset + 0u] = encode(ao);
            orm.rgba[offset + 1u] = encode(roughness);
            orm.rgba[offset + 2u] = encode(metallic);
            orm.rgba[offset + 3u] = 255u;

            // Alpha mask: the visibility raster samples this slot, the mesh GBuffer tests the
            // albedo alpha above. Both carry the same byte so the cutout matches exactly.
            alpha.rgba[offset + 0u] = mask;
            alpha.rgba[offset + 1u] = mask;
            alpha.rgba[offset + 2u] = mask;
            alpha.rgba[offset + 3u] = mask;
        }
    }

    set.albedo = upload(albedo, "strata_sw_ab_albedo");
    set.normal = upload(normal, "strata_sw_ab_normal");
    set.orm = upload(orm, "strata_sw_ab_orm");
    set.alpha = upload(alpha, "strata_sw_ab_alpha");
    if (set.albedo == nullptr || set.normal == nullptr || set.orm == nullptr ||
        set.alpha == nullptr) {
        // Both paths must fall back together, or the A/B comparison would mix textured and
        // constant materials.
        set.albedo = nullptr;
        set.normal = nullptr;
        set.orm = nullptr;
        set.alpha = nullptr;
        set.cpu.clear();
    }
    return set;
}

// Converts a bottom-up Vulkan capture into the canonical top-down RGBA8 image used
void StrataSwAbFixture::build(bool needed, bool skin) {
    if (!needed) {
        return;
    }
    pbr_sample::build_strata_sw_ab_mesh(vertices, indices, skin);
    if (skin) {
        // The skinned fixture differs per frame, so it cannot be cooked: the visibility triangles come from
        // the vertex stream itself.
        ready = true;
        return;
    }

    asset::CookedMesh cooked;
    cooked.vertices.reserve(vertices.size());
    for (const renderer::MeshVertex& source : vertices) {
        asset::MeshVertex vertex;
        vertex.position = source.position;
        vertex.normal = source.normal;
        vertex.uv = source.uv;
        vertex.tangent = source.tangent;
        vertex.joints = source.joints;
        vertex.weights = source.weights;
        cooked.vertices.push_back(vertex);
    }
    cooked.indices = indices;
    cooked.submeshes.push_back(asset::CookedSubmesh{0u, static_cast<u32>(indices.size()), 0u, 0u});
    cooked.bounds_min = {-1.8f, -1.0f, -2.0f};
    cooked.bounds_max = {1.8f, 1.0f, 2.0f};
    asset::CookedMeshLod lod;
    lod.first_vertex = 0;
    lod.vertex_count = static_cast<u32>(cooked.vertices.size());
    lod.first_index = 0;
    lod.index_count = static_cast<u32>(cooked.indices.size());
    lod.first_submesh = 0;
    lod.submesh_count = 1;
    lod.screen_size = 1.0f;
    cooked.lods = {lod};

    std::string error;
    if (!asset::build_cluster_hierarchy(cooked, strata, {}, &error)) {
        WHALE_LOG_WARN("app", "Strata software-raster A/B fixture failed: {}", error);
        return;
    }
    for (u32 page = 0; page < strata.geometry_pages.size(); ++page) {
        pages.push_back(page);
    }
    ready = true;
}

} // namespace whale::pbr_sample
#include "PbrDecalAtlas.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace whale::pbr_sample {

namespace {

constexpr u32 kDecalCellSize = 128;
constexpr u32 kDecalCellCount = 4;

[[nodiscard]] f32 noise01(u32 x, u32 y, u32 seed) {
    u32 hash = x * 374761393u + y * 668265263u + seed * 1442695041u;
    hash = (hash ^ (hash >> 13)) * 1274126177u;
    hash ^= hash >> 16;
    return static_cast<f32>(hash & 0xFFFFu) / 65535.0f;
}

[[nodiscard]] f32 smooth(f32 edge0, f32 edge1, f32 value) {
    const f32 t = std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// One coverage/value pair per texel for one atlas cell.
void generate_cell(u32 cell, std::vector<u8>& albedo, std::vector<u8>& height) {
    for (u32 y = 0; y < kDecalCellSize; ++y) {
        for (u32 x = 0; x < kDecalCellSize; ++x) {
            const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(kDecalCellSize) - 0.5f;
            const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(kDecalCellSize) - 0.5f;
            const f32 radius = std::sqrt(u * u + v * v);
            f32 coverage = 0.0f;
            f32 value = 1.0f;
            if (cell == 0) {
                // Ragged paint splat: a noisy radial edge plus two satellite lobes.
                const f32 ragged = 0.34f + 0.07f * noise01(x / 6u, y / 6u, 11u);
                coverage = 1.0f - smooth(ragged - 0.03f, ragged, radius);
                const f32 lobe =
                    std::sqrt((u - 0.22f) * (u - 0.22f) + (v + 0.18f) * (v + 0.18f));
                coverage = std::max(coverage, 1.0f - smooth(0.09f, 0.12f, lobe));
            } else if (cell == 1) {
                // Concentric rings with a solid core.
                const f32 ring = std::abs(radius - 0.30f);
                coverage = std::max(1.0f - smooth(0.035f, 0.055f, ring),
                                    1.0f - smooth(0.075f, 0.095f, radius));
            } else if (cell == 2) {
                // Diagonal warning stripes clipped to a disc.
                const f32 stripe = std::fmod((u + v) * 5.0f + 4.0f, 1.0f);
                const f32 inside = 1.0f - smooth(0.36f, 0.40f, radius);
                coverage = inside * smooth(0.42f, 0.46f, stripe);
            } else {
                // Branching crack: a broken vertical fissure with two side branches.
                const f32 wiggle =
                    0.035f * std::sin(v * 27.0f) + 0.02f * noise01(x / 8u, y / 8u, 5u);
                const f32 trunk = std::abs(u - wiggle);
                coverage = 1.0f - smooth(0.012f, 0.03f, trunk);
                const f32 branch = std::abs(u - 0.14f - v * 0.5f);
                coverage =
                    std::max(coverage, (1.0f - smooth(0.008f, 0.022f, branch)) *
                                           smooth(0.02f, 0.0f, std::abs(v + 0.16f)));
                value = 0.85f;
            }
            const usize offset = (static_cast<usize>(y) * kDecalCellSize + x) * 4u;
            albedo[offset + 0] = static_cast<u8>(std::lround(value * 255.0f));
            albedo[offset + 1] = static_cast<u8>(std::lround(value * 255.0f));
            albedo[offset + 2] = static_cast<u8>(std::lround(value * 255.0f));
            albedo[offset + 3] =
                static_cast<u8>(std::lround(std::clamp(coverage, 0.0f, 1.0f) * 255.0f));
            height[offset + 0] =
                static_cast<u8>(std::lround(std::clamp(coverage, 0.0f, 1.0f) * 255.0f));
            height[offset + 3] = 255u;
        }
    }
}

[[nodiscard]] std::unique_ptr<rhi::Texture> upload_atlas(
    rhi::Device& device, const renderer::DecalAtlasImage& image, rhi::TextureFormat format,
    const char* name) {
    if (!image.valid()) {
        return nullptr;
    }
    rhi::TextureDesc desc;
    desc.width = image.width;
    desc.height = image.height;
    desc.format = format;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    auto texture = device.create_texture(desc);
    if (!texture || !device.upload_texture(*texture, image.rgba.data(), image.rgba.size())) {
        return nullptr;
    }
    return texture;
}

} // namespace

DecalAtlasAssets build_decal_atlas_assets(rhi::Device& device) {
    // The demo ships a procedural 2x2 atlas (splat, rings, warning stripes, crack) plus a normal
    // atlas derived from the same coverage so the normal blend is visible. The packer itself is
    // the tested renderer::DecalAtlasLayout/pack_decal_atlas code.
    DecalAtlasAssets assets;
    assets.layout = renderer::DecalAtlasLayout::grid(kDecalCellCount, kDecalCellSize);

    std::array<std::vector<u8>, kDecalCellCount> albedo_cells;
    std::array<std::vector<u8>, kDecalCellCount> height_cells;
    for (u32 cell = 0; cell < kDecalCellCount; ++cell) {
        const usize bytes = static_cast<usize>(kDecalCellSize) * kDecalCellSize * 4u;
        albedo_cells[cell].assign(bytes, 0u);
        height_cells[cell].assign(bytes, 0u);
        generate_cell(cell, albedo_cells[cell], height_cells[cell]);
    }

    std::array<renderer::DecalAtlasSource, kDecalCellCount> albedo_sources{};
    std::array<renderer::DecalAtlasSource, kDecalCellCount> height_sources{};
    for (u32 cell = 0; cell < kDecalCellCount; ++cell) {
        albedo_sources[cell] = {albedo_cells[cell].data(), kDecalCellSize, kDecalCellSize};
        height_sources[cell] = {height_cells[cell].data(), kDecalCellSize, kDecalCellSize};
    }
    assets.albedo_image = renderer::pack_decal_atlas(kDecalCellSize, albedo_sources);
    assets.normal_image =
        renderer::pack_decal_normal_atlas(kDecalCellSize, height_sources, 2.5f);

    assets.albedo_texture =
        upload_atlas(device, assets.albedo_image, rhi::TextureFormat::Rgba8Srgb, "decal_atlas_albedo");
    assets.normal_texture = upload_atlas(device, assets.normal_image, rhi::TextureFormat::Rgba8Unorm,
                                         "decal_atlas_normal");
    return assets;
}

} // namespace whale::pbr_sample

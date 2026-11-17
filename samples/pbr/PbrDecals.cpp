#include "PbrDecals.h"

#include "whale/core/Log.h"
#include "whale/math/Mat4.h"

namespace whale::pbr_sample {

bool setup_sample_decals(rhi::Device& device, const std::filesystem::path& shader_directory,
                         const rhi::DescriptorSetLayout* camera_layout,
                         const renderer::DecalAtlasLayout& atlas_layout,
                         const renderer::DecalAtlasImage& albedo_image,
                         const rhi::Texture* albedo_texture, const rhi::Texture* normal_texture,
                         bool decals_enabled, std::vector<renderer::DecalDesc>& descs,
                         renderer::DecalPass& pass) {
    if (!decals_enabled) {
        return true;
    }
    if (albedo_texture == nullptr || normal_texture == nullptr) {
        WHALE_LOG_ERROR("app", "failed to build the decal atlas textures");
        return false;
    }
    const auto make_decal = [&](const Vec3& position, f32 yaw, const Vec3& size, u32 cell,
                                const Vec4& tint, u32 sort_order,
                                renderer::DecalVolume volume) {
        renderer::DecalDesc decal;
        decal.transform = Mat4::translation(position) * Mat4::rotation_y(yaw) *
                          Mat4::rotation_x(-1.57079632679f);
        decal.size = size;
        decal.volume = volume;
        decal.atlas_rect = atlas_layout.rect(cell);
        decal.tint = tint;
        decal.roughness = 0.42f;
        decal.metallic = 0.0f;
        decal.normal_strength = 1.8f;
        decal.max_distance = 45.0f;
        decal.fade_distance = 8.0f;
        decal.sort_order = sort_order;
        descs.push_back(decal);
    };
    // Two box decals on the flagstones, one warning patch and one sphere volume.
    make_decal({-1.9f, 0.0f, 8.8f}, 0.20f, {2.6f, 2.6f, 0.9f}, 0, {0.95f, 0.42f, 0.22f, 0.95f},
               0u, renderer::DecalVolume::Box);
    make_decal({1.8f, 0.0f, 7.4f}, -0.35f, {1.9f, 1.9f, 0.8f}, 1, {0.25f, 0.55f, 0.95f, 0.90f},
               10u, renderer::DecalVolume::Box);
    make_decal({3.6f, 0.0f, 9.6f}, 0.60f, {2.0f, 2.0f, 0.7f}, 2, {0.90f, 0.75f, 0.20f, 0.85f},
               5u, renderer::DecalVolume::Box);
    make_decal({-4.3f, 0.35f, 6.6f}, 0.0f, {1.8f, 1.8f, 1.8f}, 3, {0.30f, 0.90f, 0.45f, 0.90f},
               20u, renderer::DecalVolume::Sphere);
    if (!pass.create(device, shader_directory / "decal.vert.spv",
                     shader_directory / "decal.frag.spv", camera_layout, albedo_texture,
                     normal_texture)) {
        WHALE_LOG_ERROR("app", "failed to create the decal pass");
        return false;
    }
    WHALE_LOG_INFO("app", "decals: {} instance(s), {}x{} atlas", descs.size(), albedo_image.width,
                 albedo_image.height);
    return true;
}

} // namespace whale::pbr_sample

// Virtual-texturing scene content. Every surface keeps its own page table, atlas and feedback plane; the
// forward and deferred permutations share the same descriptor set, so there is no second CPU page table.
// The feature-off run never reaches this file.

#include "PbrVirtualTexturing.h"

#include "whale/asset/Manifest.h"
#include "whale/asset/VirtualTexture.h"
#include "whale/core/Log.h"
#include "whale/renderer/Material.h"

#include <filesystem>
#include <limits>
#include <string>
#include <utility>

namespace whale::pbr_sample {

bool build_vtex_scenes(const VtexSceneInputs& inputs, VtexScenes& out) {
    std::filesystem::path vtex_path = inputs.options.vtex_file;
    if (vtex_path.empty() && !inputs.options.cooked.empty()) {
        std::error_code directory_code;
        if (std::filesystem::is_directory(inputs.options.cooked, directory_code)) {
            asset::CookedManifest manifest;
            std::string manifest_error;
            if (asset::load_manifest(std::filesystem::path(inputs.options.cooked) / "manifest.whalebin",
                                     manifest, &manifest_error)) {
                // Prefer the ASTC sibling only when the device can sample
                // it; otherwise the BC7 product is the fallback.
                const bool astc_ok =
                    inputs.device.texture_format_supported(rhi::TextureFormat::Astc4x4Unorm) &&
                    inputs.device.texture_format_supported(rhi::TextureFormat::Astc4x4Srgb);
                for (const asset::ManifestAsset& asset_record : manifest.assets) {
                    const asset::ProductInfo* product =
                        asset::find_virtual_texture_product(asset_record, astc_ok);
                    if (product != nullptr) {
                        vtex_path = std::filesystem::path(inputs.options.cooked) / product->path;
                        break;
                    }
                }
            }
        }
    }
    if (vtex_path.empty()) {
        WHALE_LOG_ERROR("app", "--vtex needs --vtex-file <path.kvtex> or a --cooked directory "
                               "with a virtual texture product");
        return false;
    }
    asset::VirtualTextureAsset vtex_asset;
    std::string vtex_error;
    if (!asset::load_virtual_texture(vtex_path, vtex_asset, &vtex_error)) {
        WHALE_LOG_ERROR("app", "failed to load '{}': {}", vtex_path.string(), vtex_error);
        return false;
    }
    if (!renderer::vtex_format_supported(inputs.device, vtex_asset)) {
        // An explicitly selected ASTC product falls back to its BC7
        // sibling on devices without ASTC 4x4. The sibling is optional, so
        // a missing file keeps the clear "unsupported" error.
        std::filesystem::path fallback = vtex_path;
        const std::string name = fallback.filename().string();
        constexpr const char* kAstcSuffix = ".astc.kvtex";
        if (name.size() > 11 && name.compare(name.size() - 11, 11, kAstcSuffix) == 0) {
            fallback = fallback.parent_path() / (name.substr(0, name.size() - 11) + std::string(".kvtex"));
        }
        bool recovered = false;
        if (fallback != vtex_path && std::filesystem::exists(fallback)) {
            asset::VirtualTextureAsset bc7_asset;
            std::string bc7_error;
            if (asset::load_virtual_texture(fallback, bc7_asset, &bc7_error) &&
                renderer::vtex_format_supported(inputs.device, bc7_asset)) {
                WHALE_LOG_WARN("app", "device does not support {}; using BC7 fallback '{}'",
                               asset::vtex_format_name(vtex_asset.format), fallback.string());
                vtex_asset = std::move(bc7_asset);
                vtex_path = fallback;
                recovered = true;
            }
        }
        if (!recovered) {
            WHALE_LOG_ERROR("app", "device does not support the {} virtual texture product '{}'",
                            asset::vtex_format_name(vtex_asset.format), vtex_path.string());
            return false;
        }
    }
    WHALE_LOG_INFO("app", "virtual texture codec: {}", asset::vtex_format_name(vtex_asset.format));
    renderer::VtexRuntimeOptions vtex_options;
    vtex_options.budget_bytes = static_cast<u64>(inputs.options.vtex_budget_mb * 1024.0 * 1024.0);
    vtex_options.max_uploads_per_frame = inputs.options.vtex_uploads;
    vtex_options.tile_pixels = inputs.options.vtex_tile;
    vtex_options.max_aniso_taps = inputs.options.vtex_aniso;
    vtex_options.debug_view = inputs.options.vtex_debug ? inputs.options.vtex_debug_view : 0;

    if (inputs.floor_item == std::numeric_limits<usize>::max() ||
        inputs.floor_item >= inputs.draw_items.size()) {
        WHALE_LOG_ERROR("app", "--vtex needs the checker floor (not available in --courtyard)");
        return false;
    }

    // One layout for every surface keeps the deferred and forward pipeline
    // layouts compatible across surfaces. It was created with the other set
    // layouts so bindless and VTEX pipelines share set 4/2.
    const auto add_surface = [&](const renderer::VtexFeedbackPlane& plane) {
        auto surface = std::make_unique<VtexSurface>();
        surface->plane = plane;
        if (!surface->runtime.create(inputs.device, vtex_asset, vtex_options, inputs.paths.shaders,
                                     &vtex_error, inputs.vtex_layout)) {
            WHALE_LOG_ERROR("app", "failed to create a virtual texture surface: {}", vtex_error);
            return static_cast<renderer::VirtualTexture*>(nullptr);
        }
        out.surfaces.push_back(std::move(surface));
        return &out.surfaces.back()->runtime;
    };

    renderer::VtexFeedbackPlane floor_plane;
    floor_plane.origin = {-30.0f, 0.0f, -30.0f};
    floor_plane.axis_u = {6.0f, 0.0f, 0.0f}; // 60 m / UV tile scale 10
    floor_plane.axis_v = {0.0f, 0.0f, 6.0f};
    floor_plane.normal = {0.0f, 1.0f, 0.0f};
    floor_plane.uv_max = {10.0f, 10.0f};
    renderer::VirtualTexture* floor_vtex = add_surface(floor_plane);
    if (floor_vtex == nullptr) {
        return false;
    }

    renderer::MaterialTextures vtex_textures;
    vtex_textures.base_color = inputs.checker != nullptr ? inputs.checker : inputs.textures.white_srgb;
    vtex_textures.normal = inputs.textures.flat_normal;
    vtex_textures.orm = inputs.textures.default_orm;
    vtex_textures.emissive = inputs.textures.black_emissive;
    renderer::MaterialUniforms vtex_uniforms;
    vtex_uniforms.model = Mat4::identity();
    vtex_uniforms.normal_matrix = renderer::normal_matrix(vtex_uniforms.model);
    vtex_uniforms.base_color = {1.0f, 1.0f, 1.0f, 1.0f};
    vtex_uniforms.params = {0.0f, 0.38f, 1.0f, 1.0f};
    vtex_uniforms.flags = renderer::MaterialFlagOcclusion;
    renderer::Material* vtex_material =
        inputs.builder.add_material(inputs.material_context, vtex_uniforms, vtex_textures, false);
    if (vtex_material == nullptr) {
        WHALE_LOG_ERROR("app", "failed to create the virtual texture material");
        return false;
    }
    inputs.draw_items[inputs.floor_item].material = vtex_material;
    inputs.draw_items[inputs.floor_item].vtex = floor_vtex;

    // Optional second surface: a 12x12 m backdrop wall at z=-18 with its
    // own product residency and feedback rectangle. Both surfaces may load
    // the same .kvtex file; the page tables and atlases stay independent.
    if (inputs.options.vtex_surfaces >= 2) {
        const Mat4 wall_model = Mat4::translation({0.0f, 6.2f, -18.0f}) * Mat4::rotation_x(1.5707964f) *
                                Mat4::scale({0.2f, 0.2f, 0.2f});
        renderer::VtexFeedbackPlane wall_plane;
        wall_plane.origin = {-6.0f, 12.2f, -18.0f};
        wall_plane.axis_u = {1.2f, 0.0f, 0.0f};
        wall_plane.axis_v = {0.0f, -1.2f, 0.0f};
        wall_plane.normal = {0.0f, 0.0f, 1.0f};
        wall_plane.uv_max = {10.0f, 10.0f};
        renderer::VirtualTexture* wall_vtex = add_surface(wall_plane);
        if (wall_vtex == nullptr) {
            return false;
        }
        renderer::MaterialUniforms wall_uniforms = vtex_uniforms;
        wall_uniforms.model = wall_model;
        wall_uniforms.normal_matrix = renderer::normal_matrix(wall_model);
        renderer::Material* wall_material =
            inputs.builder.add_material(inputs.material_context, wall_uniforms, vtex_textures, false);
        if (wall_material == nullptr) {
            WHALE_LOG_ERROR("app", "failed to create the second virtual texture material");
            return false;
        }
        inputs.draw_items.push_back({&inputs.plane_mesh, 0, wall_material, false, false, false, true,
                                     AABB::from_min_max({-6.0f, 0.2f, -18.05f}, {6.0f, 12.2f, -17.95f})});
        inputs.draw_items.back().model = wall_model;
        inputs.draw_items.back().vtex = wall_vtex;
    }

    WHALE_LOG_INFO("app", "virtual texturing: {} surface(s), {} path, {} aniso taps, mip cross-fade",
                   out.surfaces.size(), inputs.options.deferred ? "deferred GBuffer" : "forward PBR",
                   inputs.options.vtex_aniso);
    return true;
}

} // namespace whale::pbr_sample

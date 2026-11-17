#include "PbrSceneBuilder.h"

#include "PbrSceneCull.h"
#include "whale/core/Log.h"

#include <cstddef>
#include <utility>

namespace whale::pbr_sample {

renderer::Mesh* SceneBuilder::add_mesh(rhi::Device& device, std::vector<renderer::MeshVertex> vertices,
                                       std::vector<u32> indices,
                                       const std::vector<renderer::Submesh>& submeshes) {
    auto mesh = std::make_unique<renderer::Mesh>();
    if (!mesh->create(device, vertices, indices, submeshes)) {
        return nullptr;
    }
    renderer::Mesh* pointer = mesh.get();
    meshes_.push_back(std::move(mesh));
    if (capture_arena_sources_) {
        // Hashed from the same vectors that are still in hand: re-deriving it later would read the mesh back
        // through the device for data this call already has.
        SceneCullArenaSource source;
        source.mesh = pointer;
        source.hash = scene_cull_source_hash(vertices, indices);
        source.vertices = std::move(vertices);
        source.indices = std::move(indices);
        arena_sources_.push_back(std::move(source));
    }
    return pointer;
}

renderer::Material* SceneBuilder::add_material(const MaterialContext& context,
                                               renderer::MaterialUniforms uniforms,
                                               renderer::MaterialTextures textures, bool double_sided) {
    // Static sample content: previous transform equals the current one, so velocity is zero.
    uniforms.prev_model = uniforms.model;
    if (context.options->toon) {
        const Options& options = *context.options;
        uniforms.flags |= renderer::MaterialFlagToon;
        if (options.style_active) {
            // The profile mask is already in MaterialFlags bit positions. Toon and pbr_specular are
            // profile-wide; hair/skin/eye are authored content features.
            uniforms.flags |= options.style_uniforms.material_flags;
            uniforms.toon_params = {0.90f, 0.02f, 0.20f, 24.0f};
            uniforms.toon_shadow_tint =
                Vec4(options.style_uniforms.shadow_tint, options.shadow_banding_override >= 0.0f
                                                             ? options.shadow_banding_override
                                                             : options.style_uniforms.shadow_banding);
            uniforms.toon_outline_color = Vec4(options.outline_color, 0.35f);
            uniforms.toon_skin_tint.w = std::clamp(options.style_uniforms.sss_scale, 0.0f, 1.0f);
            // Packed style modes: bits 0-1 hair, bits 2-3 eye. Consumed by toon.glsl and the face parallax
            // gate; bindless_params.xy are the live capacity/ramp slot.
            uniforms.bindless_params[2] = (static_cast<u32>(options.style_uniforms.hair_mode) & 3u) |
                                          ((static_cast<u32>(options.style_uniforms.eye_mode) & 3u) << 2u);
            // Bit 0 marks the packed modes as profile-authored, so face.frag keeps its legacy parallax
            // default when no style is loaded.
            uniforms.bindless_params[3] = 1u;
        } else {
            // A single style profile for the sample; hair/skin callers only adjust the extra flags/tints
            // before this call.
            uniforms.toon_params = {0.90f, 0.02f, 0.20f, 24.0f};
            uniforms.toon_shadow_tint =
                Vec4(0.55f, 0.58f, 0.72f, std::max(options.shadow_banding_override, 0.0f));
            uniforms.toon_outline_color = Vec4(options.outline_color, 0.35f);
        }
    }
    textures.toon_ramp = context.toon_ramp;
    auto material = std::make_unique<renderer::Material>();
    if (!material->create(*context.device, *context.layout, uniforms, textures, *context.sampler,
                          context.bindless, context.prev_palette)) {
        return nullptr;
    }
    renderer::Material* pointer = material.get();
    const Vec3 emitted = (uniforms.flags & renderer::MaterialFlagEmissive) != 0u
                             ? Vec3{uniforms.emissive.x, uniforms.emissive.y, uniforms.emissive.z}
                             : Vec3::zero();
    emissive_[pointer] = emitted;
    materials_.push_back(std::move(material));
    (void)double_sided;
    return pointer;
}

std::vector<std::unique_ptr<renderer::Material>> SceneBuilder::release_materials_from(usize first) {
    std::vector<std::unique_ptr<renderer::Material>> released;
    if (first >= materials_.size()) {
        return released;
    }
    for (usize index = first; index < materials_.size(); ++index) {
        // The emissive record goes with the material: an entry whose material is gone would name an emitter
        // the lighting pass can no longer light.
        emissive_.erase(materials_[index].get());
        released.push_back(std::move(materials_[index]));
    }
    materials_.erase(materials_.begin() + static_cast<std::ptrdiff_t>(first), materials_.end());
    return released;
}

void SceneBuilder::clear() {
    meshes_.clear();
    arena_sources_.clear();
    materials_.clear();
    emissive_.clear();
}

renderer::Mesh& SceneBuilder::keep(std::unique_ptr<renderer::Mesh> mesh) {
    renderer::Mesh& reference = *mesh;
    meshes_.push_back(std::move(mesh));
    return reference;
}

} // namespace whale::pbr_sample

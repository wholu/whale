#pragma once

// The mesh side of the scene builder, out of `main.cpp`.
//
// A mesh in this sample is created once, kept alive for the whole run, and read every frame. That ownership
// is the only thing this class is for: `add_mesh` returns a raw pointer into a container the builder owns, so
// a `DrawItem` can name a mesh without sharing ownership or being invalidated by the next rebuild.
//
// The arena copies are opt-in and live here for the same reason: `--scene-cull` needs the CPU vertices of
// every procedural mesh to pack one geometry arena, but a scene that will not batch should not pay for a
// second copy of every vertex. The decision is one flag at construction, not a per-call argument, so a call
// site cannot forget it.

#include "PbrOptions.h"
#include "PbrSceneCull.h"
#include "PbrSceneTypes.h"
#include "whale/renderer/BindlessTextures.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"

#include <memory>
#include <unordered_map>
#include <vector>

namespace whale::pbr_sample {

// Everything `add_material` needs that belongs to the frame rather than to the material. A struct rather than
// seven parameters because the list is stable and a call site that gets the order wrong would compile.
struct MaterialContext {
    rhi::Device* device = nullptr;
    const rhi::DescriptorSetLayout* layout = nullptr;
    const rhi::Sampler* sampler = nullptr;
    // Null when the per-material path is active; the material then creates its own set.
    renderer::BindlessTextureTable* bindless = nullptr;
    const rhi::Texture* toon_ramp = nullptr;
    const Options* options = nullptr;
    // v2: allocate the set-1 binding-7 previous-palette slot.
    bool prev_palette = false;
};

class SceneBuilder {
public:
    explicit SceneBuilder(bool capture_arena_sources) : capture_arena_sources_(capture_arena_sources) {}

    // Uploads one mesh. Returns null when the device refuses it; the caller logs and keeps the item out of
    // the draw list rather than drawing an unbound mesh.
    renderer::Mesh* add_mesh(rhi::Device& device, std::vector<renderer::MeshVertex> vertices,
                             std::vector<u32> indices, const std::vector<renderer::Submesh>& submeshes);

    // Adopts a mesh that was created somewhere else (a dynamic buffer, a debug overlay) without going
    // through `add_mesh`: the builder still owns it, so its lifetime matches every other mesh in the scene.
    renderer::Mesh& keep(std::unique_ptr<renderer::Mesh> mesh);

    // Creates one material. Returns null when the device refuses it, so the caller can leave its item out
    // instead of drawing with an unbound material.
    renderer::Material* add_material(const MaterialContext& context, renderer::MaterialUniforms uniforms,
                                     renderer::MaterialTextures textures, bool double_sided);

    // The colour a material emits, recorded when it was created. Only a material that declares the emissive
    // flag can light anything: a material without it keeps its emissive field dark, and recording that value
    // would invent an emitter the lighting pass would then trust.
    [[nodiscard]] const std::unordered_map<const renderer::Material*, Vec3>& emissive() const {
        return emissive_;
    }
    [[nodiscard]] usize material_count() const { return materials_.size(); }

    // Hands back the materials created at or after `first`, for a caller that must give ownership to someone
    // else (a cooked-scene uploader retiring its own content). The builder drops them from its own list, so
    // no pointer here can outlive the transfer.
    std::vector<std::unique_ptr<renderer::Material>> release_materials_from(usize first);

    // Releases every mesh. The teardown calls it before the device goes away, which is the whole reason the
    // builder is reachable from there at all.
    void clear();

    [[nodiscard]] usize mesh_count() const { return meshes_.size(); }
    [[nodiscard]] const std::vector<SceneCullArenaSource>& arena_sources() const { return arena_sources_; }

private:
    bool capture_arena_sources_ = false;
    std::vector<std::unique_ptr<renderer::Mesh>> meshes_;
    std::vector<SceneCullArenaSource> arena_sources_;
    std::vector<std::unique_ptr<renderer::Material>> materials_;
    std::unordered_map<const renderer::Material*, Vec3> emissive_;
};

} // namespace whale::pbr_sample

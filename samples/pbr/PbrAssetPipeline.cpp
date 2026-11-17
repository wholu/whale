#include "PbrAssetPipeline.h"

#include "FunctionSystem.h"
#include "whale/core/Log.h"

namespace pbr_assets {

// The bodies are the sample's original code, written against `asset::`/`renderer::`/`scene::`; keeping those
// spellings and importing `whale` here is what let the block move out of `main.cpp` without being rewritten.
using namespace whale;

using whale::u32;
using whale::asset::AssetId;
using whale::asset::MeshAsset;
using whale::asset::MaterialAsset;
using whale::renderer::AssetStreamCallbacks;
using whale::renderer::UploadCandidate;
using whale::scene::SystemPhase;

void AssetPipeline::describe(const std::vector<DrawItem>& items, const renderer::SceneData& scene) {
    meshes_.clear();
    materials_.clear();
    mesh_storage_.clear();
    material_storage_.clear();

    for (const renderer::ScenePrimitive& primitive : scene.primitives()) {
        if (primitive.id >= items.size()) {
            continue;
        }
        const DrawItem& item = items[primitive.id];

        auto mesh = std::make_unique<asset::MeshAsset>(primitive.mesh_asset, "mesh");
        mesh->bounds = primitive.bounds;
        mesh->skinned = (primitive.flags & renderer::kScenePrimitiveSkinned) != 0u;
        mesh->mark_loaded(mesh->measured_bytes(0u, 0u));
        (void)meshes_.set(primitive.mesh_asset, mesh.get());
        mesh_storage_.push_back(std::move(mesh));

        auto material = std::make_unique<asset::MaterialAsset>(primitive.material_asset, "material");
        material->base_color = item.albedo;
        material->emissive = item.emissive;
        material->flags = (item.alpha_mask ? 1u : 0u) | (item.double_sided ? 2u : 0u);
        material->mark_loaded(0u);
        (void)materials_.set(primitive.material_asset, material.get());
        material_storage_.push_back(std::move(material));
    }

    // Procedural meshes have no cooked payload, so the upload callback reports failure instead of pretending:
    // residency stays empty, every frame asks again, and the log says so. A cooked scene swaps this lambda for
    // `cooked_uploader.upload_mesh(...)`, which is the only line that changes.
    callbacks_.upload = [this](const asset::AssetId&, u32) {
        ++upload_attempts_;
        return false;
    };
    callbacks_.retire = [](const asset::AssetId&, u64 drop_frame) {
        WHALE_LOG_INFO("scene", "asset retiring, safe to free from frame {}", drop_frame);
    };
}

void AssetPipeline::register_systems(scene::SystemCollection& systems, const renderer::SceneData& scene) {
    (void)systems.add(std::make_unique<pbr_framesystem::FunctionSystem>(
        "assets.stream", scene::SystemPhase::Render, [this, &scene]() {
            streamer_.begin_frame();
            for (const renderer::ScenePrimitive& primitive : scene.primitives()) {
                renderer::UploadCandidate candidate;
                candidate.id = primitive.mesh_asset;
                const asset::MeshAsset* mesh = meshes_.find(primitive.mesh_asset);
                candidate.usable = mesh != nullptr;
                candidate.revision = meshes_.revision(primitive.mesh_asset);
                candidate.byte_size = mesh != nullptr ? mesh->byte_size() : 0u;
                (void)streamer_.request(candidate, callbacks_);
                if ((primitive.flags & renderer::kScenePrimitiveCastsShadow) != 0u) {
                    // A caster whose cascade renders every other frame must not be evicted in between.
                    streamer_.retain(candidate.id);
                }
            }
            // The tracker counts frames, so the drop frame needs no loop variable.
            (void)streamer_.end_frame(callbacks_, tracker_.frame_number());
            return true;
        }));

    (void)systems.add(std::make_unique<pbr_framesystem::FunctionSystem>(
        "editor.inspector", scene::SystemPhase::Render, [this, &scene]() {
            inspector_.build(scene, meshes_, &tracker_);
            return true;
        }));
}

} // namespace pbr_assets

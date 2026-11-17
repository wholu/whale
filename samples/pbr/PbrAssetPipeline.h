#pragma once

// The sample's asset pipeline, out of `main.cpp`.
//
// Everything between "the draw list exists" and "the renderer knows what content it is looking at": the typed
// tables over the snapshot's identities, the storage that owns the objects, the upload policy, the streaming
// driver and the editor's inspector. `main.cpp` keeps the draw list and the frame; this keeps the content side.
//
// Ownership is explicit on purpose: the tables hold non-owning pointers and the `unique_ptr` vectors own, so
// "who frees this" is answered by looking at one struct instead of tracing captures.

#include "PbrSceneTypes.h"

#include "whale/asset/AssetTable.h"
#include "whale/asset/MeshAsset.h"
#include "whale/editor/SceneInspector.h"
#include "whale/renderer/AssetStreamer.h"
#include "whale/renderer/AssetUploadTracker.h"
#include "whale/renderer/SceneData.h"
#include "whale/scene/Systems.h"

#include <memory>
#include <vector>

namespace pbr_assets {

// The draw item type is the sample's own (`PbrSceneTypes.h`), and the renderer types are qualified below.
using whale::u32;
using whale::u64;
using whale::pbr_sample::DrawItem;
using whale::renderer::SceneData;
using whale::scene::SystemCollection;

class AssetPipeline {
public:
    // Registers one mesh and one material asset per snapshot primitive, deriving each identity from the draw
    // item's index. Idempotent: calling it again rebuilds the tables, which is what a scene reload needs.
    void describe(const std::vector<DrawItem>& items, const SceneData& scene);

    // Adds the per-frame steps (`assets.stream`, `editor.inspector`) to the frame's system collection. They read
    // the pipeline and the snapshot by reference, so the collection outlives neither of them by accident: the
    // caller owns both in the same scope.
    void register_systems(SystemCollection& systems, const SceneData& scene);

    // True once per build while the first frames are still interesting; the sample uses it to log the chain and
    // the panel model without printing every frame.
    [[nodiscard]] bool should_log() const { return audit_frames_ <= 1u; }
    void note_frame() {
        if (audit_frames_ < 1000u) {
            ++audit_frames_;
        }
    }

    [[nodiscard]] const whale::asset::AssetTable<whale::asset::MeshAsset>& meshes() const { return meshes_; }
    [[nodiscard]] const whale::asset::AssetTable<whale::asset::MaterialAsset>& materials() const { return materials_; }
    [[nodiscard]] const whale::renderer::AssetUploadTracker& tracker() const { return tracker_; }
    [[nodiscard]] const whale::renderer::AssetStreamer& streamer() const { return streamer_; }
    [[nodiscard]] const whale::editor::SceneInspector& inspector() const { return inspector_; }
    [[nodiscard]] u32 upload_attempts() const { return upload_attempts_; }
    [[nodiscard]] u32 audit_frames() const { return audit_frames_; }

private:
    whale::asset::AssetTable<whale::asset::MeshAsset> meshes_;
    whale::asset::AssetTable<whale::asset::MaterialAsset> materials_;
    std::vector<std::unique_ptr<whale::asset::MeshAsset>> mesh_storage_;
    std::vector<std::unique_ptr<whale::asset::MaterialAsset>> material_storage_;

    whale::renderer::AssetUploadTracker tracker_;
    whale::renderer::AssetStreamer streamer_{tracker_};
    whale::editor::SceneInspector inspector_;
    whale::renderer::AssetStreamCallbacks callbacks_;

    u32 upload_attempts_ = 0;
    u32 audit_frames_ = 0;
};

} // namespace pbr_assets

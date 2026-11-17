// The game renderer. GameRenderer::Impl moved into GameRendererImpl.h with this lane, and
// the resource, mosaic, cooked, graph and draw members moved, verbatim and unchanged, into
// the units beside it:
//   GameRendererResources.cpp
//   GameRendererMosaic.cpp
//   GameRendererCooked.cpp
//   GameRendererGraph.cpp
//   GameRendererDraw.cpp
//
// The include block stays here so the file still compiles and the target keeps one entry
// point.

#include "whale/game/GameRenderer.h"

#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/Gltf.h"
#include "whale/asset/Image.h"
#include "whale/core/Log.h"
#include "whale/game/GameWorld.h"
#include "whale/game/MosaicDraw.h"
#include "whale/math/Mat4.h"
#include "whale/math/Math.h"
#include "whale/math/ShadowCascade.h"
#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/AssetUpload.h"
#include "whale/renderer/Bloom.h"
#include "whale/renderer/Camera.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Ibl.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"
#include "whale/renderer/Profiler.h"
#include "whale/renderer/ShaderLibrary.h"
#include "whale/renderer/Shadow.h"
#include "whale/renderer/Sky.h"
#include "whale/renderer/Tonemap.h"
#include "whale/rhi/Device.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>


#include "GameRendererImpl.h"

namespace whale::game {



void GameRenderer::Impl::destroy_mosaic_resources() {
    // GameRenderer::destroy() is in the read-only GameRendererDraw.cpp and calls
    // this exactly once; detach the process-wide observer here so no callback
    // can reach a renderer that is being torn down.
    unsubscribe_cooked_unmount();
    mosaic_buckets.clear();
    mosaic_staging.clear();
    mosaic_pipeline.reset();
    mosaic_shadow_pipeline.reset();
    mosaic_meshes.clear();
    mosaic_textures.clear();
    mosaic_content_root.clear();
    mosaic_mesh.reset();
    mosaic_draw_calls = 0;
    mosaic_instance_count = 0;
    mosaic_shadow_casters = 0;
}


void GameRenderer::Impl::draw_mosaic_shadow(rhi::CommandList& commands, usize frame_index,
                                            u32 cascade_index) {
    if (mosaic_shadow_pipeline == nullptr || mosaic_mesh == nullptr ||
        cascade_index >= cascades.size()) {
        return;
    }
    for (const MosaicMeshBucket& bucket : mosaic_buckets) {
        if (bucket.count == 0 || !bucket.cast_shadow || bucket.material == nullptr ||
            bucket.instances[frame_index] == nullptr) {
            continue;
        }
        if (!cascades[cascade_index].cull_frustum.intersects(bucket.bounds)) {
            continue;
        }
        renderer::Mesh* mesh = bucket.mesh != nullptr ? bucket.mesh : mosaic_mesh.get();
        if (mesh == nullptr) {
            continue;
        }
        commands.bind_pipeline(*mosaic_shadow_pipeline);
        commands.bind_descriptor_set(0, *frames[frame_index].cascade_set[cascade_index]);
        commands.bind_descriptor_set(1, bucket.material->descriptor_set());
        mesh->bind(commands);
        commands.bind_vertex_buffer(*bucket.instances[frame_index], 1);
        mesh->draw_instanced(commands, bucket.primitive, bucket.count);
        ++mosaic_shadow_casters;
    }
}

rhi::Texture* GameRenderer::Impl::add_texture(const rhi::TextureDesc& desc, const void* pixels,
                                              u64 size) {
    auto texture = device->create_texture(desc);
    if (!texture) {
        return nullptr;
    }
    if (pixels != nullptr && !device->upload_texture(*texture, pixels, size)) {
        return nullptr;
    }
    textures.push_back(std::move(texture));
    return textures.back().get();
}

rhi::Texture* GameRenderer::Impl::solid(rhi::TextureFormat format, std::array<u8, 4> rgba,
                                        const char* name) {
    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = format;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = name;
    return add_texture(desc, rgba.data(), rgba.size());
}







void GameRenderer::Impl::subscribe_cooked_unmount() {
    if (lifecycle_subscription != 0 || !cooked_unmount_notify_enabled()) {
        return;
    }
    // A renderer initialized after content->open() still needs the current
    // generation; the gate's last broadcast is the authoritative view.
    cooked_mounted = cooked_unmount_notify_mounted();
    mounted_generation = cooked_unmount_notify_generation();
    std::weak_ptr<bool> alive = lifecycle_alive;
    Impl* self = this;
    lifecycle_subscription = add_cooked_lifecycle_observer(
        [alive, self](const CookedLifecycleEvent& event) {
            if (!alive.expired()) {
                self->on_cooked_lifecycle(event);
            }
        });
}

void GameRenderer::Impl::unsubscribe_cooked_unmount() noexcept {
    if (lifecycle_subscription == 0) {
        return;
    }
    remove_cooked_lifecycle_observer(lifecycle_subscription);
    lifecycle_subscription = 0;
}

void GameRenderer::queue_cooked_plan(std::shared_ptr<const CookedScenePlan> plan) {
    // Gate OFF: the v1 path is byte-identical (no subscription, no checks).
    // Gate ON with a live subscription: a generation that was never mounted (or
    // has since unmounted) must never reach render() and apply its draws.
    if (cooked_unmount_notify_enabled() && impl_->lifecycle_subscription != 0 && plan != nullptr) {
        if (!impl_->cooked_mounted || plan->generation != impl_->mounted_generation) {
            note_cooked_stale_plan();
            return;
        }
    }
    impl_->pending_cooked = std::move(plan);
}

void GameRenderer::set_profiler(renderer::Profiler* profiler) {
    impl_->profiler = profiler;
    if (impl_->graph != nullptr) {
        impl_->graph->set_profiler(profiler);
    }
}

void GameRenderer::set_shadow_distance(f32 distance_m) {
    impl_->shadow_settings.max_distance = std::max(1.0f, distance_m);
}

void GameRenderer::clear_cooked_plan() {
    impl_->pending_cooked.reset();
}

u32 GameRenderer::draw_calls() const noexcept {
    return impl_->draw_calls;
}
u32 GameRenderer::live_passes() const noexcept {
    return impl_->graph != nullptr ? impl_->graph->live_pass_count() : 0;
}
u32 GameRenderer::draw_item_count() const noexcept {
    return static_cast<u32>(impl_->items.size());
}
u32 GameRenderer::cooked_draw_count() const noexcept {
    return impl_->cooked_draws;
}
u64 GameRenderer::cooked_generation() const noexcept {
    return impl_->cooked_generation;
}
usize GameRenderer::pending_retirements() const noexcept {
    return impl_->uploader != nullptr ? impl_->uploader->pending_retirements() : 0;
}

u32 GameRenderer::mosaic_draw_count() const noexcept {
    return impl_->mosaic_draw_calls;
}

u32 GameRenderer::mosaic_instance_count() const noexcept {
    return impl_->mosaic_instance_count;
}

u32 GameRenderer::mosaic_bucket_count() const noexcept {
    return static_cast<u32>(impl_->mosaic_buckets.size());
}

u32 GameRenderer::mosaic_shadow_caster_count() const noexcept {
    return impl_->mosaic_shadow_casters;
}

} // namespace whale::game


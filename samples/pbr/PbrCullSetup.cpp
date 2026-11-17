#include "PbrCullSetup.h"

#include "PbrSampleUtils.h"
#include "whale/core/Log.h"
#include "whale/math/ShadowCascade.h"

namespace pbr_cull {

using namespace whale;
using pbr_sample::DrawItem;

void CullSetup::build(rhi::Device& device, const std::filesystem::path& shader_dir, bool enabled,
                      const rhi::DescriptorSetLayout* material_layout,
                      const std::vector<whale::pbr_sample::SceneCullArenaSource>& sources,
                      std::vector<whale::pbr_sample::DrawItem>& items) {
    if (!enabled) {
        return;
    }
    if (material_layout == nullptr) {
        WHALE_LOG_WARN("scene-cull", "the material table needs the bindless path; keeping per-item draws");
        return;
    }
    spirv = whale::pbr_sample::read_binary_file(shader_dir / "scene_cull.comp.spv");
    if (spirv.empty()) {
        WHALE_LOG_WARN("scene-cull", "scene_cull.comp.spv is missing; keeping per-item draws");
        return;
    }
    if (!scene_cull.build(device, spirv, sources, items, *material_layout,
                          items.empty() ? nullptr : items.front().material)) {
        WHALE_LOG_WARN("scene-cull", "no batch was possible; keeping per-item draws");
        return;
    }

    // The sun shadow pass draws its casters through the same arena and model tables. The items are identical
    // to the opaque batch; only the view-projection differs, and the cut is frustum-only (no Hi-Z: a depth
    // pyramid describes the camera, not a cascade).
    shadow_cullers.resize(scene_cull.groups().size() * kMaxShadowCascades);
    shadow_batch_ready = true;
    const std::span<const pbr_sample::SceneCullGroup> groups = scene_cull.groups();
    for (usize group = 0; group < groups.size() && shadow_batch_ready; ++group) {
        const whale::pbr_sample::SceneCullGroup& source = scene_cull.groups()[group];
        if (source.culler == nullptr || source.cull_items.empty()) {
            shadow_batch_ready = false;
            break;
        }
        for (u32 cascade = 0; cascade < kMaxShadowCascades; ++cascade) {
            renderer::cull::SceneCullDesc desc;
            desc.compute_spirv = spirv;
            desc.max_items = static_cast<u32>(scene_cull.item_count());
            desc.max_viewport_width = 4096u;
            desc.max_viewport_height = 4096u;
            desc.frame_slots = device.frames_in_flight();
            desc.models_as_vertex = true;
            auto culler = std::make_unique<renderer::cull::SceneCuller>(device, desc);
            // Only casters: the opaque batch also holds items with cast_shadow off (the ground plane in the
            // courtyard), and an indirect draw cannot skip them per instance.
            std::vector<renderer::cull::SceneCullItem> caster_items;
            caster_items.reserve(source.cull_items.size());
            for (const renderer::cull::SceneCullItem& cull_item : source.cull_items) {
                if (cull_item.id < items.size() && items[cull_item.id].cast_shadow) {
                    caster_items.push_back(cull_item);
                }
            }
            if (caster_items.empty() || !culler->valid() || !culler->set_items(caster_items)) {
                WHALE_LOG_WARN("scene-cull", "shadow culler failed for permutation {}{}; the cascades keep "
                                           "per-item casts",
                             source.shader_key, source.double_sided ? " (double sided)" : "");
                shadow_batch_ready = false;
                break;
            }
            shadow_cullers[group * kMaxShadowCascades + cascade] = std::move(culler);
        }
    }
    if (!shadow_batch_ready) {
        shadow_cullers.clear();
    }
}

} // namespace pbr_cull

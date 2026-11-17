#pragma once

// The sample's GPU-driven path setup, out of `main.cpp`.
//
// Two things the frame needs before it can draw opaques: the arena batch built from the final draw list
// (`--scene-cull`), and the extra culler per (batch, cascade) that lets the sun shadow pass draw its casters
// through the same arena and model tables.
//
// Both are opt-in and both degrade the same way: a failure leaves `active()` false (or `shadow_batch_ready`
// false) and those draws keep the per-item path. The failure is logged where it happens, so a scene that lost
// the batch says so instead of silently getting slower.

#include "PbrSceneCull.h"
#include "PbrSceneTypes.h"

#include "cull/SceneCuller.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>
#include <vector>

namespace pbr_cull {

struct CullSetup {
    // scene_cull.comp.spv. Kept because the shadow cullers are built from the same module.
    std::vector<whale::u8> spirv;
    whale::pbr_sample::SceneCullSetup scene_cull;
    // One culler per (group, cascade), indexed `group * kMaxShadowCascades + cascade`. Cleared as a whole
    // when any group fails: a partially populated grid would draw some cascades through the arena and cast
    // the rest per-item, which is exactly the kind of half-state that is invisible in a screenshot.
    std::vector<std::unique_ptr<whale::renderer::cull::SceneCuller>> shadow_cullers;
    bool shadow_batch_ready = false;

    // `enabled` is the flag, not `active()`: the caller decides whether to pay for the arena copy. `items` is
    // the final draw list and is read, not modified; the culler keeps its own copy of what it needs.
    void build(whale::rhi::Device& device, const std::filesystem::path& shader_dir, bool enabled,
               const whale::rhi::DescriptorSetLayout* material_layout,
               const std::vector<whale::pbr_sample::SceneCullArenaSource>& sources,
               std::vector<whale::pbr_sample::DrawItem>& items);
};

} // namespace pbr_cull

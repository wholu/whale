// Lux many-light lane: clustered forward light assignment plus the stochastic deferred extension.
//
// Off by default. The lane owns the per-frame-slot cluster cullers (the R2 culler has one staging
// slot, so it cannot be shared between frames in flight), the light-function atlas, and the
// instanced demo orbs the sample draws so the cluster counts have something to cull.
#pragma once

#include "PbrOptions.h"
#include "PbrSceneTypes.h"
#include "cluster/ClusterCuller.h"
#include "lux/Lux.h"
#include "lux/LocalShadowAtlas.h"
#include "lux/LuxEmissiveProxies.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/GlintLocalLights.h"
#include "whale/renderer/LightFunction.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/Resources.h"

#include <array>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace whale::pbr_sample {

// Why three outcomes instead of a bool: a missing shader is a broken install and must fail the
// run, while an unsupported device only drops to the plain deferred path.
enum class LuxCreateResult {
    Ok,
    Unavailable,
    Failed,
};

struct LuxCreateInputs {
    const Options& options;
    // The camera UBO of every frame slot, in slot order. The orb descriptor set binds the slot's
    // buffer once at setup, so the sample may not grow the array afterwards.
    std::span<const rhi::Buffer* const> camera_buffers;
    u64 camera_uniform_bytes = 0;
};

// One deterministic demo emitter before the per-frame animation is applied.
struct LuxLightSeed {
    Vec3 base;
    Vec3 color;
    Vec3 direction;
    f32 phase = 0.0f;
    f32 radius = 0.0f;
    f32 intensity = 0.0f;
    f32 range = 0.0f;
    u32 type = 0;
    u32 light_function = 0; // 1-based atlas slot, 0 disables
};

// The demo light field: 1,024 animated point/spot lights around the courtyard plus the two static
// key lights, and the orb instances the instanced draw reads from the same data. Kept apart from
// LuxLane because the field is pure data - it never touches a pass, a descriptor set or the device.
class LuxLightField {
public:
    // Seeds the field from the CLI. `lights_per_pixel` only feeds the setup log.
    void seed(const Options& options, u32 lights_per_pixel, u32 draw_item_count);

    // Animates every light for this frame and rebuilds the orb instances.
    void update(f32 time);

    // Fills `view_lights` (view-space cluster lights, in the culler's canonical order) and uploads
    // this slot's light-function records. `shadow_handles` is indexed by light index and carries the
    // packed local-shadow handle (0 = unshadowed).
    void rebuild_view_lights(const Mat4& view, std::span<const u32> shadow_handles,
                             rhi::Buffer* light_function_records, u32 slot,
                             std::span<const DrawItem> draw_items,
                             const std::unordered_map<const renderer::Material*, Vec3>& emissive,
                             const Vec3& camera_position);

    // World-space local lights for Glint's radiosity solve. The caller owns the packed upload so
    // the surface cache keeps its own capacity and truncation rules.
    void pack_glint_lights(bool glint_local_lights, std::vector<renderer::GlintWorldLight>& out) const;

    std::vector<renderer::lux::Light> lights;
    std::vector<renderer::cluster::ClusterLight> view_lights;
    std::vector<OrbInstance> orbs;
    // Emissive patches rebuilt with the light list. A member so the allocation is reused instead of
    // growing every frame.
    std::vector<renderer::lux::EmissivePatch> patches;
    renderer::lux::EmissiveProxyConfig emissive_config{};
    // Upper bound on the emissive proxy lights a frame can add; the cluster culler's capacity has to
    // cover it, otherwise record() rejects the whole frame.
    u32 emissive_proxy_budget = 0;
    // One-shot diagnostics so a capture can see the proxy path being taken.
    bool proxies_reported = false;

private:
    std::vector<LuxLightSeed> light_seeds_;
};

// The slot buffers the local-shadow records are uploaded into. Null when the slot has no Lux
// shadow buffers, which only happens when `--lux-shadows` was downgraded at setup.
struct LuxShadowFrameBuffers {
    rhi::Buffer* uniforms = nullptr;
    rhi::Buffer* pages = nullptr;
    rhi::Buffer* lights = nullptr;
};

// Picks this frame's shadowed light set and keeps the leased atlas pages alive across frames.
// Split from LuxLane because the atlas needs the Umbra configuration (which owns the pool sizes)
// and runs before the lighting pass, not as part of it.
class LuxShadowScheduler {
public:
    // Borrows both: the configuration and the atlas outlive the scheduler for the whole run.
    LuxShadowScheduler(const renderer::lux::LocalShadowConfig& config,
                       renderer::lux::LocalShadowAtlas& atlas);

    LuxShadowScheduler(const LuxShadowScheduler&) = delete;
    LuxShadowScheduler& operator=(const LuxShadowScheduler&) = delete;
    LuxShadowScheduler(LuxShadowScheduler&&) = delete;
    LuxShadowScheduler& operator=(LuxShadowScheduler&&) = delete;

    // Allocates this slot's record buffers. Called once per frame slot during setup; the buffers
    // live as long as the scheduler, so the sample never has to tear them down by hand.
    [[nodiscard]] bool create_slot_buffers(rhi::Device& device, u32 slot);

    // The slot's buffers as raw pointers, for the pass that binds them. Null when the slot was
    // never created, which only happens when local shadows are off.
    [[nodiscard]] LuxShadowFrameBuffers buffers(u32 slot) const;

    // Releases the slot buffers. Must run before device.destroy(), because the scheduler is declared
    // before the device and would otherwise outlive it.
    void destroy();

    // Chooses the shadowed lights for `frame_index` (the two static key lights first, then by
    // intensity/range weighted distance), leases their pages and uploads the per-slot records.
    // `shadow_handles` is always resized to `lights.size()`, so the caller can rebuild the view
    // lights even when local shadows are off.
    void update(std::span<const renderer::lux::Light> lights, const Vec3& eye, bool shadows_active,
                bool shadow_debug, u32 slot, u64 frame_index);

    // Indexed by light index; the value is the packed record handle, 0 = unshadowed.
    std::vector<u32> shadow_handles;
    // The overlay geometry the shadow pass draws this frame.
    renderer::lux::LocalShadowPlan plan;

private:
    struct SlotBuffers {
        std::unique_ptr<rhi::Buffer> uniforms;
        std::unique_ptr<rhi::Buffer> pages;
        std::unique_ptr<rhi::Buffer> lights;
    };

    const renderer::lux::LocalShadowConfig& config_;
    renderer::lux::LocalShadowAtlas& atlas_;
    std::array<SlotBuffers, kMaxFramesInFlight> slot_buffers_{};
    u64 reported_frame_ = 0;
};

class LuxLane {
public:
    LuxLane(rhi::Device& device, const AssetPaths& paths);
    ~LuxLane();

    LuxLane(const LuxLane&) = delete;
    LuxLane& operator=(const LuxLane&) = delete;
    LuxLane(LuxLane&&) = delete;
    LuxLane& operator=(LuxLane&&) = delete;

    [[nodiscard]] LuxCreateResult create(const LuxCreateInputs& inputs);

    // Creates or recreates the per-slot cullers when the viewport or the camera planes change.
    // `max_lights` includes the caller's emissive proxy budget so a stress capture does not
    // silently fall back to the plain deferred path. `cluster_projection` is the frame camera's
    // projection for this viewport; the cluster AABBs are built in that space.
    // Releases the GPU objects the lane owns. The order matters: the orb sets reference the atlas
    // texture and the orb buffers, so the sets go first and the device is still alive.
    void destroy();

    [[nodiscard]] bool ensure_runtime(u32 width, u32 height, f32 near_plane, f32 far_plane,
                                      const Mat4& cluster_projection, u32 max_lights);

    bool ready = false;
    renderer::lux::LuxPass pass;
    renderer::cluster::ClusterGridDesc grid;
    renderer::cluster::SliceMapping mapping;
    std::vector<renderer::cluster::ClusterAabb> aabbs;
    std::array<std::unique_ptr<renderer::cluster::ClusterCuller>, kMaxFramesInFlight> cullers;
    std::array<bool, kMaxFramesInFlight> history_valid{};
    std::unique_ptr<rhi::Pipeline> orb_pipeline;
    std::array<std::unique_ptr<rhi::Buffer>, kMaxFramesInFlight> orb_buffers;
    std::array<std::unique_ptr<rhi::Buffer>, kMaxFramesInFlight> orb_staging;
    std::array<std::unique_ptr<rhi::DescriptorSet>, kMaxFramesInFlight> orb_sets;
    u32 orb_capacity = 0;
    renderer::light_function::Atlas light_function_atlas;
    std::unique_ptr<rhi::Texture> light_function_atlas_texture;

private:
    rhi::Device& device_;
    const AssetPaths& paths_;
    std::unique_ptr<rhi::DescriptorSetLayout> orb_layout_;
};

} // namespace whale::pbr_sample

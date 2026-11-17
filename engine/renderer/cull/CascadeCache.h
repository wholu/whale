#pragma once

// Re-render decisions for cached cascaded shadow maps (lane E3).
//
// A cascade only has to be drawn again when what it contains changed. Four things can change it:
//
//   * the light moved (a sun tilted by a fraction of a degree is a different shadow),
//   * the camera moved far enough that the snapped cascade centre shifted by at least half a texel
//     (below that the fit is identical, which is exactly why the centre is snapped),
//   * the camera's field of view moved, because the cascade's needed footprint radius follows it
//     (a zoom, a skydive, a vehicle): a capture made at a wide FOV passes the containment test
//     long after its content stopped matching,
//   * the set of casters changed (something was added, removed or moved).
//
// The cache holds that decision per cascade, so the shadow pass can skip a cascade and keep last
// frame's contents. It is device-free: the caller passes the state it already has (snapped centre,
// direction, footprint radius, caster version) and gets back a verdict plus the reason.
//
// Off by contract: `enabled == false` makes every query return "render", so a renderer that never
// opts in behaves exactly as before. The footprint test is guarded by a non-zero frozen radius, so
// a caller that never fills `CascadeCacheState::footprint_radius` keeps the previous verdict too.

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <array>

namespace whale::renderer::cull {

inline constexpr u32 kCascadeCacheMaxCascades = 8;

// Why a cascade is being re-rendered. Reported so a profiler/hud can say whether the cache is paying
// off, and so a test can pin the trigger that fired.
enum class CascadeInvalidation : u32 {
    None = 0,
    Disabled,
    FirstFrame,
    LightMoved,
    CameraMoved,
    CastersChanged,
    ResolutionChanged,
    Explicit,
    // Appended so every existing reason code keeps its value.
    FootprintChanged,
};

struct CascadeCacheConfig {
    bool enabled = false;
    // Direction change, in radians, that forces a re-render. The default is a twentieth of a degree:
    // below that the shadow offset is under a texel at any sane cascade resolution.
    f32 light_angle_threshold = 0.00087f;
    // Camera/cascade movement that forces a re-render, expressed in texels.
    f32 texel_threshold = 0.5f;
    // How far the needed footprint radius may drift from the frozen one, as a fraction of the frozen
    // radius, before the cascade is redrawn. The radius follows the camera's field of view (a zoom, a
    // skydive, a vehicle), so this is the test that catches a field-of-view change: 0 redraws on any
    // drift at all. The default is 5%, the value the source uses.
    f32 footprint_tolerance = 0.05f;
};

struct CascadeCacheState {
    Vec3 center{};
    Vec3 light_direction{0.0f, -1.0f, 0.0f};
    f32 texel_world_size = 0.0f;
    // The cascade's needed world-space footprint radius this frame. It follows the camera's field of
    // view, so it is the only state field that changes when the FOV changes and nothing else does.
    // Zero means "the caller does not track a footprint", and the footprint test never fires.
    f32 footprint_radius = 0.0f;
    // Bumped by the caller whenever the caster set changes (an object added, removed or moved, or a
    // material toggled between casting and not casting).
    u64 caster_version = 0u;
    u32 resolution = 0u;
};

struct CascadeCacheDecision {
    bool render = true;
    CascadeInvalidation reason = CascadeInvalidation::FirstFrame;
    // Distance from the cached centre, in texels, after the calling frame's snap.
    f32 texel_delta = 0.0f;
};

class CascadeCache {
public:
    explicit CascadeCache(const CascadeCacheConfig& config = {});

    void set_config(const CascadeCacheConfig& config);
    [[nodiscard]] const CascadeCacheConfig& config() const { return config_; }

    // Starts a new frame. Clears the per-frame counters but keeps the cached state.
    void begin_frame();

    // Verdict for one cascade this frame. A `render` verdict stores the new state; a reused verdict
    // keeps the old one so the comparison next frame is still against what is actually in the map.
    CascadeCacheDecision evaluate(u32 cascade_index, const CascadeCacheState& state);

    // Forces the cascade (or all of them, with kCascadeCacheMaxCascades) to re-render next evaluation.
    void invalidate(u32 cascade_index = kCascadeCacheMaxCascades);

    // Drops all cached state, e.g. after a resolution change or a shadow-map reallocation.
    void reset();

    [[nodiscard]] u32 cached_count() const { return cached_count_; }
    [[nodiscard]] u32 rendered_last_frame() const { return rendered_last_frame_; }
    [[nodiscard]] u32 reused_last_frame() const { return reused_last_frame_; }
    [[nodiscard]] bool has_entry(u32 cascade_index) const;

private:
    struct Entry {
        CascadeCacheState state{};
        bool valid = false;
        bool forced = false;
    };

    CascadeCacheConfig config_{};
    std::array<Entry, kCascadeCacheMaxCascades> entries_{};
    u32 cached_count_ = 0u;
    u32 rendered_last_frame_ = 0u;
    u32 reused_last_frame_ = 0u;
};

} // namespace whale::renderer::cull

#include "cull/CascadeCache.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer::cull {
namespace {

// Angle between two directions, robust against tiny denormal differences. A zero-length direction is
// treated as "moved", because a direction that degenerate cannot be trusted to describe the light.
[[nodiscard]] f32 angle_between(const Vec3& a, const Vec3& b) {
    const f32 length_a = std::sqrt(whale::length_squared(a));
    const f32 length_b = std::sqrt(whale::length_squared(b));
    if (!(length_a > 1.0e-6f) || !(length_b > 1.0e-6f)) {
        return 3.14159265f;
    }
    const f32 dot = (a.x * b.x + a.y * b.y + a.z * b.z) / (length_a * length_b);
    return std::acos(std::clamp(dot, -1.0f, 1.0f));
}

} // namespace

CascadeCache::CascadeCache(const CascadeCacheConfig& config) : config_(config) {}

void CascadeCache::set_config(const CascadeCacheConfig& config) {
    config_ = config;
    config_.light_angle_threshold = std::max(config_.light_angle_threshold, 0.0f);
    config_.texel_threshold = std::max(config_.texel_threshold, 0.0f);
    config_.footprint_tolerance = std::max(config_.footprint_tolerance, 0.0f);
}

void CascadeCache::begin_frame() {
    rendered_last_frame_ = 0u;
    reused_last_frame_ = 0u;
}

void CascadeCache::reset() {
    for (Entry& entry : entries_) {
        entry = Entry{};
    }
    cached_count_ = 0u;
    rendered_last_frame_ = 0u;
    reused_last_frame_ = 0u;
}

bool CascadeCache::has_entry(u32 cascade_index) const {
    return cascade_index < kCascadeCacheMaxCascades && entries_[cascade_index].valid;
}

void CascadeCache::invalidate(u32 cascade_index) {
    if (cascade_index >= kCascadeCacheMaxCascades) {
        for (Entry& entry : entries_) {
            if (entry.valid) {
                entry.forced = true;
            }
        }
        return;
    }
    entries_[cascade_index].forced = true;
}

CascadeCacheDecision CascadeCache::evaluate(u32 cascade_index, const CascadeCacheState& state) {
    CascadeCacheDecision decision;
    if (!config_.enabled) {
        decision.render = true;
        decision.reason = CascadeInvalidation::Disabled;
        ++rendered_last_frame_;
        return decision;
    }
    if (cascade_index >= kCascadeCacheMaxCascades) {
        decision.render = true;
        decision.reason = CascadeInvalidation::Explicit;
        ++rendered_last_frame_;
        return decision;
    }
    Entry& entry = entries_[cascade_index];
    if (!entry.valid) {
        decision.render = true;
        decision.reason = CascadeInvalidation::FirstFrame;
    } else if (entry.forced) {
        decision.render = true;
        decision.reason = CascadeInvalidation::Explicit;
    } else if (state.resolution != entry.state.resolution) {
        // A different map resolution cannot reuse the contents: the texel grid changed.
        decision.render = true;
        decision.reason = CascadeInvalidation::ResolutionChanged;
    } else if (state.caster_version != entry.state.caster_version) {
        decision.render = true;
        decision.reason = CascadeInvalidation::CastersChanged;
    } else {
        const f32 angle = angle_between(state.light_direction, entry.state.light_direction);
        if (angle > config_.light_angle_threshold) {
            decision.render = true;
            decision.reason = CascadeInvalidation::LightMoved;
        } else if (entry.state.footprint_radius > 0.0f &&
                   std::abs(state.footprint_radius - entry.state.footprint_radius) >
                       entry.state.footprint_radius * config_.footprint_tolerance) {
            // The needed footprint radius follows the camera's field of view (a zoom, a skydive, a
            // vehicle). A capture made at one FOV stays "contained" by the frozen one long after its
            // content stopped matching, so the radius drift is its own test rather than something the
            // camera-motion test below can see: a pure FOV change moves neither the centre nor the
            // light. The non-zero frozen guard keeps a caller that never tracks a footprint on the
            // previous verdict.
            decision.render = true;
            decision.reason = CascadeInvalidation::FootprintChanged;
        } else {
            // Camera motion only matters in texels: the cascade centre is snapped to the texel grid, so
            // a sub-half-texel shift produces the identical fit and the map stays valid.
            const Vec3 delta{state.center.x - entry.state.center.x, state.center.y - entry.state.center.y,
                             state.center.z - entry.state.center.z};
            const f32 texel = std::max(state.texel_world_size, 1.0e-6f);
            decision.texel_delta = std::sqrt(whale::length_squared(delta)) / texel;
            if (decision.texel_delta > config_.texel_threshold) {
                decision.render = true;
                decision.reason = CascadeInvalidation::CameraMoved;
            } else {
                decision.render = false;
                decision.reason = CascadeInvalidation::None;
            }
        }
    }

    if (decision.render) {
        entry.state = state;
        entry.valid = true;
        entry.forced = false;
        ++rendered_last_frame_;
    } else {
        ++reused_last_frame_;
    }
    u32 cached = 0u;
    for (const Entry& candidate : entries_) {
        cached += candidate.valid ? 1u : 0u;
    }
    cached_count_ = cached;
    return decision;
}

} // namespace whale::renderer::cull

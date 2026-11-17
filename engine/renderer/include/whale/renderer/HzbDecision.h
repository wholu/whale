#pragma once

// Opt-in CPU decision helper for the HZB (hierarchical-Z buffer) path.
//

// mobile HZB build an explicit decision: a feature asks for the pyramid, and only then is this
// frame's depth kept for it. No the reference code or identifiers are copied; the shapes below are Whale's
// value types and free functions, deliberately kept device-free and deterministic.
//
// This header is *inert by default*. The process-wide state starts disabled, and every host
// (SceneCuller, StrataHzbPass, ScreenSpaceSsr and the RenderPhases seam) keeps its current behaviour
// until a caller installs a decision and enables the opt-in. The three requester bits are the full set:
// adding a fourth consumer must extend this enum rather than OR an unnamed magic number somewhere.

#include "whale/core/Config.h"

#include <span>

namespace whale::renderer {

// Bitmask of features that need an HZB this frame. A view may ask for several.
enum class HzbRequester : u32 {
    None = 0u,
    AmbientOcclusion = 1u << 0,
    InstanceOcclusionCulling = 1u << 1,
    ScreenSpaceReflections = 1u << 2,
};

[[nodiscard]] constexpr HzbRequester operator|(HzbRequester a, HzbRequester b) noexcept {
    return static_cast<HzbRequester>(static_cast<u32>(a) | static_cast<u32>(b));
}
[[nodiscard]] constexpr HzbRequester operator&(HzbRequester a, HzbRequester b) noexcept {
    return static_cast<HzbRequester>(static_cast<u32>(a) & static_cast<u32>(b));
}
constexpr HzbRequester& operator|=(HzbRequester& a, HzbRequester b) noexcept {
    a = a | b;
    return a;
}

// The collected decision is a value: no device, no frame graph, no hidden global inside it.
struct HzbDecision {
    HzbRequester requesters = HzbRequester::None;

 // True when at least one feature asked for the pyramid.
    [[nodiscard]] bool ShouldRenderHZB() const noexcept { return requesters != HzbRequester::None; }

 // Derived from the very same predicate, by construction: if nobody renders an HZB, nobody needs
 // this frame's depth retained for one. The two accessors can never disagree.
    [[nodiscard]] bool RequiresStoredDepth() const noexcept { return ShouldRenderHZB(); }
};

[[nodiscard]] constexpr bool has_requester(HzbDecision decision, HzbRequester bit) noexcept {
    return (decision.requesters & bit) != HzbRequester::None;
}

// Number of *distinct* requester bits, at most three no matter how many views were collected.
[[nodiscard]] constexpr u32 hzb_requester_count(HzbDecision decision) noexcept {
    u32 mask = static_cast<u32>(decision.requesters);
    u32 count = 0u;
    while (mask != 0u) {
        mask &= mask - 1u;
        ++count;
    }
    return count;
}

// One view's requests. Each is a bool, so a feature contributes at most one bit per view; ORing
// across views deduplicates the result regardless of how many views ask for the same feature.
struct HzbViewRequesters {
    bool ambient_occlusion = false;
    bool instance_occlusion_culling = false;
    bool screen_space_reflections = false;
};

// Collects the requester bits from N views. `final_scene_color_output_enabled` is the output gate:
// a depth-prepass-only frame produces no colour for any HZB consumer to sample, so it yields an
// empty decision even when every view asked for every feature.
[[nodiscard]] inline HzbDecision collect_hzb_decision(std::span<const HzbViewRequesters> views,
                                                      bool final_scene_color_output_enabled) {
    if (!final_scene_color_output_enabled) {
        return {};
    }
    HzbDecision decision;
    for (const HzbViewRequesters& view : views) {
        if (view.ambient_occlusion) {
            decision.requesters |= HzbRequester::AmbientOcclusion;
        }
        if (view.instance_occlusion_culling) {
            decision.requesters |= HzbRequester::InstanceOcclusionCulling;
        }
        if (view.screen_space_reflections) {
            decision.requesters |= HzbRequester::ScreenSpaceReflections;
        }
    }
    return decision;
}

// Process-wide opt-in state. Function-local statics in inline functions give exactly one shared
// value per program (the same pattern the test registry uses), including when the renderer is a
// static library linked into several executables.
namespace hzb_detail {

inline bool& decision_enabled_slot() noexcept {
    static bool value = false;
    return value;
}
inline HzbDecision& decision_slot() noexcept {
    static HzbDecision value;
    return value;
}

} // namespace hzb_detail

// Installs / reads the process-wide decision. Installing a decision alone does not change any
// host: the opt-in must be enabled as well.
inline void set_hzb_decision(HzbDecision decision) noexcept { hzb_detail::decision_slot() = decision; }
[[nodiscard]] inline HzbDecision current_hzb_decision() noexcept { return hzb_detail::decision_slot(); }
inline void set_hzb_decision_enabled(bool enabled) noexcept { hzb_detail::decision_enabled_slot() = enabled; }
[[nodiscard]] inline bool hzb_decision_enabled() noexcept { return hzb_detail::decision_enabled_slot(); }

// The single source of truth the hosts consult. With the opt-in off every host stays byte-identical
// to its old path; with it on, one decision drives build, stored depth, cull use and SSR use.
[[nodiscard]] inline bool hzb_stored_depth_required() noexcept {
    return hzb_decision_enabled() && current_hzb_decision().RequiresStoredDepth();
}
[[nodiscard]] inline bool hzb_use_allowed() noexcept {
    return !hzb_decision_enabled() || hzb_stored_depth_required();
}

// Test/scope guard: enables the opt-in with `decision` for its lifetime and restores both the
// previous decision and the previous enabled flag on destruction (so nested guards work).
class ScopedHzbDecision {
public:
    explicit ScopedHzbDecision(HzbDecision decision) noexcept
        : previous_enabled_(hzb_decision_enabled()), previous_decision_(current_hzb_decision()) {
        set_hzb_decision(decision);
        set_hzb_decision_enabled(true);
    }
    ~ScopedHzbDecision() {
        set_hzb_decision(previous_decision_);
        set_hzb_decision_enabled(previous_enabled_);
    }
    ScopedHzbDecision(const ScopedHzbDecision&) = delete;
    ScopedHzbDecision& operator=(const ScopedHzbDecision&) = delete;

private:
    bool previous_enabled_;
    HzbDecision previous_decision_;
};

} // namespace whale::renderer

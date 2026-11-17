#pragma once

// Render phases (long-horizon milestone 0).
//
// The frame's pass list is currently appended in whatever order the builder reaches it, which means the order is
// a property of a 9 500-line function rather than of the renderer. This header makes the order a *declared*
// property: every pass group names a phase, phases have a fixed sequence, and the frame-graph builder appends
// groups through `RenderPhasePlan` so the sequence is checked instead of remembered.
//
// The phases are named after what they consume, not after the technique that produces it, because the technique
// changes (a new shadow method, a different upscaler) and the dependency does not:
//
//   DepthPrep    depth for anything that occludes: sun cascades, local shadow pages, HZB input
//   Visibility   cull results and occlusion: dispatch, HZB build, skin resolve, page repair
//   Geometry     opaque and masked colour, forward or deferred, batched or per item
//   Lighting     direct and indirect light application: cluster, lux, glint bounces, shadows resolve
//   Effects      screen-space work that reads colour and depth: SSR, SSAO, volumetrics, cloud composite
//   Composite    tonemap, HUD, present
//
// A group can be added twice (per-view, per-cascade); `RenderPhasePlan` keeps the last phase reached and refuses
// a group whose phase is earlier, so a pass inserted in the wrong place fails where it is inserted.

#include "whale/core/Config.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::renderer {

enum class RenderPhase : u8 {
    DepthPrep = 0,
    // Culling is not a post-process: it produces the draw arguments geometry consumes, so it precedes it.
    Visibility = 1,
    Geometry = 2,
    Lighting = 3,
    Effects = 4,
    Composite = 5,
};

inline constexpr u32 kRenderPhaseCount = 6;

[[nodiscard]] std::string_view render_phase_name(RenderPhase phase);

struct RenderPhaseGroup {
    std::string name;
    RenderPhase phase = RenderPhase::Geometry;
    // Index of the group in the order it was accepted, so a log or an editor view can present the real sequence.
    u32 order = 0;
};

class RenderPhasePlan {
public:
    // Records a group. Returns false for an empty name or a group declared earlier than the previous one, which
    // is the only ordering rule: phases never go backwards. A repeated phase is legal (several groups per phase).
    [[nodiscard]] bool add(std::string name, RenderPhase phase);

    [[nodiscard]] const std::vector<RenderPhaseGroup>& groups() const { return groups_; }
    [[nodiscard]] u32 count(RenderPhase phase) const;
    [[nodiscard]] std::size_t size() const { return groups_.size(); }
    void clear();

    // True when every group's phase is >= the one before it. Always true for a plan built through `add()`; it
    // exists so a caller that assembles groups another way can assert it before a frame is recorded.
    [[nodiscard]] bool ordered() const;

private:
    std::vector<RenderPhaseGroup> groups_;
};

// Phase a pass belongs to, decided by its name prefix. The prefixes are the ones the frame actually uses
// (`shadow.`, `umbra.`, `lux.shadow`, `strata.`, `scene.cull`, `gbuffer`, `pbr.`, `deferred.`, `tonemap`, ...).
// Unknown names land in `Geometry`, which is the conservative answer: geometry never gets to run early, so a
// misclassified pass fails visibly instead of silently reading an unwritten target.
[[nodiscard]] RenderPhase render_phase_for_pass(std::string_view pass_name);

// Opt-in seam for HZB pass classification (default off). A phase-plan builder can consult this
// before registering the HZB build / repair passes: with an installed empty decision those passes
// are not needed. With the opt-in off this is always true, so `render_phase_for_pass()` and the
// plan built from it are exactly as before.
[[nodiscard]] bool hzb_pass_permitted(std::string_view pass_name);

// Builds a plan from the names a frame actually declared, then reports whether the resulting sequence is in
// phase order. This is how a caller verifies the real frame instead of a hand-written list that can drift.
[[nodiscard]] RenderPhasePlan render_phase_plan_for(std::span<const std::string> pass_names);

} // namespace whale::renderer

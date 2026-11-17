#include "whale/renderer/RenderPhases.h"
#include "whale/renderer/HzbDecision.h"

namespace whale::renderer {

std::string_view render_phase_name(RenderPhase phase) {
    switch (phase) {
    case RenderPhase::DepthPrep:
        return "depth-prep";
    case RenderPhase::Visibility:
        return "visibility";
    case RenderPhase::Geometry:
        return "geometry";
    case RenderPhase::Lighting:
        return "lighting";
    case RenderPhase::Effects:
        return "effects";
    case RenderPhase::Composite:
        return "composite";
    }
    return "unknown";
}

bool RenderPhasePlan::add(std::string name, RenderPhase phase) {
    if (name.empty()) {
        return false;
    }
    if (!groups_.empty() && static_cast<u8>(phase) < static_cast<u8>(groups_.back().phase)) {
        // The order is the contract: a group that belongs to an earlier phase than the last one appended
        // would have to read a target that is not written yet.
        return false;
    }
    RenderPhaseGroup group;
    group.name = std::move(name);
    group.phase = phase;
    group.order = static_cast<u32>(groups_.size());
    groups_.push_back(std::move(group));
    return true;
}

u32 RenderPhasePlan::count(RenderPhase phase) const {
    u32 total = 0;
    for (const RenderPhaseGroup& group : groups_) {
        if (group.phase == phase) {
            ++total;
        }
    }
    return total;
}

void RenderPhasePlan::clear() {
    groups_.clear();
}

bool RenderPhasePlan::ordered() const {
    for (std::size_t index = 1; index < groups_.size(); ++index) {
        if (static_cast<u8>(groups_[index].phase) < static_cast<u8>(groups_[index - 1].phase)) {
            return false;
        }
    }
    return true;
}

bool ends_with(std::string_view value, std::string_view suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool starts_with(std::string_view value, std::string_view prefix) {
    return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}

RenderPhase render_phase_for_pass(std::string_view pass_name) {
    // Depth-producing work first: nothing that resolves shadows can run before the casters were drawn.
    // The bare "umbra" pass is the atlas reset, not a sub-pass: it must stay in depth prep with its pages.
    if (pass_name == "umbra" || starts_with(pass_name, "shadow.") || starts_with(pass_name, "umbra.") ||
        starts_with(pass_name, "lux.shadow") || starts_with(pass_name, "clouds.shadow") ||
        starts_with(pass_name, "clouds.sky_ao") || starts_with(pass_name, "clouds.volumetric")) {
        return RenderPhase::DepthPrep;
    }
    // Strata's software rasteriser writes colour, so it is geometry even though it shares the prefix with the
    // cull and page passes.
    if (starts_with(pass_name, "strata.sw.")) {
        return RenderPhase::Geometry;
    }
    // A light-cluster cull prepares the lighting lists and runs after geometry, unlike a geometry cull.
    if (starts_with(pass_name, "cluster.")) {
        return RenderPhase::Lighting;
    }
    // The HZB build and its repair cull read *this frame's* depth, so they are
    // registered after the opaque/GBuffer write (see the build site in
    // samples/pbr/main.cpp). They are not a pre-geometry cull despite "cull" in
    // one name, so they must be classified after Geometry like other effects.
    if (pass_name == "strata.hzb.build" || pass_name == "strata.repair.cull") {
        return RenderPhase::Effects;
    }
    // Cull, HZB, skin resolve, page repair: they produce the arguments geometry consumes.
    if (starts_with(pass_name, "strata.") || starts_with(pass_name, "scene.cull") ||
        starts_with(pass_name, "cull.") || starts_with(pass_name, "skin.") ||
        starts_with(pass_name, "hiz.") || starts_with(pass_name, "hzb.") || ends_with(pass_name, ".cull") ||
        starts_with(pass_name, "sky.view_lut")) {
        return RenderPhase::Visibility;
    }
    // Colour.
    if (starts_with(pass_name, "gbuffer") || starts_with(pass_name, "pbr.") ||
        starts_with(pass_name, "deferred.gbuffer")) {
        return RenderPhase::Geometry;
    }
    // Light application.
    if (starts_with(pass_name, "deferred.lighting") || starts_with(pass_name, "deferred.light") ||
        starts_with(pass_name, "deferred.cluster") || starts_with(pass_name, "lux.") ||
        starts_with(pass_name, "glint.") || starts_with(pass_name, "deferred.shadow")) {
        return RenderPhase::Lighting;
    }
    // Screen-space work that reads colour and depth.
    if (starts_with(pass_name, "rt.") || starts_with(pass_name, "ssao") || starts_with(pass_name, "ssr") ||
        starts_with(pass_name, "clouds.trace") || starts_with(pass_name, "clouds.composite") ||
        starts_with(pass_name, "clouds.") || starts_with(pass_name, "fog.") ||
        starts_with(pass_name, "toon.") || starts_with(pass_name, "bloom.") ||
        starts_with(pass_name, "exposure") ||
        // Temporal AA reads colour + velocity and writes colour, i.e. screen-space work.
        // Without this it fell through to Geometry and the phase plan rejected the whole TAA chain.
        starts_with(pass_name, "taa") || starts_with(pass_name, "ember.") ||
        starts_with(pass_name, "particles.") || starts_with(pass_name, "rivet.") ||
        starts_with(pass_name, "motion_blur") || starts_with(pass_name, "dof.") ||
        starts_with(pass_name, "screen.") || starts_with(pass_name, "post.grade") ||
        starts_with(pass_name, "lfv.") || starts_with(pass_name, "deferred.ss") ||
        starts_with(pass_name, "ui.composite")) {
        return RenderPhase::Effects;
    }
    // The only phase allowed to touch the swapchain.
    if (starts_with(pass_name, "post.tonemap") || starts_with(pass_name, "tonemap") ||
        starts_with(pass_name, "debug.") || starts_with(pass_name, "present") ||
        starts_with(pass_name, "ui.present") || starts_with(pass_name, "hud")) {
        return RenderPhase::Composite;
    }
    return RenderPhase::Geometry;
}

bool hzb_pass_permitted(std::string_view pass_name) {
    if (!hzb_decision_enabled()) {
        return true;
    }
    // The HZB build and its repair cull are the passes whose only reason to exist is the pyramid
    // (see their classification above). When the decision says no HZB is needed, a builder can skip
    // registering them; classification of every other pass is untouched.
    const bool hzb_pass = pass_name == "strata.hzb.build" || pass_name == "strata.repair.cull" ||
                          starts_with(pass_name, "hiz.") || starts_with(pass_name, "hzb.");
    return !hzb_pass || hzb_use_allowed();
}

RenderPhasePlan render_phase_plan_for(std::span<const std::string> pass_names) {
    RenderPhasePlan plan;
    for (const std::string& name : pass_names) {
        // `add()` refuses a group that goes backwards, so the plan's `size()` being short is itself the
        // report: a frame whose real order violates the phases comes back smaller than the frame.
        (void)plan.add(name, render_phase_for_pass(name));
    }
    return plan;
}

} // namespace whale::renderer

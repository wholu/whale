#include "test_framework.h"
#include "whale/renderer/RenderPhases.h"

using namespace whale;
using namespace whale::renderer;

TEST_CASE(render_phases_accept_groups_in_phase_order) {
    RenderPhasePlan plan;
    REQUIRE(plan.add("shadow.cascades", RenderPhase::DepthPrep));
    REQUIRE(plan.add("shadow.local", RenderPhase::DepthPrep));
    REQUIRE(plan.add("strata.cull", RenderPhase::Visibility));
    REQUIRE(plan.add("pbr.opaque", RenderPhase::Geometry));
    REQUIRE(plan.add("gbuffer", RenderPhase::Geometry));
    REQUIRE(plan.add("deferred.light", RenderPhase::Lighting));
    REQUIRE(plan.add("ssao", RenderPhase::Effects));
    REQUIRE(plan.add("tonemap", RenderPhase::Composite));

    REQUIRE(plan.size() == 8u);
    REQUIRE(plan.ordered());
    // clouds.shadow, umbra.render and shadow.cascades all produce depth.
    REQUIRE(plan.count(RenderPhase::DepthPrep) == 2u);
    REQUIRE(plan.count(RenderPhase::Geometry) == 2u);
    REQUIRE(plan.count(RenderPhase::Lighting) == 1u);
    // `order` is the accepted sequence, so a panel or a log shows the real order instead of re-deriving it.
    REQUIRE(plan.groups()[0].order == 0u);
    REQUIRE(plan.groups()[7].order == 7u);
    REQUIRE(plan.groups()[7].name == "tonemap");
}

TEST_CASE(render_phases_refuse_a_group_that_goes_backwards) {
    RenderPhasePlan plan;
    REQUIRE(plan.add("gbuffer", RenderPhase::Geometry));
    // Depth cannot follow geometry: the geometry pass would read a target nothing has written.
    REQUIRE(!plan.add("shadow.cascades", RenderPhase::DepthPrep));
    REQUIRE(plan.size() == 1u);
    // The same phase again is legal: a phase holds several groups.
    REQUIRE(plan.add("pbr.opaque", RenderPhase::Geometry));
    REQUIRE(plan.add("deferred.light", RenderPhase::Lighting));
    REQUIRE(plan.ordered());
}

TEST_CASE(render_phases_refuse_empty_names_and_clear) {
    RenderPhasePlan plan;
    REQUIRE(!plan.add("", RenderPhase::Geometry));
    REQUIRE(plan.size() == 0u);
    REQUIRE(plan.ordered());
    REQUIRE(plan.add("pbr.opaque", RenderPhase::Geometry));
    plan.clear();
    REQUIRE(plan.size() == 0u);
    REQUIRE(plan.ordered());
    // After a clear the phase gate starts over rather than remembering the old high-water mark.
    REQUIRE(plan.add("shadow.cascades", RenderPhase::DepthPrep));
}

TEST_CASE(render_phase_names_are_stable) {
    REQUIRE(render_phase_name(RenderPhase::DepthPrep) == "depth-prep");
    REQUIRE(render_phase_name(RenderPhase::Geometry) == "geometry");
    REQUIRE(render_phase_name(RenderPhase::Visibility) == "visibility");
    REQUIRE(render_phase_name(RenderPhase::Lighting) == "lighting");
    REQUIRE(render_phase_name(RenderPhase::Effects) == "effects");
    REQUIRE(render_phase_name(RenderPhase::Composite) == "composite");
    REQUIRE(kRenderPhaseCount == 6u);
}

TEST_CASE(render_phases_classify_the_frames_real_pass_names) {
    // The names the frame actually declares (taken from the builder), each with the phase it must land in. A
    // misclassification is not cosmetic: it either lets geometry run before its cull or hides an unwritten
    // target.
    struct Expected {
        std::string_view name;
        RenderPhase phase;
    };
    const std::vector<Expected> expected{
        {"shadow.cascades", RenderPhase::DepthPrep},
        {"umbra.render", RenderPhase::DepthPrep},
        {"umbra", RenderPhase::DepthPrep},
        {"lux.shadow_render", RenderPhase::DepthPrep},
        {"clouds.shadow", RenderPhase::DepthPrep},
        {"clouds.sky_ao_filter", RenderPhase::DepthPrep},
        {"strata.cull", RenderPhase::Visibility},
        {"scene.cull", RenderPhase::Visibility},
        {"skin.cache", RenderPhase::Visibility},
        {"cluster.cull", RenderPhase::Lighting},
        {"gbuffer", RenderPhase::Geometry},
        {"gbuffer.repair", RenderPhase::Geometry},
        {"pbr.opaque", RenderPhase::Geometry},
        {"pbr.opaque.repair", RenderPhase::Geometry},
        {"pbr.sky", RenderPhase::Geometry},
        {"pbr.forward_overlay", RenderPhase::Geometry},
        {"strata.sw.raster", RenderPhase::Geometry},
        {"deferred.lighting", RenderPhase::Lighting},
        {"lux.orbs", RenderPhase::Lighting},
        {"lux.orb_upload", RenderPhase::Lighting},
        {"rt.reflection", RenderPhase::Effects},
        {"clouds.trace", RenderPhase::Effects},
        {"clouds.composite", RenderPhase::Effects},
        {"fog.volume", RenderPhase::Effects},
        {"fog.composite", RenderPhase::Effects},
        {"bloom.down1", RenderPhase::Effects},
        {"taa.resolve", RenderPhase::Effects},
        {"taa.history", RenderPhase::Effects},
        {"taa.history_depth", RenderPhase::Effects},
        {"toon.outline.mask", RenderPhase::Effects},
        {"ember.copy", RenderPhase::Effects},
        {"particles.sim", RenderPhase::Effects},
        {"particles.render", RenderPhase::Effects},
        {"rivet.resolve", RenderPhase::Effects},
        {"rivet.upscale", RenderPhase::Effects},
        {"motion_blur.tile_x", RenderPhase::Effects},
        {"dof.coc", RenderPhase::Effects},
        {"screen.composite", RenderPhase::Effects},
        // HZB build and repair read this frame's depth, so they run after Geometry.
        {"strata.hzb.build", RenderPhase::Effects},
        {"strata.repair.cull", RenderPhase::Effects},
        {"post.grade", RenderPhase::Effects},
        {"lfv.splat", RenderPhase::Effects},
        {"post.tonemap", RenderPhase::Composite},
        {"debug.shadow_map", RenderPhase::Composite},
    };
    for (const Expected& entry : expected) {
        REQUIRE(render_phase_for_pass(entry.name) == entry.phase);
    }
    // An unknown name lands in geometry: conservative, because geometry never runs early.
    REQUIRE(render_phase_for_pass("something.new") == RenderPhase::Geometry);
}

TEST_CASE(render_phases_plan_from_real_frame_is_complete) {
    // A representative frame, in the order the builder declares it.
    const std::vector<std::string> frame{
        "clouds.shadow", "umbra.render",     "shadow.cascades", "strata.cull",       "scene.cull",
        "skin.cache",    "gbuffer",          "pbr.opaque",      "deferred.lighting", "strata.hzb.build",
        "fog.volume",    "clouds.composite", "bloom.down1",     "post.tonemap",
    };
    const RenderPhasePlan plan = render_phase_plan_for(frame);
    // Every pass was accepted: the frame's real order satisfies the phases.
    REQUIRE(plan.size() == frame.size());
    // clouds.shadow, umbra.render and shadow.cascades all produce depth.
    REQUIRE(plan.count(RenderPhase::DepthPrep) == 3u);
    REQUIRE(plan.count(RenderPhase::Visibility) == 3u);
    REQUIRE(plan.count(RenderPhase::Geometry) == 2u);
    REQUIRE(plan.count(RenderPhase::Lighting) == 1u);
    // HZB build, fog.volume, clouds.composite and bloom.down1 read depth/colour after Geometry.
    REQUIRE(plan.count(RenderPhase::Effects) == 4u);
    REQUIRE(plan.count(RenderPhase::Composite) == 1u);

    // The same frame with one pass moved to the wrong place: the plan comes back short, and the shortfall is
    // the report a caller logs.
    std::vector<std::string> broken = frame;
    broken.insert(broken.begin(), "post.tonemap");
    const RenderPhasePlan rejected = render_phase_plan_for(broken);
    REQUIRE(rejected.size() < broken.size());
    // Only the two composite passes are accepted (the moved one at the front, the original one at the end);
    // everything between them tried to go backwards.
    REQUIRE(rejected.size() == 2u);
    // A plan assembled through add() is always internally ordered: the shortfall is the only evidence.
    REQUIRE(rejected.ordered());
}

TEST_CASE(render_phases_plan_accepts_the_neutral_bench_frame) {
    // The exact declared order from `whale_pbr --bench --scene neutral`. TAA used
    // to fall through to Geometry after the Effects passes, so the plan dropped
    // three groups and the sample logged a phase-order error on every frame.
    const std::vector<std::string> frame{
        "shadow.cascades",   "sky.view_lut",        "pbr.sky",          "pbr.opaque",
        "fog.volume",        "fog.composite",       "taa.resolve",      "taa.history",
        "taa.history_depth", "exposure.luminance0", "exposure.reduce1", "exposure.reduce2",
        "exposure.reduce3",  "exposure.reduce4",    "exposure.reduce5", "exposure.reduce6",
        "exposure.reduce7",  "exposure.reduce8",    "exposure.adapt",   "exposure.copy",
        "bloom.setup",       "bloom.down1",         "bloom.down2",      "bloom.down3",
        "bloom.down4",       "bloom.down5",         "bloom.up4",        "bloom.up3",
        "bloom.up2",         "bloom.up1",           "bloom.up0",        "post.tonemap",
    };
    const RenderPhasePlan plan = render_phase_plan_for(frame);
    REQUIRE(plan.size() == frame.size());
    REQUIRE(plan.ordered());
}

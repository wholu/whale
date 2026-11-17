// test_hzb_decision.cpp - CPU-only HZB requester / stored-depth decision.
//


// the values they record, and these cases pin both the decision math and the opt-in parity.
//
// The real sample entry points (samples/pbr/**) are user-owned, so they are not wired here. The
// seams are tested directly through their public APIs; with the opt-in off every value below is the
// pre-existing one.

#include "test_framework.h"

#include "whale/renderer/HzbDecision.h"
#include "whale/renderer/RenderPhases.h"
#include "cull/SceneCuller.h"
#include "strata/StrataHzbPass.h"

#include <array>
#include <span>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::cull;
using namespace whale::renderer::strata;

namespace {

// Forces the opt-in off for the baseline half of the wiring test, then restores whatever was there.
struct ScopedOptInOff {
    bool previous_enabled = hzb_decision_enabled();
    HzbDecision previous_decision = current_hzb_decision();

    ScopedOptInOff() noexcept { set_hzb_decision_enabled(false); }
    ~ScopedOptInOff() {
        set_hzb_decision(previous_decision);
        set_hzb_decision_enabled(previous_enabled);
    }
    ScopedOptInOff(const ScopedOptInOff&) = delete;
    ScopedOptInOff& operator=(const ScopedOptInOff&) = delete;
};

HzbViewRequesters ssr_view() {
    HzbViewRequesters view;
    view.screen_space_reflections = true;
    return view;
}

} // namespace

TEST_CASE(hzb_decision_no_requesters_is_empty_and_both_predicates_false) {
    const HzbDecision decision = collect_hzb_decision(std::span<const HzbViewRequesters>{}, true);
    CHECK(decision.requesters == HzbRequester::None);
    CHECK(!decision.ShouldRenderHZB());
    CHECK(!decision.RequiresStoredDepth());
    CHECK(decision.ShouldRenderHZB() == decision.RequiresStoredDepth());
    CHECK(hzb_requester_count(decision) == 0u);
}

TEST_CASE(hzb_decision_single_ambient_occlusion_sets_exact_bit) {
    const std::array<HzbViewRequesters, 1> views = {HzbViewRequesters{true, false, false}};
    const HzbDecision decision = collect_hzb_decision(views, true);
    CHECK(decision.requesters == HzbRequester::AmbientOcclusion);
    CHECK(has_requester(decision, HzbRequester::AmbientOcclusion));
    CHECK(!has_requester(decision, HzbRequester::InstanceOcclusionCulling));
    CHECK(!has_requester(decision, HzbRequester::ScreenSpaceReflections));
    CHECK(decision.ShouldRenderHZB());
    CHECK(decision.RequiresStoredDepth());
    CHECK(decision.ShouldRenderHZB() == decision.RequiresStoredDepth());
    CHECK(hzb_requester_count(decision) == 1u);
}

TEST_CASE(hzb_decision_multi_view_ssr_is_deduplicated) {
    const std::array<HzbViewRequesters, 1> single = {ssr_view()};
    std::array<HzbViewRequesters, 8> many{};
    // Only view 2 asks for SSR; the decision must not depend on which view asked.
    many[2] = ssr_view();

    const HzbDecision one = collect_hzb_decision(single, true);
    const HzbDecision several = collect_hzb_decision(many, true);
    CHECK(one.requesters == HzbRequester::ScreenSpaceReflections);
    CHECK(one.requesters == several.requesters);
    CHECK(hzb_requester_count(one) == 1u);
    CHECK(hzb_requester_count(several) == 1u);
    CHECK(one.ShouldRenderHZB() == several.ShouldRenderHZB());
    CHECK(one.RequiresStoredDepth() == several.RequiresStoredDepth());

    // A crowd of views all asking for the same feature still contributes one bit.
    std::array<HzbViewRequesters, 64> crowded{};
    for (HzbViewRequesters& view : crowded) {
        view = ssr_view();
    }
    const HzbDecision packed = collect_hzb_decision(crowded, true);
    CHECK(packed.requesters == one.requesters);
    CHECK(hzb_requester_count(packed) == 1u);
}

TEST_CASE(hzb_decision_output_gate_off_discards_every_requester) {
    std::array<HzbViewRequesters, 4> all{};
    for (HzbViewRequesters& view : all) {
        view.ambient_occlusion = true;
        view.instance_occlusion_culling = true;
        view.screen_space_reflections = true;
    }
    // Colour output on: one bit per distinct feature, never one per view.
    const HzbDecision with_colour = collect_hzb_decision(all, true);
    CHECK(hzb_requester_count(with_colour) == 3u);

    // Depth-prepass-only: no consumer can sample an HZB, so the collected decision is empty.
    const HzbDecision depth_only = collect_hzb_decision(all, false);
    CHECK(depth_only.requesters == HzbRequester::None);
    CHECK(!depth_only.ShouldRenderHZB());
    CHECK(!depth_only.RequiresStoredDepth());
    CHECK(depth_only.ShouldRenderHZB() == depth_only.RequiresStoredDepth());
    CHECK(hzb_requester_count(depth_only) == 0u);
}

TEST_CASE(hzb_decision_host_wiring_parity) {
    {
        const ScopedOptInOff baseline;
        CHECK(!hzb_decision_enabled());
        CHECK(hzb_use_allowed());
        CHECK(!hzb_stored_depth_required());
        // Old SceneCuller counts[3] expression, bit for bit: (levels && pyramid) | (items ? 2 : 0).
        CHECK(SceneCuller::cull_flags(true, true, true) == 3u);
        CHECK(SceneCuller::cull_flags(true, true, false) == 1u);
        CHECK(SceneCuller::cull_flags(false, true, true) == 2u);
        CHECK(SceneCuller::cull_flags(true, false, true) == 2u);
        CHECK(SceneCuller::cull_flags(false, false, false) == 0u);
        CHECK(StrataHzbPass::build_permitted());
        CHECK(hzb_pass_permitted("strata.hzb.build"));
        CHECK(hzb_pass_permitted("strata.repair.cull"));
    }
    {
        // Empty decision with the opt-in on: a stale pyramid pointer + valid mips + items must not
        // re-enable the HZB uniform bit; bit 1 (non-empty table) is unaffected.
        const ScopedHzbDecision guard(HzbDecision{});
        CHECK(hzb_decision_enabled());
        CHECK(!hzb_use_allowed());
        CHECK(!hzb_stored_depth_required());
        CHECK(SceneCuller::cull_flags(true, true, true) == 2u);
        CHECK(SceneCuller::cull_flags(true, true, false) == 0u);
        CHECK(!StrataHzbPass::build_permitted());
        CHECK(!hzb_pass_permitted("strata.hzb.build"));
        // A non-HZB pass is still classified exactly as before.
        CHECK(hzb_pass_permitted("ssr.trace"));
    }
    {
        const std::array<HzbViewRequesters, 1> views = {ssr_view()};
        const ScopedHzbDecision guard(collect_hzb_decision(views, true));
        CHECK(hzb_use_allowed());
        CHECK(hzb_stored_depth_required());
        CHECK(current_hzb_decision().ShouldRenderHZB());
        CHECK(current_hzb_decision().RequiresStoredDepth());
        CHECK(SceneCuller::cull_flags(true, true, true) == 3u);
        CHECK(StrataHzbPass::build_permitted());
        CHECK(hzb_pass_permitted("strata.hzb.build"));
    }
}

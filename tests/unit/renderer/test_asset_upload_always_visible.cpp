#include "whale/renderer/AssetStreamer.h"
#include "whale/renderer/AssetUploadTracker.h"

#include "test_framework.h"

#include <cmath>
#include <limits>
#include <utility>
#include <vector>

// (SSAM always-visible primitive retention); the Whale
// analogue below is, not copied. These cases pin the opt-in without changing any default behavior.

using namespace whale;
using namespace whale::asset;
using namespace whale::renderer;

namespace {

// Same fixture shape as tests/unit/renderer/test_asset_upload_tracker.cpp, kept local as requested.
UploadCandidate make_candidate(u64 lo, u32 revision, bool usable = true, u64 byte_size = 1024u) {
    UploadCandidate candidate;
    candidate.id = AssetId{0x10u, lo};
    candidate.revision = revision;
    candidate.byte_size = byte_size;
    candidate.usable = usable;
    return candidate;
}

UploadCandidate make_visible_candidate(u64 lo, u32 revision, u64 byte_size = 1024u) {
    UploadCandidate candidate = make_candidate(lo, revision, true, byte_size);
    candidate.always_visible = true;
    return candidate;
}

void upload(AssetUploadTracker& tracker, const UploadCandidate& candidate) {
    tracker.note_uploaded(candidate.id, candidate.revision, candidate.byte_size);
}

// Tracker + callbacks in one place so the streamer cases do not repeat the wiring.
struct StreamRig {
    AssetUploadTracker tracker;
    AssetStreamer streamer{tracker, 2u};
    std::vector<AssetId> uploaded;
    std::vector<std::pair<AssetId, u64>> retired;
    AssetStreamCallbacks callbacks;

    StreamRig() {
        callbacks.upload = [this](const AssetId& id, u32) {
            uploaded.push_back(id);
            return true;
        };
        callbacks.retire = [this](const AssetId& id, u64 drop_frame) {
            retired.emplace_back(id, drop_frame);
        };
    }
};

} // namespace

TEST_CASE(asset_upload_always_visible_survives_a_frame_with_zero_candidates) {
    AssetUploadTracker tracker;
    const UploadCandidate caster = make_visible_candidate(1u, 1u, 4096u);
    tracker.begin_frame();
    REQUIRE(tracker.decide(caster) == UploadDecision::Missing);
    upload(tracker, caster);
    REQUIRE(tracker.end_frame().empty());
    REQUIRE(tracker.is_always_visible(caster.id));

    // No candidate at all this frame: the ordinary policy would evict, the opt-in must not.
    tracker.begin_frame();
    REQUIRE(tracker.end_frame().empty());
    REQUIRE(tracker.resident(caster.id));
    REQUIRE(tracker.resident_bytes() == 4096u);
    REQUIRE(tracker.resident_count() == 1u);

    // And again: retention is persistent while the flag is set, not a one-frame pin.
    tracker.begin_frame();
    REQUIRE(tracker.end_frame().empty());
    REQUIRE(tracker.resident(caster.id));
}

TEST_CASE(asset_upload_always_visible_ignores_stale_finite_render_time) {
    AssetUploadTracker tracker;
    const UploadCandidate caster = make_visible_candidate(2u, 1u);
    tracker.begin_frame();
    (void)tracker.decide(caster);
    upload(tracker, caster);
    (void)tracker.end_frame();
    REQUIRE(tracker.last_render_time(caster.id) == AssetUploadTracker::kAlwaysVisibleLastRenderTime);

    // A visibility pass that sees the primitive on an ordinary cadence must not let the sentinel go stale.
    tracker.note_last_render_time(caster.id, 1.0f);
    REQUIRE(tracker.last_render_time(caster.id) == AssetUploadTracker::kAlwaysVisibleLastRenderTime);
    tracker.note_last_render_time(caster.id, 12345.0f);
    REQUIRE(tracker.last_render_time(caster.id) == AssetUploadTracker::kAlwaysVisibleLastRenderTime);

    tracker.begin_frame();
    REQUIRE(tracker.end_frame().empty());
    tracker.begin_frame();
    REQUIRE(tracker.end_frame().empty());
    REQUIRE(tracker.resident(caster.id));
}

TEST_CASE(asset_upload_always_visible_toggle_off_reverts_to_retire_delay) {
    StreamRig rig;
    UploadCandidate caster = make_visible_candidate(3u, 1u);
    rig.streamer.begin_frame();
    REQUIRE(rig.streamer.request(caster, rig.callbacks) == UploadDecision::Missing);
    (void)rig.streamer.end_frame(rig.callbacks, 0u);
    REQUIRE(rig.retired.empty());

    rig.streamer.begin_frame();
    REQUIRE(rig.streamer.end_frame(rig.callbacks, 1u).evicted == 0u);
    REQUIRE(rig.tracker.resident(caster.id));

    // A later decision without the flag clears it; from here the normal unseen-frame rule applies again.
    rig.streamer.begin_frame();
    caster.always_visible = false;
    REQUIRE(rig.streamer.request(caster, rig.callbacks) == UploadDecision::Resident);
    REQUIRE(!rig.tracker.is_always_visible(caster.id));
    (void)rig.streamer.end_frame(rig.callbacks, 2u);
    REQUIRE(rig.tracker.resident(caster.id));

    rig.streamer.begin_frame();
    const AssetStreamFrame stats = rig.streamer.end_frame(rig.callbacks, 7u);
    REQUIRE(stats.evicted == 1u);
    REQUIRE(stats.retired == 1u);
    REQUIRE(rig.retired.size() == 1u);
    REQUIRE(rig.retired[0].first == caster.id);
    REQUIRE(rig.retired[0].second == 7u + 2u); // existing frame + retire_delay rule
    REQUIRE(!rig.tracker.resident(caster.id));
    REQUIRE(rig.tracker.resident_bytes() == 0u);
}

TEST_CASE(asset_upload_always_visible_mixed_set_evicts_only_normal_ids) {
    AssetUploadTracker tracker;
    const UploadCandidate caster = make_visible_candidate(9u, 1u, 2048u);
    const UploadCandidate normal = make_candidate(5u, 1u, true, 512u);
    tracker.begin_frame();
    (void)tracker.decide(caster);
    (void)tracker.decide(normal);
    upload(tracker, caster);
    upload(tracker, normal);
    (void)tracker.end_frame();
    REQUIRE(tracker.resident_bytes() == 2560u);

    tracker.begin_frame();
    const std::vector<AssetId> evicted = tracker.end_frame();
    REQUIRE(evicted.size() == 1u);
    REQUIRE(evicted[0] == normal.id);
    REQUIRE(tracker.stats().evicted == 1u);
    REQUIRE(tracker.resident(caster.id));
    REQUIRE(!tracker.resident(normal.id));
    // The flagged id keeps its charge; the normal id gives its bytes back.
    REQUIRE(tracker.resident_bytes() == 2048u);
    REQUIRE(tracker.resident_count() == 1u);
}

TEST_CASE(asset_upload_always_visible_default_off_matches_existing_policy) {
    // Parity with two existing cases in test_asset_upload_tracker.cpp, run with default candidates. Neither
    // their decisions, eviction order, byte accounting nor frame numbering may change.
    UploadCandidate a = make_candidate(21u, 1u, true, 100u);
    UploadCandidate b = make_candidate(15u, 1u, true, 200u);
    REQUIRE(!a.always_visible);
    REQUIRE(!b.always_visible);

    AssetUploadTracker tracker;
    tracker.begin_frame();
    (void)tracker.decide(a);
    (void)tracker.decide(b);
    upload(tracker, a);
    upload(tracker, b);
    (void)tracker.end_frame();
    REQUIRE(tracker.resident_count() == 2u);
    REQUIRE(tracker.resident_bytes() == 300u);

    tracker.begin_frame();
    std::vector<AssetId> evicted = tracker.end_frame();
    REQUIRE(evicted.size() == 2u);
    REQUIRE(evicted[0] == b.id); // sorted by id, exactly as before
    REQUIRE(evicted[1] == a.id);
    REQUIRE(tracker.frame_number() == 2u);
    REQUIRE(tracker.resident_bytes() == 0u);

    // The existing per-frame retain behavior is unchanged too: a pin survives one silent frame, then drops.
    const UploadCandidate page = make_candidate(22u, 1u, true, 4096u);
    tracker.begin_frame();
    (void)tracker.decide(page);
    upload(tracker, page);
    (void)tracker.end_frame();
    tracker.begin_frame();
    tracker.retain(page.id);
    REQUIRE(tracker.end_frame().empty());
    REQUIRE(tracker.resident(page.id));
    tracker.begin_frame();
    evicted = tracker.end_frame();
    REQUIRE(evicted.size() == 1u);
    REQUIRE(evicted[0] == page.id);
    REQUIRE(tracker.resident_bytes() == 0u);
}

TEST_CASE(asset_upload_always_visible_introspects_last_render_time) {
    AssetUploadTracker tracker;
    const UploadCandidate flagged = make_visible_candidate(31u, 1u);
    const UploadCandidate normal = make_candidate(32u, 1u);
    tracker.begin_frame();
    (void)tracker.decide(flagged);
    (void)tracker.decide(normal);
    upload(tracker, flagged);
    upload(tracker, normal);
    (void)tracker.end_frame();

    REQUIRE(AssetUploadTracker::kAlwaysVisibleLastRenderTime == std::numeric_limits<f32>::max());
    REQUIRE(tracker.is_always_visible(flagged.id));
    REQUIRE(!tracker.is_always_visible(normal.id));
    REQUIRE(tracker.last_render_time(flagged.id) == AssetUploadTracker::kAlwaysVisibleLastRenderTime);
    REQUIRE(std::isfinite(tracker.last_render_time(normal.id)));
    REQUIRE(tracker.last_render_time(normal.id) != AssetUploadTracker::kAlwaysVisibleLastRenderTime);

    // A normal resident's clock advances; a flagged one is still pinned at the sentinel.
    tracker.note_last_render_time(normal.id, 42.5f);
    REQUIRE(tracker.last_render_time(normal.id) == 42.5f);
    tracker.note_last_render_time(flagged.id, 42.5f);
    REQUIRE(tracker.last_render_time(flagged.id) == AssetUploadTracker::kAlwaysVisibleLastRenderTime);

    // Unknown ids have no clock and are not flagged.
    const AssetId unknown{0x10u, 999u};
    REQUIRE(tracker.last_render_time(unknown) == 0.0f);
    REQUIRE(!tracker.is_always_visible(unknown));
}

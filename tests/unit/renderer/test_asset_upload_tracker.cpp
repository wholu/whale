#include "whale/renderer/AssetStreamer.h"
#include "whale/renderer/AssetUploadTracker.h"

#include "test_framework.h"

using namespace whale;
using namespace whale::asset;
using namespace whale::renderer;

namespace {

UploadCandidate make_candidate(u64 lo, u32 revision, bool usable = true, u64 byte_size = 1024u) {
    UploadCandidate candidate;
    candidate.id = AssetId{0x10u, lo};
    candidate.revision = revision;
    candidate.byte_size = byte_size;
    candidate.usable = usable;
    return candidate;
}

} // namespace

TEST_CASE(asset_upload_first_frame_is_missing) {
    AssetUploadTracker tracker;
    tracker.begin_frame();
    const UploadCandidate candidate = make_candidate(1u, 1u);
    REQUIRE(tracker.decide(candidate) == UploadDecision::Missing);
    REQUIRE(tracker.pending_count() == 1u);
    REQUIRE(!tracker.resident(candidate.id));

    tracker.note_uploaded(candidate.id, candidate.revision, candidate.byte_size);
    REQUIRE(tracker.resident(candidate.id));
    REQUIRE(tracker.resident_revision(candidate.id) == 1u);
    REQUIRE(tracker.resident_bytes() == 1024u);
    REQUIRE(tracker.end_frame().empty());
}

TEST_CASE(asset_upload_same_revision_is_resident) {
    AssetUploadTracker tracker;
    const UploadCandidate candidate = make_candidate(2u, 4u);
    tracker.begin_frame();
    (void)tracker.decide(candidate);
    tracker.note_uploaded(candidate.id, candidate.revision, candidate.byte_size);
    (void)tracker.end_frame();

    tracker.begin_frame();
    // Same id, same revision: no upload, no pending intent.
    REQUIRE(tracker.decide(candidate) == UploadDecision::Resident);
    REQUIRE(tracker.pending_count() == 0u);
    REQUIRE(tracker.end_frame().empty());
    REQUIRE(tracker.resident_bytes() == 1024u);
}

TEST_CASE(asset_upload_revision_bump_is_stale_and_replaces_bytes) {
    AssetUploadTracker tracker;
    const UploadCandidate first = make_candidate(3u, 1u, true, 4096u);
    tracker.begin_frame();
    (void)tracker.decide(first);
    tracker.note_uploaded(first.id, first.revision, first.byte_size);
    (void)tracker.end_frame();
    REQUIRE(tracker.resident_bytes() == 4096u);

    // A hot reload rebuilt the payload under the same identity.
    tracker.begin_frame();
    const UploadCandidate reloaded = make_candidate(3u, 2u, true, 512u);
    REQUIRE(tracker.decide(reloaded) == UploadDecision::Stale);
    tracker.note_uploaded(reloaded.id, reloaded.revision, reloaded.byte_size);
    // The replacement credits the old size instead of piling both into the budget.
    REQUIRE(tracker.resident_bytes() == 512u);
    REQUIRE(tracker.resident_revision(reloaded.id) == 2u);
}

TEST_CASE(asset_upload_unusable_is_reported_both_ways) {
    AssetUploadTracker tracker;
    const UploadCandidate candidate = make_candidate(4u, 1u);

    // Never uploaded and unusable: the caller must not upload it at all.
    tracker.begin_frame();
    REQUIRE(tracker.decide(make_candidate(4u, 1u, false)) == UploadDecision::Unusable);
    REQUIRE(tracker.pending_count() == 0u);
    REQUIRE(tracker.end_frame().empty());

    // Resident then unusable: still reported unusable, and the id is not evicted implicitly (an asset that
    // fails this frame may come back, so eviction is the caller's explicit `note_evicted`).
    tracker.begin_frame();
    (void)tracker.decide(candidate);
    tracker.note_uploaded(candidate.id, candidate.revision, candidate.byte_size);
    (void)tracker.end_frame();

    tracker.begin_frame();
    REQUIRE(tracker.decide(make_candidate(4u, 1u, false)) == UploadDecision::Unusable);
    REQUIRE(tracker.end_frame().empty());
    tracker.note_evicted(candidate.id);
    REQUIRE(!tracker.resident(candidate.id));
    REQUIRE(tracker.resident_bytes() == 0u);
}

TEST_CASE(asset_upload_unreferenced_id_is_evicted_in_id_order) {
    AssetUploadTracker tracker;
    const UploadCandidate a = make_candidate(9u, 1u, true, 100u);
    const UploadCandidate b = make_candidate(5u, 1u, true, 200u);
    tracker.begin_frame();
    (void)tracker.decide(a);
    (void)tracker.decide(b);
    tracker.note_uploaded(a.id, a.revision, a.byte_size);
    tracker.note_uploaded(b.id, b.revision, b.byte_size);
    (void)tracker.end_frame();
    REQUIRE(tracker.resident_count() == 2u);
    REQUIRE(tracker.resident_bytes() == 300u);

    // Next frame references neither: both go, and the list is ordered by id so a log compares between runs.
    tracker.begin_frame();
    const std::vector<AssetId> evicted = tracker.end_frame();
    REQUIRE(evicted.size() == 2u);
    REQUIRE(evicted[0].lo == 5u);
    REQUIRE(evicted[1].lo == 9u);
    REQUIRE(tracker.resident_count() == 0u);
    REQUIRE(tracker.resident_bytes() == 0u);
    // Two frames were started: the upload frame and the frame that referenced nothing.
    REQUIRE(tracker.frame_number() == 2u);
}

TEST_CASE(asset_upload_retain_survives_a_silent_frame) {
    AssetUploadTracker tracker;
    const UploadCandidate page = make_candidate(11u, 1u, true, 4096u);
    tracker.begin_frame();
    (void)tracker.decide(page);
    tracker.note_uploaded(page.id, page.revision, page.byte_size);
    (void)tracker.end_frame();

    // A frame that never mentions the asset: without a pin it would be evicted and re-uploaded.
    tracker.begin_frame();
    tracker.retain(page.id);
    REQUIRE(tracker.end_frame().empty());
    REQUIRE(tracker.resident(page.id));
    REQUIRE(tracker.resident_bytes() == 4096u);

    // The same frame without the pin gives the id back to the normal policy.
    tracker.begin_frame();
    const std::vector<AssetId> evicted = tracker.end_frame();
    REQUIRE(evicted.size() == 1u);
    REQUIRE(!tracker.resident(page.id));
}

TEST_CASE(asset_upload_retain_does_not_hide_a_missing_upload) {
    AssetUploadTracker tracker;
    tracker.begin_frame();
    // Nothing is resident, so a pin cannot make the policy believe the asset exists.
    tracker.retain(make_candidate(12u, 1u).id);
    REQUIRE(!tracker.resident(make_candidate(12u, 1u).id));
    REQUIRE(tracker.end_frame().empty());
    // Asking in the same frame still reports the missing upload.
    REQUIRE(tracker.decide(make_candidate(12u, 1u)) == UploadDecision::Missing);
}

TEST_CASE(asset_upload_frame_stats_count_every_decision) {
    AssetUploadTracker tracker;
    const UploadCandidate a = make_candidate(21u, 1u);
    const UploadCandidate b = make_candidate(22u, 1u);

    tracker.begin_frame();
    REQUIRE(tracker.stats().decided() == 0u);
    (void)tracker.decide(a);
    (void)tracker.decide(b);
    (void)tracker.decide(make_candidate(23u, 1u, false));
    REQUIRE(tracker.stats().missing == 2u);
    REQUIRE(tracker.stats().unusable == 1u);
    REQUIRE(tracker.stats().decided() == 3u);
    REQUIRE(tracker.stats().evicted == 0u);

    tracker.note_uploaded(a.id, a.revision, a.byte_size);
    tracker.note_uploaded(b.id, b.revision, b.byte_size);
    REQUIRE(tracker.end_frame().empty());

    // Resident, then one revision bump: both counted in the same frame.
    tracker.begin_frame();
    REQUIRE(tracker.decide(a) == UploadDecision::Resident);
    REQUIRE(tracker.decide(make_candidate(22u, 2u)) == UploadDecision::Stale);
    REQUIRE(tracker.stats().resident == 1u);
    REQUIRE(tracker.stats().stale == 1u);
    (void)tracker.end_frame();

    // A frame that decides nothing evicts both residents and resets the counters.
    tracker.begin_frame();
    const std::vector<AssetId> evicted = tracker.end_frame();
    REQUIRE(evicted.size() == 2u);
    REQUIRE(tracker.stats().evicted == 2u);
    REQUIRE(tracker.stats().missing == 0u);

    tracker.begin_frame();
    REQUIRE(tracker.stats().evicted == 0u);
    REQUIRE(tracker.stats().decided() == 0u);
}

TEST_CASE(asset_streamer_uploads_only_what_policy_asks_for) {
    AssetUploadTracker tracker;
    AssetStreamer streamer(tracker);
    std::vector<AssetId> uploaded;
    AssetStreamCallbacks callbacks;
    callbacks.upload = [&uploaded](const AssetId& id, u32) {
        uploaded.push_back(id);
        return true;
    };

    const UploadCandidate candidate = make_candidate(31u, 1u);
    streamer.begin_frame();
    REQUIRE(streamer.request(candidate, callbacks) == UploadDecision::Missing);
    REQUIRE(uploaded.size() == 1u);
    REQUIRE(streamer.frame_stats().uploaded == 1u);
    REQUIRE(tracker.resident(candidate.id));
    (void)streamer.end_frame(callbacks, 0u);

    // Resident at the same revision: the policy answers before the callback is reached.
    streamer.begin_frame();
    REQUIRE(streamer.request(candidate, callbacks) == UploadDecision::Resident);
    REQUIRE(uploaded.size() == 1u);
    REQUIRE(streamer.frame_stats().uploaded == 0u);
    (void)streamer.end_frame(callbacks, 1u);
}

TEST_CASE(asset_streamer_failed_upload_is_retried_not_remembered) {
    AssetUploadTracker tracker;
    AssetStreamer streamer(tracker);
    u32 attempts = 0;
    AssetStreamCallbacks callbacks;
    // First attempt fails, the second succeeds: a transient failure must not become residency.
    callbacks.upload = [&attempts](const AssetId&, u32) { return ++attempts > 1u; };

    const UploadCandidate candidate = make_candidate(32u, 1u);
    streamer.begin_frame();
    (void)streamer.request(candidate, callbacks);
    REQUIRE(streamer.frame_stats().failed == 1u);
    REQUIRE(!tracker.resident(candidate.id));
    (void)streamer.end_frame(callbacks, 0u);

    streamer.begin_frame();
    REQUIRE(streamer.request(candidate, callbacks) == UploadDecision::Missing);
    REQUIRE(tracker.resident(candidate.id));
    REQUIRE(streamer.frame_stats().uploaded == 1u);
    (void)streamer.end_frame(callbacks, 1u);
}

TEST_CASE(asset_streamer_revision_bump_replaces_payload) {
    AssetUploadTracker tracker;
    AssetStreamer streamer(tracker);
    std::vector<u32> revisions;
    AssetStreamCallbacks callbacks;
    callbacks.upload = [&revisions](const AssetId&, u32 revision) {
        revisions.push_back(revision);
        return true;
    };

    streamer.begin_frame();
    (void)streamer.request(make_candidate(33u, 1u), callbacks);
    (void)streamer.end_frame(callbacks, 0u);
    streamer.begin_frame();
    REQUIRE(streamer.request(make_candidate(33u, 2u), callbacks) == UploadDecision::Stale);
    // The replacement carries the new revision, which is what the GPU copy must be keyed on.
    REQUIRE(revisions.size() == 2u);
    REQUIRE(revisions[1] == 2u);
    REQUIRE(tracker.resident_revision(make_candidate(33u, 2u).id) == 2u);
    (void)streamer.end_frame(callbacks, 1u);
}

TEST_CASE(asset_streamer_retirement_carries_drop_frame) {
    AssetUploadTracker tracker;
    AssetStreamer streamer(tracker, 2u);
    AssetStreamCallbacks callbacks;
    callbacks.upload = [](const AssetId&, u32) { return true; };
    u64 retire_drop_frame = 0;
    u32 retired = 0;
    callbacks.retire = [&retire_drop_frame, &retired](const AssetId&, u64 drop_frame) {
        retire_drop_frame = drop_frame;
        ++retired;
    };

    streamer.begin_frame();
    (void)streamer.request(make_candidate(34u, 1u), callbacks);
    (void)streamer.end_frame(callbacks, 10u);
    REQUIRE(retired == 0u);

    // A frame that never asks: the asset leaves residency and the callback gets frame + delay, so no caller
    // has to remember the convention.
    streamer.begin_frame();
    const AssetStreamFrame stats = streamer.end_frame(callbacks, 11u);
    REQUIRE(stats.evicted == 1u);
    REQUIRE(stats.retired == 1u);
    REQUIRE(retire_drop_frame == 13u);
    REQUIRE(tracker.resident_count() == 0u);
}

TEST_CASE(asset_streamer_pins_survive_a_silent_frame) {
    AssetUploadTracker tracker;
    AssetStreamer streamer(tracker);
    AssetStreamCallbacks callbacks;
    callbacks.upload = [](const AssetId&, u32) { return true; };

    const UploadCandidate caster = make_candidate(35u, 1u);
    streamer.begin_frame();
    (void)streamer.request(caster, callbacks);
    (void)streamer.end_frame(callbacks, 0u);

    // The cascade that uses it renders on odd frames only: the pin keeps it resident through the gap.
    streamer.begin_frame();
    streamer.retain(caster.id);
    REQUIRE(streamer.end_frame(callbacks, 1u).evicted == 0u);
    REQUIRE(tracker.resident(caster.id));
}

// (a) The cooked path's seam: a payload becomes a candidate with its real byte cost, and the driver treats a
// content change as a new revision. No GPU here on purpose - the upload itself is the uploader's gate; this
// covers the part that was untested, namely that the policy is told the truth about the payload.
namespace {

asset::CookedMesh make_cooked_triangle() {
    asset::CookedMesh mesh;
    mesh.bounds_min = Vec3{-1.0f, -1.0f, 0.0f};
    mesh.bounds_max = Vec3{1.0f, 1.0f, 0.0f};
    mesh.vertices.resize(3);
    mesh.indices = {0u, 1u, 2u};
    asset::CookedSubmesh submesh;
    submesh.first_index = 0u;
    submesh.index_count = 3u;
    mesh.submeshes.push_back(submesh);
    return mesh;
}

} // namespace

TEST_CASE(asset_streamer_cooked_mesh_candidate_charges_payload) {
    const asset::CookedMesh mesh = make_cooked_triangle();
    const UploadCandidate candidate = renderer::cooked_mesh_candidate(AssetId{0x30u, 1u}, 3u, mesh);
    REQUIRE(candidate.usable);
    REQUIRE(candidate.revision == 3u);
    REQUIRE(candidate.byte_size > 0u);
    // Exactly vertices + indices + submesh records, so a budget line means what it says.
    const u64 expected = 3ull * sizeof(asset::MeshVertex) + 3ull * sizeof(u32) +
                         sizeof(asset::CookedSubmesh);
    REQUIRE(candidate.byte_size == expected);

    // An invalid payload is not usable and charges nothing: it must not reserve budget it will not use.
    asset::CookedMesh empty;
    const UploadCandidate none = renderer::cooked_mesh_candidate(AssetId{0x30u, 2u}, 1u, empty);
    REQUIRE(!none.usable);
    REQUIRE(none.byte_size == 0u);
}

TEST_CASE(asset_streamer_cooked_revision_bump_is_a_new_upload) {
    AssetUploadTracker tracker;
    renderer::AssetStreamer streamer(tracker);
    std::vector<u32> revisions;
    AssetStreamCallbacks callbacks;
    callbacks.upload = [&revisions](const AssetId&, u32 revision) {
        revisions.push_back(revision);
        return true;
    };

    const asset::CookedMesh mesh = make_cooked_triangle();
    const AssetId id{0x31u, 1u};

    streamer.begin_frame();
    REQUIRE(streamer.request(renderer::cooked_mesh_candidate(id, 1u, mesh), callbacks) ==
            renderer::UploadDecision::Missing);
    (void)streamer.end_frame(callbacks, 0u);
    REQUIRE(tracker.resident_bytes() == renderer::cooked_mesh_candidate(id, 1u, mesh).byte_size);

    // The cook produced a new revision of the same identity: the policy must ask again, and the budget must
    // hold one copy of the payload, not two.
    streamer.begin_frame();
    REQUIRE(streamer.request(renderer::cooked_mesh_candidate(id, 2u, mesh), callbacks) ==
            renderer::UploadDecision::Stale);
    (void)streamer.end_frame(callbacks, 1u);
    REQUIRE(revisions.size() == 2u);
    REQUIRE(revisions[1] == 2u);
    REQUIRE(tracker.resident_bytes() == renderer::cooked_mesh_candidate(id, 2u, mesh).byte_size);
}

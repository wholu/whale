// Opt-in pathfinding observer coverage for the single NavMesh::find_path funnel.
//
// (navigation debug/pathfinding observer
// hooks) was read for intent only; everything here is in Whale
// style. 's world/tile-lifecycle observer, async repaths and -transaction
// commit gating have no Whale equivalent (no tile-actor lifecycle, synchronous
// queries, no transaction commit phase) and are deliberately not faked: these
// tests exercise only synchronous per-query events. The real EQS/PathDistance
// host is used in case 6, so the host chain is covered rather than simulated.

#include "nav_test_helpers.h"
#include "test_framework.h"
#include "whale/ai/Eqs.h"
#include "whale/navigation/NavMesh.h"
#include "whale/navigation/NavMeshTypes.h"

#include <cstring>
#include <vector>

namespace {

using namespace whale;
using namespace whale::navigation;
using namespace nav_test;

struct RecordedFinish {
    NavPathStatus status = NavPathStatus::Failed;
    bool success = false;
    u32 poly_count = 0;
    Array<NavCorridorPoly> corridor;
};

struct RecordingObserver : NavPathfindingObserver {
    u32 starts = 0;
    u32 finishes = 0;
    u32 rejects = 0;
    Array<NavPathQueryInfo> queries;
    Array<RecordedFinish> completions;
    Array<NavPathRejectReason> reasons;

    void on_query_started(const NavPathQueryInfo& query) override {
        ++starts;
        queries.push_back(query);
    }

    void on_query_finished(NavPathStatus status, bool success, u32 poly_count,
                           const Array<NavCorridorPoly>& corridor_metadata) override {
        ++finishes;
        RecordedFinish entry;
        entry.status = status;
        entry.success = success;
        entry.poly_count = poly_count;
        entry.corridor = corridor_metadata;
        completions.push_back(entry);
    }

    void on_attempt_rejected(NavPathRejectReason reason) override {
        ++rejects;
        reasons.push_back(reason);
    }
};

// Re-enters find_path from on_query_started; the observer latch must suppress
// all events from the nested call so the callback cannot recurse indefinitely.
struct ReentrantObserver : RecordingObserver {
    const NavMesh* mesh = nullptr;

    void on_query_started(const NavPathQueryInfo& query) override {
        RecordingObserver::on_query_started(query);
        if (mesh != nullptr) {
            (void)mesh->find_path({-8.0f, 0.2f, -6.0f}, {8.0f, 0.2f, 6.0f});
        }
    }
};

template <typename T>
void append_pod(std::vector<u8>& out, const T& value) {
    const auto* bytes = reinterpret_cast<const u8*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(T));
}

// Byte-level snapshot of the observable EQS result, used to prove the observer
// does not perturb the host's answer when it is switched off.
std::vector<u8> snapshot(const whale::ai::EqsResult& result) {
    std::vector<u8> out;
    append_pod(out, result.generated);
    append_pod(out, result.passed);
    append_pod(out, result.filtered);
    append_pod(out, result.truncated);
    append_pod(out, static_cast<u32>(result.items.size()));
    for (const whale::ai::EqsItem& item : result.items) {
        append_pod(out, item.location);
        append_pod(out, item.score);
        append_pod(out, item.index);
        append_pod(out, static_cast<u32>(item.test_scores.size()));
        for (f32 score : item.test_scores) {
            append_pod(out, score);
        }
    }
    return out;
}

bool same_points(const NavPath& a, const NavPath& b) {
    if (a.points.size() != b.points.size()) {
        return false;
    }
    for (usize index = 0; index < a.points.size(); ++index) {
        if (std::memcmp(&a.points[index], &b.points[index], sizeof(Vec3)) != 0) {
            return false;
        }
    }
    return true;
}

const Vec3 kStart{-8.0f, 0.2f, -6.0f};
const Vec3 kEnd{8.0f, 0.2f, 6.0f};

} // namespace

// 1. Default off: no observer means zero events and an unchanged path.
TEST_CASE(pathfinding_observer_default_off_matches_baseline) {
    const MeshData mesh = make_courtyard();
    const NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, test_settings());
    REQUIRE(navmesh.valid());

    RecordingObserver unregistered;
    const NavPath path = navmesh.find_path(kStart, kEnd);
    CHECK(unregistered.starts == 0u);
    CHECK(unregistered.finishes == 0u);
    CHECK(unregistered.rejects == 0u);
    CHECK(!navmesh.register_observer(nullptr));

    const NavMesh baseline = NavMesh::build(mesh.positions, mesh.indices, test_settings());
    REQUIRE(baseline.valid());
    const NavPath expected = baseline.find_path(kStart, kEnd);
    CHECK(path.status == expected.status);
    CHECK(same_points(path, expected));
    CHECK_NEAR(path.length(), expected.length(), 0.0);
}

// 2. Successful query: one start, one finish, success=true, no corridor when
// capture was not requested. Also exercises the observer re-entry latch.
TEST_CASE(pathfinding_observer_reports_one_success) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    RecordingObserver observer;
    REQUIRE(navmesh.register_observer(&observer));
    const NavPath path = navmesh.find_path(kStart, kEnd);
    CHECK(path.status == NavPathStatus::Success);
    CHECK(observer.starts == 1u);
    CHECK(observer.finishes == 1u);
    CHECK(observer.rejects == 0u);
    REQUIRE(observer.queries.size() == 1u);
    CHECK(std::memcmp(&observer.queries[0].start, &kStart, sizeof(Vec3)) == 0);
    CHECK(std::memcmp(&observer.queries[0].end, &kEnd, sizeof(Vec3)) == 0);
    REQUIRE(observer.completions.size() == 1u);
    CHECK(observer.completions[0].status == NavPathStatus::Success);
    CHECK(observer.completions[0].success);
    CHECK(observer.completions[0].poly_count > 0u);
    CHECK(observer.completions[0].corridor.empty());

    navmesh.unregister_observer(&observer);
    ReentrantObserver reentrant;
    reentrant.mesh = &navmesh;
    REQUIRE(navmesh.register_observer(&reentrant));
    const NavPath nested_path = navmesh.find_path(kStart, kEnd);
    CHECK(nested_path.status == NavPathStatus::Success);
    CHECK(reentrant.starts == 1u);
    CHECK(reentrant.finishes == 1u);
    navmesh.unregister_observer(&reentrant);
}

// 3. Corridor capture is opt-in and reads area/flags from live Detour polys,
// which carry the build settings for every ground polygon.
TEST_CASE(pathfinding_observer_corridor_metadata_is_opt_in) {
    const MeshData mesh = make_courtyard();
    NavMeshBuildSettings settings = test_settings();
    settings.ground_area = static_cast<u8>(3u);
    settings.walkable_flags = static_cast<u16>(0x0040u);
    const NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, settings);
    REQUIRE(navmesh.valid());

    RecordingObserver observer;
    NavPathObserverOptions options;
    options.capture_corridor = true;
    REQUIRE(navmesh.register_observer(&observer, options));
    const NavPath result = navmesh.find_path(kStart, kEnd);
    REQUIRE(result.status == NavPathStatus::Success);
    REQUIRE(observer.completions.size() == 1u);
    const RecordedFinish& captured = observer.completions[0];
    CHECK(captured.success);
    CHECK(captured.poly_count > 0u);
    REQUIRE(captured.corridor.size() == captured.poly_count);
    for (const NavCorridorPoly& poly : captured.corridor) {
        CHECK(poly.poly_ref != 0u);
        CHECK(poly.area == settings.ground_area);
        CHECK(poly.flags == settings.walkable_flags);
    }

    navmesh.unregister_observer(&observer);
    RecordingObserver unobserved;
    REQUIRE(navmesh.register_observer(&unobserved)); // default options: no capture
    (void)navmesh.find_path(kStart, kEnd);
    REQUIRE(unobserved.completions.size() == 1u);
    CHECK(unobserved.completions[0].corridor.empty());
}

// 4. Early refusals still emit exactly one start/finish, no corridor, no crash.
TEST_CASE(pathfinding_observer_failure_has_no_corridor) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    RecordingObserver missing_start;
    REQUIRE(navmesh.register_observer(&missing_start));
    const NavPath failed_start = navmesh.find_path({200.0f, 0.2f, 200.0f}, kEnd);
    CHECK(failed_start.status == NavPathStatus::Failed);
    CHECK(failed_start.points.empty());
    CHECK(missing_start.starts == 1u);
    CHECK(missing_start.finishes == 1u);
    CHECK(missing_start.rejects == 1u);
    REQUIRE(missing_start.reasons.size() == 1u);
    CHECK(missing_start.reasons[0] == NavPathRejectReason::NoStartPoly);
    REQUIRE(missing_start.completions.size() == 1u);
    CHECK(missing_start.completions[0].status == NavPathStatus::Failed);
    CHECK(!missing_start.completions[0].success);
    CHECK(missing_start.completions[0].poly_count == 0u);
    CHECK(missing_start.completions[0].corridor.empty());

    navmesh.unregister_observer(&missing_start);
    RecordingObserver missing_goal;
    REQUIRE(navmesh.register_observer(&missing_goal));
    const NavPath failed_goal = navmesh.find_path(kStart, {200.0f, 0.2f, 200.0f});
    CHECK(failed_goal.status == NavPathStatus::Failed);
    CHECK(failed_goal.points.empty());
    CHECK(missing_goal.starts == 1u);
    CHECK(missing_goal.finishes == 1u);
    REQUIRE(missing_goal.reasons.size() == 1u);
    CHECK(missing_goal.reasons[0] == NavPathRejectReason::NoGoalPoly);
    REQUIRE(missing_goal.completions.size() == 1u);
    CHECK(!missing_goal.completions[0].success);
    CHECK(missing_goal.completions[0].corridor.empty());

    navmesh.unregister_observer(&missing_goal);
}

// 5. One slot: duplicates and foreign pointers fail; unregister stops events;
// re-register resumes them.
TEST_CASE(pathfinding_observer_registration_lifecycle) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    RecordingObserver first;
    RecordingObserver second;
    REQUIRE(navmesh.register_observer(&first));
    CHECK(!navmesh.register_observer(&first));
    CHECK(!navmesh.register_observer(&second));
    navmesh.unregister_observer(&second); // wrong pointer must not drop the owner
    (void)navmesh.find_path(kStart, kEnd);
    CHECK(first.starts == 1u);
    CHECK(first.finishes == 1u);
    CHECK(second.starts == 0u);

    navmesh.unregister_observer(&first);
    (void)navmesh.find_path(kStart, kEnd);
    CHECK(first.starts == 1u);
    CHECK(first.finishes == 1u);

    REQUIRE(navmesh.register_observer(&first));
    (void)navmesh.find_path(kStart, kEnd);
    CHECK(first.starts == 2u);
    CHECK(first.finishes == 2u);

    navmesh.unregister_observer(); // nullptr clears whichever slot is occupied
    (void)navmesh.find_path(kStart, kEnd);
    CHECK(first.starts == 2u);
    CHECK(first.finishes == 2u);
}

// 6. Real host wiring: AI EQS PathDistance calls find_path once per candidate.
TEST_CASE(pathfinding_observer_eqs_host_wiring) {
    const NavMesh navmesh = build_test_navmesh();
    REQUIRE(navmesh.valid());

    whale::ai::EqsQuery query;
    query.generator = whale::ai::make_grid_generator(Vec3{0.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 4.0f}, 2.0f);
    whale::ai::EqsTest path_distance;
    path_distance.type = whale::ai::EqsTestType::PathDistance;
    path_distance.mode = whale::ai::EqsTestMode::Score;
    path_distance.score_max = 30.0f;
    query.tests.push_back(path_distance);
    query.best_n = 0; // keep every candidate so the observation count is exact

    whale::ai::EqsContext context;
    context.location = kStart;
    context.navmesh = &navmesh;

    RecordingObserver observer;
    REQUIRE(navmesh.register_observer(&observer));
    const whale::ai::EqsResult observed = whale::ai::run_eqs(query, context);
    const u32 candidates = observed.generated;
    REQUIRE(candidates > 0u);
    CHECK(observer.starts == candidates);
    CHECK(observer.finishes == candidates);
    CHECK(observer.rejects <= candidates);
    REQUIRE(observer.completions.size() == candidates);
    for (const RecordedFinish& completion : observer.completions) {
        // EQS may filter a candidate whose path fails; every call must still
        // reach a terminal stage and produce one well-formed finish.
        CHECK(completion.status != NavPathStatus::Invalid);
        CHECK(completion.success == (completion.status == NavPathStatus::Success ||
                                     completion.status == NavPathStatus::Partial));
        if (!completion.success) {
            CHECK(completion.corridor.empty());
        }
    }

    navmesh.unregister_observer(&observer);
    const whale::ai::EqsResult unobserved = whale::ai::run_eqs(query, context);
    CHECK(observer.starts == candidates); // no new events after unregister
    CHECK(observer.finishes == candidates);
    CHECK(unobserved.generated == candidates);
    CHECK(snapshot(observed) == snapshot(unobserved));
}

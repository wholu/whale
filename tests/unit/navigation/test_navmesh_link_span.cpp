// Build-time off-mesh link tile-span diagnostic,

// use the defaulted `out` sink and the existing navigation fixtures.
#include "nav_test_helpers.h"
#include "test_framework.h"
#include "whale/core/Log.h"
#include "whale/navigation/NavMesh.h"

#include <algorithm>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nav_test;
using whale::navigation::LinkSpanDiagnostic;
using whale::navigation::NavMesh;

// Captures exactly the warning category emitted by the generation-time
// diagnostic. The log level is forced (and restored) so a previous test's
// level cannot make an expected warning disappear.
class NavLogCapture {
public:
    NavLogCapture() : previous_level_(whale::log_level()) {
        whale::log_set_level(whale::LogLevel::Trace);
        whale::log_add_sink(&NavLogCapture::on_log, this);
    }
    ~NavLogCapture() {
        whale::log_remove_sink(&NavLogCapture::on_log);
        whale::log_set_level(previous_level_);
    }
    NavLogCapture(const NavLogCapture&) = delete;
    NavLogCapture& operator=(const NavLogCapture&) = delete;

    void reset() {
        count = 0;
        messages.clear();
    }

    std::size_t count = 0;
    std::vector<std::string> messages;

private:
    static void on_log(whale::LogLevel, std::string_view category, std::string_view message, void* user) {
        if (category != "navmesh.offmesh") {
            return;
        }
        auto* self = static_cast<NavLogCapture*>(user);
        ++self->count;
        self->messages.emplace_back(message);
    }

    whale::LogLevel previous_level_;
};

// make_large_ground spans [-12, 12] in X and Z. With tiled_test_settings the
// cell-aligned tile width is 8.1 m, so tile 0 covers [-12, -3.9) and tile 2
// starts at 4.2. X = -11 lands in tile 0; X = 5 lands in tile 2.
NavOffMeshLink spanning_link(whale::u32 user_id, whale::f32 z) {
    NavOffMeshLink link = jump_link();
    link.start = {-11.0f, 0.2f, z};
    link.end = {5.0f, 0.2f, z};
    link.user_id = user_id;
    return link;
}

std::span<const NavOffMeshLink> one_link(const NavOffMeshLink& link) {
    return std::span<const NavOffMeshLink>(&link, 1);
}

TEST_CASE(navmesh_link_span_reports_one_warning_for_three_tile_jump) {
    const MeshData mesh = make_large_ground();
    const NavOffMeshLink link = spanning_link(4242u, -11.0f);
    std::vector<LinkSpanDiagnostic> diagnostics;
    NavLogCapture logs;

    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, one_link(link), tiled_test_settings(),
                                     &error, &diagnostics);
    if (!navmesh.valid()) {
        std::printf("    link-span navmesh build failed: %s\n", error.c_str());
    }
    REQUIRE(navmesh.valid());

    REQUIRE(diagnostics.size() == 1u);
    const LinkSpanDiagnostic& diagnostic = diagnostics.front();
    CHECK(diagnostic.link_id == 0u);
    CHECK(diagnostic.user_id == 4242u);
    CHECK(diagnostic.tile_x == 0);
    CHECK(diagnostic.tile_y == 0);
    CHECK(diagnostic.min_x == 0);
    CHECK(diagnostic.min_y == 0);
    CHECK_NEAR(diagnostic.start.x, -11.0f, 1.0e-6f);
    CHECK_NEAR(diagnostic.start.z, -11.0f, 1.0e-6f);
    CHECK_NEAR(diagnostic.end.x, 5.0f, 1.0e-6f);
    CHECK_NEAR(diagnostic.end.z, -11.0f, 1.0e-6f);

    // One link, one warning: not one per tile it crosses.
    REQUIRE(logs.count == 1u);
    REQUIRE(logs.messages.size() == 1u);
    CHECK(logs.messages.front().find("user_id 4242") != std::string::npos);
    CHECK(logs.messages.front().find("owner=(0, 0)") != std::string::npos);
    CHECK(logs.messages.front().find("block=[0, 1]x[0, 1]") != std::string::npos);
}

TEST_CASE(navmesh_link_span_adjacent_tile_link_is_quiet_and_bidirectional) {
    const MeshData mesh = make_jump_world();
    const NavOffMeshLink link = jump_link();
    std::vector<LinkSpanDiagnostic> diagnostics;
    NavLogCapture logs;

    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, one_link(link), tiled_test_settings(),
                                     nullptr, &diagnostics);
    REQUIRE(navmesh.valid());
    CHECK(diagnostics.empty());
    CHECK(logs.count == 0u);

    // The existing off-mesh behaviour is untouched by the additive diagnostic.
    const Vec3 lower{0.0f, 0.2f, -4.0f};
    const Vec3 upper{0.0f, 3.2f, 4.0f};
    CHECK(navmesh.find_path(lower, upper).status == NavPathStatus::Success);
    CHECK(navmesh.find_path(upper, lower).status == NavPathStatus::Success);
}

TEST_CASE(navmesh_link_span_two_offenders_are_reported_in_link_order) {
    const MeshData mesh = make_large_ground();
    const NavOffMeshLink first = spanning_link(100u, -11.0f);
    const NavOffMeshLink second = spanning_link(200u, 5.0f);
    const NavOffMeshLink links[] = {first, second};
    std::vector<LinkSpanDiagnostic> diagnostics;
    NavLogCapture logs;

    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices,
                                     std::span<const NavOffMeshLink>(links, 2), tiled_test_settings(),
                                     nullptr, &diagnostics);
    REQUIRE(navmesh.valid());

    REQUIRE(diagnostics.size() == 2u);
    CHECK(diagnostics[0].link_id == 0u);
    CHECK(diagnostics[0].user_id == 100u);
    CHECK(diagnostics[0].tile_x == 0);
    CHECK(diagnostics[0].tile_y == 0);
    CHECK(diagnostics[0].min_x == 0);
    CHECK(diagnostics[0].min_y == 0);
    CHECK(diagnostics[1].link_id == 1u);
    CHECK(diagnostics[1].user_id == 200u);
    CHECK(diagnostics[1].tile_x == 0);
    CHECK(diagnostics[1].tile_y == 2);
    CHECK(diagnostics[1].min_x == 0);
    CHECK(diagnostics[1].min_y == 2);

    REQUIRE(logs.count == 2u);
    REQUIRE(logs.messages.size() == 2u);
    CHECK(logs.messages[0].find("user_id 100") != std::string::npos);
    CHECK(logs.messages[1].find("user_id 200") != std::string::npos);
    CHECK(logs.messages[1].find("block=[0, 1]x[2, 3]") != std::string::npos);
}

TEST_CASE(navmesh_link_span_is_silent_on_load_and_streaming) {
    const MeshData mesh = make_large_ground();
    const NavOffMeshLink link = spanning_link(7u, -11.0f);
    std::vector<LinkSpanDiagnostic> diagnostics;
    NavLogCapture logs;

    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices, one_link(link), tiled_test_settings(),
                                     nullptr, &diagnostics);
    REQUIRE(navmesh.valid());
    REQUIRE(diagnostics.size() == 1u);
    REQUIRE(logs.count == 1u);

    logs.reset();
    const whale::Array<whale::u8> bytes = navmesh.serialize();
    REQUIRE(!bytes.empty());
    std::string error;
    NavMesh loaded = NavMesh::deserialize(std::span<const whale::u8>(bytes.data(), bytes.size()), &error);
    REQUIRE(loaded.valid());

    (void)loaded.set_tile_loaded(0, 0, false);
    (void)loaded.unload_tile_at({-11.0f, 0.2f, -11.0f});
    (void)loaded.load_tile_at({-11.0f, 0.2f, -11.0f});

    CHECK(logs.count == 0u);
    CHECK(diagnostics.size() == 1u); // no extra diagnostics from loading
}

TEST_CASE(navmesh_link_span_out_param_does_not_change_build_bytes) {
    const MeshData mesh = make_large_ground();
    const NavOffMeshLink link = spanning_link(99u, -11.0f);
    const NavMeshBuildSettings settings = tiled_test_settings();

    NavLogCapture logs;
    std::string error;
    NavMesh plain = NavMesh::build(mesh.positions, mesh.indices, one_link(link), settings, &error);
    REQUIRE(plain.valid());
    CHECK(logs.count == 0u); // opt-in: no warning without the sink

    std::vector<LinkSpanDiagnostic> diagnostics;
    NavMesh diagnosed =
        NavMesh::build(mesh.positions, mesh.indices, one_link(link), settings, &error, &diagnostics);
    REQUIRE(diagnosed.valid());
    REQUIRE(diagnostics.size() == 1u);
    CHECK(logs.count == 1u);

    CHECK(plain.content_hash() == diagnosed.content_hash());
    CHECK(plain.tile_count() == diagnosed.tile_count());
    const whale::Array<whale::u8> plain_bytes = plain.serialize();
    const whale::Array<whale::u8> diagnosed_bytes = diagnosed.serialize();
    REQUIRE(plain_bytes.size() == diagnosed_bytes.size());
    CHECK(std::equal(plain_bytes.begin(), plain_bytes.end(), diagnosed_bytes.begin()));
}

TEST_CASE(navmesh_link_span_outside_grid_endpoints_are_ignored) {
    const MeshData mesh = make_large_ground();
    NavOffMeshLink outside = jump_link();
    outside.start = {20.0f, 0.2f, 0.0f};
    outside.end = {-20.0f, 0.2f, 0.0f};
    outside.user_id = 1u;
    NavOffMeshLink partial = jump_link();
    partial.start = {-11.0f, 0.2f, -11.0f}; // inside, but its end is outside
    partial.end = {20.0f, 0.2f, 0.0f};
    partial.user_id = 2u;
    const NavOffMeshLink links[] = {outside, partial};

    std::vector<LinkSpanDiagnostic> diagnostics;
    NavLogCapture logs;
    std::string error;
    NavMesh navmesh = NavMesh::build(mesh.positions, mesh.indices,
                                     std::span<const NavOffMeshLink>(links, 2), tiled_test_settings(),
                                     &error, &diagnostics);
    if (!navmesh.valid()) {
        std::printf("    link-span outside-grid build failed: %s\n", error.c_str());
    }
    REQUIRE(navmesh.valid());
    CHECK(navmesh.tile_count() > 0u);
    CHECK(diagnostics.empty());
    CHECK(logs.count == 0u);
}

} // namespace

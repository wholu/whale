#include "whale/editor/SceneInspector.h"

// The inspector header forward-declares both renderer types, so a unit that constructs them
// includes the definitions itself. This case is graphics-gated in tests/CMakeLists.txt.
#include "whale/renderer/AssetUploadTracker.h"
#include "whale/renderer/SceneData.h"

#include "test_framework.h"

using namespace whale;
using namespace whale::asset;
using namespace whale::editor;

namespace {

// Assets are not copyable (identity and state belong to one object), so the helper fills in place.
void fill_mesh(MeshAsset& mesh, u64 bytes) {
    AABB box;
    box.min = Vec3{-1.0f, -1.0f, -1.0f};
    box.max = Vec3{1.0f, 1.0f, 1.0f};
    mesh.bounds = box;
    mesh.vertex_count = 3u;
    mesh.index_count = 3u;
    mesh.mark_loaded(bytes);
}

} // namespace

TEST_CASE(scene_inspector_reports_missing_and_procedural_rows) {
    renderer::SceneData scene;
    (void)scene.begin_frame(1u);
    renderer::ScenePrimitive procedural;
    procedural.mesh = 1u;
    procedural.material = 1u;
    procedural.id = 0u;
    procedural.flags = renderer::kScenePrimitiveCastsShadow;
    (void)scene.add_primitive(procedural);

    renderer::ScenePrimitive named;
    named.mesh = 2u;
    named.material = 2u;
    named.id = 1u;
    named.mesh_asset = {0x40u, 7u};
    (void)scene.add_primitive(named);

    AssetTable<MeshAsset> meshes;
    MeshAsset mesh{AssetId{0x40u, 7u}, "mesh"};
    fill_mesh(mesh, 512u);
    (void)meshes.set(mesh.id(), &mesh);

    renderer::AssetUploadTracker tracker;
    tracker.begin_frame();

    SceneInspector inspector;
    inspector.build(scene, meshes, &tracker);
    const std::vector<SceneRow>& rows = inspector.rows();
    REQUIRE(rows.size() == 2u);
    // A procedural primitive has nothing to fetch, so it is not "missing".
    REQUIRE(rows[0].state == SceneRowState::Unnamed);
    REQUIRE(rows[0].kind == "procedural");
    REQUIRE(rows[0].casts_shadow);
    REQUIRE(rows[1].state == SceneRowState::Missing);
    REQUIRE(rows[1].kind == "mesh");
    REQUIRE(rows[1].payload_bytes == 512u);
    REQUIRE(inspector.count(SceneRowState::Missing) == 1u);
    REQUIRE(inspector.count(SceneRowState::Unnamed) == 1u);
    // Only named rows contribute to the asked-for budget.
    REQUIRE(inspector.requested_bytes() == 512u);
}

TEST_CASE(scene_inspector_detects_stale_and_unusable) {
    renderer::SceneData scene;
    (void)scene.begin_frame(1u);
    renderer::ScenePrimitive resident;
    resident.id = 0u;
    resident.mesh_asset = {0x40u, 8u};
    (void)scene.add_primitive(resident);
    renderer::ScenePrimitive stale;
    stale.id = 1u;
    stale.mesh_asset = {0x40u, 9u};
    (void)scene.add_primitive(stale);
    renderer::ScenePrimitive unknown;
    unknown.id = 2u;
    unknown.mesh_asset = {0x40u, 10u};
    (void)scene.add_primitive(unknown);

    AssetTable<MeshAsset> meshes;
    MeshAsset fresh{AssetId{0x40u, 8u}, "mesh"};
    fill_mesh(fresh, 100u);
    (void)meshes.set(fresh.id(), &fresh);
    MeshAsset bumped{AssetId{0x40u, 9u}, "mesh"};
    fill_mesh(bumped, 200u);
    (void)meshes.set(bumped.id(), &bumped);
    // `bumped` moved on after the GPU copy was taken: revision 2 now.
    (void)meshes.set(bumped.id(), &bumped);

    renderer::AssetUploadTracker tracker;
    tracker.begin_frame();
    tracker.note_uploaded(fresh.id(), 1u, 100u);
    // The stale one is resident at revision 1 while the table says 2.
    tracker.note_uploaded(bumped.id(), 1u, 200u);

    SceneInspector inspector;
    inspector.build(scene, meshes, &tracker);
    const std::vector<SceneRow>& rows = inspector.rows();
    // Same revision on both sides: the drawn copy is current.
    REQUIRE(rows[0].state == SceneRowState::Resident);
    // The table moved to revision 2 while the GPU copy is at 1: the panel must say stale, not resident.
    REQUIRE(rows[1].state == SceneRowState::Stale);
    // No asset for the third id: unusable, never reported as missing content to fetch.
    REQUIRE(rows[2].state == SceneRowState::Unusable);

    // Without a tracker the inspector falls back to "usable means resident", which is what a debug build shows.
    SceneInspector plain;
    plain.build(scene, meshes, nullptr);
    REQUIRE(plain.count(SceneRowState::Resident) == 2u);
    REQUIRE(plain.count(SceneRowState::Unusable) == 1u);
    REQUIRE(plain.requested_bytes() == 300u);
}

TEST_CASE(scene_inspector_panel_says_what_it_hides) {
    renderer::SceneData scene;
    (void)scene.begin_frame(1u);
    for (u32 index = 0; index < 3u; ++index) {
        renderer::ScenePrimitive primitive;
        primitive.id = index;
        if (index != 2u) {
            primitive.mesh_asset = {0x40u, 100u + index};
        }
        (void)scene.add_primitive(primitive);
    }

    AssetTable<MeshAsset> meshes;
    MeshAsset a{AssetId{0x40u, 100u}, "mesh"};
    fill_mesh(a, 64u);
    (void)meshes.set(a.id(), &a);
    MeshAsset b{AssetId{0x40u, 101u}, "mesh"};
    fill_mesh(b, 128u);
    (void)meshes.set(b.id(), &b);

    renderer::AssetUploadTracker tracker;
    tracker.begin_frame();
    tracker.note_uploaded(a.id(), 1u, 64u);

    SceneInspector inspector;
    inspector.build(scene, meshes, &tracker);

    InspectorPanelConfig config;
    config.max_rows = 2u;
    const InspectorPanel panel = build_inspector_panel(inspector, &tracker, config);
    REQUIRE(panel.title == "Scene inspector");
    REQUIRE(panel.lines.size() == 2u);
    // A truncated panel reports the rows it dropped instead of looking complete.
    REQUIRE(panel.hidden_rows == 1u);
    REQUIRE(panel.lines[0].find("resident") != std::string::npos);
    REQUIRE(panel.lines[0].find("no-cast") != std::string::npos);
    REQUIRE(panel.lines[1].find("missing") != std::string::npos);
    // Subtitle carries both numbers: what the frame asks for and what it holds.
    REQUIRE(panel.subtitle.find("requested 192 B") != std::string::npos);
    REQUIRE(panel.subtitle.find("resident 64 B") != std::string::npos);
    REQUIRE(panel.subtitle.find("1 procedural") != std::string::npos);

    // No policy: the resident figure is unknown, and saying "?" is better than a confident zero.
    const InspectorPanel unknown = build_inspector_panel(inspector, nullptr, config);
    REQUIRE(unknown.subtitle.find("resident ? B") != std::string::npos);

    // Flags off keeps the line shorter but the state word is not optional.
    config.max_rows = 0u;
    config.show_flags = false;
    const InspectorPanel plain = build_inspector_panel(inspector, &tracker, config);
    REQUIRE(plain.lines.size() == 3u);
    REQUIRE(plain.hidden_rows == 0u);
}

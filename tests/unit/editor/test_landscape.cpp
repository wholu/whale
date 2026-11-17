#include "whale/editor/Landscape.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/UndoStack.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::editor;

namespace {

Ray down_ray(f32 x, f32 z, f32 height = 800.0f) {
    return make_ray(Vec3{x, height, z}, Vec3{0.0f, -1.0f, 0.0f});
}

f32 height_at_center(const LandscapeComponent& landscape) {
    const u32 center = landscape.resolution / 2u;
    return landscape.heights[landscape.index(center, center)];
}

LandscapeBrushSettings brush_for(LandscapeTool tool, f32 radius = 20.0f) {
    LandscapeBrushSettings settings;
    settings.tool = tool;
    settings.radius = radius;
    settings.falloff = 0.5f;
    settings.strength = 1.0f;
    return settings;
}

void settle(Scene& scene) { scene.transforms().resolve_all(); }

std::filesystem::path temp_scene_path(const char* name) {
    return test::process_temp_directory("whale-landscape-tests") / name;
}

Entity make_landscape_entity(Scene& scene, u32 resolution = 33, f32 size_meters = 100.0f,
                             f32 height_scale = 100.0f) {
    const Entity entity = scene.create_with_transform();
    scene.transforms().set_local(entity, Vec3::zero(), Quat::identity(), Vec3::one());
    LandscapeComponent landscape;
    landscape.reset(resolution, size_meters, height_scale);
    scene.registry().emplace<LandscapeComponent>(entity, std::move(landscape));
    return entity;
}

bool heights_all_zero(const LandscapeComponent& landscape) {
    return std::all_of(landscape.heights.begin(), landscape.heights.end(),
                       [](f32 value) { return value == 0.0f; });
}

bool heights_any_raised(const LandscapeComponent& landscape) {
    return std::any_of(landscape.heights.begin(), landscape.heights.end(),
                       [](f32 value) { return value > 0.0f; });
}

// Observer state is file-local because the guard uses a function pointer (no captures),
// which keeps every guarded state-machine entry point noexcept-safe.
LandscapeCleanupEvent g_last_cleanup_event = LandscapeCleanupEvent::GuardedRetarget;
Entity g_last_cleanup_entity = kInvalidEntity;
usize g_cleanup_observer_calls = 0;

void record_cleanup_event(LandscapeCleanupEvent event, Entity entity) {
    ++g_cleanup_observer_calls;
    g_last_cleanup_event = event;
    g_last_cleanup_entity = entity;
}

// The guard is per-editor and defaults OFF. RAII restores the previous guard value and
// zeroes the observer log so no case can leak an opt-in into a later case.
class ScopedCleanupGuard final {
public:
    explicit ScopedCleanupGuard(LandscapeEditor& editor, bool enabled) noexcept
        : editor_(editor), previous_(editor.cleanup_guard()) {
        editor_.cleanup_guard().reset();
        g_cleanup_observer_calls = 0;
        g_last_cleanup_entity = kInvalidEntity;
        editor_.set_cleanup_guard_observer(&record_cleanup_event);
        editor_.set_cleanup_guard_enabled(enabled);
    }

    ~ScopedCleanupGuard() { editor_.cleanup_guard() = previous_; }

    ScopedCleanupGuard(const ScopedCleanupGuard&) = delete;
    ScopedCleanupGuard& operator=(const ScopedCleanupGuard&) = delete;

private:
    LandscapeEditor& editor_;
    LandscapeCleanupGuard previous_;
};

} // namespace

TEST_CASE(landscape_reset_grid_mapping_and_sampling) {
    LandscapeComponent landscape;
    landscape.reset(9, 100.0f, 100.0f);
    REQUIRE(landscape.valid());
    CHECK(landscape.resolution == 9u);
    CHECK(landscape.texel_count() == 81u);
    CHECK_NEAR(landscape.grid_step_meters(), 12.5f, 1.0e-4f);
    CHECK_NEAR(landscape.half_size_meters(), 50.0f, 1.0e-4f);
    CHECK_NEAR(landscape.sample_height(0.0f, 0.0f), 0.0f, 1.0e-5f);
    CHECK_NEAR(landscape.layer_weight(0, 4, 4), 1.0f, 1.0e-5f);
    CHECK_NEAR(landscape.layer_weight(2, 4, 4), 0.0f, 1.0e-5f);

    // x ramp across the heightfield.
    for (u32 y = 0; y < 9; ++y) {
        for (u32 x = 0; x < 9; ++x) {
            landscape.heights[landscape.index(x, y)] = static_cast<f32>(x) / 8.0f;
        }
    }
    CHECK_NEAR(landscape.sample_height(-50.0f, 0.0f), 0.0f, 1.0e-4f);
    CHECK_NEAR(landscape.sample_height(0.0f, 0.0f), 50.0f, 1.0e-4f);
    CHECK_NEAR(landscape.sample_height(50.0f, 0.0f), 100.0f, 1.0e-4f);
    const Vec3 normal = landscape.sample_normal(0.0f, 0.0f);
    CHECK(normal.x < -0.5f);
    CHECK(normal.y > 0.5f);

    f32 grid_x = 0.0f;
    f32 grid_z = 0.0f;
    CHECK(landscape.world_to_grid(0.0f, 0.0f, grid_x, grid_z));
    CHECK_NEAR(grid_x, 4.0f, 1.0e-4f);
    CHECK(!landscape.world_to_grid(200.0f, 0.0f, grid_x, grid_z));
}

TEST_CASE(landscape_brush_falloff_is_monotonic) {
    CHECK_NEAR(landscape_brush_weight(0.0f, 10.0f, 0.5f), 1.0f, 1.0e-5f);
    CHECK_NEAR(landscape_brush_weight(5.0f, 10.0f, 0.5f), 1.0f, 1.0e-5f);
    const f32 shoulder = landscape_brush_weight(7.5f, 10.0f, 0.5f);
    CHECK(shoulder > 0.0f);
    CHECK(shoulder < 1.0f);
    CHECK_NEAR(landscape_brush_weight(10.0f, 10.0f, 0.5f), 0.0f, 1.0e-5f);
    CHECK_NEAR(landscape_brush_weight(20.0f, 10.0f, 0.5f), 0.0f, 1.0e-5f);

    // Zero falloff is a hard edge.
    CHECK_NEAR(landscape_brush_weight(9.9f, 10.0f, 0.0f), 1.0f, 1.0e-5f);
    CHECK_NEAR(landscape_brush_weight(10.1f, 10.0f, 0.0f), 0.0f, 1.0e-5f);

    // Linear falloff: the weight drops toward the rim.
    const f32 near_rim = landscape_brush_weight(9.0f, 10.0f, 1.0f);
    const f32 middle = landscape_brush_weight(5.0f, 10.0f, 1.0f);
    CHECK(near_rim < middle);
    CHECK(middle < 1.0f);
}

TEST_CASE(landscape_raycast_hits_heightfield) {
    LandscapeComponent landscape;
    landscape.reset(33, 100.0f, 100.0f);
    for (u32 y = 0; y < 33; ++y) {
        for (u32 x = 0; x < 33; ++x) {
            landscape.heights[landscape.index(x, y)] = static_cast<f32>(x) / 32.0f;
        }
    }

    const auto flat = raycast_landscape(landscape, down_ray(-50.0f, -50.0f));
    REQUIRE(flat.has_value());
    CHECK_NEAR(flat->position.y, 0.0f, 0.05f);

    const auto ramp = raycast_landscape(landscape, down_ray(25.0f, 0.0f));
    REQUIRE(ramp.has_value());
    const f32 expected = landscape.sample_height(25.0f, 0.0f);
    CHECK_NEAR(ramp->position.y, expected, 0.1f);
    CHECK_NEAR(ramp->position.x, 25.0f, 0.5f);
    CHECK(ramp->normal.x < 0.0f);

    // A ray above the terrain that never descends must miss.
    const Ray upward = make_ray(Vec3{0.0f, 500.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f});
    CHECK(!raycast_landscape(landscape, upward).has_value());
    const Ray sideways = make_ray(Vec3{-400.0f, 300.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f});
    CHECK(!raycast_landscape(landscape, sideways).has_value());
}

TEST_CASE(landscape_brush_preview_and_rings) {
    LandscapeComponent landscape;
    landscape.reset(33, 100.0f, 100.0f);
    LandscapeBrushSettings settings = brush_for(LandscapeTool::SculptRaise, 20.0f);
    const LandscapeBrushPreview preview =
        build_brush_preview(landscape, down_ray(0.0f, 0.0f), settings, 24);
    REQUIRE(preview.valid);
    CHECK(!preview.empty());
    CHECK(preview.min_x <= 16u);
    CHECK(preview.max_x >= 16u);
    CHECK(preview.outer_ring.size() == 25u);
    CHECK(preview.inner_ring.size() == 25u);
    CHECK_NEAR(preview.weight_at(0.0f, 0.0f), 1.0f, 1.0e-5f);
    CHECK_NEAR(preview.weight_at(25.0f, 0.0f), 0.0f, 1.0e-5f);

    // Miss above the terrain produces an invalid preview.
    const LandscapeBrushPreview miss =
        build_brush_preview(landscape, make_ray(Vec3{0.0f, 300.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}),
                            settings, 24);
    CHECK(!miss.valid);
}

TEST_CASE(landscape_sculpt_raise_lower_smooth_flatten) {
    LandscapeComponent landscape;
    landscape.reset(33, 100.0f, 100.0f);
    LandscapeBrushSettings settings = brush_for(LandscapeTool::SculptRaise, 20.0f);
    const LandscapeBrushPreview preview =
        build_brush_preview(landscape, down_ray(0.0f, 0.0f), settings, 24);
    REQUIRE(preview.valid);

    const LandscapeDabResult raised = apply_brush_dab(landscape, settings, preview);
    CHECK(raised.changed);
    CHECK(raised.texels > 0u);
    const f32 after_raise = height_at_center(landscape);
    CHECK(after_raise > 0.0f);
    CHECK_NEAR(landscape.layer_weight(0, 16, 16), 1.0f, 1.0e-5f);

    settings.tool = LandscapeTool::SculptLower;
    const LandscapeDabResult lowered = apply_brush_dab(landscape, settings, preview);
    CHECK(lowered.changed);
    CHECK(height_at_center(landscape) < after_raise);

    // Smooth flattens a sharp spike.
    landscape.heights[landscape.index(16, 16)] = 1.0f;
    settings.tool = LandscapeTool::SculptSmooth;
    settings.strength = 0.8f;
    apply_brush_dab(landscape, settings, preview);
    CHECK(height_at_center(landscape) < 1.0f);

    // Flatten pulls the center toward the stroke target.
    landscape.heights[landscape.index(16, 16)] = 0.9f;
    settings.tool = LandscapeTool::SculptFlatten;
    settings.strength = 1.0f;
    settings.flatten_height = 0.25f;
    apply_brush_dab(landscape, settings, preview);
    CHECK_NEAR(height_at_center(landscape), 0.25f, 1.0e-4f);

    // Raise clamps at 1 after enough dabs.
    settings.tool = LandscapeTool::SculptRaise;
    for (u32 dab = 0; dab < 500; ++dab) {
        apply_brush_dab(landscape, settings, preview);
    }
    CHECK_NEAR(height_at_center(landscape), 1.0f, 1.0e-5f);
}

TEST_CASE(landscape_splat_paint_keeps_normalized_weights) {
    LandscapeComponent landscape;
    landscape.reset(33, 100.0f, 100.0f);
    LandscapeBrushSettings settings = brush_for(LandscapeTool::PaintLayer, 20.0f);
    settings.layer = 2;
    settings.strength = 1.0f;
    settings.falloff = 0.0f; // hard edge so the center reaches the target in one dab
    const LandscapeBrushPreview preview =
        build_brush_preview(landscape, down_ray(0.0f, 0.0f), settings, 24);
    REQUIRE(preview.valid);

    const LandscapeDabResult painted = apply_brush_dab(landscape, settings, preview);
    CHECK(painted.changed);
    CHECK(landscape.layer_weight(2, 16, 16) > 0.99f);
    f32 sum = 0.0f;
    for (u32 layer = 0; layer < kLandscapeLayerCount; ++layer) {
        sum += landscape.layer_weight(layer, 16, 16);
    }
    CHECK_NEAR(sum, 1.0f, 1.0e-4f);

    // Erasing layer 2 gives the weight back to the remaining layers.
    settings.invert = true;
    apply_brush_dab(landscape, settings, preview);
    CHECK(landscape.layer_weight(2, 16, 16) < 0.01f);
    CHECK(landscape.layer_weight(0, 16, 16) > 0.3f);

    // Sampling is normalized too.
    const auto sampled = landscape.sample_splat(0.0f, 0.0f);
    f32 sampled_sum = 0.0f;
    for (const f32 weight : sampled) {
        sampled_sum += weight;
    }
    CHECK_NEAR(sampled_sum, 1.0f, 1.0e-4f);
}

TEST_CASE(landscape_stroke_undo_redo_matches_before_and_after) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    const Entity entity = editor.create_landscape(33, 100.0f, 100.0f);
    settle(scene);
    REQUIRE(editor.has_landscape());
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));

    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.begin_stroke());
    CHECK(editor.apply_stroke(down_ray(-10.0f, 0.0f)));
    CHECK(editor.apply_stroke(down_ray(0.0f, 0.0f)));
    CHECK(editor.apply_stroke(down_ray(10.0f, 0.0f)));
    CHECK(editor.end_stroke());
    CHECK(undo.can_undo());
    CHECK(undo.undo_name().find("Landscape") != std::string_view::npos);
    CHECK(document.dirty());

    const std::vector<f32> painted = editor.component()->heights;
    REQUIRE(std::any_of(painted.begin(), painted.end(), [](f32 value) { return value > 0.0f; }));

    REQUIRE(undo.undo());
    const std::vector<f32>& restored = editor.component()->heights;
    CHECK(std::all_of(restored.begin(), restored.end(), [](f32 value) { return value == 0.0f; }));

    REQUIRE(undo.redo());
    const std::vector<f32>& redone = editor.component()->heights;
    REQUIRE(redone.size() == painted.size());
    for (usize index = 0; index < painted.size(); ++index) {
        CHECK(redone[index] == painted[index]);
    }
    CHECK(scene.registry().valid(entity));
}

TEST_CASE(landscape_cancel_stroke_restores_terrain) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    editor.create_landscape(33, 100.0f, 100.0f);
    settle(scene);
    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(0.0f, 0.0f)));
    editor.cancel_stroke();
    CHECK(!undo.can_undo());
    CHECK(std::all_of(editor.component()->heights.begin(), editor.component()->heights.end(),
                      [](f32 value) { return value == 0.0f; }));
}

TEST_CASE(landscape_scene_save_load_roundtrip) {
    const std::filesystem::path path = temp_scene_path("whale_landscape_roundtrip.whalescene");
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);

    const f32 heights[2] = {0.25f, 0.75f};
    {
        Scene scene;
        SceneDocument document(scene);
        UndoStack undo;
        document.set_external_components({make_landscape_codec(scene)});
        LandscapeEditor editor(scene, undo, document);
        editor.create_landscape(33, 100.0f, 120.0f);
        editor.component()->heights[editor.component()->index(16, 16)] = heights[0];
        editor.component()->heights[editor.component()->index(3, 7)] = heights[1];
        editor.component()->splat[2][editor.component()->index(16, 16)] = 0.6f;
        editor.component()->splat[0][editor.component()->index(16, 16)] = 0.4f;
        editor.component()->foliage_types.push_back(
            FoliageType{"assets/foliage/pine.kmesh", 12.0f, 1.5f, 0.8f, 1.3f});
        editor.component()->foliage_instances.push_back(
            std::vector<FoliageInstance>{FoliageInstance{{1.0f, 2.0f, -3.0f}, 0.5f, 1.1f}});
        settle(scene);
        std::string error;
        REQUIRE(document.save_as(path, &error));
        CHECK(error.empty());
    }

    {
        Scene scene;
        SceneDocument document(scene);
        document.set_external_components({make_landscape_codec(scene)});
        std::string error;
        REQUIRE(document.open(path, &error));
        CHECK(error.empty());
        const LandscapeComponent* landscape = nullptr;
        for (Entity entity : scene.registry().entities()) {
            landscape = scene.registry().try_get<LandscapeComponent>(entity);
            if (landscape != nullptr) {
                break;
            }
        }
        REQUIRE(landscape != nullptr);
        CHECK(landscape->resolution == 33u);
        CHECK_NEAR(landscape->size_meters, 100.0f, 1.0e-3f);
        CHECK_NEAR(landscape->height_scale, 120.0f, 1.0e-3f);
        CHECK_NEAR(landscape->heights[landscape->index(16, 16)], heights[0], 1.0e-4f);
        CHECK_NEAR(landscape->heights[landscape->index(3, 7)], heights[1], 1.0e-4f);
        CHECK_NEAR(landscape->splat[2][landscape->index(16, 16)], 0.6f, 1.0f / 255.0f);
        REQUIRE(landscape->foliage_types.size() == 1u);
        CHECK(landscape->foliage_types[0].mesh == "assets/foliage/pine.kmesh");
        CHECK_NEAR(landscape->foliage_types[0].density, 12.0f, 1.0e-4f);
        REQUIRE(landscape->foliage_instances.size() == 1u);
        REQUIRE(landscape->foliage_instances[0].size() == 1u);
        CHECK_NEAR(landscape->foliage_instances[0][0].position.y, 2.0f, 1.0e-4f);
        CHECK_NEAR(landscape->foliage_instances[0][0].scale, 1.1f, 1.0e-4f);
    }
    std::filesystem::remove(path, remove_error);
}

TEST_CASE(landscape_codec_rejects_truncated_or_corrupt_payload) {
    LandscapeComponent landscape;
    landscape.reset(9, 100.0f, 100.0f);
    landscape.heights[landscape.index(4, 4)] = 0.5f;
    const std::vector<u8> payload = encode_landscape(landscape);
    REQUIRE(!payload.empty());

    LandscapeComponent decoded;
    REQUIRE(decode_landscape(decoded, payload));
    CHECK_NEAR(decoded.heights[decoded.index(4, 4)], 0.5f, 1.0e-4f);

    LandscapeComponent untouched;
    untouched.reset(5, 10.0f, 10.0f);
    std::vector<u8> truncated(payload.begin(), payload.end() - 1);
    CHECK(!decode_landscape(untouched, truncated));
    CHECK(untouched.resolution == 5u);

    std::vector<u8> corrupt = payload;
    corrupt[0] = 0xFF;
    CHECK(!decode_landscape(untouched, corrupt));
}

TEST_CASE(landscape_foliage_scatter_erase_and_determinism) {
    LandscapeComponent a;
    a.reset(65, 200.0f, 50.0f);
    a.foliage_types.push_back(FoliageType{"grass", 1000.0f, 0.5f, 0.8f, 1.2f});
    a.foliage_instances.emplace_back();
    LandscapeComponent b = a;

    u64 rng_a = 1234u;
    const u32 added_a = scatter_foliage_dab(a, 0, Vec3{0.0f, 0.0f, 0.0f}, 30.0f, 1.0f, rng_a);
    u64 rng_b = 1234u;
    const u32 added_b = scatter_foliage_dab(b, 0, Vec3{0.0f, 0.0f, 0.0f}, 30.0f, 1.0f, rng_b);
    CHECK(added_a > 0u);
    CHECK(added_a == added_b);
    REQUIRE(a.foliage_instances[0].size() == added_a);
    for (usize index = 0; index < a.foliage_instances[0].size(); ++index) {
        const FoliageInstance& instance = a.foliage_instances[0][index];
        CHECK_NEAR(instance.position.y, a.sample_height(instance.position.x, instance.position.z),
                   1.0e-5f);
        CHECK(instance.scale >= 0.8f);
        CHECK(instance.scale <= 1.2f);
        CHECK(instance.position.x >= -30.5f && instance.position.x <= 30.5f);
        CHECK(instance.position.z >= -30.5f && instance.position.z <= 30.5f);
    }

    // Strength 1 with a hard edge removes everything inside the brush.
    u64 rng_erase = 99u;
    const u32 removed =
        erase_foliage_dab(a, 0, Vec3{0.0f, 0.0f, 0.0f}, 40.0f, 0.0f, 1.0f, rng_erase);
    CHECK(removed == added_a);
    CHECK(a.foliage_instances[0].empty());
}

TEST_CASE(landscape_foliage_fill_reaches_gate_counts) {
    LandscapeComponent landscape;
    landscape.reset(65, 400.0f, 50.0f);
    landscape.foliage_types.push_back(FoliageType{"grass", 1000.0f, 0.75f, 0.5f, 1.5f});
    landscape.foliage_instances.emplace_back();
    const u32 added = fill_foliage(landscape, 0, 10000, 777u);
    CHECK(added == 10000u);
    CHECK(landscape.foliage_instances[0].size() == 10000u);

    // No pair violates the minimum radius (brute force over a sample of the set).
    const f32 min_radius = landscape.foliage_types[0].min_radius;
    const f32 min_sq = min_radius * min_radius;
    usize violations = 0;
    for (usize i = 0; i < landscape.foliage_instances[0].size(); i += 97) {
        for (usize j = i + 1; j < landscape.foliage_instances[0].size(); j += 89) {
            const Vec3 delta = landscape.foliage_instances[0][i].position -
                               landscape.foliage_instances[0][j].position;
            if (delta.x * delta.x + delta.z * delta.z < min_sq) {
                ++violations;
            }
        }
    }
    CHECK(violations == 0u);
}

TEST_CASE(landscape_foliage_paint_stroke_undo) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    editor.create_landscape(65, 200.0f, 50.0f);
    settle(scene);
    const u32 type = editor.add_foliage_type(FoliageType{"grass", 2000.0f, 0.5f, 0.8f, 1.2f});
    REQUIRE(type == 0u);

    editor.brush() = brush_for(LandscapeTool::FoliagePaint, 40.0f);
    editor.brush().foliage_type = type;
    editor.brush().foliage_pressure = 1.0f;
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    for (u32 dab = 0; dab < 4; ++dab) {
        CHECK(editor.apply_stroke(down_ray(static_cast<f32>(dab) * 10.0f, 0.0f)));
    }
    CHECK(editor.end_stroke());
    const usize painted = editor.foliage_count();
    CHECK(painted > 0u);

    REQUIRE(undo.undo());
    CHECK(editor.foliage_count() == 0u);
    REQUIRE(undo.redo());
    CHECK(editor.foliage_count() == painted);

    // Erase the painted patch.
    editor.brush().tool = LandscapeTool::FoliageErase;
    editor.brush().radius = 100.0f;
    editor.brush().falloff = 0.0f;
    editor.brush().strength = 1.0f;
    REQUIRE(editor.update_preview(down_ray(10.0f, 0.0f, 500.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(10.0f, 0.0f, 500.0f)));
    CHECK(editor.end_stroke());
    CHECK(editor.foliage_count() == 0u);
    REQUIRE(undo.undo());
    CHECK(editor.foliage_count() == painted);
}

TEST_CASE(landscape_paged_bridge_shares_world_sampling) {
    LandscapeComponent landscape;
    landscape.reset(33, 128.0f, 64.0f);
    for (u32 y = 0; y < 33; ++y) {
        for (u32 x = 0; x < 33; ++x) {
            landscape.heights[landscape.index(x, y)] =
                static_cast<f32>(x + y) / 64.0f;
        }
    }
    const terrain::PagedHeightfield field = landscape.to_paged_heightfield();
    REQUIRE(field.valid());
    CHECK(field.width() == 33u);
    CHECK(field.height() == 33u);
    CHECK(field.spacing() > 0.0f);

    bool matches = true;
    for (u32 index = 0; index < 16; ++index) {
        const f32 world_x = -56.0f + static_cast<f32>(index) * 7.0f;
        const f32 world_z = 44.0f - static_cast<f32>(index) * 5.0f;
        matches = matches && std::fabs(field.sample_height(world_x, world_z) -
                                       landscape.sample_height(world_x, world_z)) <= 1.0e-4f;
    }
    CHECK(matches);

    // Shipping a paged field back into the authoring component keeps the same samples.
    LandscapeComponent roundtrip;
    REQUIRE(roundtrip.from_paged_heightfield(field));
    CHECK(roundtrip.resolution == landscape.resolution);
    CHECK_NEAR(roundtrip.sample_height(0.0f, 0.0f), landscape.sample_height(0.0f, 0.0f),
               1.0e-4f);
}

TEST_CASE(landscape_one_kilometer_paint_fill_undo_save) {
    const std::filesystem::path path = temp_scene_path("whale_landscape_1km.whalescene");
    std::error_code remove_error;
    std::filesystem::remove(path, remove_error);

    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    document.set_external_components({make_landscape_codec(scene)});
    LandscapeEditor editor(scene, undo, document);
    editor.create_landscape(512, 1000.0f, 250.0f);
    settle(scene);
    REQUIRE(editor.has_landscape());
    CHECK_NEAR(editor.component()->grid_step_meters(), 1000.0f / 511.0f, 1.0e-3f);

    editor.brush() = brush_for(LandscapeTool::SculptRaise, 40.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    for (u32 dab = 0; dab < 24; ++dab) {
        CHECK(editor.apply_dab_at(Vec3{-220.0f + static_cast<f32>(dab) * 20.0f, 0.0f,
                                       60.0f}));
    }
    CHECK(editor.end_stroke());

    const f32 tallest = *std::max_element(editor.component()->heights.begin(),
                                          editor.component()->heights.end());
    CHECK(tallest > 0.0f);

    const u32 type = editor.add_foliage_type(FoliageType{"grass", 200.0f, 1.0f, 0.7f, 1.3f});
    CHECK(editor.fill_foliage_type(type, 10000) == 10000u);
    CHECK(editor.foliage_count() == 10000u);

    REQUIRE(undo.undo());
    CHECK(editor.foliage_count() == 0u);
    REQUIRE(undo.redo());
    CHECK(editor.foliage_count() == 10000u);

    std::string error;
    REQUIRE(document.save_as(path, &error));
    CHECK(error.empty());

    Scene loaded_scene;
    SceneDocument loaded_document(loaded_scene);
    loaded_document.set_external_components({make_landscape_codec(loaded_scene)});
    REQUIRE(loaded_document.open(path, &error));
    CHECK(error.empty());

    const LandscapeComponent* loaded = nullptr;
    for (Entity entity : loaded_scene.registry().entities()) {
        loaded = loaded_scene.registry().try_get<LandscapeComponent>(entity);
        if (loaded != nullptr) {
            break;
        }
    }
    REQUIRE(loaded != nullptr);
    CHECK(loaded->resolution == 512u);
    CHECK_NEAR(loaded->size_meters, 1000.0f, 1.0e-2f);
    CHECK_NEAR(*std::max_element(loaded->heights.begin(), loaded->heights.end()), tallest,
               1.0f / 65535.0f);
    CHECK(loaded->foliage_instances[0].size() == 10000u);

    std::filesystem::remove(path, remove_error);
}

TEST_CASE(landscape_layer_names_match_the_renderer_splat_order) {
    // 0 grass/base, 1 rock/slope, 2 dirt/low, 3 snow/high, matching
    // renderer::LandscapeDesc's default layers.
    CHECK(std::string(landscape_layer_name(0)) == "Grass");
    CHECK(std::string(landscape_layer_name(1)) == "Rock");
    CHECK(std::string(landscape_layer_name(2)) == "Dirt");
    CHECK(std::string(landscape_layer_name(3)) == "Snow");
    CHECK(std::string(landscape_layer_name(4)) == "Unknown");
}

// --- Opt-in world-cleanup guard -------------------
// Whale has no world-cleanup delegate or spline-tool handle, so the owning target is
// checked at the existing state-machine entry points. Every case below restores the
// default-off gate on scope exit.

TEST_CASE(landscape_cleanup_guard_off_keeps_legacy_retarget_cancel) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    const Entity a = editor.create_landscape(33, 100.0f, 100.0f);
    const Entity b = make_landscape_entity(scene);
    settle(scene);

    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(0.0f, 0.0f)));
    CHECK(editor.stroke_active());
    CHECK(editor.stroke_snapshot_valid());

    editor.set_target(b);
    CHECK(editor.stroke_active()); // v1 latch survives the retarget
    CHECK(editor.cancel_stroke()); // and restores the A snapshot onto B
    CHECK(!editor.stroke_active());

    CHECK(editor.guarded_retargets() == 0u);
    CHECK(editor.target_cleanups() == 0u);
    CHECK(editor.ignored_foreign_cleanups() == 0u);
    CHECK(undo.undo_size() == 0u);
    const LandscapeComponent* painted = scene.registry().try_get<LandscapeComponent>(b);
    REQUIRE(painted != nullptr);
    // v1 copies A's pre-stroke snapshot (all zeros) onto B, so B stays flat —
    // that is exactly the legacy wrong-target restore the guard prevents.
    CHECK(heights_all_zero(*painted));
    const LandscapeComponent* source = scene.registry().try_get<LandscapeComponent>(a);
    REQUIRE(source != nullptr);
    CHECK(heights_any_raised(*source));
}

TEST_CASE(landscape_cleanup_guard_retarget_abandons_stale_stroke) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    (void)editor.create_landscape(33, 100.0f, 100.0f);
    const Entity b = make_landscape_entity(scene);
    settle(scene);

    ScopedCleanupGuard gate(editor, true);
    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(0.0f, 0.0f)));

    editor.set_target(b);
    CHECK(!editor.stroke_active());
    CHECK(!editor.stroke_snapshot_valid());
    CHECK(!editor.cancel_stroke()); // no stale snapshot left to restore
    CHECK(editor.guarded_retargets() == 1u);
    CHECK(editor.target_cleanups() == 0u);
    CHECK(undo.undo_size() == 0u);

    // Same-target retarget under the gate is a no-op: no second guard event.
    editor.set_target(b);
    CHECK(editor.guarded_retargets() == 1u);
    CHECK(editor.target() == b);

    const LandscapeComponent* fresh = scene.registry().try_get<LandscapeComponent>(b);
    REQUIRE(fresh != nullptr);
    CHECK(heights_all_zero(*fresh)); // the undelivered A dab never landed on B
    CHECK(g_cleanup_observer_calls == 1u);
    CHECK(g_last_cleanup_event == LandscapeCleanupEvent::GuardedRetarget);
}

TEST_CASE(landscape_cleanup_guard_dead_target_deactivates_tool) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    const Entity a = editor.create_landscape(33, 100.0f, 100.0f);
    settle(scene);

    ScopedCleanupGuard gate(editor, true);
    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(0.0f, 0.0f)));
    editor.set_editing(true);
    REQUIRE(scene.destroy(a));

    CHECK(!editor.update_preview(down_ray(0.0f, 0.0f)));
    CHECK(!editor.stroke_active());
    CHECK(!editor.editing());
    CHECK(!editor.preview().valid);
    CHECK(!editor.stroke_snapshot_valid());
    CHECK(!editor.cancel_stroke());
    CHECK(editor.target() == kInvalidEntity);
    CHECK(editor.target_cleanups() == 1u);
    CHECK(editor.guarded_retargets() == 0u);
    CHECK(editor.dirty_updates() == 0u); // dead target publishes no dirty change
    CHECK(undo.undo_size() == 0u);
    CHECK(g_cleanup_observer_calls == 1u);
    CHECK(g_last_cleanup_event == LandscapeCleanupEvent::TargetCleanup);
    CHECK(g_last_cleanup_entity == a);
}

TEST_CASE(landscape_cleanup_guard_fill_unblocked_by_stale_latch) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    (void)editor.create_landscape(65, 400.0f, 50.0f);
    const Entity b = make_landscape_entity(scene, 65, 400.0f, 50.0f);
    settle(scene);

    // Build the stale latch with the gate OFF: a stroke on A, then a legacy retarget
    // to B leaves stroke_active_ true with A's snapshot behind it.
    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    editor.set_target(b);
    REQUIRE(editor.stroke_active());
    REQUIRE(editor.add_foliage_type(
                FoliageType{"assets/foliage/grass.kmesh", 2000.0f, 0.5f, 0.8f, 1.2f}) == 0u);

    ScopedCleanupGuard gate(editor, true);
    CHECK(editor.fill_foliage_type(0, 10000) > 0u); // latch ignored under the gate
    CHECK(editor.stroke_active());                  // the latch is left intact

    editor.set_cleanup_guard_enabled(false);
    CHECK(editor.fill_foliage_type(0, 10000) == 0u); // v1 parity restored
}

TEST_CASE(landscape_cleanup_guard_ignores_foreign_target_invalidation) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    const Entity a = editor.create_landscape(33, 100.0f, 100.0f);
    const Entity b = make_landscape_entity(scene);
    settle(scene);

    ScopedCleanupGuard gate(editor, true);
    editor.set_target(b); // A is remembered but no longer the owning target
    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(0.0f, 0.0f)));
    CHECK(editor.stroke_active());

    REQUIRE(scene.destroy(a));
    CHECK(editor.apply_stroke(down_ray(10.0f, 0.0f))); // B's stroke keeps running
    CHECK(editor.stroke_active());
    CHECK(editor.target() == b);
    CHECK(editor.target_cleanups() == 0u);
    CHECK(editor.ignored_foreign_cleanups() == 1u);
    CHECK(editor.end_stroke());
    CHECK(undo.undo_size() == 1u);
    CHECK(g_cleanup_observer_calls == 1u);
    CHECK(g_last_cleanup_event == LandscapeCleanupEvent::IgnoredForeignCleanup);
    CHECK(g_last_cleanup_entity == a);
}

TEST_CASE(landscape_cleanup_guard_retarget_then_fresh_stroke_undo_parity) {
    Scene scene;
    SceneDocument document(scene);
    UndoStack undo;
    LandscapeEditor editor(scene, undo, document);
    const Entity a = editor.create_landscape(33, 100.0f, 100.0f);
    const Entity b = make_landscape_entity(scene);
    settle(scene);

    ScopedCleanupGuard gate(editor, true);
    editor.brush() = brush_for(LandscapeTool::SculptRaise, 20.0f);
    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(0.0f, 0.0f)));
    editor.set_target(b); // guarded: abandons A's stroke without an undo entry
    CHECK(editor.guarded_retargets() == 1u);
    CHECK(editor.dirty_updates() == 0u);

    // A keeps the dab that was already applied to it; what must stay byte-identical is
    // A after the retarget, because the fresh stroke belongs to B alone.
    const LandscapeComponent* at_retarget = scene.registry().try_get<LandscapeComponent>(a);
    REQUIRE(at_retarget != nullptr);
    const std::vector<u8> a_bytes = encode_landscape(*at_retarget);

    REQUIRE(editor.update_preview(down_ray(0.0f, 0.0f)));
    REQUIRE(editor.begin_stroke());
    REQUIRE(editor.apply_stroke(down_ray(0.0f, 0.0f)));
    CHECK(editor.end_stroke());
    CHECK(undo.undo_size() == 1u);
    CHECK(editor.dirty_updates() == 1u);
    CHECK(editor.target_cleanups() == 0u);

    const LandscapeComponent* untouched_a = scene.registry().try_get<LandscapeComponent>(a);
    REQUIRE(untouched_a != nullptr);
    CHECK(encode_landscape(*untouched_a) == a_bytes);
}

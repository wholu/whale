#include <cmath>
#include <set>
#include <string>
#include <vector>

#include "whale/visage/Face.h"
#include "whale/visage/Morph.h"
#include "whale/math/Mat4.h"
#include "test_framework.h"

using namespace whale;

namespace {

anim::MorphSet make_two_target_set() {
    anim::MorphSet set;
    set.vertex_count = 3;
    anim::MorphTarget up;
    up.name = "up";
    up.name_hash = anim::hash_name(up.name);
    up.vertex_offset = 0;
    up.deltas.assign(3, anim::MorphDelta{});
    up.deltas[0].position = {0.0f, 1.0f, 0.0f};
    up.deltas[1].position = {0.0f, 1.0f, 0.0f};
    up.lod_mask = 0x01;
    anim::MorphTarget side;
    side.name = "side";
    side.name_hash = anim::hash_name(side.name);
    side.vertex_offset = 1;
    side.deltas.assign(2, anim::MorphDelta{});
    side.deltas[0].position = {1.0f, 0.0f, 0.0f};
    side.lod_mask = 0x03;
    set.targets.push_back(up);
    set.targets.push_back(side);
    return set;
}

} // namespace

TEST_CASE(morph_weights_combine_override_and_additive) {
    const f32 base_values[] = {0.2f, 0.5f, 1.0f};
    const f32 layer_values[] = {0.3f, 0.9f, 0.1f};
    f32 out[3]{};

    anim::combine_morph_weights(base_values, layer_values, anim::MorphCombine::Override, out);
    CHECK_NEAR(out[0], 0.3f, 1.0e-6f);
    CHECK_NEAR(out[1], 0.9f, 1.0e-6f);
    CHECK_NEAR(out[2], 0.1f, 1.0e-6f);

    anim::combine_morph_weights(base_values, layer_values, anim::MorphCombine::Additive, out);
    CHECK_NEAR(out[0], 0.5f, 1.0e-6f);
    CHECK_NEAR(out[1], 1.0f, 1.0e-6f);
    CHECK_NEAR(out[2], 1.0f, 1.0e-6f); // clamped

 // A shorter layer is a no-op for additive and keeps the base for override.
    const f32 short_layer[] = {0.1f};
    anim::combine_morph_weights(base_values, short_layer, anim::MorphCombine::Additive, out);
    CHECK_NEAR(out[0], 0.3f, 1.0e-6f);
    CHECK_NEAR(out[1], 0.5f, 1.0e-6f);
    anim::combine_morph_weights(base_values, short_layer, anim::MorphCombine::Override, out);
    CHECK_NEAR(out[0], 0.1f, 1.0e-6f);
    CHECK_NEAR(out[1], 0.5f, 1.0e-6f);

 // Non-finite layer values are treated as zero.
    const f32 bad_layer[] = {std::nanf(""), INFINITY, -INFINITY};
    anim::combine_morph_weights(base_values, bad_layer, anim::MorphCombine::Additive, out);
    CHECK_NEAR(out[0], 0.2f, 1.0e-6f);
    CHECK_NEAR(out[1], 0.5f, 1.0e-6f);
    CHECK_NEAR(out[2], 1.0f, 1.0e-6f);
}

TEST_CASE(face_registry_has_40_named_shapes_in_eight_regions) {
    REQUIRE(anim::kFaceShapes.size() >= 40);
    CHECK(anim::kFaceShapes.size() == anim::kFaceShapeCount);
    std::set<std::string> names;
    std::array<u32, anim::kFaceRegionCount> per_region{};
    for (const anim::FaceShape& shape : anim::kFaceShapes) {
        CHECK(!shape.name.empty());
        CHECK(names.insert(std::string(shape.name)).second);
        const usize region = static_cast<usize>(shape.region);
        REQUIRE(region < per_region.size());
        ++per_region[region];
        const anim::FaceShape* found = anim::find_face_shape(shape.name);
        REQUIRE(found != nullptr);
        CHECK(found->name == shape.name);
        CHECK(found->region == shape.region);
        CHECK(anim::face_shape_index(shape.name) ==
              static_cast<u8>(&shape - anim::kFaceShapes.data()));
        CHECK(std::string(anim::face_region_name(shape.region)) != "unknown");
    }
    for (u32 count : per_region) {
        CHECK(count >= 4);
    }
    CHECK(anim::find_face_shape("does_not_exist") == nullptr);
}

TEST_CASE(face_expressions_resolve_and_clamp) {
    CHECK(anim::find_face_expression("smile") != nullptr);
    CHECK(anim::find_face_expression("not_an_expression") == nullptr);
    for (const anim::FaceExpression& expression : anim::kFaceExpressions) {
        CHECK(!expression.name.empty());
        for (const anim::FaceKey& key : expression.keys) {
            CHECK(key.shape < anim::kFaceShapeCount);
            CHECK(key.weight >= 0.0f && key.weight <= 1.0f);
        }
        anim::FaceWeights weights;
        anim::apply_face_expression(expression, weights);
        for (const f32 value : weights.values) {
            CHECK(std::isfinite(value));
            CHECK(value >= 0.0f && value <= 1.0f);
        }
    }
}

TEST_CASE(blink_and_saccade_are_deterministic) {
    anim::ProceduralFaceParams params;
    const anim::ProceduralFaceState a = anim::evaluate_procedural_face(1.234, params, 42, nullptr);
    const anim::ProceduralFaceState b = anim::evaluate_procedural_face(1.234, params, 42, nullptr);
    CHECK_NEAR(a.left_blink, b.left_blink, 0.0f);
    CHECK_NEAR(a.right_blink, b.right_blink, 0.0f);
    CHECK_NEAR(a.gaze.x, b.gaze.x, 0.0f);
    CHECK_NEAR(a.gaze.y, b.gaze.y, 0.0f);
    CHECK_NEAR(a.breath, b.breath, 0.0f);

    bool different = false;
    for (f64 time = 0.0; time < 12.0; time += 0.25) {
        const anim::ProceduralFaceState left = anim::evaluate_procedural_face(time, params, 17, nullptr);
        const anim::ProceduralFaceState right = anim::evaluate_procedural_face(time, params, 18, nullptr);
        CHECK(left.left_blink >= 0.0f && left.left_blink <= 1.0f);
        CHECK(left.right_blink >= 0.0f && left.right_blink <= 1.0f);
        CHECK(std::isfinite(left.gaze.x) && std::isfinite(left.gaze.y));
        CHECK(std::fabs(left.gaze.x) <= params.saccade.yaw_amplitude + 1.0e-5f);
        CHECK(std::fabs(left.gaze.y) <= params.saccade.pitch_amplitude + 1.0e-5f);
        if (std::fabs(left.left_blink - right.left_blink) > 1.0e-4f ||
            std::fabs(left.gaze.x - right.gaze.x) > 1.0e-4f) {
            different = true;
        }
    }
    CHECK(different);
 // A blink starts closed at t = 0 only after the close ramp begins; the
 // first sample must be open.
    CHECK(anim::blink_weight(0.0, params.blink, 17, 0) <= 1.0e-6f);
}

TEST_CASE(lip_flap_visemes_are_bounded_and_non_zero) {
    const anim::LipFlapTrack track = anim::make_demo_lip_flap_track();
    REQUIRE(!track.events.empty());
    REQUIRE(track.duration > 0.0f);
    bool saw_lip = false;
    for (f64 time = 0.0; time < static_cast<f64>(track.duration) * 2.0; time += 0.01) {
        anim::FaceWeights weights;
        anim::sample_lip_flap(track, time, weights, 1.0f);
        for (const f32 value : weights.values) {
            CHECK(std::isfinite(value));
            CHECK(value >= 0.0f && value <= 1.0f);
        }
        if (weights.get("jaw_open") > 0.0f || weights.get("lip_lower_down") > 0.0f) {
            saw_lip = true;
        }
    }
    CHECK(saw_lip);
}

TEST_CASE(visage_lip_flap_non_looping_track_advances_with_time) {
    anim::LipFlapTrack track;
    track.loop = false;
    track.duration = 2.0f;
    track.events.push_back({0.1f, 0.2f, anim::Phoneme::A});
    track.events.push_back({1.2f, 0.2f, anim::Phoneme::M});

    anim::FaceWeights early;
    anim::sample_lip_flap(track, 0.15, early, 1.0f);
    CHECK(early.get("jaw_open") > 0.0f);
    CHECK(early.get("lip_upper_down") == 0.0f);

    anim::FaceWeights late;
    anim::sample_lip_flap(track, 1.25, late, 1.0f);
    CHECK(late.get("lip_upper_down") > 0.0f);
    CHECK(late.get("lip_lower_up") > 0.0f);
    CHECK(late.get("jaw_open") == 0.0f);
}

TEST_CASE(morph_lod_retention_drops_detail_targets) {
    anim::MorphSet set = make_two_target_set();
    const f32 weights[] = {1.0f, 1.0f};
    anim::MorphVertex vertices[3]{};
    vertices[0].position = {0.0f, 0.0f, 0.0f};
    vertices[1].position = {0.0f, 0.0f, 0.0f};
    vertices[2].position = {0.0f, 0.0f, 0.0f};

    anim::MorphApplyStats stats;
    REQUIRE(anim::apply_morphs(set, weights, vertices, 0, &stats));
    CHECK_NEAR(vertices[0].position.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(vertices[1].position.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(vertices[1].position.x, 1.0f, 1.0e-6f); // "side" starts at vertex 1
    CHECK(stats.applied_targets == 2);

    vertices[0].position = {0.0f, 0.0f, 0.0f};
    vertices[1].position = {0.0f, 0.0f, 0.0f};
    REQUIRE(anim::apply_morphs(set, weights, vertices, 1, &stats));
    CHECK_NEAR(vertices[0].position.y, 0.0f, 1.0e-6f); // "up" is LOD0 only
    CHECK_NEAR(vertices[1].position.x, 1.0f, 1.0e-6f); // "side" survives LOD1
    CHECK(stats.applied_targets == 1);

    vertices[0].position = {0.0f, 0.0f, 0.0f};
    vertices[1].position = {0.0f, 0.0f, 0.0f};
    REQUIRE(anim::apply_morphs(set, weights, vertices, 2, &stats));
    CHECK_NEAR(vertices[0].position.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(vertices[1].position.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(vertices[0].position.y, 0.0f, 1.0e-6f);
    CHECK(stats.applied_targets == 0);
    CHECK(set.active_count(0) == 2);
    CHECK(set.active_count(1) == 1);
    CHECK(set.active_count(2) == 0);
}

TEST_CASE(morph_nan_guards_reject_bad_weights_and_deltas) {
    anim::MorphSet set = make_two_target_set();
    anim::MorphVertex vertices[3]{};
    const f32 bad_weights[] = {std::nanf(""), INFINITY};
    REQUIRE(anim::apply_morphs(set, bad_weights, vertices, 0, nullptr));
    for (const anim::MorphVertex& vertex : vertices) {
        CHECK(std::isfinite(vertex.position.x));
        CHECK(std::isfinite(vertex.position.y));
        CHECK(std::isfinite(vertex.position.z));
        CHECK(std::isfinite(vertex.normal.x));
        CHECK(std::isfinite(vertex.tangent.x));
    }

    anim::MorphSet invalid = make_two_target_set();
    invalid.targets[0].deltas[0].position.x = std::nanf("");
    std::string error;
    CHECK(!anim::validate_morph_set(invalid, &error));
    CHECK(!error.empty());

 // The runtime still skips a non-finite delta rather than poisoning the vertex.
    const f32 weights[] = {1.0f, 0.0f};
    vertices[0].position = {0.0f, 0.0f, 0.0f};
    REQUIRE(anim::apply_morphs(invalid, weights, vertices, 0, nullptr));
    CHECK(std::isfinite(vertices[0].position.x));
    CHECK(std::isfinite(vertices[0].position.y));

    anim::MorphSet duplicate = make_two_target_set();
    duplicate.targets[1].name = duplicate.targets[0].name;
    duplicate.targets[1].name_hash = duplicate.targets[0].name_hash;
    CHECK(!anim::validate_morph_set(duplicate, &error));
}

// Re-orthonormalization touches only the vertices the applied targets wrote.
// rule is that the derived pass visits the modified
// points rather than the whole span; the default here is the unchanged whole-span
// path, so this is an opt-in.
TEST_CASE(morph_renormalize_visits_only_the_touched_points) {
 // A 6-vertex set where one target writes vertices 0..2 and the other writes
 // 3..5, so the touched set is the whole span and the two paths must agree.
    anim::MorphSet whole = make_two_target_set();
    whole.vertex_count = 6;
    whole.targets[0].deltas.assign(3, anim::MorphDelta{});
    whole.targets[1].vertex_offset = 3;
    whole.targets[1].deltas.assign(3, anim::MorphDelta{});

    anim::MorphVertex defaulted[6]{};
    anim::MorphVertex selective[6]{};
    for (u32 index = 0; index < 6; ++index) {
 // A deliberately non-unit normal, so the difference is observable.
        defaulted[index].normal = {0.0f, 0.0f, 3.0f};
        selective[index].normal = {0.0f, 0.0f, 3.0f};
        defaulted[index].tangent = {2.0f, 0.0f, 0.0f};
        selective[index].tangent = {2.0f, 0.0f, 0.0f};
    }

    anim::MorphApplyStats default_stats;
    const f32 both[] = {1.0f, 1.0f};
    REQUIRE(anim::apply_morphs(whole, both, defaulted, 0, &default_stats));
    anim::MorphApplyStats selective_stats;
    REQUIRE(anim::apply_morphs(whole, both, selective, 0, &selective_stats, true, true));

 // Whole span: the default path reports the span size, the opt-in one reports
 // the touched set, and here they are the same number.
    CHECK(default_stats.vertices_renormalized == 6);
    CHECK(selective_stats.vertices_renormalized == 6);
    for (u32 index = 0; index < 6; ++index) {
        CHECK_NEAR(defaulted[index].normal.y, selective[index].normal.y, 0.0);
        CHECK_NEAR(defaulted[index].tangent.x, selective[index].tangent.x, 0.0);
    }

 // A partial set: only vertices 0..1 are written, so the opt-in path visits two
 // vertices and leaves the other four exactly as the caller supplied them.
    anim::MorphSet partial = make_two_target_set();
    partial.vertex_count = 6;
    const f32 weights[] = {1.0f, 0.0f};  // "side" is off, so it writes nothing
    for (u32 index = 0; index < 6; ++index) {
        selective[index].normal = {0.0f, 0.0f, 3.0f};
        selective[index].tangent = {2.0f, 0.0f, 0.0f};
    }
    anim::MorphApplyStats partial_stats;
    REQUIRE(anim::apply_morphs(partial, weights, selective, 0, &partial_stats, true, true));

    CHECK(partial_stats.vertices_touched == 3);  // "up" covers 0..2
    CHECK(partial_stats.vertices_renormalized == 3);
 // The untouched vertices keep the caller's non-unit normals verbatim.
    CHECK_NEAR(selective[3].normal.z, 3.0f, 0.0);
    CHECK_NEAR(selective[3].tangent.x, 2.0f, 0.0);
    CHECK_NEAR(selective[5].normal.z, 3.0f, 0.0);
 // The written vertices are unit length and orthonormal.
    for (u32 index = 0; index < 3; ++index) {
        CHECK_NEAR(length(selective[index].normal), 1.0f, 1.0e-6);
        CHECK_NEAR(length(selective[index].tangent), 1.0f, 1.0e-6);
        CHECK_NEAR(dot(selective[index].normal, selective[index].tangent), 0.0f, 1.0e-6);
    }

 // With renormalize off, nothing is visited at all.
    anim::MorphApplyStats off_stats;
    REQUIRE(anim::apply_morphs(partial, weights, selective, 0, &off_stats, false, true));
    CHECK(off_stats.vertices_renormalized == 0);

 // The selected-set entry point takes the same opt-in and reports the same
 // numbers, so the two call sites are one rule.
    anim::MorphActiveBudget budget;
    budget.max_active_targets = 2;
    budget.max_delta_ops = 1024;
    anim::MorphActiveSet active;
    anim::select_active_morphs(partial, weights, 0, budget, active);
    REQUIRE(active.targets.size() == 1);
    for (u32 index = 0; index < 6; ++index) {
        selective[index].normal = {0.0f, 0.0f, 3.0f};
        selective[index].tangent = {2.0f, 0.0f, 0.0f};
    }
    anim::MorphApplyStats selected_stats;
    REQUIRE(anim::apply_morphs_selected(partial, active, selective, true, &selected_stats, true));
    CHECK(selected_stats.vertices_renormalized == 3);
    CHECK_NEAR(selective[4].normal.z, 3.0f, 0.0);
    CHECK_NEAR(length(selective[0].normal), 1.0f, 1.0e-6);
}

// A non-finite position anywhere in the span forces the whole span, which is the reference's
// documented fallback: the position repair is a safety net, and skipping it would
// let a NaN survive in a vertex the touched set does not name.
TEST_CASE(morph_renormalize_touched_only_falls_back_for_a_nan_position) {
    anim::MorphSet set = make_two_target_set();
    const f32 weights[] = {1.0f, 0.0f};
    anim::MorphVertex vertices[3]{};
 // Vertex 2 is written by no target and carries a NaN position.
    vertices[0].position = {0.0f, 0.0f, 0.0f};
    vertices[1].position = {0.0f, 0.0f, 0.0f};
    vertices[2].position = {std::nanf(""), 0.0f, 0.0f};
    for (u32 index = 0; index < 3; ++index) {
        vertices[index].normal = {0.0f, 0.0f, 3.0f};
    }

    anim::MorphApplyStats stats;
    REQUIRE(anim::apply_morphs(set, weights, vertices, 0, &stats, true, true));

 // The whole span was visited, so the counter is the fallback's number and the
 // NaN position was repaired rather than left behind.
    CHECK(stats.vertices_renormalized == 3);
    CHECK(std::isfinite(vertices[2].position.x));
    CHECK_NEAR(vertices[2].position.x, 0.0f, 0.0);
    CHECK_NEAR(length(vertices[2].normal), 1.0f, 1.0e-6);
}

TEST_CASE(morphs_are_applied_before_skinning) {
    anim::MorphSet set = make_two_target_set();
    const f32 weights[] = {1.0f, 0.0f};
    anim::MorphVertex local[3]{};
    local[0].position = {0.0f, 0.0f, 0.0f};
    REQUIRE(anim::apply_morphs(set, weights, local, 0, nullptr));
    CHECK_NEAR(local[0].position.y, 1.0f, 1.0e-6f);

    const Vec4 joints[] = {{0.0f, 0.0f, 0.0f, 0.0f}};
    const Vec4 skin_weights[] = {{1.0f, 0.0f, 0.0f, 0.0f}};
    const Mat4 palette[] = {Mat4::translation({2.0f, 0.0f, 0.0f})};
    anim::MorphVertex out[1]{};
    anim::skin_morph_vertices(std::span<const anim::MorphVertex>(local, 1), joints, skin_weights,
                              palette, out);
    CHECK_NEAR(out[0].position.x, 2.0f, 1.0e-6f);
    CHECK_NEAR(out[0].position.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(out[0].position.z, 0.0f, 1.0e-6f);
}

TEST_CASE(face_rig_override_wins_over_procedural_layers) {
    anim::FaceRig rig;
    REQUIRE(rig.set_expression("smile"));
    rig.set_seed(7);
    rig.set_time(0.0);
    rig.set_override("brow_down_L", 0.9f);
    rig.evaluate();
    CHECK_NEAR(rig.weights().get("brow_down_L"), 0.9f, 1.0e-6f);
    CHECK(rig.weights().get("lip_corner_pull_L") > 0.0f);
    CHECK(rig.state().left_blink <= 1.0e-6f);
    rig.clear_overrides();
    rig.evaluate();
    CHECK_NEAR(rig.weights().get("brow_down_L"), 0.0f, 1.0e-6f);

 // Same time and seed must reproduce the full vector exactly.
    anim::FaceRig other;
    REQUIRE(other.set_expression("smile"));
    other.set_seed(7);
    other.set_time(0.0);
    other.evaluate();
    for (usize index = 0; index < anim::kFaceShapeCount; ++index) {
        CHECK_NEAR(rig.weights().values[index], other.weights().values[index], 0.0f);
    }
}

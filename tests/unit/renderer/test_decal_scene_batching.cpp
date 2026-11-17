// CPU-only subset of decal scene-extension batching

// See Decal.h for the exact Whale bit layout and the out-of-scope note.

#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/Decal.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

bool near(f32 a, f32 b, f32 tolerance = 1.0e-4f) {
    return std::abs(a - b) <= tolerance;
}

Mat4 floor_decal_transform(const Vec3& position) {
    return Mat4::translation(position) * Mat4::rotation_x(-1.57079632679f);
}

Frustum test_frustum() {
    const Mat4 projection = Mat4::perspective_rh_zo(1.04719755f, 16.0f / 9.0f, 0.1f, 100.0f);
    const Mat4 view = Mat4::look_at_rh({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    return Frustum::from_view_projection(projection * view);
}

// Determinant of an affine matrix's upper-left 3x3 (local copy so the header stays minimal).
f32 determinant3(const Mat4& m) {
    return m.m[0] * (m.m[5] * m.m[10] - m.m[9] * m.m[6]) -
           m.m[4] * (m.m[1] * m.m[10] - m.m[9] * m.m[2]) +
           m.m[8] * (m.m[1] * m.m[6] - m.m[5] * m.m[2]);
}

DecalSceneDesc with_meta(const DecalDesc& desc, u32 material, u32 group, u64 id) {
    DecalSceneDesc scene;
    scene.desc = desc;
    scene.effective_material_id = material;
    scene.group_id = group;
    scene.stable_id = id;
    return scene;
}

using BatchPrint = std::vector<std::pair<u64, std::vector<u64>>>;

BatchPrint fingerprint(const DecalBatchResult& result) {
    BatchPrint out;
    out.reserve(result.batch_count());
    for (const DecalBatch& batch : result.batches) {
        std::vector<u64> ids;
        ids.reserve(batch.records.size());
        for (const DecalBatchRecord& record : batch.records) {
            ids.push_back(record.stable_id);
        }
        out.emplace_back(batch.key.value, std::move(ids));
    }
    return out;
}

DecalDesc base_decal() {
    DecalDesc desc;
    desc.transform = floor_decal_transform({0.0f, 0.0f, 0.0f});
    desc.size = {1.0f, 1.0f, 0.3f};
    return desc;
}

} // namespace

// (1) Equal keys merge into one batch; sort/material/mirror differences split batches.
TEST_CASE(decal_scene_batch_key_groups_and_splits) {
    const DecalDesc base = base_decal();

    const DecalSceneDesc a = with_meta(base, 7, 2, 100);
    DecalSceneDesc b = with_meta(base, 7, 2, 101);
    b.desc.tint = {0.5f, 0.5f, 0.5f, 1.0f}; // same key, different content
    DecalSceneDesc c = with_meta(base, 7, 2, 102);
    c.desc.sort_order = 3;
    const DecalSceneDesc d = with_meta(base, 8, 2, 103); // material differs
    DecalSceneDesc e = with_meta(base, 7, 2, 104);
    e.desc.transform = base.transform * Mat4::scale({-1.0f, 1.0f, 1.0f}); // mirrored

    const std::array<DecalDesc, 5> descs = {a.desc, b.desc, c.desc, d.desc, e.desc};
    const std::array<DecalSceneDesc, 5> scenes = {a, b, c, d, e};
    const DecalBatchResult result = build_decal_batches(descs, scenes);

    CHECK(result.decal_count == 5);
    CHECK(result.mirrored_count == 1);
    CHECK(result.batch_count() == 4);
    CHECK(result.singleton_count == 0);
    CHECK(result.stable_id_min == 100);
    CHECK(result.stable_id_max == 104);

    REQUIRE(result.batches.size() == 4);
    REQUIRE(result.batches[0].records.size() == 2);
    CHECK(result.batches[0].records[0].stable_id == 100);
    CHECK(result.batches[0].records[1].stable_id == 101);
    CHECK(result.batches[0].key.material_id() == 7);
    CHECK(result.batches[0].key.group_id() == 2);
    CHECK(result.batches[0].key.sort_order() == 0);
    CHECK(!result.batches[0].key.mirrored());

    bool found_mirrored = false;
    for (const DecalBatch& batch : result.batches) {
        if (!batch.key.mirrored()) {
            continue;
        }
        found_mirrored = true;
        REQUIRE(batch.records.size() == 1);
        CHECK(batch.records[0].stable_id == 104);
        CHECK(batch.records[0].mirrored);
    }
    CHECK(found_mirrored);

    const DecalBatchKey key = make_decal_batch_key(a);
    CHECK(key.draw_in_game());
    CHECK(key.draw_in_editor());
    CHECK(!key.non_batchable());
    CHECK(key == result.batches[0].key);

    // No metadata: one decal is still one deterministic batch.
    const std::array<DecalDesc, 1> single_desc = {base};
    const DecalBatchResult single = build_decal_batches(single_desc);
    CHECK(single.decal_count == 1);
    REQUIRE(single.batch_count() == 1);
    REQUIRE(single.batches[0].records.size() == 1);
    CHECK(single.batches[0].records[0].stable_id == decal_stable_id(base));
    CHECK(build_decal_batches(std::span<const DecalDesc>{}).empty());
}

// (2) Permuting the input cannot change batch order or record order (pointer-free stable ids).
TEST_CASE(decal_scene_batch_permuted_input_is_deterministic) {
    const DecalDesc base = base_decal();
    std::vector<DecalDesc> decals;
    std::vector<DecalSceneDesc> scenes;
    for (u32 index = 0; index < 6; ++index) {
        DecalDesc variant = base;
        variant.sort_order = index % 2;
        variant.tint.x = 0.1f * static_cast<f32>(index + 1);
        decals.push_back(variant);
        scenes.push_back(with_meta(variant, 1 + (index % 2), index % 3,
                                   900ull - static_cast<u64>(index) * 7ull));
    }

    const BatchPrint expected = fingerprint(build_decal_batches(decals, scenes));
    REQUIRE(expected.size() >= 2);
    CHECK(expected.front().second.size() >= 1);

    const std::array<usize, 6> permutation = {4, 0, 5, 2, 1, 3};
    std::vector<DecalDesc> permuted_decals;
    std::vector<DecalSceneDesc> permuted_scenes;
    for (usize index : permutation) {
        permuted_decals.push_back(decals[index]);
        permuted_scenes.push_back(scenes[index]);
    }
    const BatchPrint permuted = fingerprint(build_decal_batches(permuted_decals, permuted_scenes));
    CHECK(permuted == expected);

    // Records inside every batch are ascending by stable id, not by input position.
    const DecalBatchResult result = build_decal_batches(permuted_decals, permuted_scenes);
    for (const DecalBatch& batch : result.batches) {
        for (usize i = 1; i < batch.records.size(); ++i) {
            CHECK(batch.records[i - 1].stable_id < batch.records[i].stable_id);
        }
    }
    CHECK(result.stable_id_min == 865ull);
    CHECK(result.stable_id_max == 900ull);
}

// (3) Owner-see / individually-addressed / non-batchable decals become singletons before grouping.
TEST_CASE(decal_scene_batch_owner_see_is_singleton) {
    const DecalDesc base = base_decal();
    const DecalSceneDesc normal = with_meta(base, 3, 1, 10);
    DecalSceneDesc owner_see = with_meta(base, 3, 1, 11);
    owner_see.owner_see = true;
    DecalSceneDesc individual = with_meta(base, 3, 1, 12);
    individual.individually_addressed = true;
    DecalSceneDesc non_batchable = with_meta(base, 3, 1, 13);
    non_batchable.non_batchable = true;

    const std::array<DecalDesc, 4> descs = {normal.desc, owner_see.desc, individual.desc,
                                            non_batchable.desc};
    const std::array<DecalSceneDesc, 4> scenes = {normal, owner_see, individual, non_batchable};
    const DecalBatchResult result = build_decal_batches(descs, scenes);

    CHECK(result.decal_count == 4);
    CHECK(result.singleton_count == 3);
    CHECK(result.batch_count() == 4);

    usize singleton_batches = 0;
    usize normal_batches = 0;
    bool saw_non_batchable_key = false;
    for (const DecalBatch& batch : result.batches) {
        REQUIRE(batch.records.size() == 1);
        if (batch.singleton()) {
            ++singleton_batches;
            CHECK(batch.records[0].singleton);
            saw_non_batchable_key = saw_non_batchable_key || batch.key.non_batchable();
        } else {
            ++normal_batches;
            CHECK(batch.records[0].stable_id == 10);
        }
    }
    CHECK(singleton_batches == 3);
    CHECK(normal_batches == 1);
    CHECK(saw_non_batchable_key);

    // Same key as a normal decal must not merge the owner-see decal into the group; only the
    // non-batchable decal carries the extra key bit.
    const DecalBatchKey shared_key = make_decal_batch_key(normal);
    for (const DecalBatch& batch : result.batches) {
        const u64 id = batch.records[0].stable_id;
        if (id == 13) {
            CHECK(batch.key.non_batchable());
        } else {
            CHECK(batch.key == shared_key);
        }
    }
}

// (4) View-independent list returns the same ids for cameras with disjoint frustums.
TEST_CASE(decal_scene_view_independent_list) {
    std::array<DecalDesc, 4> decals{};
    decals[0] = base_decal();
    decals[1] = base_decal();
    decals[1].transform = floor_decal_transform({1.0f, 0.0f, -1.0f});
    decals[2] = base_decal();
    decals[2].transform = floor_decal_transform({-1.0f, 0.0f, 1.0f});
    decals[3] = base_decal();
    decals[3].visible = false;

    DecalFrameState camera_a{{0.0f, 0.0f, 5.0f}, test_frustum()};
    const Mat4 projection = Mat4::perspective_rh_zo(1.04719755f, 16.0f / 9.0f, 0.1f, 100.0f);
    const Mat4 view_b = Mat4::look_at_rh({100.0f, 0.0f, 0.0f}, {101.0f, 0.0f, 0.0f},
                                         {0.0f, 1.0f, 0.0f});
    DecalFrameState camera_b{{100.0f, 0.0f, 0.0f},
                             Frustum::from_view_projection(projection * view_b)};

    const DecalViewList list_a = build_view_independent_decal_list(decals, {}, &camera_a);
    const DecalViewList list_b = build_view_independent_decal_list(decals, {}, &camera_b);
    CHECK(list_a.decal_ids() == list_b.decal_ids());
    CHECK(list_a.size() == 3);
    CHECK(list_b.size() == 3);

    // Fade/lifetime/max-distance are record data, not list membership.
    for (const DecalViewRecord& record : list_a.records) {
        CHECK(near(record.max_distance, 60.0f));
        CHECK(near(record.fade_distance, 12.0f));
        CHECK(near(record.remaining_lifetime, 0.0f));
    }

    // Contrast: the default collector is still view dependent.
    std::array<DecalDraw, kMaxDecals> draws{};
    const usize visible_a =
        collect_decals(decals, camera_a.camera_position, camera_a.frustum, draws);
    const usize visible_b =
        collect_decals(decals, camera_b.camera_position, camera_b.frustum, draws);
    CHECK(visible_a == 3);
    CHECK(visible_b == 0);
}

// (5) Mirrored primitive + unmirrored instance record reconstructs the original transform.
TEST_CASE(decal_scene_mirror_unmirror_round_trip) {
    const Mat4 mirrored = Mat4::translation({2.0f, 0.5f, -3.0f}) *
                          Mat4::rotation_y(0.6f) *
                          Mat4::scale({-2.0f, 1.0f, 0.4f});
    DecalDesc desc;
    desc.transform = mirrored;
    CHECK(determinant3(mirrored) < 0.0f);
    CHECK(decal_transform_determinant(desc) < 0.0f);
    CHECK(decal_is_mirrored(desc));

    DecalMirrorCorrection correction;
    REQUIRE(decal_unmirror_transform(mirrored, correction));

    DecalDesc primitive_desc;
    primitive_desc.transform = correction.unmirrored_primitive;
    CHECK(decal_transform_determinant(primitive_desc) > 0.0f);
    CHECK(determinant3(correction.instance_correction) < 0.0f);

    const Mat4 rebuilt = correction.reconstruct();
    for (u32 column = 0; column < 4; ++column) {
        for (u32 row = 0; row < 4; ++row) {
            CHECK_NEAR(rebuilt.m[column * 4 + row], mirrored.m[column * 4 + row], 1.0e-4);
        }
    }

    const Vec3 local{0.25f, -0.125f, 0.1f};
    const Vec3 original_world = mirrored.transform_point(local);
    const Vec3 rebuilt_world = rebuilt.transform_point(local);
    CHECK_NEAR(rebuilt_world.x, original_world.x, 1.0e-4);
    CHECK_NEAR(rebuilt_world.y, original_world.y, 1.0e-4);
    CHECK_NEAR(rebuilt_world.z, original_world.z, 1.0e-4);

    // Complementary packing: mirrored shared primitive + unmirrored per-decal instance record.
    DecalMirroredPrimitiveResult alternative;
    REQUIRE(decal_mirrored_primitive_with_unmirrored_instance(mirrored, alternative));
    DecalDesc alternative_primitive;
    alternative_primitive.transform = alternative.mirrored_primitive;
    CHECK(decal_transform_determinant(alternative_primitive) < 0.0f);
    DecalDesc alternative_instance;
    alternative_instance.transform = alternative.unmirrored_instance;
    CHECK(decal_transform_determinant(alternative_instance) > 0.0f);
    const Mat4 alternative_rebuilt = alternative.reconstruct();
    for (u32 column = 0; column < 4; ++column) {
        for (u32 row = 0; row < 4; ++row) {
            CHECK_NEAR(alternative_rebuilt.m[column * 4 + row], mirrored.m[column * 4 + row],
                       1.0e-4);
        }
    }

    // Unmirrored and degenerate inputs are rejected without touching the output.
    DecalMirrorCorrection untouched;
    CHECK(!decal_unmirror_transform(Mat4::identity(), untouched));
    CHECK(near(untouched.unmirrored_primitive.m[0], 1.0f));
    CHECK(near(untouched.instance_correction.m[0], 1.0f));
    DecalMirroredPrimitiveResult untouched_alternative;
    CHECK(!decal_mirrored_primitive_with_unmirrored_instance(Mat4::identity(),
                                                             untouched_alternative));
    CHECK(near(untouched_alternative.mirrored_primitive.m[0], 1.0f));
}

// (6) The default path is untouched: collect_decals output is unchanged before/after opt-in APIs.
TEST_CASE(decal_scene_default_path_is_byte_identical) {
    const Frustum frustum = test_frustum();
    const DecalDesc visible = base_decal();
    DecalDesc behind = visible;
    behind.transform = floor_decal_transform({0.0f, 0.0f, 20.0f});
    DecalDesc outside = visible;
    outside.transform = floor_decal_transform({100.0f, 0.0f, 0.0f});
    DecalDesc too_far = visible;
    too_far.max_distance = 1.0f;
    DecalDesc hidden = visible;
    hidden.visible = false;
    DecalDesc nearer = visible;
    nearer.transform = floor_decal_transform({0.0f, 0.0f, 2.0f});

    const std::array<DecalDesc, 6> decals = {visible, behind, outside, too_far, hidden, nearer};
    std::array<DecalDraw, kMaxDecals> draws{};
    const usize count = collect_decals(decals, {0.0f, 0.0f, 5.0f}, frustum, draws);
    REQUIRE(count == 2);
    CHECK(draws[0].center.z < draws[1].center.z);
    CHECK(near(draws[0].fade, 1.0f));
    CHECK(near(draws[1].fade, 1.0f));

    std::array<u8, sizeof(DecalDraw) * 2> before{};
    std::memcpy(before.data(), draws.data(), before.size());

    // The opt-in builders are pure and must not mutate the caller's decals or the default path.
    const DecalBatchResult batches = build_decal_batches(decals);
    const DecalViewList view_list = build_view_independent_decal_list(decals);
    CHECK(batches.decal_count == 5); // hidden one is filtered by the shared scene filter
    CHECK(view_list.size() == 5);

    std::array<DecalDraw, kMaxDecals> again{};
    const usize repeated = collect_decals(decals, {0.0f, 0.0f, 5.0f}, frustum, again);
    CHECK(repeated == count);
    CHECK(std::memcmp(before.data(), again.data(), before.size()) == 0);

    // Explicit sort order still wins over distance, exactly as in the original contract.
    DecalDesc later = nearer;
    later.sort_order = 10;
    DecalDesc earlier = visible;
    earlier.transform = floor_decal_transform({0.0f, 0.0f, -2.0f});
    earlier.sort_order = 1;
    const std::array<DecalDesc, 2> ordered = {later, earlier};
    REQUIRE(collect_decals(ordered, {0.0f, 0.0f, 5.0f}, frustum, again) == 2);
    CHECK(again[0].desc.sort_order == 1);
    CHECK(again[1].desc.sort_order == 10);
}

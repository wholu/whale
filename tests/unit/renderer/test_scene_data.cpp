// test_scene_data.cpp - architecture step 2: the renderer's per-frame snapshot.
//
// The renderer reads this instead of gameplay objects, so the gates are about the contract a pass relies on:
// a frame stamp that only moves forward (a repeated stamp silently reuses last frame's cull results), an
// element index that is an identity for the whole frame (indirect arguments carry it as firstInstance), and
// bounds that distinguish "nothing to draw" from "everything at the origin".

#include "whale/renderer/SceneData.h"
#include "test_framework.h"

using namespace whale;
using namespace whale::renderer;

namespace {

ScenePrimitive make_primitive(u32 id, Vec3 minimum, Vec3 maximum, u32 flags = 0u) {
    ScenePrimitive primitive;
    primitive.id = id;
    primitive.mesh = id;
    primitive.material = id;
    primitive.flags = flags;
    primitive.bounds = AABB{minimum, maximum};
    return primitive;
}

} // namespace

// A frame stamp must increase. Reusing one would let every consumer of "this frame's" results read the
// previous frame's, which is the class of bug that only shows up as flicker.
TEST_CASE(scene_data_frame_number_only_moves_forward) {
    SceneData scene;
    REQUIRE(scene.begin_frame(1u));
    const u32 first = scene.add_primitive(make_primitive(0u, Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 1.0f, 1.0f}));
    REQUIRE(first == 0u);

    REQUIRE(!scene.begin_frame(1u)); // repeated stamp is refused
    REQUIRE(!scene.begin_frame(0u)); // older stamp is refused
    REQUIRE(scene.frame_number() == 1u);
    // The refused call must not have cleared the snapshot: a caller that ignored the result would otherwise
    // render an empty scene.
    REQUIRE(scene.primitive_count() == 1u);

    REQUIRE(scene.begin_frame(2u));
    REQUIRE(scene.primitive_count() == 0u); // a new frame starts empty
    REQUIRE(scene.frame_number() == 2u);
}

// An element's index is its identity for the frame, and appending must not renumber anything: indirect
// arguments and the per-item tables are keyed by it.
TEST_CASE(scene_data_indices_are_stable_within_a_frame) {
    SceneData scene;
    REQUIRE(scene.begin_frame(7u));
    for (u32 index = 0; index < 5u; ++index) {
        const u32 added = scene.add_primitive(
            make_primitive(index, Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 1.0f, 1.0f}));
        REQUIRE(added == index);
    }
    REQUIRE(scene.primitive_count() == 5u);
    for (u32 index = 0; index < 5u; ++index) {
        REQUIRE(scene.primitives()[index].id == index);
    }

    REQUIRE(scene.add_light(SceneLight{}) == 0u);
    const u32 second_light = scene.add_light(SceneLight{});
    REQUIRE(second_light == 1u);
    REQUIRE(scene.light_count() == 2u);
    REQUIRE(scene.primitive_count() == 5u); // lights do not consume primitive indices
}

// "Nothing to draw" is not "everything at the origin": the cull skips whole passes on an empty snapshot only.
TEST_CASE(scene_data_bounds_distinguish_empty_from_origin) {
    SceneData scene;
    REQUIRE(scene.begin_frame(1u));
    REQUIRE(scene.empty());
    const AABB empty_bounds = scene.bounds();
    // The empty sentinel, not a zero box at the origin: a cull can tell the two apart.
    REQUIRE(empty_bounds.min.x > empty_bounds.max.x);
    REQUIRE(empty_bounds.min.z > empty_bounds.max.z);

    REQUIRE(scene.begin_frame(2u));
    (void)scene.add_primitive(make_primitive(0u, Vec3{2.0f, 3.0f, 4.0f}, Vec3{5.0f, 6.0f, 7.0f}));
    (void)scene.add_primitive(make_primitive(1u, Vec3{-1.0f, -2.0f, -3.0f}, Vec3{0.5f, 0.5f, 0.5f}));
    const AABB bounds = scene.bounds();
    REQUIRE(bounds.min.x == -1.0f);
    REQUIRE(bounds.min.y == -2.0f);
    REQUIRE(bounds.min.z == -3.0f);
    REQUIRE(bounds.max.x == 5.0f);
    REQUIRE(bounds.max.y == 6.0f);
    REQUIRE(bounds.max.z == 7.0f);
}

// Flag counting is what the passes ask before doing work, so it must match an explicit walk exactly.
TEST_CASE(scene_data_counts_primitive_flags) {
    SceneData scene;
    REQUIRE(scene.begin_frame(1u));
    (void)scene.add_primitive(make_primitive(0u, Vec3{}, Vec3{1.0f, 1.0f, 1.0f},
                                            kScenePrimitiveCastsShadow | kScenePrimitiveSkinned));
    (void)scene.add_primitive(make_primitive(1u, Vec3{}, Vec3{1.0f, 1.0f, 1.0f},
                                            kScenePrimitiveCastsShadow));
    (void)scene.add_primitive(make_primitive(2u, Vec3{}, Vec3{1.0f, 1.0f, 1.0f}));

    REQUIRE(scene.count_primitive_flag(kScenePrimitiveCastsShadow) == 2u);
    REQUIRE(scene.count_primitive_flag(kScenePrimitiveSkinned) == 1u);
    REQUIRE(scene.count_primitive_flag(kScenePrimitiveAlphaMask) == 0u);

    scene.clear();
    REQUIRE(scene.empty());
    REQUIRE(scene.frame_number() == 0u);
    REQUIRE(scene.begin_frame(1u)); // clear() resets the stamp on purpose: it is a full teardown
}

TEST_CASE(scene_data_primitive_carries_content_identity) {
    // The primitive can name its content without naming a renderer type: two 128-bit keys, zero = unnamed.
    renderer::SceneData data;
    (void)data.begin_frame(1u);
    renderer::ScenePrimitive unnamed;
    unnamed.mesh = 1u;
    unnamed.material = 1u;
    const u32 unnamed_index = data.add_primitive(unnamed);
    renderer::ScenePrimitive named;
    named.mesh = 2u;
    named.material = 2u;
    named.mesh_asset = {0x0001ull, 7ull};
    named.material_asset = {0x0002ull, 7ull};
    const u32 named_index = data.add_primitive(named);

    REQUIRE(unnamed_index != named_index);
    REQUIRE(!data.primitives()[unnamed_index].mesh_asset.valid());
    REQUIRE(!data.primitives()[unnamed_index].material_asset.valid());
    REQUIRE(data.primitives()[named_index].mesh_asset.hi == 0x0001u);
    REQUIRE(data.primitives()[named_index].mesh_asset.lo == 7u);
    REQUIRE(data.primitives()[named_index].material_asset.hi == 0x0002u);
}

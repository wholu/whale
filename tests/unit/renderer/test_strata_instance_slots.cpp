// Gates for the per-instance argument slots (lane C.3). Device free: this module is the CPU reference
// the instanced cut in strata_cull.comp mirrors, so a mismatch here would show up as a pair list the
// GPU cannot reproduce.

#include "strata/StrataInstanceSlots.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

namespace {

using whale::f32;
using whale::u32;
using whale::Vec3;
using whale::renderer::strata::StrataVisiblePair;
using namespace whale::renderer::strata;

[[nodiscard]] whale::Mat4 translation(f32 x, f32 y, f32 z) {
    return whale::Mat4::translation(Vec3{x, y, z});
}

// A frustum that keeps everything in front of z = 0 and inside |x|, |y| <= 10. Four planes, four
// floats each: the same layout the shader reads from its uniform block.
[[nodiscard]] std::vector<f32> simple_frustum() {
    return {
        0.0f, 0.0f, -1.0f, 0.0f,  // z <= 0 is inside: distance = -z
        1.0f, 0.0f, 0.0f, 10.0f,  // x <= 10
        -1.0f, 0.0f, 0.0f, 10.0f, // x >= -10
        0.0f, 1.0f, 0.0f, 10.0f,  // y <= 10
    };
}

} // namespace

TEST_CASE(instance_scale_mirrors_the_shader_axis_length) {
    // The cull shader scales a cluster radius by the model's largest axis length. A test that pins the
    // CPU mirror keeps the two in step.
    CHECK_NEAR(strata_instance_scale(whale::Mat4::identity()), 1.0f, 1.0e-6f);
    const whale::Mat4 scaled = whale::Mat4::scale(Vec3{2.0f, 3.0f, 4.0f});
    CHECK_NEAR(strata_instance_scale(scaled), 4.0f, 1.0e-6f);
    // Rotation does not change the axis lengths. Built by hand so the test does not depend on a
    // rotation helper existing on Mat4.
    whale::Mat4 rotated = whale::Mat4::identity();
    const f32 c = std::cos(0.7f);
    const f32 s = std::sin(0.7f);
    rotated.m[0] = c;
    rotated.m[2] = -s;
    rotated.m[8] = s;
    rotated.m[10] = c;
    CHECK_NEAR(strata_instance_scale(rotated), 1.0f, 1.0e-5f);
    // Translation is not a scale.
    CHECK_NEAR(strata_instance_scale(translation(5.0f, -3.0f, 2.0f)), 1.0f, 1.0e-6f);
    // A non-finite matrix cannot report a usable scale, so it falls back to 1 rather than poisoning the
    // radius the frustum test uses.
    whale::Mat4 broken = whale::Mat4::identity();
    broken.m[0] = std::numeric_limits<f32>::quiet_NaN();
    CHECK_NEAR(strata_instance_scale(broken), 1.0f, 0.0f);
}

TEST_CASE(instanced_visible_pairs_are_per_cluster_and_instance) {
    // Two clusters, three instances: the pair list is the cut a per-instance culler has to emit, in
    // cluster-then-instance order so the slot table is deterministic.
    const std::vector<Vec3> centers{Vec3{0.0f, 0.0f, -1.0f}, Vec3{100.0f, 0.0f, -1.0f}};
    const std::vector<f32> radii{0.5f, 0.5f};
    const std::vector<whale::Mat4> models{translation(0.0f, 0.0f, 0.0f),
                                        translation(2.0f, 0.0f, 0.0f),
                                        translation(-3.0f, 0.0f, 0.0f)};
    const std::vector<f32> planes = simple_frustum();
    std::vector<StrataVisiblePair> pairs;
    // Three instances of the near cluster; the far cluster is outside |x| <= 10 for every instance, so
    // it contributes no pair at all.
    REQUIRE(strata_instanced_visible_pairs(centers, radii, models, planes, pairs) == 3u);
    u32 expected_cluster = 0;
    u32 expected_instance = 0;
    for (const StrataVisiblePair& pair : pairs) {
        CHECK(pair.cluster == expected_cluster);
        CHECK(pair.instance == expected_instance);
        if (++expected_instance == 3u) {
            expected_instance = 0;
            ++expected_cluster;
        }
    }
    // The far cluster is outside the frustum for every instance, so it contributes nothing.
    CHECK(pairs.size() == 3u);
    for (const StrataVisiblePair& pair : pairs) {
        CHECK(pair.cluster == 0u);
    }
}

TEST_CASE(instanced_visible_pairs_cull_per_instance_not_per_mesh) {
    // One cluster, two instances, one of them pushed out of the frustum: only one pair survives. This is
    // the property the whole lane rests on - an instance's model matrix decides its own visibility.
    const std::vector<Vec3> centers{Vec3{0.0f, 0.0f, -1.0f}};
    const std::vector<f32> radii{0.5f};
    const std::vector<whale::Mat4> models{translation(0.0f, 0.0f, 0.0f), translation(50.0f, 0.0f, 0.0f)};
    const std::vector<f32> planes = simple_frustum();
    std::vector<StrataVisiblePair> pairs;
    REQUIRE(strata_instanced_visible_pairs(centers, radii, models, planes, pairs) == 1u);
    CHECK(pairs[0].cluster == 0u);
    CHECK(pairs[0].instance == 0u);
    // An empty plane list means "no frustum": both instances survive, which is the disabled path.
    REQUIRE(strata_instanced_visible_pairs(centers, radii, models, {}, pairs) == 2u);
    CHECK(pairs[1].instance == 1u);
    // A radius that reaches a plane keeps the cluster: the test is conservative, distance >= -radius.
    // The second instance is 40 units past the x <= 10 plane, so a 6 unit radius still culls it - the
    // test must not turn into "any instance visible means all instances visible".
    const std::vector<f32> raddi_big{6.0f};
    REQUIRE(strata_instanced_visible_pairs(centers, raddi_big, models, planes, pairs) == 1u);
    CHECK(pairs[0].instance == 0u);
    // A radius large enough to reach the culled instance brings it back, which proves the radius enters
    // the test rather than being ignored.
    const std::vector<f32> raddi_huge{45.0f};
    REQUIRE(strata_instanced_visible_pairs(centers, raddi_huge, models, planes, pairs) == 2u);
    // A malformed plane list must not reject anything rather than silently culling the scene.
    const std::vector<f32> malformed{1.0f, 0.0f, 0.0f};
    REQUIRE(strata_instanced_visible_pairs(centers, radii, models, malformed, pairs) == 2u);
    // Mismatched inputs produce nothing at all, never a partial list.
    const std::vector<f32> short_radii{0.5f, 0.5f};
    CHECK(strata_instanced_visible_pairs(centers, short_radii, models, planes, pairs) == 0u);
    CHECK(pairs.empty());
}

TEST_CASE(instance_model_packing_is_bounded_and_slot_safe) {
    std::vector<whale::Mat4> models;
    for (u32 index = 0; index < 4u; ++index) {
        models.push_back(translation(static_cast<f32>(index), 0.0f, 0.0f));
    }
    std::vector<f32> out(16u * 4u, -1.0f);
    REQUIRE(strata_pack_instance_models(models, out) == 4u);
    CHECK_NEAR(out[0 * 16u + 12u], 0.0f, 0.0f);
    CHECK_NEAR(out[2 * 16u + 12u], 2.0f, 0.0f);
    // A destination that cannot hold every instance reports zero and writes nothing usable, rather than
    // uploading half a list and renumbering the slots.
    std::vector<f32> too_small(16u * 2u, -1.0f);
    CHECK(strata_pack_instance_models(models, too_small) == 0u);
    CHECK_NEAR(too_small[0], -1.0f, 0.0f);
    // An empty source is not an error, it is "no instances".
    CHECK(strata_pack_instance_models({}, out) == 0u);
    // A non-finite matrix becomes the identity so the instance keeps its slot.
    whale::Mat4 broken = whale::Mat4::identity();
    broken.m[13] = std::numeric_limits<f32>::infinity();
    const std::vector<whale::Mat4> mixed{models[0], broken};
    std::vector<f32> packed(32u, 0.0f);
    REQUIRE(strata_pack_instance_models(mixed, packed) == 2u);
    CHECK_NEAR(packed[1 * 16u + 12u], 0.0f, 0.0f); // identity translation, not infinity
    CHECK_NEAR(packed[1 * 16u + 0u], 1.0f, 0.0f);
    // The count is capped even when the caller passes more models than the buffer can describe.
    std::vector<whale::Mat4> many(kStrataMaxInstances + 8u, whale::Mat4::identity());
    std::vector<f32> room(16u * (kStrataMaxInstances + 8u), 0.0f);
    CHECK(strata_pack_instance_models(many, room) == kStrataMaxInstances);
}

TEST_CASE(slot_table_round_trips_and_matches_the_pair_list) {
    const std::vector<StrataVisiblePair> pairs{{3u, 0u}, {3u, 1u}, {7u, 2u}};
    std::vector<u32> table(pairs.size() * kStrataSlotWords, 0xFFFFFFFFu);
    strata_write_slot_table(pairs, table);
    for (u32 slot = 0; slot < pairs.size(); ++slot) {
        StrataVisiblePair entry;
        REQUIRE(strata_read_slot_table(table, slot, entry));
        CHECK(entry.cluster == pairs[slot].cluster);
        CHECK(entry.instance == pairs[slot].instance);
    }
    // Reading past the end fails instead of returning a stale pair.
    StrataVisiblePair beyond{1u, 1u};
    CHECK(!strata_read_slot_table(table, static_cast<u32>(pairs.size()), beyond));
    CHECK(beyond.cluster == 1u);
    // A destination smaller than the pair list truncates to whole slots rather than splitting one.
    std::vector<u32> small(3u, 0u); // one slot plus a stray word
    strata_write_slot_table(pairs, small);
    CHECK(small[0] == 3u);
    CHECK(small[1] == 0u);
    CHECK(small[2] == 0u); // the second slot is not written at all
}

TEST_CASE(frustum_test_is_conservative_at_the_boundary) {
    const std::vector<f32> planes{0.0f, 0.0f, -1.0f, 0.0f}; // z <= 0 inside
    // Inside, on the plane, and outside by less than the radius: all visible.
    CHECK(strata_sphere_visible(planes, Vec3{0.0f, 0.0f, -1.0f}, 0.5f));
    CHECK(strata_sphere_visible(planes, Vec3{0.0f, 0.0f, 0.0f}, 0.0f));
    CHECK(strata_sphere_visible(planes, Vec3{0.0f, 0.0f, 0.25f}, 0.5f));
    // Outside by more than the radius: culled.
    CHECK(!strata_sphere_visible(planes, Vec3{0.0f, 0.0f, 0.75f}, 0.5f));
    // A negative or non-finite radius is not a sphere, so it must not be reported visible.
    CHECK(!strata_sphere_visible(planes, Vec3{}, -1.0f));
    CHECK(!strata_sphere_visible(planes, Vec3{}, std::numeric_limits<f32>::quiet_NaN()));
    // No planes means no frustum: everything is visible, which is the disabled path.
    CHECK(strata_sphere_visible({}, Vec3{1000.0f, 0.0f, 1000.0f}, 0.1f));
}

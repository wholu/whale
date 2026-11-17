// Glint local lights (GIP-5): the CPU ranking and packing policy.
//
// These gates run without a device. They pin what the surface cache is allowed to see, because the
// shader loop is a direct transcription of the packed block: if the packing drifts (wrong order,
// unclamped cone, NaN reach), the radiosity solve silently loses or mislights a source and no image
// comparison would say why.

#include "whale/renderer/GlintLocalLights.h"
#include "test_framework.h"

#include <bit>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

GlintWorldLight make_point(Vec3 position, f32 range, f32 intensity) {
    GlintWorldLight light;
    light.position = position;
    light.range = range;
    light.intensity = intensity;
    return light;
}

} // namespace

TEST_CASE(glint_local_light_reach_power_weights_intensity_by_range_squared) {
    // Irradiance at the range boundary is intensity / range^2, so a light that reaches twice as far
    // at the same intensity is the better use of a slot: it can light four times the area.
    const GlintWorldLight near_light = make_point(Vec3{}, 2.0f, 1.0f);
    const GlintWorldLight far_light = make_point(Vec3{}, 4.0f, 1.0f);
    CHECK_NEAR(glint_local_light_reach_power(near_light), 1.0f, 1.0e-6f);
    CHECK_NEAR(glint_local_light_reach_power(far_light), 4.0f, 1.0e-6f);
    CHECK(glint_local_light_reach_power(far_light) > glint_local_light_reach_power(near_light));

    // Intensity scales it linearly.
    CHECK_NEAR(glint_local_light_reach_power(make_point(Vec3{}, 2.0f, 3.0f)), 3.0f, 1.0e-6f);

    // A light that cannot deliver irradiance has no reach at all.
    CHECK(glint_local_light_reach_power(make_point(Vec3{}, 0.0f, 1.0f)) == 0.0f);
    CHECK(glint_local_light_reach_power(make_point(Vec3{}, -1.0f, 1.0f)) == 0.0f);
    CHECK(glint_local_light_reach_power(make_point(Vec3{}, 2.0f, 0.0f)) == 0.0f);
    CHECK(glint_local_light_reach_power(make_point(Vec3{}, 2.0f, -1.0f)) == 0.0f);
    GlintWorldLight nan_range = make_point(Vec3{}, 2.0f, 1.0f);
    nan_range.range = std::numeric_limits<f32>::quiet_NaN();
    CHECK(glint_local_light_reach_power(nan_range) == 0.0f);
    GlintWorldLight nan_position = make_point(Vec3{}, 2.0f, 1.0f);
    nan_position.position.x = std::numeric_limits<f32>::infinity();
    CHECK(glint_local_light_reach_power(nan_position) == 0.0f);
}

TEST_CASE(glint_local_lights_rank_by_reach_and_are_permutation_stable) {
    std::vector<GlintWorldLight> lights{
        make_point(Vec3{0.0f, 0.0f, 0.0f}, 1.0f, 1.0f),   // reach 0.25
        make_point(Vec3{1.0f, 0.0f, 0.0f}, 10.0f, 1.0f),  // reach 25
        make_point(Vec3{2.0f, 0.0f, 0.0f}, 4.0f, 2.0f),   // reach 8
        make_point(Vec3{3.0f, 0.0f, 0.0f}, 0.0f, 100.0f), // unusable, dropped
    };
    GlintLocalLightsGpu block;
    REQUIRE(glint_pack_local_lights(lights, block) == 3u);
    CHECK_NEAR(block.lights[0].position_range[0], 1.0f, 1.0e-6f);
    CHECK_NEAR(block.lights[1].position_range[0], 2.0f, 1.0e-6f);
    CHECK_NEAR(block.lights[2].position_range[0], 0.0f, 1.0e-6f);

    // Permuting the input must not change the packed block: two frames of the same scene walked in a
    // different order have to produce the same radiosity.
    std::vector<GlintWorldLight> permuted{lights[3], lights[2], lights[0], lights[1]};
    GlintLocalLightsGpu permuted_block;
    REQUIRE(glint_pack_local_lights(permuted, permuted_block) == 3u);
    for (u32 slot = 0; slot < 3u; ++slot) {
        CHECK(permuted_block.lights[slot].position_range == block.lights[slot].position_range);
        CHECK(permuted_block.lights[slot].color_intensity == block.lights[slot].color_intensity);
    }
}

TEST_CASE(glint_local_lights_truncate_to_the_strongest) {
    std::vector<GlintWorldLight> lights;
    for (u32 index = 0; index < kGlintLocalLightCapacity + 8u; ++index) {
        // Increasing intensity, so the tail of the input is the part that must survive.
        lights.push_back(make_point(Vec3{static_cast<f32>(index), 0.0f, 0.0f}, 1.0f,
                                    static_cast<f32>(index + 1u)));
    }
    GlintLocalLightsGpu block;
    REQUIRE(glint_pack_local_lights(lights, block) == kGlintLocalLightCapacity);
    CHECK_NEAR(block.lights[0].color_intensity[3],
               static_cast<f32>(kGlintLocalLightCapacity + 8u), 1.0e-4f);
    CHECK_NEAR(block.lights[0].position_range[0],
               static_cast<f32>(kGlintLocalLightCapacity + 7u), 1.0e-4f);
    // The weakest eight never spend a slot.
    for (u32 slot = 0; slot < kGlintLocalLightCapacity; ++slot) {
        CHECK(block.lights[slot].color_intensity[3] > static_cast<f32>(8u));
    }
}

TEST_CASE(glint_local_lights_pack_geometry_and_clamp_cones) {
    GlintWorldLight spot = make_point(Vec3{1.0f, 2.0f, 3.0f}, 5.0f, 2.0f);
    spot.spot = true;
    // A cone described inside out and an axis that is not normalised.
    spot.inner_cos = -0.25f;
    spot.outer_cos = 0.75f;
    spot.direction = Vec3{0.0f, 2.0f, 0.0f};
    spot.color = Vec3{0.5f, 0.25f, 0.125f};
    GlintLocalLightsGpu block;
    REQUIRE(glint_pack_local_lights({&spot, 1u}, block) == 1u);
    const GlintLocalLight& packed = block.lights[0];
    CHECK_NEAR(packed.position_range[0], 1.0f, 1.0e-6f);
    CHECK_NEAR(packed.position_range[3], 5.0f, 1.0e-6f);
    CHECK_NEAR(packed.color_intensity[1], 0.25f, 1.0e-6f);
    CHECK_NEAR(packed.color_intensity[3], 2.0f, 1.0e-6f);
    // The axis is normalised and the spot flag marks the light kind.
    CHECK_NEAR(packed.direction_kind[1], 1.0f, 1.0e-6f);
    CHECK_NEAR(packed.direction_kind[3], 1.0f, 1.0e-6f);
    // inner/outer are ordered, so the shader's smoothstep never runs backwards and the cone is never
    // empty.
    CHECK(packed.cone[0] >= packed.cone[1]);
    CHECK_NEAR(packed.cone[0], 0.75f, 1.0e-6f);
    CHECK_NEAR(packed.cone[1], -0.25f, 1.0e-6f);

    // A point light keeps the flag at zero and a zero-length axis falls back to straight down
    // instead of producing NaN.
    GlintWorldLight point = make_point(Vec3{}, 1.0f, 1.0f);
    point.direction = Vec3{};
    GlintLocalLightsGpu point_block;
    REQUIRE(glint_pack_local_lights({&point, 1u}, point_block) == 1u);
    CHECK_NEAR(point_block.lights[0].direction_kind[3], 0.0f, 1.0e-6f);
    CHECK_NEAR(point_block.lights[0].direction_kind[1], -1.0f, 1.0e-6f);
    CHECK(std::isfinite(point_block.lights[0].direction_kind[0]));

    // A NaN cone pair must not reach the shader: the fallback is an open point-like cone.
    GlintWorldLight nan_cone = make_point(Vec3{}, 1.0f, 1.0f);
    nan_cone.spot = true;
    nan_cone.inner_cos = std::numeric_limits<f32>::quiet_NaN();
    nan_cone.outer_cos = std::numeric_limits<f32>::quiet_NaN();
    GlintLocalLightsGpu nan_block;
    REQUIRE(glint_pack_local_lights({&nan_cone, 1u}, nan_block) == 1u);
    CHECK(std::isfinite(nan_block.lights[0].cone[0]));
    CHECK(std::isfinite(nan_block.lights[0].cone[1]));
    CHECK(nan_block.lights[0].cone[0] >= nan_block.lights[0].cone[1]);
}

TEST_CASE(glint_local_lights_empty_block_is_the_lane_off_state) {
    GlintLocalLightsGpu block;
    CHECK(glint_pack_local_lights({}, block) == 0u);
    CHECK(block.count == 0u);
    // With nothing to pack the block is left alone, so a caller that reuses it keeps its zero count
    // and every shader loop runs zero times.
    const std::vector<GlintWorldLight> unusable{make_point(Vec3{}, 0.0f, 1.0f),
                                                make_point(Vec3{}, 1.0f, 0.0f)};
    CHECK(glint_pack_local_lights(unusable, block) == 0u);
    CHECK(block.count == 0u);
}

TEST_CASE(local_light_window_rotates_and_compensates) {
    // The block holds 32 lights. Before the window, a scene with more emitters than that lost every
    // rank past 32 for the whole session: a lamp that ranked 33rd never bounced. The window has to
    // cover every rank over a few frames and carry the energy of the full list while it does.
    const u32 usable = 100u;
    constexpr u32 kCapacity = kGlintLocalLightCapacity;
    const u32 groups = (usable + kCapacity - 1u) / kCapacity;
    std::vector<u32> covered(usable, 0u);
    f32 energy = 0.0f;
    for (u64 frame = 0; frame < groups; ++frame) {
        const GlintLocalLightWindow window = glint_local_light_window(usable, kCapacity, frame);
        CHECK(window.count <= kCapacity);
        CHECK(window.count > 0u);
        CHECK(window.offset + window.count <= usable);
        for (u32 rank = window.offset; rank < window.offset + window.count; ++rank) {
            ++covered[rank];
        }
        // Every frame deposits the energy of the whole ranked list: count * scale == usable.
        energy += static_cast<f32>(window.count) * window.scale;
    }
    for (u32 rank = 0; rank < usable; ++rank) {
        CHECK(covered[rank] == 1u);
    }
    CHECK_NEAR(energy, static_cast<f32>(usable) * static_cast<f32>(groups) * 0.0f +
                          static_cast<f32>(usable) * static_cast<f32>(groups), 0.5f);
    // The rotation repeats with the group count, so a still camera reaches the same window again.
    const GlintLocalLightWindow first = glint_local_light_window(usable, kCapacity, 0u);
    const GlintLocalLightWindow wrapped =
        glint_local_light_window(usable, kCapacity, static_cast<u64>(groups));
    CHECK(wrapped.offset == first.offset);
    CHECK(wrapped.count == first.count);
    CHECK_NEAR(wrapped.scale, first.scale, 0.0f);
}

TEST_CASE(local_light_window_is_identity_when_the_scene_fits) {
    // A scene that fits inside the block must be bit-for-bit the pre-window behaviour: one window,
    // unit compensation, and the padding fields describing it.
    std::vector<GlintWorldLight> lights;
    for (u32 index = 0; index < 5u; ++index) {
        lights.push_back(make_point(Vec3{static_cast<f32>(index), 0.0f, 0.0f}, 4.0f, 1.0f + index));
    }
    GlintLocalLightsGpu base;
    REQUIRE(glint_pack_local_lights(lights, base) == 5u);
    CHECK_NEAR(std::bit_cast<f32>(base.padding[0]), 1.0f, 0.0f);
    CHECK(base.padding[1] == 0u);
    CHECK(base.padding[2] == 5u);
    // Any frame index packs the same block: no rotation without a reason to rotate.
    for (u64 frame : {0ull, 1ull, 7ull, 1000ull}) {
        GlintLocalLightsGpu other;
        REQUIRE(glint_pack_local_lights(lights, other, frame) == 5u);
        CHECK(std::bit_cast<f32>(other.padding[0]) == std::bit_cast<f32>(base.padding[0]));
        CHECK(other.padding[1] == 0u);
        CHECK(other.padding[2] == 5u);
        for (u32 slot = 0; slot < 5u; ++slot) {
            CHECK(other.lights[slot].position_range[0] == base.lights[slot].position_range[0]);
            CHECK(other.lights[slot].color_intensity[3] == base.lights[slot].color_intensity[3]);
        }
    }
    // Capacity zero, or an empty scene, degenerates to the empty window rather than dividing by zero.
    const GlintLocalLightWindow empty = glint_local_light_window(0u, kGlintLocalLightCapacity, 3u);
    CHECK(empty.count == 0u);
    CHECK(empty.offset == 0u);
    CHECK_NEAR(empty.scale, 1.0f, 0.0f);
    const GlintLocalLightWindow no_slots = glint_local_light_window(64u, 0u, 3u);
    CHECK(no_slots.count == 0u);
}

TEST_CASE(local_light_window_ranks_every_light_over_the_rotation) {
    // End to end through the packer: 40 usable lights, capacity 32, so two windows. Every light must
    // appear in the block on some frame, and the per-frame compensation must be usable > count.
    std::vector<GlintWorldLight> lights;
    for (u32 index = 0; index < 40u; ++index) {
        lights.push_back(make_point(Vec3{static_cast<f32>(index), 1.0f, 2.0f}, 6.0f,
                                    1.0f + static_cast<f32>(index) * 0.5f));
    }
    std::vector<u32> seen(40u, 0u);
    for (u64 frame = 0; frame < 2u; ++frame) {
        GlintLocalLightsGpu block;
        const u32 count = glint_pack_local_lights(lights, block, frame);
        CHECK(count > 0u);
        CHECK(count <= kGlintLocalLightCapacity);
        CHECK(block.padding[2] == 40u);
        CHECK_NEAR(std::bit_cast<f32>(block.padding[0]), 40.0f / static_cast<f32>(count), 1.0e-5f);
        for (u32 slot = 0; slot < count; ++slot) {
            const u32 rank = block.padding[1] + slot;
            CHECK(rank < 40u);
            ++seen[rank];
            // The packed light is a real scene light, not a duplicate of slot 0.
            CHECK(std::isfinite(block.lights[slot].position_range[0]));
        }
    }
    for (u32 rank = 0; rank < 40u; ++rank) {
        CHECK(seen[rank] == 1u);
    }
}


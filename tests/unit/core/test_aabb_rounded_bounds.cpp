// Conservative one-ULP outward AABB bounds tests.
//
// ExpandBounds
// The per-axis rule is here independently of the header so these tests assert the spec,
// not the implementation:
//   sign = bits >> 31, magnitude = bits & 0x7fffffff
//   MIN: magnitude + 2*sign - 1,  MAX: magnitude + 1 - 2*sign   (outward, away from zero)
//   magnitude <= 0x00800000: MIN -> 0x80800001, MAX -> 0x00800001 (flush-to-zero guard)
//   magnitude >= 0x7f800000: input bits returned unchanged           (inf / NaN)
//
// The default AABB::from_center_extents must stay byte-for-byte identical; expansion is opt-in only.

#include "test_framework.h"
#include "whale/math/AABB.h"

#include <bit>
#include <limits>

using namespace whale;

namespace {

u32 bits(f32 value) { return std::bit_cast<u32>(value); }

// Independent oracle for the MIN rule, written straight from the spec above.
u32 spec_min_bits(u32 input_bits) {
    const u32 magnitude = input_bits & 0x7fffffffu;
    if (magnitude >= 0x7f800000u) {
        return input_bits;
    }
    if (magnitude <= 0x00800000u) {
        return 0x80800001u;
    }
    const u32 sign = input_bits >> 31;
    return (sign << 31) | (magnitude + 2u * sign - 1u);
}

// Independent oracle for the MAX rule.
u32 spec_max_bits(u32 input_bits) {
    const u32 magnitude = input_bits & 0x7fffffffu;
    if (magnitude >= 0x7f800000u) {
        return input_bits;
    }
    if (magnitude <= 0x00800000u) {
        return 0x00800001u;
    }
    const u32 sign = input_bits >> 31;
    return (sign << 31) | (magnitude + 1u - 2u * sign);
}

struct AxisPair {
    f32 min;
    f32 max;
};

AxisPair axis(u32 index, const AABB& box) {
    if (index == 0u) {
        return {box.min.x, box.max.x};
    }
    if (index == 1u) {
        return {box.min.y, box.max.y};
    }
    return {box.min.z, box.max.z};
}

} // namespace

TEST_CASE(aabb_rounded_bounds_step_one_ulp_outward_for_large_center) {
    // A large center with small extents is where center +/- extents loses low bits: the unrounded
    // bound is normal-range (so the general branch applies) and must move exactly one ULP outward.
    const Vec3 center{1.0e6f, -1.0e6f, 65536.0f};
    const Vec3 extents{1.0f / 3.0f, 0.1f, 1.0e-3f};

    const AABB base = AABB::from_center_extents(center, extents);
    const AABB rounded = AABB::from_center_extents_rounded(center, extents);

    for (u32 index = 0u; index < 3u; ++index) {
        const AxisPair unrounded = axis(index, base);
        const AxisPair expanded = axis(index, rounded);
        const u32 base_min = bits(unrounded.min);
        const u32 base_max = bits(unrounded.max);

        // The unrounded value is exactly the default factory's arithmetic.
        CHECK(base_min == bits(index == 0u ? center.x - extents.x
                               : index == 1u ? center.y - extents.y
                                             : center.z - extents.z));
        CHECK(base_max == bits(index == 0u ? center.x + extents.x
                               : index == 1u ? center.y + extents.y
                                             : center.z + extents.z));

        // General branch preconditions: finite and above the flush-to-zero
        // threshold. Compare the MAGNITUDE (sign stripped) — a negative value
        // has its sign bit set, which would otherwise look >= 0x7f800000u.
        CHECK((base_min & 0x7fffffffu) > 0x00800000u &&
              (base_min & 0x7fffffffu) < 0x7f800000u);
        CHECK((base_max & 0x7fffffffu) > 0x00800000u &&
              (base_max & 0x7fffffffu) < 0x7f800000u);

        // One ULP outward, bit for bit, and strictly outward numerically on both sides.
        CHECK(bits(expanded.min) == spec_min_bits(base_min));
        CHECK(bits(expanded.max) == spec_max_bits(base_max));
        CHECK(expanded.min < unrounded.min);
        CHECK(expanded.max > unrounded.max);
    }
}

TEST_CASE(aabb_rounded_bounds_flush_to_zero_substitutes) {
    // Zero, both signs of zero, subnormals and the smallest normal all take the FTZ guard.
    const u32 near_zero[] = {0x00000000u, 0x80000000u, 0x00000001u,
                             0x80000001u, 0x007fffffu, 0x00800000u,
                             0x807fffffu, 0x80800000u};
    for (const u32 input : near_zero) {
        const f32 value = std::bit_cast<f32>(input);
        CHECK(bits(expand_min_one_ulp(value)) == 0x80800001u);
        CHECK(bits(expand_max_one_ulp(value)) == 0x00800001u);
    }

    // Same substitution reached through the factory when center +/- extents is exactly zero.
    const AABB rounded = AABB::from_center_extents_rounded({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f});
    CHECK(bits(rounded.min.x) == 0x80800001u);
    CHECK(bits(rounded.min.y) == 0x80800001u);
    CHECK(bits(rounded.min.z) == 0x80800001u);
    CHECK(bits(rounded.max.x) == 0x00800001u);
    CHECK(bits(rounded.max.y) == 0x00800001u);
    CHECK(bits(rounded.max.z) == 0x00800001u);
}

TEST_CASE(aabb_rounded_bounds_preserve_non_finite_bits) {
    // Infinities and every NaN payload are passed through without touching a single bit.
    const u32 non_finite[] = {0x7f800000u, // +inf
                              0xff800000u, // -inf
                              0x7fc00000u, // canonical qNaN
                              0xffc00000u, // negative qNaN
                              0x7fffffffu, // qNaN, full payload
                              0x7fbfffffu, // qNaN, alternate payload
                              0xffbfffffu};// negative qNaN, alternate payload
    for (const u32 input : non_finite) {
        const f32 value = std::bit_cast<f32>(input);
        CHECK(bits(expand_min_one_ulp(value)) == input);
        CHECK(bits(expand_max_one_ulp(value)) == input);
    }

    // Factory path with infinities: center +/- extents stays infinite, bits unchanged.
    const f32 inf = std::numeric_limits<f32>::infinity();
    const AABB positive_inf =
        AABB::from_center_extents_rounded({inf, inf, inf}, {1.0f, 1.0f, 1.0f});
    CHECK(bits(positive_inf.min.x) == 0x7f800000u);
    CHECK(bits(positive_inf.max.z) == 0x7f800000u);
    const AABB negative_inf =
        AABB::from_center_extents_rounded({-inf, -inf, -inf}, {1.0f, 1.0f, 1.0f});
    CHECK(bits(negative_inf.min.x) == 0xff800000u);
    CHECK(bits(negative_inf.max.z) == 0xff800000u);

    // For NaN, hardware may choose the propagated payload, so compare the rounded box against
    // the unrounded box produced by the same arithmetic: the expansion must not alter it at all.
    const f32 nan = std::bit_cast<f32>(0x7fc00000u);
    const AABB nan_base = AABB::from_center_extents({nan, nan, nan}, {1.0f, 1.0f, 1.0f});
    const AABB nan_rounded =
        AABB::from_center_extents_rounded({nan, nan, nan}, {1.0f, 1.0f, 1.0f});
    for (u32 index = 0u; index < 3u; ++index) {
        const AxisPair unrounded = axis(index, nan_base);
        const AxisPair expanded = axis(index, nan_rounded);
        CHECK(bits(expanded.min) == bits(unrounded.min));
        CHECK(bits(expanded.max) == bits(unrounded.max));
    }
}

TEST_CASE(aabb_rounded_bounds_default_factory_is_unchanged) {
    // Opt-in only: with expansion off, the result is exactly the raw f32 arithmetic on every axis,
    // including a case where the rounded factory would differ.
    const Vec3 center{1.0e6f, -1.0e6f, 65536.0f};
    const Vec3 extents{1.0f / 3.0f, 0.1f, 1.0e-3f};
    const AABB base = AABB::from_center_extents(center, extents);
    const AABB rounded = AABB::from_center_extents_rounded(center, extents);

    CHECK(bits(base.min.x) == bits(center.x - extents.x));
    CHECK(bits(base.min.y) == bits(center.y - extents.y));
    CHECK(bits(base.min.z) == bits(center.z - extents.z));
    CHECK(bits(base.max.x) == bits(center.x + extents.x));
    CHECK(bits(base.max.y) == bits(center.y + extents.y));
    CHECK(bits(base.max.z) == bits(center.z + extents.z));

    bool differs = false;
    for (u32 index = 0u; index < 3u; ++index) {
        const AxisPair plain = axis(index, base);
        const AxisPair expanded = axis(index, rounded);
        CHECK(bits(expanded.min) == spec_min_bits(bits(plain.min)));
        CHECK(bits(expanded.max) == spec_max_bits(bits(plain.max)));
        differs = differs || bits(expanded.min) != bits(plain.min) ||
                  bits(expanded.max) != bits(plain.max);
    }
    CHECK(differs); // prove this case actually exercises the opt-in expansion
}

TEST_CASE(aabb_rounded_bounds_contain_the_unrounded_bounds) {
    // Outward guarantee across positive/negative centers, zero/subnormal extents and large values.
    struct Case {
        Vec3 center;
        Vec3 extents;
    };
    const Case cases[] = {
        {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},
        {{0.0f, 0.0f, 0.0f}, {1.0e-30f, 1.0e-20f, std::numeric_limits<f32>::denorm_min()}},
        {{1000.0f, -1000.0f, 0.0f}, {0.333f, 0.1f, 5.0f}},
        {{-1.0e5f, 1.0e5f, 0.0f}, {0.25f, 2.0f, 0.5f}},
        {{1.0e30f, -1.0e30f, 3.0e10f}, {1.0e20f, 1.0e20f, 1.0f}},
    };

    for (const Case& test_case : cases) {
        const AABB base = AABB::from_center_extents(test_case.center, test_case.extents);
        const AABB rounded =
            AABB::from_center_extents_rounded(test_case.center, test_case.extents);

        REQUIRE(base.is_valid());
        CHECK(rounded.is_valid());
        for (u32 index = 0u; index < 3u; ++index) {
            const AxisPair unrounded = axis(index, base);
            const AxisPair expanded = axis(index, rounded);
            CHECK(expanded.min <= unrounded.min);
            CHECK(expanded.max >= unrounded.max);
        }
        CHECK(rounded.contains(base.min));
        CHECK(rounded.contains(base.max));
    }
}

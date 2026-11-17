// test_noise_library.cpp - CPU mirror of shaders/glsl/include/noise.glsl.
//
// The library is pure ALU noise for surface textures; this file mirrors it
// statement for statement in double precision, so a change on either side fails
// here. The mirrors live in noise_water_mirror.h (shared with the water test and
// the GPU parity test); the cases pin the properties the
// doc spec relies on: hash determinism and ranges, ramp endpoints and derivatives,
// gradient noise zero on the lattice, composer bounds, warp continuity, wind-gust
// range and the seamless tiling period.
//
//   .\build\windows-x64\bin\whale_tests.exe --filter noise_library

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "noise_water_mirror.h"


namespace {

// Named `is_finite`, not `finite`: libstdc++ pulls the C `::finite(double)` in
// through <cmath>, and an unqualified `finite(value)` is then ambiguous between it
// and this helper (clang accepts it, GCC rejects it).
bool is_finite(double value) {
    return std::isfinite(value);
}

} // namespace

TEST_CASE(noise_library_hash_deterministic_and_bounded) {
    // Same lattice -> same bits; every lane stays in the 16-bit range the shift promises.
    const noise_mirror::UVec3 first = noise_mirror::hash3(12345u, 6789u, 1u);
    const noise_mirror::UVec3 again = noise_mirror::hash3(12345u, 6789u, 1u);
    CHECK(first.x == again.x);
    CHECK(first.y == again.y);
    CHECK(first.z == again.z);
    CHECK(first.x <= 65535u);
    CHECK(first.y <= 65535u);
    CHECK(first.z <= 65535u);

    // Distinct lattice -> (almost surely) distinct bits, and negatives behave: the
    // reinterpret-as-unsigned step must not collapse around zero.
    const noise_mirror::UVec3 different = noise_mirror::hash3(12346u, 6789u, 1u);
    CHECK(different.x != first.x || different.y != first.y || different.z != first.z);
    const noise_mirror::UVec3 negative = noise_mirror::hash3(
        static_cast<uint32_t>(-3), static_cast<uint32_t>(-7), static_cast<uint32_t>(-11));
    CHECK(negative.x != first.x || negative.y != first.y || negative.z != first.z);

    // The [0, 1) conversion multiplies by 2^-16.
    const double unit = noise_mirror::hash01(12345u, 6789u, 1u);
    CHECK(unit >= 0.0);
    CHECK(unit < 1.0);
    CHECK_NEAR(unit, static_cast<double>(first.x) * (1.0 / 65536.0), 1.0e-12);
}

TEST_CASE(noise_library_ramp_endpoints_and_derivatives) {
    CHECK_NEAR(noise_mirror::ramp(0.0), 0.0, 1.0e-12);
    CHECK_NEAR(noise_mirror::ramp(1.0), 1.0, 1.0e-12);
    CHECK_NEAR(noise_mirror::ramp(0.5), 0.5, 1.0e-12);
    CHECK_NEAR(noise_mirror::ramp_derivative(0.0), 0.0, 1.0e-12);
    CHECK_NEAR(noise_mirror::ramp_derivative(1.0), 0.0, 1.0e-12);
    // Monotone in [0, 1].
    double previous = -1.0;
    for (int step = 0; step <= 20; ++step) {
        const double t = static_cast<double>(step) / 20.0;
        const double value = noise_mirror::ramp(t);
        CHECK(value >= previous);
        previous = value;
    }
}

TEST_CASE(noise_library_gradient_zero_on_lattice_and_bounded) {
    // Gradient noise vanishes exactly at integer lattice points: every corner
    // offset is a lattice vector and every ramp weight is zero.
    for (int x = -3; x <= 3; ++x) {
        for (int y = -3; y <= 3; ++y) {
            for (int z = -2; z <= 2; ++z) {
                const double value = noise_mirror::gradient3(
                    {static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)}, 17.0);
                CHECK_NEAR(value, 0.0, 1.0e-12);
            }
        }
    }

    // Bounded between lattice points with the documented slack.
    for (int step = 0; step < 256; ++step) {
        const double t = static_cast<double>(step) * 0.0637;
        const double value = noise_mirror::gradient3({t * 1.13, t * 2.71 - 4.0, t * 0.37}, 3.5);
        CHECK(is_finite(value));
        CHECK(value >= -1.1);
        CHECK(value <= 1.1);
    }

    // The 2D wrapper is the 3D call with a zeroed z: same value for the same xy.
    CHECK_NEAR(noise_mirror::gradient2(1.37, -0.71, 5.0),
               noise_mirror::gradient3({1.37, -0.71, 0.0}, 5.0), 1.0e-12);
}

TEST_CASE(noise_library_value_noise_lattice_hash_and_bounded) {
    // At an integer lattice point the value noise reproduces the corner hash.
    const double lattice = noise_mirror::value3({2.0, -1.0, 3.0}, 11.0);
    const double corner = noise_mirror::hash01(
        static_cast<uint32_t>(static_cast<int32_t>(2.0 * 19.0 + (-1.0) * 47.0 + 3.0 * 101.0 + 11.0)), 0u, 0u);
    CHECK_NEAR(lattice, corner, 1.0e-12);

    for (int step = 0; step < 128; ++step) {
        const double t = static_cast<double>(step) * 0.131;
        const double value = noise_mirror::value3({t, t * 0.5 + 2.0, -t}, 7.0);
        CHECK(is_finite(value));
        CHECK(value >= 0.0);
        CHECK(value < 1.0);
    }
}

TEST_CASE(noise_library_simplex_bounded_and_continuous) {
    // Bounded range across a swept line (the line deliberately starts off the
    // lattice: an exact lattice *vertex* is shared by six tetrahedra whose corner
    // sets disagree, so the tie-break there is a measure-zero spike every simplex
    // construction carries).
    for (int step = 0; step < 200; ++step) {
        const double t = 0.005 + static_cast<double>(step) * 0.081;
        const double value = noise_mirror::simplex3({t * 1.7, t * 0.9, t * 2.3}, 23.0);
        CHECK(is_finite(value));
        CHECK(value >= -1.1);
        CHECK(value <= 1.1);
    }

    // Continuity as a Lipschitz bound: a true cell-boundary discontinuity jumps by
    // O(1) across an arbitrarily small move, while a continuous field moves by
    // O(delta). Generic off-lattice points only.
    const double delta = 1.0e-5;
    for (int x = -2; x <= 2; ++x) {
        for (int y = -2; y <= 2; ++y) {
            for (int z = -2; z <= 2; ++z) {
                const double bx = static_cast<double>(x) * 0.41 + 0.37;
                const double by = static_cast<double>(y) * 0.47 + 0.23;
                const double bz = static_cast<double>(z) * 0.53 + 0.61;
                const double a = noise_mirror::simplex3({bx, by, bz}, 23.0);
                const double b = noise_mirror::simplex3({bx + delta, by + delta * 0.5, bz - delta * 0.25}, 23.0);
                CHECK(std::abs(b - a) < 5.0 * delta);
            }
        }
    }
}

TEST_CASE(noise_library_composers_bounded) {
    const noise_mirror::Vec3 p = {1.37, -2.19, 0.73};
    const double fbm4 = noise_mirror::fbm(p, 31.0, 4, 0.5, 2.0);
    CHECK(fbm4 >= -1.0);
    CHECK(fbm4 <= 1.0);

    // Gain 0 keeps only octave 0: the normalised sum is the base gradient field.
    CHECK_NEAR(noise_mirror::fbm(p, 31.0, 4, 0.0, 2.0), noise_mirror::gradient3(p, 31.0), 1.0e-12);

    const double ridge = noise_mirror::ridged(p, 41.0, 3, 0.5, 2.0);
    CHECK(ridge >= 0.0);
    CHECK(ridge <= 1.0);
    const double lumps = noise_mirror::billow(p, 43.0, 3, 0.5, 2.0);
    CHECK(lumps >= 0.0);
    CHECK(lumps <= 1.0);
}

TEST_CASE(noise_library_warp_continuous) {
    // A small input move moves the warped point by a bounded amount: no
    // discontinuity.
    const noise_mirror::Vec3 p = {0.6, 1.4, -0.3};
    const noise_mirror::Vec3 a = noise_mirror::warp(p, 51.0, 0.8, 4);
    const noise_mirror::Vec3 b = noise_mirror::warp({p.x + 0.01, p.y + 0.01, p.z + 0.01}, 51.0, 0.8, 4);
    CHECK(std::abs(a.x - b.x) < 0.1);
    CHECK(std::abs(a.y - b.y) < 0.1);
    CHECK(std::abs(a.z - b.z) < 0.1);
    // Amount 0 is the identity.
    const noise_mirror::Vec3 identity = noise_mirror::warp(p, 51.0, 0.0, 4);
    CHECK_NEAR(identity.x, p.x, 1.0e-12);
    CHECK_NEAR(identity.y, p.y, 1.0e-12);
    CHECK_NEAR(identity.z, p.z, 1.0e-12);
}

TEST_CASE(noise_library_wind_gust_bounded_and_scrolled) {
    // Range over a swept time window, then continuity as a Lipschitz bound on a
    // tiny time move (a discontinuity would break the O(delta) bound).
    for (int step = 0; step < 100; ++step) {
        const double time = static_cast<double>(step) * 0.05;
        const double gust = noise_mirror::wind_gust(12.0, -3.0, time, 1.0, 0.25, 2.0, 0.35, 61.0);
        CHECK(gust >= 0.0);
        CHECK(gust <= 1.0);
    }
    const double delta = 1.0e-5;
    for (int step = 0; step < 20; ++step) {
        const double time = 0.7 + static_cast<double>(step) * 0.11;
        const double a = noise_mirror::wind_gust(12.0, -3.0, time, 1.0, 0.25, 2.0, 0.35, 61.0);
        const double b = noise_mirror::wind_gust(12.0, -3.0, time + delta, 1.0, 0.25, 2.0, 0.35, 61.0);
        // Time slope = |grad fbm| (~3) * scroll speed (|wind_dir|^2 * speed ~2.1)
        // ~ 6.4/s; 20/s leaves margin and still fails an actual discontinuity.
        CHECK(std::abs(b - a) < 20.0 * delta);
    }
}

TEST_CASE(noise_library_tiled_gradient_repeats) {
    // One full period along any wrapped axis reproduces the value exactly: the
    // corner seeds see wrapped lattice coordinates and the fraction is unchanged.
    const double seed = 5.5;
    const double rx = 8.0;
    const double ry = 6.0;
    const double x = 2.37;
    const double y = 4.71;
    CHECK_NEAR(noise_mirror::gradient2_tiled(x, y, seed, rx, ry),
               noise_mirror::gradient2_tiled(x + rx, y, seed, rx, ry), 1.0e-12);
    CHECK_NEAR(noise_mirror::gradient2_tiled(x, y, seed, rx, ry),
               noise_mirror::gradient2_tiled(x, y + ry, seed, rx, ry), 1.0e-12);
    CHECK_NEAR(noise_mirror::gradient2_tiled(x, y, seed, rx, ry),
               noise_mirror::gradient2_tiled(x + rx, y + ry, seed, rx, ry), 1.0e-12);
    // A repeat_size of 0 means "no wrap on this axis": the tiled call matches the
    // untiled one.
    CHECK_NEAR(noise_mirror::gradient2_tiled(x, y, seed, 0.0, 0.0),
               noise_mirror::gradient2(x, y, seed), 1.0e-12);
}

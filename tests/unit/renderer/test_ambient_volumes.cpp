// AmbientVolume CPU contract tests. The math mirrors shaders/glsl/include/ambient_volume.glsl
// statement for statement, so a change on either side fails here. All tests are device-free.
//
//   .\build\windows-x64\bin\whale_tests.exe --filter ambient

#include "whale/renderer/AmbientVolume.h"
#include "whale/renderer/DeferredLighting.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

bool near(f32 a, f32 b, f32 tolerance = 1.0e-4f) {
    return std::abs(a - b) <= tolerance;
}

AmbientVolume box_volume() {
    AmbientVolume volume;
    volume.shape = AmbientVolumeShape::Box;
    volume.center = {0.0f, 0.0f, 0.0f};
    volume.half_extent = {2.0f, 1.0f, 3.0f};
    volume.soft_transition = 1.0f;
    return volume;
}

AmbientVolume sphere_volume() {
    AmbientVolume volume;
    volume.shape = AmbientVolumeShape::Sphere;
    volume.center = {0.0f, 0.0f, 0.0f};
    volume.half_extent = {2.0f, 2.0f, 2.0f};
    volume.soft_transition = 1.0f;
    return volume;
}

std::filesystem::path write_temp(const std::string& name, const std::string& contents) {
    const std::filesystem::path path =
        test::process_temp_directory("whale_ambient_volumes") / name;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << contents;
    return path;
}

struct FrameFixture {
    AmbientVolumeFrame frame;
};

FrameFixture make_frame(std::span<const AmbientVolume> volumes, const Vec3& camera = {0.0f, 0.0f, 10.0f},
                        std::array<u32, 3> resolution = {8, 8, 8}, u32 per_voxel = 4) {
    FrameFixture fixture;
    prepare_ambient_volumes(volumes, camera, resolution, per_voxel, fixture.frame);
    return fixture;
}

} // namespace

TEST_CASE(ambient_volume_contract) {
    CHECK(kMaxAmbientVolumes == 64);
    CHECK(kAmbientVolumeRecordVec4 == 7);
    CHECK(kAmbientVolumeRecordBytes == 112);
    CHECK(sizeof(AmbientVolumeGpuRecord) == 112);
    CHECK(sizeof(AmbientVolumeParams) == 64 + 64 * 112);
    CHECK(offsetof(AmbientVolumeParams, records) == 64);
    CHECK(DeferredLightingPass::Bindings::kAmbientSet == 8);
    CHECK(DeferredLightingPass::kDescriptorSetCount == 9);

    const AmbientVolumeGpuRecord record = pack_ambient_volume(box_volume(), 1.0f);
    CHECK_NEAR(record.falloff_flags.x, 2.0f, 1.0e-6f);
    CHECK_NEAR(record.falloff_flags.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(record.falloff_flags.z, 3.0f, 1.0e-6f);
    CHECK(static_cast<u32>(record.falloff_flags.w + 0.5f) == 0u);
    CHECK_NEAR(record.diffuse_tint_fade.w, 1.0f, 1.0e-6f);

    AmbientVolume sphere = sphere_volume();
    sphere.blend = AmbientVolumeBlend::Alpha;
    sphere.use_radiance = true;
    const AmbientVolumeGpuRecord sphere_record = pack_ambient_volume(sphere, 0.5f);
    const u32 flags = static_cast<u32>(sphere_record.falloff_flags.w + 0.5f);
    CHECK((flags & kAmbientVolumeFlagSphere) != 0u);
    CHECK((flags & kAmbientVolumeFlagAlphaBlend) != 0u);
    CHECK((flags & kAmbientVolumeFlagRadiance) != 0u);
    CHECK_NEAR(sphere_record.diffuse_tint_fade.w, 0.5f, 1.0e-6f);
}

TEST_CASE(ambient_volume_box_coverage_and_falloff_monotonicity) {
    const AmbientVolume volume = box_volume();
    const AmbientVolumeGpuRecord record = pack_ambient_volume(volume, 1.0f);

    CHECK_NEAR(ambient_volume_coverage(record, {0.0f, 0.0f, 0.0f}), 1.0f, 1.0e-6f);
    // The y half extent and soft are both 1, so moving half a metre toward the y face halves the
    // coverage. The x face is the limiting axis from x = 1.5 outward.
    CHECK_NEAR(ambient_volume_coverage(record, {0.0f, 0.5f, 0.0f}), 0.5f, 1.0e-5f);
    CHECK_NEAR(ambient_volume_coverage(record, {1.5f, 0.0f, 0.0f}), 0.5f, 1.0e-5f);
    CHECK_NEAR(ambient_volume_coverage(record, {2.0f, 0.0f, 0.0f}), 0.0f, 1.0e-5f);
    CHECK_NEAR(ambient_volume_coverage(record, {2.1f, 0.0f, 0.0f}), 0.0f, 1.0e-5f);

    // Monotone decreasing along +x from the centre (the ramp is measured from the inset
    // surface, so it rises to 1 at the centre and falls to 0 at the volume surface).
    f32 last = ambient_volume_coverage(record, {0.0f, 0.0f, 0.0f});
    for (u32 step = 1; step <= 32; ++step) {
        const f32 x = 2.2f * static_cast<f32>(step) / 32.0f;
        const f32 coverage = ambient_volume_coverage(record, {x, 0.0f, 0.0f});
        CHECK(coverage <= last + 1.0e-5f);
        last = coverage;
    }

    // A larger soft transition lowers coverage at the same point but still reaches 0 at the
    // surface; the clamp keeps the value in [0, 1].
    AmbientVolume wide = volume;
    wide.soft_transition = 2.0f;
    const AmbientVolumeGpuRecord wide_record = pack_ambient_volume(wide, 1.0f);
    CHECK(ambient_volume_coverage(wide_record, {1.5f, 0.0f, 0.0f}) <
          ambient_volume_coverage(record, {1.5f, 0.0f, 0.0f}));
    CHECK_NEAR(ambient_volume_coverage(wide_record, {2.0f, 0.0f, 0.0f}), 0.0f, 1.0e-5f);
}

TEST_CASE(ambient_volume_sphere_coverage_and_soft_transition) {
    AmbientVolume volume = sphere_volume();
    const AmbientVolumeGpuRecord record = pack_ambient_volume(volume, 1.0f);

    CHECK_NEAR(ambient_volume_coverage(record, {0.0f, 0.0f, 0.0f}), 1.0f, 1.0e-5f);
    CHECK_NEAR(ambient_volume_coverage(record, {1.0f, 0.0f, 0.0f}), 1.0f, 1.0e-5f);
    CHECK_NEAR(ambient_volume_coverage(record, {1.5f, 0.0f, 0.0f}), 0.5f, 1.0e-5f);
    CHECK_NEAR(ambient_volume_coverage(record, {2.0f, 0.0f, 0.0f}), 0.0f, 1.0e-5f);

    f32 last = 2.0f;
    for (u32 step = 0; step <= 40; ++step) {
        const f32 radius = 2.2f * static_cast<f32>(step) / 40.0f;
        // Diagonal direction exercises the ellipsoid radial scaling.
        const Vec3 point = normalize(Vec3{1.0f, 1.0f, 1.0f}) * radius;
        const f32 coverage = ambient_volume_coverage(record, point);
        CHECK(coverage <= last + 1.0e-5f);
        CHECK(coverage >= -1.0e-6f && coverage <= 1.0f + 1.0e-6f);
        last = coverage;
    }

    volume.soft_transition = 4.0f;
    const AmbientVolumeGpuRecord soft = pack_ambient_volume(volume, 1.0f);
    CHECK(ambient_volume_coverage(soft, {1.5f, 0.0f, 0.0f}) <
          ambient_volume_coverage(record, {1.5f, 0.0f, 0.0f}));
    CHECK_NEAR(ambient_volume_coverage(soft, {2.0f, 0.0f, 0.0f}), 0.0f, 1.0e-5f);
}

TEST_CASE(ambient_volume_priority_resolve) {
    AmbientVolume low;
    low.shape = AmbientVolumeShape::Box;
    low.half_extent = {3.0f, 3.0f, 3.0f};
    low.soft_transition = 3.0f;
    low.diffuse_tint = {0.5f, 1.0f, 1.0f};
    low.specular_tint = {0.5f, 1.0f, 1.0f};
    low.priority = 1.0f;

    AmbientVolume high = low;
    high.diffuse_tint = {1.0f, 0.5f, 1.0f};
    high.specular_tint = {1.0f, 0.5f, 1.0f};
    high.priority = 9.0f;

    const std::array<AmbientVolume, 2> volumes{low, high};
    const FrameFixture fixture = make_frame(volumes);
    CHECK(fixture.frame.enabled);
    CHECK(fixture.frame.volume_count == 2u);
    const AmbientVolumeSample sample = sample_ambient_volumes(fixture.frame, {0.0f, 0.0f, 0.0f});
    CHECK(sample.inside_grid);
    // Both multiply, applied low first then high, so the product carries both channels.
    CHECK_NEAR(sample.diffuse_tint.x, 0.5f, 1.0e-5f);
    CHECK_NEAR(sample.diffuse_tint.y, 0.5f, 1.0e-5f);
    CHECK_NEAR(sample.diffuse_tint.z, 1.0f, 1.0e-5f);
    // The sorted record 0 is the high-priority volume.
    CHECK(sample.volume == 0u);

    // Alpha blend on the highest priority replaces the lower tint at full coverage.
    AmbientVolume alpha = high;
    alpha.blend = AmbientVolumeBlend::Alpha;
    const std::array<AmbientVolume, 2> alpha_volumes{low, alpha};
    const FrameFixture alpha_fixture = make_frame(alpha_volumes);
    const AmbientVolumeSample alpha_sample =
        sample_ambient_volumes(alpha_fixture.frame, {0.0f, 0.0f, 0.0f});
    CHECK_NEAR(alpha_sample.diffuse_tint.x, 1.0f, 1.0e-5f);
    CHECK_NEAR(alpha_sample.diffuse_tint.y, 0.5f, 1.0e-5f);
    CHECK_NEAR(alpha_sample.diffuse_tint.z, 1.0f, 1.0e-5f);
    CHECK(alpha_sample.volume == 0u);

    // Deterministic order: equal priorities fall back to view distance, then authored index.
    AmbientVolume a = low;
    AmbientVolume b = high;
    b.priority = a.priority;
    a.center = {-4.0f, 0.0f, 0.0f};
    b.center = {0.0f, 0.0f, 0.0f};
    const std::array<AmbientVolume, 2> tie_volumes{a, b};
    const FrameFixture tie_fixture = make_frame(tie_volumes, {0.0f, 0.0f, 10.0f});
    const AmbientVolumeSample tie_sample =
        sample_ambient_volumes(tie_fixture.frame, {0.0f, 0.0f, 0.0f});
    CHECK(tie_sample.considered == 2u);
    CHECK(tie_sample.volume == 0u); // the nearer volume (b) sorts first

    // Repeating the prepare yields the identical grid (no hash/float-order drift).
    AmbientVolumeFrame repeat;
    prepare_ambient_volumes(tie_volumes, {0.0f, 0.0f, 10.0f}, {8, 8, 8}, 4, repeat);
    CHECK(repeat.grid == tie_fixture.frame.grid);
}

TEST_CASE(ambient_volume_cull_distance_and_fade) {
    AmbientVolume volume = box_volume();
    volume.center = {0.0f, 0.0f, 0.0f};
    volume.cull_distance = 10.0f;
    volume.cull_fade_range = 4.0f;
    const std::array<AmbientVolume, 1> volumes{volume};

    // Camera inside the fade band: distance 8 -> fade (10 - 8) / 4 = 0.5.
    const FrameFixture faded = make_frame(volumes, {0.0f, 0.0f, 8.0f});
    CHECK(faded.frame.enabled);
    const AmbientVolumeSample faded_sample =
        sample_ambient_volumes(faded.frame, {0.0f, 0.0f, 0.0f});
    CHECK_NEAR(faded_sample.coverage, 0.5f, 1.0e-5f);

    // Distance 9 -> fade 0.25, monotonically smaller.
    const FrameFixture further = make_frame(volumes, {0.0f, 0.0f, 9.0f});
    const AmbientVolumeSample further_sample =
        sample_ambient_volumes(further.frame, {0.0f, 0.0f, 0.0f});
    CHECK(further_sample.coverage < faded_sample.coverage);

    // Outside cull distance: the volume is dropped entirely and the fallback is the identity.
    const FrameFixture culled = make_frame(volumes, {0.0f, 0.0f, 10.5f});
    CHECK(!culled.frame.enabled);
    CHECK(culled.frame.volume_count == 0u);
    const AmbientVolumeSample culled_sample =
        sample_ambient_volumes(culled.frame, {0.0f, 0.0f, 0.0f});
    CHECK_NEAR(culled_sample.diffuse_tint.x, 1.0f, 0.0f);
    CHECK_NEAR(culled_sample.radiance_weight, 0.0f, 0.0f);

    // Hard cut (fade range 0) inside the distance.
    volume.cull_fade_range = 0.0f;
    const std::array<AmbientVolume, 1> hard{volume};
    const FrameFixture hard_frame = make_frame(hard, {0.0f, 0.0f, 9.0f});
    CHECK_NEAR(sample_ambient_volumes(hard_frame.frame, {0.0f, 0.0f, 0.0f}).coverage, 1.0f,
               1.0e-5f);
}

TEST_CASE(ambient_volume_grid_voxel_clamp) {
    const std::array<AmbientVolume, 1> volumes{box_volume()};
    const FrameFixture fixture = make_frame(volumes, {0.0f, 0.0f, 10.0f}, {8, 4, 6}, 2);
    const AmbientVolumeFrame& frame = fixture.frame;
    CHECK(frame.grid_resolution[0] == 8u);
    CHECK(frame.grid_resolution[1] == 4u);
    CHECK(frame.grid_resolution[2] == 6u);
    CHECK(frame.grid.size() == static_cast<usize>(8 * 4 * 6) * 3u);

    const Vec3 minimum = frame.bounds_min;
    const Vec3 maximum = frame.bounds_max;
    // Outside the grid on every axis clamps to the nearest border voxel.
    const std::array<u32, 3> low = frame.voxel_for({minimum.x - 100.0f, minimum.y - 100.0f,
                                                    minimum.z - 100.0f});
    CHECK(low[0] == 0u && low[1] == 0u && low[2] == 0u);
    const std::array<u32, 3> high = frame.voxel_for({maximum.x + 100.0f, maximum.y + 100.0f,
                                                     maximum.z + 100.0f});
    CHECK(high[0] == 7u && high[1] == 3u && high[2] == 5u);
    CHECK(high[0] < frame.grid_resolution[0]);
    CHECK(high[1] < frame.grid_resolution[1]);
    CHECK(high[2] < frame.grid_resolution[2]);
    CHECK(frame.voxel_entry_count(99u, 99u, 99u) == frame.voxel_entry_count(7u, 3u, 5u));

    // A point outside the AABB grid is the identity sample even though the voxel clamps.
    const AmbientVolumeSample outside =
        sample_ambient_volumes(frame, {maximum.x + 1.0f, 0.0f, 0.0f});
    CHECK(!outside.inside_grid);
    CHECK_NEAR(outside.diffuse_tint.x, 1.0f, 0.0f);
    CHECK(outside.considered == 0u);

    // A point on the clamped border reports the border entry count (the volume touches it).
    const u32 border = frame.voxel_entry_count(7u, 3u, 5u);
    const AmbientVolumeSample clamped =
        sample_ambient_volumes(frame, {maximum.x + 0.5f, maximum.y - 0.01f, maximum.z - 0.01f});
    CHECK(!clamped.inside_grid);
    CHECK(border <= frame.max_per_voxel);
}

TEST_CASE(ambient_volume_missing_and_empty_fallback) {
    AmbientVolumeFrame frame;
    prepare_ambient_volumes(std::span<const AmbientVolume>{}, Vec3{0.0f, 0.0f, 0.0f}, {8, 8, 8}, 4, frame);
    CHECK(!frame.enabled);
    CHECK(frame.volume_count == 0u);
    CHECK(frame.grid.empty());
    const AmbientVolumeSample sample = sample_ambient_volumes(frame, {0.0f, 0.0f, 0.0f});
    CHECK_NEAR(sample.diffuse_tint.x, 1.0f, 0.0f);
    CHECK_NEAR(sample.specular_tint.z, 1.0f, 0.0f);
    CHECK_NEAR(sample.radiance_weight, 0.0f, 0.0f);
    CHECK(!sample.inside_grid);

    AmbientVolumeFile missing;
    std::string error;
    CHECK(!load_ambient_volumes(
        std::filesystem::temp_directory_path() / "whale_ambient_does_not_exist_12345.txt", missing,
        &error));
    CHECK(!error.empty());
    CHECK(missing.volumes.empty());

    const std::filesystem::path empty_path = write_temp("whale_ambient_empty.txt", "# nothing\n");
    AmbientVolumeFile empty;
    CHECK(load_ambient_volumes(empty_path, empty, &error));
    CHECK(empty.volumes.empty());
    CHECK(empty.grid_resolution[0] == kAmbientVolumeDefaultGridX);
    CHECK(empty.max_per_voxel == kAmbientVolumeDefaultMaxPerVoxel);
    std::filesystem::remove(empty_path);
}

TEST_CASE(ambient_volume_energy_bounds) {
    AmbientVolume volume = sphere_volume();
    volume.diffuse_tint = {1.4f, 0.4f, 0.9f};
    volume.specular_tint = {0.9f, 1.2f, 0.6f};
    volume.radiance = {0.3f, 0.4f, 0.5f};
    volume.use_radiance = true;
    volume.blend = AmbientVolumeBlend::Alpha;
    const std::array<AmbientVolume, 1> volumes{volume};
    const FrameFixture fixture = make_frame(volumes, {0.0f, 0.0f, 10.0f}, {16, 16, 16}, 4);

    for (u32 z = 0; z < 17; ++z) {
        for (u32 y = 0; y < 17; ++y) {
            for (u32 x = 0; x < 17; ++x) {
                const Vec3 point{-2.4f + 4.8f * static_cast<f32>(x) / 16.0f,
                                 -2.4f + 4.8f * static_cast<f32>(y) / 16.0f,
                                 -2.4f + 4.8f * static_cast<f32>(z) / 16.0f};
                const AmbientVolumeSample sample = sample_ambient_volumes(fixture.frame, point);
                CHECK(std::isfinite(sample.diffuse_tint.x));
                CHECK(std::isfinite(sample.specular_tint.y));
                CHECK(sample.coverage >= 0.0f && sample.coverage <= 1.0f);
                CHECK(sample.radiance_weight >= 0.0f && sample.radiance_weight <= 1.0f);
                CHECK(sample.diffuse_tint.x >= 0.0f && sample.diffuse_tint.x <= 1.4f + 1.0e-5f);
                CHECK(sample.diffuse_tint.y >= 0.0f && sample.diffuse_tint.y <= 1.4f + 1.0e-5f);
                CHECK(sample.specular_tint.y >= 0.0f && sample.specular_tint.y <= 1.2f + 1.0e-5f);
            }
        }
    }

    // Off-path parity: the identity sample is exact, so a disabled frame leaves the ink unchanged.
    AmbientVolumeFrame disabled;
    prepare_ambient_volumes(std::span<const AmbientVolume>{}, Vec3{}, {8, 8, 8}, 4, disabled);
    const AmbientVolumeSample identity = sample_ambient_volumes(disabled, {1.0f, 2.0f, 3.0f});
    CHECK(identity.diffuse_tint.x == 1.0f && identity.diffuse_tint.y == 1.0f &&
          identity.diffuse_tint.z == 1.0f);
    CHECK(identity.specular_tint.x == 1.0f && identity.specular_tint.y == 1.0f &&
          identity.specular_tint.z == 1.0f);
    CHECK(identity.radiance_weight == 0.0f);

    // A Layer that is fully inside a multiply volume with tint 1 is an exact identity too.
    AmbientVolume neutral;
    neutral = box_volume();
    neutral.diffuse_tint = Vec3::one();
    neutral.specular_tint = Vec3::one();
    neutral.soft_transition = 8.0f;
    const std::array<AmbientVolume, 1> neutral_volumes{neutral};
    const FrameFixture neutral_frame = make_frame(neutral_volumes);
    const AmbientVolumeSample neutral_sample =
        sample_ambient_volumes(neutral_frame.frame, {0.0f, 0.0f, 0.0f});
    CHECK(neutral_sample.diffuse_tint.x == 1.0f);
    CHECK(neutral_sample.specular_tint.x == 1.0f);
}

TEST_CASE(ambient_volume_loader_round_trip) {
    const std::string text =
        "# whale ambient volumes v1\n"
        "grid 16 8 12\n"
        "max_per_voxel 3\n"
        "volume\n"
        "  shape box\n"
        "  center 1 2 3\n"
        "  half_extent 4 5 6\n"
        "  rotation 0 0.5 0\n"
        "  diffuse_tint 1.1 0.9 0.7\n"
        "  specular_tint 0.8 0.85 0.95\n"
        "  radiance 0.2 0.3 0.4\n"
        "  use_radiance 1\n"
        "  blend alpha\n"
        "  soft_transition 2.5\n"
        "  priority -3\n"
        "  cull_distance 80\n"
        "  cull_fade_range 10\n"
        "end\n"
        "volume\n"
        "  shape sphere\n"
        "  center -2 0 0\n"
        "  half_extent 2 2 2\n"
        "end\n";
    const std::filesystem::path path = write_temp("whale_ambient_loader.txt", text);
    AmbientVolumeFile file;
    std::string error;
    REQUIRE(load_ambient_volumes(path, file, &error));
    CHECK(file.volumes.size() == 2u);
    CHECK(file.grid_resolution[0] == 16u && file.grid_resolution[1] == 8u &&
          file.grid_resolution[2] == 12u);
    CHECK(file.max_per_voxel == 3u);
    CHECK(file.volumes[0].shape == AmbientVolumeShape::Box);
    CHECK(near(file.volumes[0].center.x, 1.0f));
    CHECK(near(file.volumes[0].half_extent.z, 6.0f));
    CHECK(file.volumes[0].blend == AmbientVolumeBlend::Alpha);
    CHECK(file.volumes[0].use_radiance);
    CHECK(near(file.volumes[0].priority, -3.0f));
    CHECK(near(file.volumes[0].cull_distance, 80.0f));
    CHECK(file.volumes[1].shape == AmbientVolumeShape::Sphere);
    std::filesystem::remove(path);

    const std::filesystem::path bad = write_temp("whale_ambient_bad.txt",
                                                 "volume\n  shape pyramid\nend\n");
    AmbientVolumeFile bad_file;
    CHECK(!load_ambient_volumes(bad, bad_file, &error));
    CHECK(error.find("line 2") != std::string::npos);
    std::filesystem::remove(bad);
}

TEST_CASE(ambient_volume_demo_scene_is_deterministic) {
    const std::vector<AmbientVolume> first = ambient_volume_demo_scene();
    const std::vector<AmbientVolume> second = ambient_volume_demo_scene();
    REQUIRE(first.size() == 2u);
    CHECK(first[0].shape == AmbientVolumeShape::Box);
    CHECK(first[1].shape == AmbientVolumeShape::Sphere);
    CHECK(first[0].priority < first[1].priority);
    CHECK(first[1].use_radiance);
    for (u32 index = 0; index < first.size(); ++index) {
        CHECK(first[index].center.x == second[index].center.x);
        CHECK(first[index].center.y == second[index].center.y);
        CHECK(first[index].center.z == second[index].center.z);
        CHECK(first[index].soft_transition == second[index].soft_transition);
    }
    // The two demo volumes overlap around the courtyard origin.
    const FrameFixture fixture = make_frame(first, {10.0f, 4.0f, 22.0f}, {32, 16, 32}, 4);
    CHECK(fixture.frame.enabled);
    CHECK(fixture.frame.volume_count == 2u);
    const AmbientVolumeSample overlap =
        sample_ambient_volumes(fixture.frame, {0.0f, 2.0f, 0.0f});
    CHECK(overlap.considered == 2u);
    CHECK(overlap.radiance_weight > 0.0f);
}

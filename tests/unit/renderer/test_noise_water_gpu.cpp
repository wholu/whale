// GPU/CPU parity for the surface noise library and the Gerstner water model. The
// probe shader (tests/shaders/noise_water_probe.comp) includes the shipping
// shaders/glsl/include/noise.glsl and water.glsl, so this compares the exact
// functions a water or material pass would run against the double-precision
// mirrors in noise_water_mirror.h. Skips when no Vulkan device exists; CI sets
// WHALE_REQUIRE_GPU so a missing device fails there instead of silently shrinking
// coverage.
//
//   .\build\windows-x64\bin\whale_tests.exe --filter noise_water_gpu

#include "gpu_test_context.h"
#include "noise_water_mirror.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <vector>

using namespace whale;

namespace {

constexpr double kProbeTime = 1.37;
constexpr double kProbeDepth = 4.0;
constexpr double kProbeMaskDepth = 3.0;
constexpr double kGravity = 9.81;

// The same eight waves the band-linearity case packs; low -> middle -> high order
// with band ids 0/1/2 in the drive word.
std::vector<std::array<double, 8>> probe_waves() {
    return {
        {1.0, 0.0, 12.0, 0.5, 0.6, 0.0, 0.0, 0.0},
        {0.0, 1.0, 9.0, 0.35, 0.5, 0.0, 0.0, 0.0},
        {-0.7, 0.7, 7.0, 0.25, 0.4, 1.0, 0.0, 0.0},
        {0.6, -0.8, 5.0, 0.2, 0.5, 1.0, 0.0, 0.0},
        {1.0, 1.0, 3.5, 0.12, 0.3, 2.0, 0.0, 0.0},
        {-1.0, 0.3, 2.6, 0.1, 0.4, 2.0, 0.0, 0.0},
        {0.2, -1.0, 2.1, 0.08, 0.5, 2.0, 0.0, 0.0},
        {0.9, 0.44, 1.8, 0.06, 0.6, 2.0, 0.0, 0.0},
    };
}

} // namespace

TEST_CASE(noise_water_gpu_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("noise_water_gpu_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP noise_water_gpu_matches_cpu: compute unavailable\n");
        return;
    }

    // Off-lattice positions with distinct seeds; the f32 the GPU sees is exactly
    // what the mirror evaluates in double, so the comparison isolates float vs
    // double rounding, not an input mismatch.
    struct Case {
        float x;
        float y;
        float z;
        float seed;
    };
    const Case cases[] = {
        {0.37f, 0.23f, 0.61f, 1.0f},
        {1.19f, -0.71f, 2.33f, 3.5f},
        {-2.05f, 0.88f, 1.11f, 17.0f},
        {3.41f, 1.63f, -0.42f, 31.0f},
        {0.02f, 2.71f, 0.93f, 5.5f},
        {-1.37f, -2.19f, 0.73f, 41.0f},
        {2.77f, 0.41f, 3.07f, 7.0f},
        {-0.44f, 1.02f, -1.88f, 23.0f},
    };
    const u32 case_count = static_cast<u32>(std::size(cases));

    std::vector<Vec4> positions(case_count);
    for (u32 index = 0; index < case_count; ++index) {
        positions[index] = Vec4{cases[index].x, cases[index].y, cases[index].z, cases[index].seed};
    }
    const std::vector<std::array<double, 4>> words = water_mirror::pack_waves(probe_waves());
    std::vector<Vec4> wave_words(words.size());
    for (usize index = 0; index < words.size(); ++index) {
        wave_words[index] = Vec4{static_cast<f32>(words[index][0]), static_cast<f32>(words[index][1]),
                                 static_cast<f32>(words[index][2]),
                                 static_cast<f32>(words[index][3])};
    }

    std::vector<Vec4> results(static_cast<usize>(case_count) * 4u);

    rhi::Device& device = gpu.device();
    auto case_buffer =
        device.create_buffer(positions.data(), positions.size() * sizeof(Vec4), rhi::BufferUsage::Storage);
    auto wave_buffer =
        device.create_buffer(wave_words.data(), wave_words.size() * sizeof(Vec4), rhi::BufferUsage::Storage);
    auto result_buffer = device.create_buffer(nullptr, results.size() * sizeof(Vec4),
                                              rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, results.size() * sizeof(Vec4),
                                        rhi::BufferUsage::Staging);
    REQUIRE(case_buffer != nullptr);
    REQUIRE(wave_buffer != nullptr);
    REQUIRE(result_buffer != nullptr);
    REQUIRE(staging != nullptr);

    // Set 0 carries the probe's own bindings (results, cases); WATER_SET is 1, so
    // water.glsl's packed wave buffer sits at set 1 binding 0.
    const rhi::DescriptorBinding main_bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    const rhi::DescriptorBinding wave_bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto main_layout = device.create_descriptor_set_layout(main_bindings);
    auto wave_layout = device.create_descriptor_set_layout(wave_bindings);
    REQUIRE(main_layout != nullptr);
    REQUIRE(wave_layout != nullptr);
    auto main_set = device.create_descriptor_set(*main_layout);
    auto wave_set = device.create_descriptor_set(*wave_layout);
    REQUIRE(main_set != nullptr);
    REQUIRE(wave_set != nullptr);
    main_set->write_storage_buffer(0, *result_buffer);
    main_set->write_storage_buffer(1, *case_buffer);
    wave_set->write_storage_buffer(0, *wave_buffer);

    const std::vector<u8> code = whale_gpu_test::read_test_spirv("noise_water_probe.comp.spv");
    REQUIRE(!code.empty());
    const rhi::DescriptorSetLayout* layouts[] = {main_layout.get(), wave_layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "noise-water-probe";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const bool submitted = device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *main_set);
        commands.bind_compute_descriptor_set(1, *wave_set);
        commands.push_compute_constants(&case_count, sizeof(case_count));
        commands.dispatch((case_count + 63u) / 64u);
        commands.buffer_barrier(*result_buffer, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*result_buffer, *staging, results.size() * sizeof(Vec4));
    });
    REQUIRE(submitted);
    REQUIRE(staging->read(results.data(), results.size() * sizeof(Vec4)));

    for (u32 index = 0; index < case_count; ++index) {
        const noise_mirror::Vec3 p{static_cast<double>(cases[index].x),
                                   static_cast<double>(cases[index].y),
                                   static_cast<double>(cases[index].z)};
        const double seed = static_cast<double>(cases[index].seed);
        const water_mirror::Vec2 xz{cases[index].x, cases[index].z};

        const double gradient = noise_mirror::gradient3(p, seed);
        const double value = noise_mirror::value3(p, seed);
        const double simplex = noise_mirror::simplex3(p, seed);
        const double fbm = noise_mirror::fbm(p, seed, 4, 0.5, 2.0);
        const double ridged = noise_mirror::ridged(p, seed, 3, 0.5, 2.0);
        const double billow = noise_mirror::billow(p, seed, 3, 0.5, 2.0);
        const double gust =
            noise_mirror::wind_gust(xz.x, xz.y, kProbeTime, 1.0, 0.35, 2.0, 0.35, seed);
        const double warped = noise_mirror::gradient3(noise_mirror::warp(p, seed, 0.8, 3), seed);

        const Vec4 gpu_a = results[index * 4u + 0u];
        const Vec4 gpu_b = results[index * 4u + 1u];
        CHECK_NEAR(gpu_a.x, gradient, 2.0e-4f);
        CHECK_NEAR(gpu_a.y, value, 2.0e-4f);
        CHECK_NEAR(gpu_a.z, simplex, 2.0e-4f);
        CHECK_NEAR(gpu_a.w, fbm, 2.0e-4f);
        CHECK_NEAR(gpu_b.x, ridged, 2.0e-4f);
        CHECK_NEAR(gpu_b.y, billow, 2.0e-4f);
        CHECK_NEAR(gpu_b.z, gust, 2.0e-4f);
        CHECK_NEAR(gpu_b.w, warped, 4.0e-4f);

        const water_mirror::WaveSample full = water_mirror::gerstner_waves(
            words, 0, 8, -1, {static_cast<double>(xz.x), static_cast<double>(xz.y)}, kProbeTime,
            kProbeDepth, kProbeMaskDepth, kGravity);
        const water_mirror::WaveSample low = water_mirror::gerstner_waves(
            words, 0, 8, 0, {static_cast<double>(xz.x), static_cast<double>(xz.y)}, kProbeTime,
            kProbeDepth, kProbeMaskDepth, kGravity);
        const water_mirror::WaveSample middle = water_mirror::gerstner_waves(
            words, 0, 8, 1, {static_cast<double>(xz.x), static_cast<double>(xz.y)}, kProbeTime,
            kProbeDepth, kProbeMaskDepth, kGravity);
        const water_mirror::WaveSample high = water_mirror::gerstner_waves(
            words, 0, 8, 2, {static_cast<double>(xz.x), static_cast<double>(xz.y)}, kProbeTime,
            kProbeDepth, kProbeMaskDepth, kGravity);
        const water_mirror::Vec3 normal = water_mirror::reconstruct_normal(full);
        const double attenuation =
            water_mirror::depth_attenuation(kProbeDepth, kProbeMaskDepth, 8.0);

        const Vec4 gpu_c = results[index * 4u + 2u];
        const Vec4 gpu_d = results[index * 4u + 3u];
        CHECK_NEAR(gpu_c.x, normal.y, 2.0e-4f);
        CHECK_NEAR(gpu_c.y, full.wpo.x, 2.0e-4f);
        CHECK_NEAR(gpu_c.z, full.wpo.y, 2.0e-4f);
        CHECK_NEAR(gpu_c.w, full.crest, 2.0e-4f);
        CHECK_NEAR(gpu_d.x, low.wpo.y, 2.0e-4f);
        CHECK_NEAR(gpu_d.y, middle.wpo.y, 2.0e-4f);
        CHECK_NEAR(gpu_d.z, high.wpo.y, 2.0e-4f);
        CHECK_NEAR(gpu_d.w, attenuation, 2.0e-4f);
    }
}

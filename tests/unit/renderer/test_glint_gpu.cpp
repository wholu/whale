// test_glint_gpu.cpp - part of tests/unit/renderer/test_glint.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_glint_shared.h.

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/LightDirection.h"
#include "whale/rhi/Device.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace whale;

#include "unit/renderer/test_glint_shared.h"

TEST_CASE(glint_cpu_reference_synthetic_scene) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    CHECK(volume.valid());
    const std::vector<GlintBox> boxes = synthetic_room_boxes();
    GlintSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = Vec3::zero();
    sun.ambient = {0.4f, 0.5f, 0.6f};

    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * kGlintIrradianceTexels * kGlintIrradianceTexels);
    std::vector<Vec2> moments(probes * kGlintDepthTexels * kGlintDepthTexels);
    std::vector<GlintRaySample> rays(volume.rays);
    for (u32 probe = 0; probe < probes; ++probe) {
        const Vec3 origin = volume.position(probe);
        for (u32 ray = 0; ray < volume.rays; ++ray) {
            rays[ray] = trace_reference_ray(volume, boxes, sun, origin, probe, ray);
        }
        const GlintProbeUpdate update = glint_update_probe_cpu(volume, rays, {}, {}, Vec3{}, 0u);
        for (u32 texel = 0; texel < kGlintIrradianceTexels * kGlintIrradianceTexels; ++texel) {
            CHECK(std::isfinite(update.irradiance[texel].x));
            CHECK(update.irradiance[texel].x >= 0.0f);
            irradiance[static_cast<usize>(probe) * kGlintIrradianceTexels * kGlintIrradianceTexels +
                       texel] = update.irradiance[texel];
        }
        for (u32 texel = 0; texel < kGlintDepthTexels * kGlintDepthTexels; ++texel) {
            CHECK(update.moments[texel].x >= 0.0f);
            CHECK(update.moments[texel].y + 1.0e-4f >=
                  update.moments[texel].x * update.moments[texel].x);
            moments[static_cast<usize>(probe) * kGlintDepthTexels * kGlintDepthTexels + texel] =
                update.moments[texel];
        }
    }

    const GlintFieldSample sample = glint_sample_field_cpu(volume, Vec3{0, 0, 0}, Vec3{0, 1, 0},
                                                            irradiance, moments);
    CHECK(sample.weight > 0.0f);
    CHECK(sample.irradiance.x > 0.0f);
    CHECK(sample.irradiance.x < sun.ambient.x + 1.0e-3f); // albedo <= 1 keeps it bounded
}

TEST_CASE(glint_gpu_reference_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("glint_gpu_reference_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP glint_gpu_reference_matches_cpu: no compute/storage images\n");
        return;
    }

    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    volume.hysteresis = 0.0f;
    const std::vector<GlintBox> boxes = synthetic_room_boxes();
    GlintSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = Vec3::zero();
    sun.ambient = {0.4f, 0.5f, 0.6f};

    GlintPass pass;
    REQUIRE(pass.create(device,
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_trace.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_update.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_border.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_bounds.comp.spv"));
    pass.set_uniform_sky(true);
    REQUIRE(pass.configure(volume, boxes, sun));
    pass.update_frame(volume, sun, 0u, Vec3{0, 0, 0});

    std::unique_ptr<rhi::Texture> sky;
    REQUIRE(create_sky_cube(device, sky));
    pass.set_ibl_texture(*sky);
    REQUIRE(device.submit_immediate(
        [&](rhi::CommandList& commands) { pass.record_probe_passes(commands); }));

    const u32 width = volume.irradiance_width();
    const u32 height = volume.irradiance_height();
    const u64 bytes = static_cast<u64>(width) * height * 8u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*pass.irradiance_atlas(), rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*pass.irradiance_atlas(), *staging);
    }));
    std::vector<u8> pixels(static_cast<usize>(bytes));
    REQUIRE(staging->read(pixels.data(), bytes));

    // CPU reference for every probe texel.
    std::vector<GlintRaySample> rays(volume.rays);
    f32 worst = 0.0f;
    u32 reported = 0;
    f64 gpu_sum = 0.0;
    u32 gpu_count = 0;
    for (usize index = 0; index < pixels.size(); index += 8) {
        u16 bits = 0;
        std::memcpy(&bits, pixels.data() + index, sizeof(bits));
        gpu_sum += half_to_float(bits);
        ++gpu_count;
    }
    std::printf("    glint GPU mean R %.6f over %u texels\n",
                static_cast<double>(gpu_sum / std::max(gpu_count, 1u)), gpu_count);
    for (u32 probe = 0; probe < volume.probe_count(); ++probe) {
        const Vec3 origin = volume.position(probe);
        for (u32 ray = 0; ray < volume.rays; ++ray) {
            rays[ray] = trace_reference_ray(volume, boxes, sun, origin, probe, ray);
        }
        const GlintProbeUpdate reference = glint_update_probe_cpu(volume, rays, {}, {}, Vec3{}, 0u);
        const u32 tile_x = probe % volume.atlas_tiles_x();
        const u32 tile_y = probe / volume.atlas_tiles_x();
        for (u32 y = 0; y < kGlintIrradianceTexels; ++y) {
            for (u32 x = 0; x < kGlintIrradianceTexels; ++x) {
                const u32 atlas_x = tile_x * kGlintIrradianceStride + 1u + x;
                const u32 atlas_y = tile_y * kGlintIrradianceStride + 1u + y;
                const usize offset = (static_cast<usize>(atlas_y) * width + atlas_x) * 8u;
                for (u32 channel = 0; channel < 3; ++channel) {
                    u16 bits = 0;
                    std::memcpy(&bits, pixels.data() + offset + channel * 2u, sizeof(bits));
                    const f32 actual = half_to_float(bits);
                    const Vec3& expected_vec =
                        reference.irradiance[static_cast<usize>(y) * kGlintIrradianceTexels + x];
                    const f32 expected_value = channel == 0   ? expected_vec.x
                                               : channel == 1 ? expected_vec.y
                                                              : expected_vec.z;
                    worst = std::max(worst, std::fabs(actual - expected_value));
                    if (std::fabs(actual - expected_value) > 2.0e-3f && reported < 12) {
                        std::printf(
                            "    mismatch probe %u texel (%u,%u) channel %u actual %.5f expected %.5f\n",
                            probe, x, y, channel, static_cast<double>(actual),
                            static_cast<double>(expected_value));
                        ++reported;
                    }
                    CHECK_NEAR(actual, expected_value, 2.0e-3f);
                }
            }
        }
    }
    std::printf("    glint CPU/GPU worst irradiance delta %.6f\n", static_cast<double>(worst));
    CHECK(worst < 2.0e-3f);
}

TEST_CASE(glint_gpu_untraced_probes_are_invalid) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("glint_gpu_untraced_probes_are_invalid");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP glint_gpu_untraced_probes_are_invalid: no compute/storage images\n");
        return;
    }

    using namespace renderer;
    // One probe per frame: after two frames probes 0 and 1 are traced and the remaining six must
    // still report validity 0, which is what drives the per-probe IBL fallback.
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 1;
    const std::vector<GlintBox> boxes = synthetic_room_boxes();
    GlintSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = Vec3::zero();
    sun.ambient = {0.4f, 0.5f, 0.6f};

    GlintPass pass;
    REQUIRE(pass.create(device,
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_trace.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_update.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_border.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_bounds.comp.spv"));
    pass.set_uniform_sky(true);
    REQUIRE(pass.configure(volume, boxes, sun));
    std::unique_ptr<rhi::Texture> sky;
    REQUIRE(create_sky_cube(device, sky));
    pass.set_ibl_texture(*sky);
    for (u32 frame = 0; frame < 2; ++frame) {
        pass.update_frame(volume, sun, frame, Vec3{0, 0, 0});
        REQUIRE(device.submit_immediate(
            [&](rhi::CommandList& commands) { pass.record_probe_passes(commands); }));
    }

    const u32 width = volume.depth_width();
    const u32 height = volume.depth_height();
    const u64 bytes = static_cast<u64>(width) * height * 8u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*pass.depth_atlas(), rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*pass.depth_atlas(), *staging);
    }));
    std::vector<u8> pixels(static_cast<usize>(bytes));
    REQUIRE(staging->read(pixels.data(), bytes));

    const auto validity = [&](u32 probe) {
        const u32 tile_x = probe % volume.atlas_tiles_x();
        const u32 tile_y = probe / volume.atlas_tiles_x();
        const u32 atlas_x = tile_x * kGlintDepthStride + 1u + kGlintDepthTexels / 2u;
        const u32 atlas_y = tile_y * kGlintDepthStride + 1u + kGlintDepthTexels / 2u;
        const usize offset = (static_cast<usize>(atlas_y) * width + atlas_x) * 8u + 6u;
        u16 bits = 0;
        std::memcpy(&bits, pixels.data() + offset, sizeof(bits));
        return half_to_float(bits);
    };
    CHECK(validity(0) > 0.5f);
    CHECK(validity(1) > 0.5f);
    for (u32 probe = 2; probe < volume.probe_count(); ++probe) {
        CHECK(validity(probe) < 0.5f);
    }
}

TEST_CASE(glint_gpu_deterministic) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("glint_gpu_deterministic");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        test::count_gpu_skip();
        std::printf("    SKIP glint_gpu_deterministic: no compute/storage images\n");
        return;
    }

    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-1.0f, -1.0f, -1.0f};
    volume.extent = {2.0f, 2.0f, 2.0f};
    volume.dims = {2, 2, 2};
    volume.rays = 32;
    volume.update_budget = 8;
    volume.hysteresis = 0.0f;
    const std::vector<GlintBox> boxes = synthetic_room_boxes();
    GlintSun sun;
    sun.direction = {0.4f, 0.8f, 0.2f};
    sun.color = {1.5f, 1.4f, 1.2f};
    sun.ambient = {0.2f, 0.25f, 0.3f};

    GlintPass pass;
    REQUIRE(pass.create(device,
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_trace.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_update.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_border.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_bounds.comp.spv"));
    pass.set_uniform_sky(true);
    REQUIRE(pass.configure(volume, boxes, sun));

    std::unique_ptr<rhi::Texture> sky;
    REQUIRE(create_sky_cube(device, sky));
    pass.set_ibl_texture(*sky);

    const u32 width = volume.irradiance_width();
    const u32 height = volume.irradiance_height();
    const u64 bytes = static_cast<u64>(width) * height * 8u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    std::vector<std::vector<u8>> runs;
    for (u32 run = 0; run < 2; ++run) {
        pass.update_frame(volume, sun, 0u, Vec3{0, 0, 0});
        REQUIRE(device.submit_immediate(
            [&](rhi::CommandList& commands) { pass.record_probe_passes(commands); }));
        REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
            commands.transition(*pass.irradiance_atlas(), rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*pass.irradiance_atlas(), *staging);
        }));
        std::vector<u8> pixels(static_cast<usize>(bytes));
        REQUIRE(staging->read(pixels.data(), bytes));
        runs.push_back(std::move(pixels));
    }
    CHECK(runs[0] == runs[1]);
}

// ---------------------------------------------------------------------------------------------
// P1 quality lane
// ---------------------------------------------------------------------------------------------

TEST_CASE(glint_neighbour_clamp_bounds_are_order_independent) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-2.0f, -2.0f, -2.0f};
    volume.extent = {4.0f, 4.0f, 4.0f};
    volume.dims = {4, 4, 4};
    volume.rays = 32;
    volume.update_budget = 64;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * 64u);
    std::vector<u8> validity(probes, 1u);
    for (u32 probe = 0; probe < probes; ++probe) {
        for (u32 texel = 0; texel < 64u; ++texel) {
            const f32 value = 0.2f + 0.01f * static_cast<f32>(probe) +
                              0.001f * static_cast<f32>(texel % 7u);
            irradiance[static_cast<usize>(probe) * 64u + texel] = Vec3{value, value, value};
        }
    }
    const Vec3 camera{0.0f, 0.0f, 0.0f};
    const u32 centre = volume.index(1, 1, 1);
    const GlintProbeBounds first =
        glint_compute_probe_bounds_cpu(volume, irradiance, validity, centre, camera);
    const GlintProbeBounds second =
        glint_compute_probe_bounds_cpu(volume, irradiance, validity, centre, camera);
    CHECK(first.valid);
    CHECK(first.minimum.x == second.minimum.x);
    CHECK(first.maximum.x == second.maximum.x);
    CHECK(first.variance == second.variance);
    CHECK(first.maximum.x >= first.minimum.x);
    CHECK(first.coverage > 0.99f);
    CHECK(first.confidence > 0.0f && first.confidence <= 1.0f);

    const Vec3 inside{first.minimum.x + (first.maximum.x - first.minimum.x) * 0.5f, 0.0f, 0.0f};
    const Vec3 clamped = glint_clamp_to_bounds_cpu(Vec3{1000.0f, -1000.0f, 0.0f}, first);
    CHECK(clamped.x <= first.maximum.x + (first.maximum.x - first.minimum.x) * 0.05f + 1.0e-4f);
    CHECK(clamped.y >= first.minimum.y - (first.maximum.y - first.minimum.y) * 0.05f - 1.0e-4f);
    CHECK(glint_clamp_to_bounds_cpu(inside, first).x == inside.x);
    // Invalid bounds leave the value untouched (the first trace path).
    GlintProbeBounds invalid;
    CHECK(glint_clamp_to_bounds_cpu(Vec3{5.0f, 5.0f, 5.0f}, invalid).x == 5.0f);
    std::printf("    glint clamp: bounds [%.4f, %.4f], variance %.6f\n",
                static_cast<double>(first.minimum.x), static_cast<double>(first.maximum.x),
                static_cast<double>(first.variance));
}


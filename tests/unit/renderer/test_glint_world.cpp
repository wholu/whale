// test_glint_world.cpp - part of tests/unit/renderer/test_glint.cpp, split out by the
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

TEST_CASE(glint_sun_direction_guard_is_finite) {
    // glint_trace_radiance_cpu() and the Glint GPU upload both derive the sun direction from the
    // same GlintSun. Zero used to produce a dead term; NaN/Inf previously propagated into the
    // returned radiance. The shared guard maps every degenerate input to +Y.
    constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
    constexpr f32 kInf = std::numeric_limits<f32>::infinity();
    const renderer::GlintBox box{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, {0.5f, 0.5f, 0.5f}, 0.0f};
    renderer::GlintSun sun;
    sun.color = {2.0f, 2.0f, 2.0f};
    sun.ambient = {0.1f, 0.1f, 0.1f};
    const auto finite = [](const Vec3& value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    for (const Vec3& invalid : {Vec3{}, Vec3{kNaN, 0.0f, 0.0f}, Vec3{0.0f, kInf, 0.0f},
                                Vec3{0.0f, 1.0e-9f, 0.0f}}) {
        sun.direction = invalid;
        const Vec3 radiance =
            renderer::glint_trace_radiance_cpu(box, Vec3{0.0f, 1.0f, 0.0f}, sun, Vec3{0.5f, 0.5f, 0.5f});
        CHECK(finite(radiance));
        CHECK(radiance.x >= 0.0f);
        CHECK(radiance.y >= 0.0f);
        CHECK(radiance.z >= 0.0f);
    }
    // A valid direction keeps its orientation: light straight down is blocked by the +Y receiver.
    sun.direction = {0.0f, 1.0f, 0.0f};
    const Vec3 lit = renderer::glint_trace_radiance_cpu(box, Vec3{0.0f, 1.0f, 0.0f}, sun,
                                                        Vec3{0.5f, 0.5f, 0.5f});
    CHECK(lit.y > 0.1f);
}

// ---------------------------------------------------------------------------------------------
// World-scale selection lane (--glint-world)
// ---------------------------------------------------------------------------------------------

TEST_CASE(glint_world_selection_snaps_in_probe_steps) {
    using namespace renderer;
    GlintVolume base;
    const f32 radius = 16.0f;
    const Vec3 base_center = base.origin + base.extent * 0.5f;

    const GlintWorldSelection first =
        glint_world_select(base, radius, kGlintWorldDefaultCore, kGlintWorldDefaultSnap,
                           base_center, GlintWorldSelection{});
    CHECK(first.active);
    CHECK(!first.moved);
    CHECK(first.generation == 1u);
    CHECK_NEAR(first.origin.x, base_center.x - radius, 1.0e-4f);
    CHECK_NEAR(first.origin.z, base_center.z - radius, 1.0e-4f);
    CHECK(first.rotation[0] == 0u && first.rotation[2] == 0u);

    // Camera motion inside the core does not move the volume (no jitter-driven re-snap).
    const GlintWorldSelection inside =
        glint_world_select(base, radius, kGlintWorldDefaultCore, kGlintWorldDefaultSnap,
                           base_center + Vec3{4.0f, 0.0f, -3.0f}, first);
    CHECK(!inside.moved);
    CHECK(inside.origin.x == first.origin.x && inside.origin.z == first.origin.z);
    CHECK(inside.generation == first.generation);

    // Leaving the core snaps the origin by a whole number of probe cells; the atlas tile
    // rotation is the anchor modulo the grid.
    const Vec3 spacing{2.0f * radius / static_cast<f32>(base.dims[0]),
                       base.extent.y / static_cast<f32>(base.dims[1]),
                       2.0f * radius / static_cast<f32>(base.dims[2])};
    const u32 snap_cells_x =
        std::max(1u, static_cast<u32>(std::lround(radius * kGlintWorldDefaultSnap / spacing.x)));
    const f32 step_x = static_cast<f32>(snap_cells_x) * spacing.x;
    const GlintWorldSelection moved =
        glint_world_select(base, radius, kGlintWorldDefaultCore, kGlintWorldDefaultSnap,
                           base_center + Vec3{3.0f * step_x + 1.0f, 0.0f, 0.0f}, first);
    CHECK(moved.active);
    CHECK(moved.moved);
    CHECK(moved.generation == first.generation + 1u);
    const f32 delta = moved.origin.x - first.origin.x;
    CHECK_NEAR(delta / step_x, std::round(delta / step_x), 1.0e-3f);
    CHECK(moved.anchor[0] == static_cast<i64>(std::lround(delta / step_x)));
    const i64 shift = moved.anchor[0] * static_cast<i64>(snap_cells_x);
    const i64 expected_rotation = ((shift % base.dims[0]) + base.dims[0]) % base.dims[0];
    CHECK(moved.rotation[0] == static_cast<u32>(expected_rotation));

    // Same input and same previous state are bit-identical (deterministic selection).
    const GlintWorldSelection again =
        glint_world_select(base, radius, kGlintWorldDefaultCore, kGlintWorldDefaultSnap,
                           base_center + Vec3{3.0f * step_x + 1.0f, 0.0f, 0.0f}, first);
    CHECK(again.origin.x == moved.origin.x && again.origin.z == moved.origin.z);
    CHECK(again.rotation[0] == moved.rotation[0]);
    CHECK(again.generation == moved.generation);

    const GlintVolume world = glint_world_volume(base, moved, radius);
    CHECK_NEAR(world.extent.x, 2.0f * radius, 1.0e-4f);
    CHECK_NEAR(world.extent.z, 2.0f * radius, 1.0e-4f);
    CHECK(world.origin.y == base.origin.y);
    CHECK(world.valid());

    // A non-finite camera must not produce an unspecified integer anchor.
    const GlintWorldSelection non_finite =
        glint_world_select(base, radius, kGlintWorldDefaultCore, kGlintWorldDefaultSnap,
                           Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f}, moved);
    CHECK(non_finite.origin.x == moved.origin.x && non_finite.origin.z == moved.origin.z);
    CHECK(non_finite.anchor == moved.anchor);
    // Residency mapping: identity when the selection is inactive, rotation otherwise.
    GlintWorldSelection identity;
    for (u32 local = 0; local < world.probe_count(); local += 97u) {
        CHECK(glint_world_slot(world, identity, local) == local);
        const u32 slot = glint_world_slot(world, moved, local);
        CHECK(slot < world.probe_count());
        const Vec3 position = glint_world_probe_position(world, moved, local);
        CHECK_NEAR(position.x, world.position(local).x, 1.0e-4f);
    }
}

TEST_CASE(glint_world_budget_is_hard_and_evicts_far_probes) {
    using namespace renderer;
    GlintVolume base;
    base.origin = {-4.0f, 0.0f, -4.0f};
    base.extent = {8.0f, 8.0f, 8.0f};
    base.dims = {8, 4, 8};
    const f32 radius = 4.0f;
    const Vec3 camera{0.0f, 1.0f, 0.0f};
    const GlintWorldSelection selection =
        glint_world_select(base, radius, kGlintWorldDefaultCore, kGlintWorldDefaultSnap, camera,
                           GlintWorldSelection{});
    const GlintVolume world = glint_world_volume(base, selection, radius);
    const u32 count = world.probe_count();

    std::vector<u32> schedule(16u, 0u);
    const u32 full = glint_world_schedule(world, selection, camera, 8u, 0u, schedule);
    CHECK(full == 8u);
    std::vector<bool> seen(count, false);
    for (u32 index = 0; index < full; ++index) {
        CHECK(schedule[index] < count);
        CHECK(!seen[schedule[index]]);
        seen[schedule[index]] = true;
    }
    // The nearest half is ordered by distance, then by index: the farthest probe of the volume
    // can never win a slot in the priority half.
    const u32 nearest = 4u;
    const auto distance_squared = [&](u32 probe) {
        const Vec3 delta = world.position(probe) - camera;
        return dot(delta, delta);
    };
    for (u32 index = 1; index < nearest; ++index) {
        const f32 previous = distance_squared(schedule[index - 1u]);
        const f32 current = distance_squared(schedule[index]);
        CHECK(previous <= current);
    }
    u32 farthest = 0u;
    for (u32 probe = 1; probe < count; ++probe) {
        if (distance_squared(probe) > distance_squared(farthest)) {
            farthest = probe;
        }
    }
    bool farthest_priority = false;
    for (u32 index = 0; index < nearest; ++index) {
        farthest_priority = farthest_priority || schedule[index] == farthest;
    }
    CHECK(!farthest_priority);

    // A smaller budget is a strict cap and stays unique/deterministic.
    std::vector<u32> small(16u, 0u);
    const u32 small_count = glint_world_schedule(world, selection, camera, 4u, 0u, small);
    CHECK(small_count == 4u);
    std::vector<bool> small_seen(count, false);
    for (u32 index = 0; index < small_count; ++index) {
        CHECK(!small_seen[small[index]]);
        small_seen[small[index]] = true;
    }
    std::vector<u32> small_again(16u, 0u);
    CHECK(glint_world_schedule(world, selection, camera, 4u, 0u, small_again) == small_count);
    CHECK(small == small_again);

    // The round-robin half visits every probe within ceil(count / block) frames.
    const u32 block = 8u - nearest;
    const u32 frames = (count + block - 1u) / block;
    std::vector<bool> visited(count, false);
    for (u32 frame = 0; frame < frames; ++frame) {
        std::vector<u32> frame_schedule(8u, 0u);
        CHECK(glint_world_schedule(world, selection, camera, 8u, frame, frame_schedule) == 8u);
        for (u32 probe : frame_schedule) {
            visited[probe] = true;
        }
    }
    for (u32 probe = 0; probe < count; ++probe) {
        CHECK(visited[probe]);
    }

    // A budget larger than the grid is clamped, never over-dispatched.
    std::vector<u32> huge(count + 8u, 0u);
    CHECK(glint_world_schedule(world, selection, camera, count + 32u, 0u, huge) == count);
}

TEST_CASE(glint_far_field_fallback_is_shared_and_bounded) {
    using namespace renderer;
    GlintSun sun;
    sun.direction = {0.0f, 1.0f, 0.0f};
    sun.color = {2.0f, 2.4f, 3.0f};
    sun.ambient = {0.2f, 0.25f, 0.3f};

    const Vec3 up = glint_far_field_irradiance(sun, Vec3{0.0f, 1.0f, 0.0f}, 1.0f);
    const Vec3 down = glint_far_field_irradiance(sun, Vec3{0.0f, -1.0f, 0.0f}, 1.0f);
    const Vec3 side = glint_far_field_irradiance(sun, Vec3{1.0f, 0.0f, 0.0f}, 1.0f);
    CHECK(up.y > side.y);
    CHECK_NEAR(side.y, down.y, 1.0e-6f);
    CHECK_NEAR(down.y, 0.0f, 1.0e-6f);
    CHECK_NEAR(up.y, sun.color.y * (kGlintFarSunVisibility / kLocalPi), 1.0e-5f);
    CHECK_NEAR(glint_far_field_irradiance(sun, Vec3{0.0f, 1.0f, 0.0f}, 0.5f).y, up.y * 0.5f,
               1.0e-6f);
    CHECK(glint_far_field_irradiance(sun, Vec3{0.0f, 1.0f, 0.0f}, 0.0f).y == 0.0f);
    CHECK_NEAR(glint_far_field_radiance(sun, Vec3{0.0f, 1.0f, 0.0f}, 1.0f).y, up.y * 1.5f,
               1.0e-6f);

    // Exit distance: from the centre of a 42 x 9 x 42 volume along +X is half the x extent.
    GlintVolume base;
    const Vec3 center = base.origin + base.extent * 0.5f;
    CHECK_NEAR(glint_volume_exit_distance(base, center, Vec3{1.0f, 0.0f, 0.0f}, 100.0f),
               base.extent.x * 0.5f, 1.0e-3f);
    CHECK_NEAR(glint_volume_exit_distance(base, base.origin + Vec3{-1.0f, 1.0f, 1.0f},
                                          Vec3{1.0f, 0.0f, 0.0f}, 100.0f),
               100.0f, 1.0e-3f);
    CHECK_NEAR(glint_volume_exit_distance(base, center, Vec3{0.0f, 1.0f, 0.0f}, 100.0f),
               base.extent.y * 0.5f, 1.0e-3f);

    // Ambient blend: off and fully covered paths return the near result bit-identically; an
    // uncovered pixel adds exactly the far diffuse term.
    GlintAmbientBlend near_blend;
    near_blend.diffuse = {0.2f, 0.3f, 0.4f};
    near_blend.coverage = 1.0f;
    const Vec3 albedo{0.5f, 0.5f, 0.5f};
    const Vec3 kd{0.8f, 0.8f, 0.8f};
    CHECK(glint_blend_world_ambient(false, near_blend, sun, Vec3{0, 1, 0}, 1.0f, albedo, kd, 1.0f)
              .diffuse.x == near_blend.diffuse.x);
    CHECK(glint_blend_world_ambient(true, near_blend, sun, Vec3{0, 1, 0}, 1.0f, albedo, kd, 1.0f)
              .diffuse.x == near_blend.diffuse.x);
    GlintAmbientBlend uncovered = near_blend;
    uncovered.coverage = 0.0f;
    uncovered.diffuse = {0.1f, 0.1f, 0.1f};
    const GlintAmbientBlend blended =
        glint_blend_world_ambient(true, uncovered, sun, Vec3{0, 1, 0}, 0.5f, albedo, kd, 1.0f);
    const f32 expected = 0.1f + albedo.x * kd.x * up.x * 0.5f;
    CHECK_NEAR(blended.diffuse.x, expected, 1.0e-5f);
    CHECK(glint_blend_world_ambient(true, uncovered, sun, Vec3{0, 1, 0}, 0.0f, albedo, kd, 1.0f)
              .diffuse.x == uncovered.diffuse.x);
}

TEST_CASE(glint_world_temporal_clamp_is_bounded_and_rejects_disocclusion) {
    using namespace renderer;
    const f32 max_history = 0.95f;
    for (f32 age : {0.0f, 1.0f, 4.0f, 8.0f, 64.0f}) {
        const f32 alpha = glint_world_temporal_alpha(0.94f, age, 1.0f, 1.0f, false, max_history);
        CHECK(alpha >= 1.0f - max_history - 1.0e-6f);
        CHECK(alpha <= 1.0f);
    }
    CHECK(glint_world_temporal_alpha(0.94f, 8.0f, 1.0f, 1.0f, true, max_history) == 1.0f);
    // A large relative change rejects stale history: at least the rejection alpha.
    const f32 rejected = glint_world_temporal_alpha(0.94f, 8.0f, 1.0f, 0.0f, false, max_history);
    CHECK(rejected >= kGlintWorldRejectAlpha);
    // A zero max history bound takes every sample immediately.
    CHECK(glint_world_temporal_alpha(0.94f, 8.0f, 1.0f, 1.0f, false, 0.0f) == 1.0f);
    // Older history leans on the old estimate more than fresh history.
    const f32 young = glint_world_temporal_alpha(0.94f, 0.0f, 1.0f, 1.0f, false, max_history);
    const f32 old = glint_world_temporal_alpha(0.94f, 8.0f, 1.0f, 1.0f, false, max_history);
    CHECK(young >= old);
}

TEST_CASE(glint_gpu_world_far_field_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("glint_gpu_world_far_field_matches_cpu");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        std::printf("    SKIP glint_gpu_world_far_field_matches_cpu: no compute/storage images\n");
        return;
    }

    using namespace renderer;
    GlintVolume base;
    base.origin = {-1.0f, -2.0f, -1.0f};
    base.extent = {2.0f, 4.0f, 2.0f};
    base.dims = {2, 2, 2};
    base.rays = 32;
    base.update_budget = 8;
    base.hysteresis = 0.0f;
    base.world = true;
    base.world_radius = 4.0f;
    base.world_core = kGlintWorldDefaultCore;
    base.world_snap = kGlintWorldDefaultSnap;
    base.far_field_weight = 0.5f;
    base.temporal_max_history = kGlintWorldDefaultMaxHistory;

    const Vec3 camera{5.0f, 0.0f, 5.0f};
    const GlintWorldSelection selection =
        glint_world_select(base, base.world_radius, base.world_core, base.world_snap, camera,
                           GlintWorldSelection{});
    REQUIRE(selection.active);
    REQUIRE(selection.rotation[0] != 0u || selection.rotation[2] != 0u);
    const GlintVolume world = glint_world_volume(base, selection, base.world_radius);

    std::vector<GlintBox> boxes = synthetic_room_boxes();
    for (GlintBox& box : boxes) {
        box.min += Vec3{5.0f, 0.0f, 5.0f};
        box.max += Vec3{5.0f, 0.0f, 5.0f};
    }
    GlintSun sun;
    sun.direction = {0.4f, 0.8f, 0.2f};
    sun.color = {1.2f, 1.1f, 1.0f};
    sun.ambient = {0.3f, 0.35f, 0.4f};

    GlintPass pass;
    REQUIRE(pass.create(device,
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_trace.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_update.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_border.comp.spv",
                        test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR) / "glint_probe_bounds.comp.spv"));
    pass.set_uniform_sky(true);
    REQUIRE(pass.configure(base, boxes, sun));
    pass.update_frame(base, sun, 0u, camera);
    CHECK(pass.world_selection().active);
    CHECK(pass.world_selection().rotation[0] == selection.rotation[0]);
    CHECK(pass.world_selection().rotation[2] == selection.rotation[2]);
    CHECK(pass.scheduled_probes() == world.probe_count());

    std::unique_ptr<rhi::Texture> sky;
    REQUIRE(create_sky_cube(device, sky));
    pass.set_ibl_texture(*sky);
    REQUIRE(device.submit_immediate(
        [&](rhi::CommandList& commands) { pass.record_probe_passes(commands); }));

    const u32 width = world.irradiance_width();
    const u32 height = world.irradiance_height();
    const u64 bytes = static_cast<u64>(width) * height * 8u;
    auto staging = device.create_buffer(nullptr, bytes, rhi::BufferUsage::Staging);
    REQUIRE(staging != nullptr);
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.transition(*pass.irradiance_atlas(), rhi::TextureLayout::TransferSrc);
        commands.copy_texture_to_buffer(*pass.irradiance_atlas(), *staging);
    }));
    std::vector<u8> pixels(static_cast<usize>(bytes));
    REQUIRE(staging->read(pixels.data(), bytes));

    std::vector<GlintRaySample> rays(world.rays);
    f32 worst = 0.0f;
    u32 bad = 0u;
    u32 bad_probe = 0u;
    u32 bad_x = 0u;
    u32 bad_y = 0u;
    u32 bad_channel = 0u;
    f32 bad_actual = 0.0f;
    f32 bad_expected = 0.0f;
    for (u32 probe = 0; probe < world.probe_count(); ++probe) {
        const Vec3 origin = glint_world_probe_position(world, selection, probe);
        for (u32 ray = 0; ray < world.rays; ++ray) {
            rays[ray] = trace_world_reference_ray(world, boxes, sun, origin, probe, ray);
        }
        const GlintProbeUpdate reference = glint_update_probe_cpu(world, rays, {}, {}, Vec3{}, 0u);
        const u32 slot = glint_world_slot(world, selection, probe);
        const u32 tile_x = slot % world.atlas_tiles_x();
        const u32 tile_y = slot / world.atlas_tiles_x();
        for (u32 y = 0; y < kGlintIrradianceTexels; ++y) {
            for (u32 x = 0; x < kGlintIrradianceTexels; ++x) {
                const u32 atlas_x = tile_x * kGlintIrradianceStride + 1u + x;
                const u32 atlas_y = tile_y * kGlintIrradianceStride + 1u + y;
                const usize offset = (static_cast<usize>(atlas_y) * width + atlas_x) * 8u;
                const Vec3& expected_vec =
                    reference.irradiance[static_cast<usize>(y) * kGlintIrradianceTexels + x];
                for (u32 channel = 0; channel < 3; ++channel) {
                    u16 bits = 0;
                    std::memcpy(&bits, pixels.data() + offset + channel * 2u, sizeof(bits));
                    const f32 actual = half_to_float(bits);
                    const f32 expected_value = channel == 0   ? expected_vec.x
                                               : channel == 1 ? expected_vec.y
                                                              : expected_vec.z;
                    const f32 delta = std::fabs(actual - expected_value);
                    if (delta > 2.0e-3f) {
                        ++bad;
                        if (delta >= worst) {
                            worst = delta;
                            bad_probe = probe;
                            bad_x = x;
                            bad_y = y;
                            bad_channel = channel;
                            bad_actual = actual;
                            bad_expected = expected_value;
                        }
                    } else if (delta > worst) {
                        worst = delta;
                    }
                }
            }
        }
    }
    std::printf("    glint world CPU/GPU worst irradiance delta %.6f at probe %u texel (%u,%u) "
                "channel %u actual %.5f expected %.5f (%u bad)\n",
                static_cast<double>(worst), bad_probe, bad_x, bad_y, bad_channel,
                static_cast<double>(bad_actual), static_cast<double>(bad_expected), bad);
    CHECK(worst < 2.0e-3f);
}

// GlintReflections declares its two history copies after the trace/denoise passes that sample the
// previous frame's history. The copies are side effects (they only feed the next frame), so the
// graph must keep both writers live and order them after their readers.
TEST_CASE(glint_reflection_history_copies_stay_live) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("glint_reflection_history_copies_stay_live");
        return;
    }
    rhi::Device& device = gpu.device();
    renderer::FrameGraph graph(device);

    const auto make_persistent = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = 8;
        desc.height = 8;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
        desc.name = name;
        return device.create_texture(desc);
    };
    const auto scene_history_texture = make_persistent("glint_scene_history");
    const auto reflection_history_texture = make_persistent("glint_reflection_history");
    REQUIRE(scene_history_texture != nullptr);
    REQUIRE(reflection_history_texture != nullptr);
    const renderer::TextureHandle scene_history = graph.import_texture(*scene_history_texture);
    const renderer::TextureHandle reflection_history =
        graph.import_texture(*reflection_history_texture);

    rhi::TextureDesc transient_desc;
    transient_desc.width = 8;
    transient_desc.height = 8;
    transient_desc.format = rhi::TextureFormat::Rgba16Float;
    transient_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    transient_desc.name = "glint_reflection_test";
    const renderer::TextureHandle lit = graph.create_texture(transient_desc);
    const renderer::TextureHandle trace = graph.create_texture(transient_desc);
    const renderer::TextureHandle denoised = graph.create_texture(transient_desc);
    REQUIRE(lit != renderer::FrameGraph::kInvalid);
    REQUIRE(trace != renderer::FrameGraph::kInvalid);
    REQUIRE(denoised != renderer::FrameGraph::kInvalid);

    const std::array<renderer::TextureHandle, 0> no_reads{};
    const std::array<renderer::TextureHandle, 1> write_lit{lit};
    graph.add_compute_pass("test.glint.lit", no_reads, write_lit, [](rhi::CommandList&) {});

    const std::array<renderer::TextureHandle, 1> trace_reads{scene_history};
    const std::array<renderer::TextureHandle, 1> trace_writes{trace};
    graph.add_compute_pass("test.glint.reflection.trace", trace_reads, trace_writes,
                           [](rhi::CommandList&) {});

    const std::array<renderer::TextureHandle, 2> denoise_reads{trace, reflection_history};
    const std::array<renderer::TextureHandle, 1> denoise_writes{denoised};
    graph.add_compute_pass("test.glint.reflection.denoise", denoise_reads, denoise_writes,
                           [](rhi::CommandList&) {});
    graph.add_pass_dependency("test.glint.reflection.denoise", "test.glint.reflection.trace");

    // Same declaration order as GlintReflections: the copies come after their consumers.
    graph.add_copy_pass("test.glint.reflection.scene_history", lit, scene_history);
    graph.add_pass_dependency("test.glint.reflection.scene_history", "test.glint.reflection.trace");
    graph.add_copy_pass("test.glint.reflection.history", denoised, reflection_history);
    graph.add_pass_dependency("test.glint.reflection.history", "test.glint.reflection.denoise");
    graph.add_side_effect(scene_history);
    graph.add_side_effect(reflection_history);

    graph.compile();

    REQUIRE(graph.pass_count() == 5u);
    REQUIRE(graph.live_pass_count() == 5u);
    const std::span<const u32> order = graph.execution_order();
    const auto position = [&](u32 index) {
        return std::find(order.begin(), order.end(), index);
    };
    const auto lit_pass = position(0u);
    const auto trace_pass = position(1u);
    const auto denoise_pass = position(2u);
    const auto scene_copy = position(3u);
    const auto reflection_copy = position(4u);
    REQUIRE(lit_pass != order.end());
    REQUIRE(trace_pass != order.end());
    REQUIRE(denoise_pass != order.end());
    REQUIRE(scene_copy != order.end());
    REQUIRE(reflection_copy != order.end());
    CHECK(lit_pass < scene_copy);
    CHECK(trace_pass < scene_copy);
    CHECK(denoise_pass < reflection_copy);
}

// Glint's debug views share one integer namespace with Umbra and the material/lighting views in
// deferred_light.comp. This scans the shipping shader so a duplicated `debug == N` branch cannot
// compile unnoticed (12 used to mean both Umbra page occupancy and Glint probe validity).

// ---------------------------------------------------------------------------------------------
// Staleness-priority probe scheduling (--glint-world)
// ---------------------------------------------------------------------------------------------

TEST_CASE(glint_world_schedule_priority_puts_never_traced_first) {
    // Bucket 0 of the staleness histogram is the never-traced set, taken in index order: a probe
    // with no data is the first thing the trace budget should buy.
    using namespace renderer;
    GlintVolume volume;
    const u32 count = volume.probe_count();
    std::vector<u32> last_traced(count, kGlintProbeNeverTraced);
    std::vector<u32> out(12u, 0u);
    const u32 written = glint_world_schedule(volume, GlintWorldSelection{}, Vec3{0.0f, 0.0f, 0.0f},
                                             12u, 100u, out, last_traced);
    CHECK(written == 12u);
    for (u32 index = 0; index < 12u; ++index) {
        CHECK(out[index] == index);
    }
}

TEST_CASE(glint_world_schedule_priority_prefers_stale_probes) {
    // One probe aged 30 frames with every other probe freshly traced: the stale probe is the only
    // entry of its high staleness bucket, so it precedes the whole fresh set.
    using namespace renderer;
    GlintVolume volume;
    const u32 count = volume.probe_count();
    const u64 frame = 40u;
    std::vector<u32> last_traced(count, static_cast<u32>(frame - 1u));
    const u32 stale = 500u;
    last_traced[stale] = static_cast<u32>(frame - 30u);
    std::vector<u32> out(64u, 0u);
    const u32 written = glint_world_schedule(volume, GlintWorldSelection{}, Vec3{0.0f, 0.0f, 0.0f},
                                             64u, frame, out, last_traced);
    CHECK(written == 64u);
    CHECK(out[0] == stale);
    // The rest of the budget is fresh-probe work; the stale probe must not repeat.
    const auto repeat = std::find(out.begin() + 1, out.end(), stale);
    CHECK(repeat == out.end());
}

TEST_CASE(glint_world_schedule_priority_rotation_keeps_membership_fair) {
    // Probes with equal staleness are walked in a per-frame rotated order: consecutive frames
    // start at different probes, so a budget smaller than a bucket rotates through it instead of
    // freezing one set.
    using namespace renderer;
    GlintVolume volume;
    const u32 count = volume.probe_count();
    std::vector<u32> last_traced(count, 0u);
    std::vector<u32> first(8u, 0u);
    std::vector<u32> second(8u, 0u);
    (void)glint_world_schedule(volume, GlintWorldSelection{}, Vec3{0.0f, 0.0f, 0.0f}, 8u, 0u, first,
                               last_traced);
    (void)glint_world_schedule(volume, GlintWorldSelection{}, Vec3{0.0f, 0.0f, 0.0f}, 8u, 1u, second,
                               last_traced);
    // The rotation start is (frame_index + bucket * 37) mod count; bucket 1 at frames 0 and 1
    // starts at 37 and 38.
    CHECK(first[0] == 37u);
    CHECK(second[0] == 38u);
    // Same set size, different membership: the budget moved on instead of repeating.
    CHECK(first != second);
}

TEST_CASE(glint_world_schedule_empty_last_traced_keeps_legacy_round_robin) {
    // An empty span is the legacy contract: an inactive selection walks a deterministic cursor.
    using namespace renderer;
    GlintVolume volume;
    std::vector<u32> out(5u, 0u);
    const u32 written = glint_world_schedule(volume, GlintWorldSelection{}, Vec3{0.0f, 0.0f, 0.0f},
                                             5u, 3u, out);
    CHECK(written == 5u);
    const u32 count = volume.probe_count();
    const u32 cursor = static_cast<u32>((3u * 5u) % count);
    for (u32 index = 0; index < 5u; ++index) {
        CHECK(out[index] == (cursor + index) % count);
    }
}

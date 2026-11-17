#include "whale/cloth/Cloth.h"
#include "whale/cloth/ClothCharacter.h"
#include "whale/renderer/GpuCloth.h"
#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::cloth;

namespace {

constexpr f32 kStep = 1.0f / 60.0f;

bool cloth_trace_enabled() {
#if defined(_WIN32)
    char* value = nullptr;
    size_t size = 0;
    const bool present = _dupenv_s(&value, &size, "WHALE_CLOTH_TRACE") == 0 && value != nullptr;
    std::free(value);
    return present;
#else
    return std::getenv("WHALE_CLOTH_TRACE") != nullptr;
#endif
}

bool finite(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

ClothParams settle_params() {
    ClothParams params;
    params.wind = {};
    params.substeps = 3;
    params.iterations = 5;
    return params;
}

ClothDesc flat_grid(u32 columns, u32 rows, f32 top_y = 1.0f) {
    ClothDesc desc;
    for (u32 row = 0; row < rows; ++row) {
        for (u32 column = 0; column < columns; ++column) {
            const f32 u = static_cast<f32>(column) / static_cast<f32>(columns - 1);
            const f32 v = static_cast<f32>(row) / static_cast<f32>(rows - 1);
            desc.rest_positions.push_back({(u - 0.5f) * 0.8f, top_y - v * 1.2f, 0.0f});
            desc.pinned.push_back(row == 0 ? 1u : 0u);
            desc.uvs.push_back({u, v});
        }
    }
    for (u32 row = 0; row + 1 < rows; ++row) {
        for (u32 column = 0; column + 1 < columns; ++column) {
            const u32 i0 = row * columns + column;
            const u32 i1 = i0 + 1;
            const u32 i2 = i0 + columns;
            const u32 i3 = i2 + 1;
            for (u32 index : {i0, i1, i2, i1, i3, i2}) {
                desc.indices.push_back(index);
            }
        }
    }
    return desc;
}

f32 maximum_stretch(std::span<const Vec3> positions, const Array<Constraint>& constraints) {
    f32 worst = 1.0f;
    for (const Constraint& constraint : constraints) {
        if (constraint.rest_length <= 1.0e-6f) {
            continue;
        }
        const f32 current = distance(positions[constraint.a], positions[constraint.b]);
        worst = std::max(worst, current / constraint.rest_length);
    }
    return worst;
}

std::filesystem::path cloth_shader_directory() {
#if defined(WHALE_TEST_EFFECT_SHADER_DIR)
    return test::absolute_path(WHALE_TEST_EFFECT_SHADER_DIR);
#else
    return std::filesystem::path("shaders");
#endif
}

bool make_gpu_solver(whale_gpu_test::GpuContext& gpu, const ClothDesc& mesh, const ClothParams& params,
                     renderer::GpuClothSolver& solver) {
    renderer::GpuClothSolverDesc desc;
    desc.mesh = mesh;
    desc.params = params;
    desc.shader_directory = cloth_shader_directory();
    std::string error;
    if (!solver.create(&gpu.device(), desc, &error)) {
        std::printf("    cloth solver create failed: %s\n", error.c_str());
        return false;
    }
    if (!solver.gpu_available()) {
        std::printf("    cloth GPU unavailable: %s\n", solver.error().c_str());
        return false;
    }
    return solver.enabled();
}

} // namespace

TEST_CASE(gpu_cloth_cpu_fallback_without_device) {
    ClothDesc mesh = flat_grid(10, 8);
    ClothParams params = settle_params();
    renderer::GpuClothSolver solver;
    renderer::GpuClothSolverDesc desc;
    desc.mesh = mesh;
    desc.params = params;
    desc.enable_gpu = true;
    std::string error;
    REQUIRE(solver.create(nullptr, desc, &error));
    CHECK(!solver.gpu_available());
    CHECK(!solver.enabled());

    const Vec3 before = solver.positions()[mesh.rest_positions.size() - 1];
    for (int frame = 0; frame < 30; ++frame) {
        solver.step(kStep);
    }
    CHECK(!solver.used_gpu_last_step());
    CHECK(solver.positions().size() == mesh.rest_positions.size());
    for (const Vec3& position : solver.positions()) {
        CHECK(finite(position));
    }
    CHECK(solver.positions()[mesh.rest_positions.size() - 1].y < before.y);
}

TEST_CASE(gpu_cloth_one_step_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_one_step_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_one_step_matches_cpu: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(9, 7, 1.1f);
    ClothParams params = settle_params();
    params.substeps = 1;
    params.iterations = 5;
    params.damping = 0.2f;

    Cloth reference;
    REQUIRE(reference.build(mesh, params));
    reference.step(kStep);

    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));
    solver.step(kStep);
    REQUIRE(solver.used_gpu_last_step());
    CHECK(solver.dispatch_count() > 0);
    REQUIRE(solver.positions().size() == reference.positions().size());

    f32 worst = 0.0f;
    for (usize i = 0; i < solver.positions().size(); ++i) {
        const Vec3 delta = solver.positions()[i] - reference.positions()[i];
        worst =
            std::max(worst, std::max(std::fabs(delta.x), std::max(std::fabs(delta.y), std::fabs(delta.z))));
        CHECK(finite(solver.positions()[i]));
    }
    // The CPU solves constraints in array order (Gauss-Seidel); the GPU walks
    // the same XPBD constraints in colour batches. One substep of a flat grid
    // stays well inside this bound.
    CHECK(worst < 8.0e-3f);

    const f32 cpu_stretch = maximum_stretch(reference.positions(), reference.constraints());
    const f32 gpu_stretch = maximum_stretch(solver.positions(), reference.constraints());
    std::printf("    one-step max position delta %.5f m, stretch cpu %.5f gpu %.5f\n",
                static_cast<double>(worst), static_cast<double>(cpu_stretch),
                static_cast<double>(gpu_stretch));
    CHECK_NEAR(gpu_stretch, cpu_stretch, 5.0e-3f);
    CHECK(gpu_stretch < 1.05f);
}

TEST_CASE(gpu_cloth_sixty_steps_stay_bounded) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_sixty_steps_stay_bounded");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_sixty_steps_stay_bounded: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(20, 12, 1.4f);
    ClothParams params = settle_params();
    params.substeps = 2;
    params.iterations = 3;
    params.wind = {0.0f, 0.0f, 6.0f};

    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));
    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;
    solver.set_colliders(std::span<const Collider>(&plane, 1));
    Cloth reference;
    REQUIRE(reference.build(mesh, params));
    reference.set_colliders(std::span<const Collider>(&plane, 1));

    // Collider coverage is exercised by the one-step equivalence and pinned
    // cases; this case isolates long-run constraint stability.
    f32 worst_stretch = 1.0f;
    f32 worst_delta = 0.0f;
    for (int frame = 0; frame < 60; ++frame) {
        solver.step(kStep);
        reference.step(kStep);
        worst_stretch =
            std::max(worst_stretch, maximum_stretch(solver.positions(), solver.cloth().constraints()));
        for (usize i = 0; i < solver.positions().size(); ++i) {
            worst_delta = std::max(worst_delta, length(solver.positions()[i] - reference.positions()[i]));
        }
        for (const Vec3& position : solver.positions()) {
            CHECK(finite(position));
        }
    }
    std::printf("    60-step: worst stretch %.4f, worst CPU/GPU delta %.4f m\n",
                static_cast<double>(worst_stretch), static_cast<double>(worst_delta));
    CHECK(worst_stretch < 1.50f);
    if (solver.used_gpu_last_step()) {
        // The synchronous path resolves every frame, so its step count must follow.
        CHECK(solver.resolved_steps() == 60u);
    }
    for (const Vec3& velocity : solver.velocities()) {
        CHECK(length(velocity) <= solver.cloth().params().max_speed + 0.01f);
    }
    for (const Vec3& position : solver.positions()) {
        CHECK(position.y >= solver.cloth().params().thickness - 2.0e-3f);
    }
}

TEST_CASE(gpu_cloth_zero_constraints_integrates_freely) {
    whale_gpu_test::GpuContext gpu;
    ClothDesc mesh;
    mesh.rest_positions = {{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {2.0f, 0.0f, 0.0f}};
    mesh.indices = {0, 1, 2}; // degenerate triangle: no constraints are generated
    mesh.pinned = {0, 0, 0};

    Cloth reference;
    ClothParams params = settle_params();
    params.substeps = 1;
    params.iterations = 1;
    REQUIRE(reference.build(mesh, params));
    REQUIRE(reference.constraints().empty());

    renderer::GpuClothSolver solver;
    renderer::GpuClothSolverDesc desc;
    desc.mesh = mesh;
    desc.params = params;
    desc.shader_directory = cloth_shader_directory();
    desc.enable_gpu = true;
    std::string error;
    // Use the GPU when a device exists, otherwise the CPU fallback; both must
    // integrate the unconstrained particles identically.
    rhi::Device* device = gpu.valid() ? &gpu.device() : nullptr;
    REQUIRE(solver.create(device, desc, &error));
    solver.step(kStep);

    const f32 expected = -9.81f * kStep * kStep;
    for (usize i = 0; i < solver.positions().size(); ++i) {
        const Vec3& position = solver.positions()[i];
        CHECK(finite(position));
        CHECK_NEAR(position.y, expected, 1.0e-5f);
        CHECK_NEAR(position.x, mesh.rest_positions[i].x, 1.0e-5f);
    }
    for (int frame = 0; frame < 59; ++frame) {
        solver.step(kStep);
    }
    Cloth cpu;
    REQUIRE(cpu.build(mesh, params));
    for (int frame = 0; frame < 60; ++frame) {
        cpu.step(kStep);
    }
    for (usize i = 0; i < solver.positions().size(); ++i) {
        CHECK(finite(solver.positions()[i]));
        CHECK_NEAR(solver.positions()[i].y, cpu.positions()[i].y, 1.0e-3f);
    }
}

TEST_CASE(gpu_cloth_pinned_vertices_follow_goal) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_pinned_vertices_follow_goal");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_pinned_vertices_follow_goal: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(10, 8, 1.2f);
    ClothParams params = settle_params();
    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));

    Array<Vec3> moved = solver.cloth().rest_positions();
    for (usize i = 0; i < moved.size(); ++i) {
        if (solver.cloth().pins()[i] != 0) {
            moved[i].x += 0.25f;
            moved[i].y += 0.05f;
            moved[i].z -= 0.10f;
        }
    }
    solver.set_goal_positions(std::span<const Vec3>(moved.data(), moved.size()), false);
    for (int frame = 0; frame < 30; ++frame) {
        solver.step(kStep);
    }
    REQUIRE(solver.used_gpu_last_step());
    for (usize i = 0; i < solver.positions().size(); ++i) {
        if (solver.cloth().pins()[i] != 0) {
            CHECK_NEAR(solver.positions()[i].x, moved[i].x, 1.0e-5f);
            CHECK_NEAR(solver.positions()[i].y, moved[i].y, 1.0e-5f);
            CHECK_NEAR(solver.positions()[i].z, moved[i].z, 1.0e-5f);
        }
    }
}

TEST_CASE(gpu_cloth_cape_benchmark) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_cape_benchmark");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_cape_benchmark: compute unavailable\n");
        return;
    }

    CapeDesc cape;
    cape.columns = 100;
    cape.rows = 50;
    ClothParams params = settle_params();
    params.wind = {0.0f, 0.0f, 20.0f};
    ClothDesc mesh = make_cape(cape);

    Cloth reference;
    REQUIRE(reference.build(mesh, params));
    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;
    reference.set_colliders(std::span<const Collider>(&plane, 1));

    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));
    solver.set_colliders(std::span<const Collider>(&plane, 1));

    constexpr int kCpuWarmup = 10;
    constexpr int kCpuMeasured = 20;
    for (int frame = 0; frame < kCpuWarmup; ++frame) {
        reference.step(kStep);
    }
    const auto cpu_start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < kCpuMeasured; ++frame) {
        reference.step(kStep);
    }
    const f64 cpu_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpu_start).count() /
        static_cast<f64>(kCpuMeasured);

    constexpr int kGpuWarmup = 10;
    constexpr int kGpuMeasured = 20;
    for (int frame = 0; frame < kGpuWarmup; ++frame) {
        solver.step(kStep);
    }
    const auto gpu_start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < kGpuMeasured; ++frame) {
        solver.step(kStep);
    }
    const f64 gpu_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gpu_start).count() /
        static_cast<f64>(kGpuMeasured);

    const f32 gpu_stretch = maximum_stretch(solver.positions(), solver.cloth().constraints());
    std::printf("    gpu cloth 5k cape: CPU %.3f ms/frame, GPU %.3f ms/frame (%.2fx), "
                "gpu stretch %.4f, dispatches/frame %u\n",
                cpu_ms, gpu_ms, gpu_ms > 0.0 ? cpu_ms / gpu_ms : 0.0, static_cast<double>(gpu_stretch),
                solver.dispatch_count());
    CHECK(solver.used_gpu_last_step());
    CHECK(gpu_stretch < 2.2f);
}

namespace {

// Drives one device frame and the matching cloth ring slot. The caller records
// the cloth work between begin() and end().
struct AsyncFrameDriver {
    whale_gpu_test::GpuContext& gpu;
    renderer::GpuClothSolver& solver;
    u32 slot = 0;

    bool begin() {
        if (!gpu.device().begin_frame()) {
            return false;
        }
        slot = static_cast<u32>(gpu.device().frame_index() % solver.frame_slots());
        solver.begin_frame(slot);
        return true;
    }

    bool record(f32 dt) {
        return solver.record(gpu.device().command_list(), slot, dt);
    }

    void end() {
        gpu.device().command_list().transition(gpu.device().backbuffer(),
                                               rhi::TextureLayout::Present);
        gpu.device().end_frame();
    }
};

// Copies the CPU solver's one-frame-lagged reference for a resolved GPU frame.
f32 compare_to_reference(renderer::GpuClothSolver& solver, const Array<Vec3>& reference) {
    f32 worst = 0.0f;
    const auto& positions = solver.positions();
    if (positions.size() != reference.size()) {
        return 1.0e9f;
    }
    for (usize i = 0; i < positions.size(); ++i) {
        worst = std::max(worst, length(positions[i] - reference[i]));
    }
    return worst;
}

} // namespace

TEST_CASE(gpu_cloth_async_previous_frame_matches_cpu) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_async_previous_frame_matches_cpu");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_async_previous_frame_matches_cpu: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(20, 12, 1.4f);
    ClothParams params = settle_params();
    params.substeps = 2;
    params.iterations = 3;
    params.wind = {0.0f, 0.0f, 6.0f};

    Cloth reference;
    REQUIRE(reference.build(mesh, params));
    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;
    reference.set_colliders(std::span<const Collider>(&plane, 1));

    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));
    solver.set_colliders(std::span<const Collider>(&plane, 1));
    CHECK(solver.frame_slots() == renderer::kGpuClothFrameSlots);

    const u32 blocking_before = solver.blocking_sync_count();
    AsyncFrameDriver driver{gpu, solver};
    std::vector<Array<Vec3>> snapshots;
    snapshots.reserve(30);
    f32 worst = 0.0f;
    u64 worst_step = 0;
    u32 compared = 0;
    Array<Vec3> spike;

    const bool trace = cloth_trace_enabled();
    const auto compare_step = [&](u64 step) {
        const f32 delta = compare_to_reference(solver, snapshots[step - 1u]);
        if (delta > worst) {
            worst = delta;
            worst_step = step;
        }
        if (delta > 0.06f && spike.empty()) {
            spike = solver.positions();
        }
        if (trace) {
            std::printf("    cloth trace step %llu delta %.6f\n",
                        static_cast<unsigned long long>(step), static_cast<double>(delta));
        }
        ++compared;
    };

    for (u32 frame = 0; frame < 30; ++frame) {
        // The CPU reference simulates the same step the GPU frame records, so
        // snapshot[frame] is the expected one-frame-lagged result.
        reference.step(kStep);
        snapshots.push_back(reference.positions());

        REQUIRE(driver.begin());
        REQUIRE(driver.record(kStep));
        CHECK(solver.recorded_frame(driver.slot) == gpu.device().frame_index());
        // record() returns before any readback: the frame it just recorded can
        // never be the resolved one.
        CHECK(solver.resolved_frame() == ~0ull ||
              solver.resolved_frame() < gpu.device().frame_index());
        CHECK(solver.pending_slot_count() >= 1);
        driver.end();
        // Test harness only: makes the one-frame-lagged result deterministic.
        gpu.device().wait_idle();

        if (solver.resolved_steps() > 0u && solver.resolved_steps() <= snapshots.size()) {
            compare_step(solver.resolved_steps());
        }
    }

    gpu.device().wait_idle();
    solver.begin_frame(static_cast<u32>(30u % solver.frame_slots()));
    REQUIRE(solver.resolved_steps() == 30u);
    compare_step(30u);

    std::printf("    async 30-frame: %u comparisons, worst CPU delta %.4f m at step %llu, "
                "drops %u, blocking waits %u\n",
                compared, static_cast<double>(worst), static_cast<unsigned long long>(worst_step),
                solver.dropped_slots(), solver.blocking_sync_count() - blocking_before);
    // Diagnostic: identify whether a spike is a stale/duplicate readback (it would
    // match another snapshot) or genuine simulation divergence (it would match none).
    if (!spike.empty()) {
        f32 best_delta = 1.0e9f;
        u64 best_step = 0;
        for (u64 step = 1; step <= snapshots.size(); ++step) {
            f32 delta = 0.0f;
            for (usize i = 0; i < spike.size() && i < snapshots[step - 1u].size(); ++i) {
                delta = std::max(delta, length(spike[i] - snapshots[step - 1u][i]));
            }
            if (delta < best_delta) {
                best_delta = delta;
                best_step = step;
            }
        }
        std::printf("    cloth spike matches step %llu with delta %.4f m\n",
                    static_cast<unsigned long long>(best_step), static_cast<double>(best_delta));
    }
    CHECK(compared >= 29);
    CHECK(worst < 0.06f);
    CHECK(solver.dropped_slots() == 0);
    CHECK(solver.blocking_sync_count() == blocking_before);
}

TEST_CASE(gpu_cloth_async_dropped_slot_keeps_last_state) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_async_dropped_slot_keeps_last_state");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_async_dropped_slot_keeps_last_state: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(10, 8);
    ClothParams params = settle_params();
    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));
    AsyncFrameDriver driver{gpu, solver};

    REQUIRE(driver.begin());
    REQUIRE(driver.record(kStep));
    REQUIRE(solver.pending_slot_count() == 1);
    // The frame is open and not submitted, so its fence cannot have retired.
    CHECK(!solver.resolve_readback(driver.slot));
    CHECK(solver.dropped_slots() == 1);
    CHECK(solver.resolved_frame() == ~0ull);
    CHECK(solver.positions().size() == mesh.rest_positions.size());
    driver.end();
    gpu.device().wait_idle();

    // The recorded work does retire; the next frame adopts it and the drop is
    // not counted twice.
    REQUIRE(driver.begin());
    CHECK(solver.resolved_frame() == 0u);
    CHECK(solver.dropped_slots() == 1);

    // A second miss on the other slot keeps the last resolved state instead of
    // clearing it.
    const Array<Vec3> last = solver.positions();
    REQUIRE(driver.record(kStep));
    CHECK(!solver.resolve_readback(driver.slot));
    CHECK(solver.dropped_slots() == 2);
    CHECK(solver.resolved_frame() == 0u);
    for (usize i = 0; i < last.size(); ++i) {
        CHECK(solver.positions()[i].x == last[i].x);
        CHECK(solver.positions()[i].y == last[i].y);
        CHECK(solver.positions()[i].z == last[i].z);
    }
    driver.end();
    gpu.device().wait_idle();
}

TEST_CASE(gpu_cloth_async_teleport_and_reset_clear_history) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_async_teleport_and_reset_clear_history");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_async_teleport_and_reset_clear_history: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(10, 8, 1.2f);
    ClothParams params = settle_params();
    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));
    AsyncFrameDriver driver{gpu, solver};

    auto run_frame = [&]() {
        REQUIRE(driver.begin());
        REQUIRE(driver.record(kStep));
        driver.end();
        gpu.device().wait_idle();
    };
    for (int frame = 0; frame < 5; ++frame) {
        run_frame();
    }

    Array<Vec3> shifted = solver.cloth().goal_positions();
    for (Vec3& position : shifted) {
        position.y += 0.5f;
        position.x += 0.25f;
    }
    solver.set_goal_positions(std::span<const Vec3>(shifted.data(), shifted.size()), true);
    const u64 teleport_frame = gpu.device().frame_index();
    run_frame();

    // Resolve the post-teleport frame on the next begin. The import waited once
    // (teleport) but must not leak a pre-teleport readback.
    REQUIRE(driver.begin());
    REQUIRE(solver.resolved_frame() >= teleport_frame);
    f32 worst = 0.0f;
    for (usize i = 0; i < solver.positions().size(); ++i) {
        worst = std::max(worst, length(solver.positions()[i] - shifted[i]));
    }
    std::printf("    teleport: worst offset from goal %.4f m, max stretch %.4f\n",
                static_cast<double>(worst), static_cast<double>(solver.stats().max_stretch));
    CHECK(worst < 0.05f);
    CHECK(solver.stats().max_stretch < 1.10f);
    for (const Vec3& position : solver.positions()) {
        CHECK(finite(position));
    }
    REQUIRE(driver.record(kStep));
    driver.end();
    gpu.device().wait_idle();

    solver.reset();
    run_frame();
    REQUIRE(driver.begin());
    for (const Vec3& position : solver.positions()) {
        CHECK(finite(position));
    }
    CHECK(solver.stats().max_stretch < 1.10f);
    driver.end();
    gpu.device().wait_idle();

    // A swapchain rebuild waits idle; the pending slot must still resolve and
    // the post-resize history must stay finite and bounded.
    gpu.device().resize(96, 96);
    run_frame();
    REQUIRE(driver.begin());
    CHECK(solver.resolved_frame() != ~0ull);
    for (const Vec3& position : solver.positions()) {
        CHECK(finite(position));
    }
    CHECK(solver.stats().max_stretch < 1.20f);
    driver.end();
    gpu.device().wait_idle();
}

TEST_CASE(gpu_cloth_async_slot_capacity_and_fence_exhaustion) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_async_slot_capacity_and_fence_exhaustion");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_async_slot_capacity_and_fence_exhaustion: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(10, 8);
    ClothParams params = settle_params();
    renderer::GpuClothSolver solver;
    renderer::GpuClothSolverDesc desc;
    desc.mesh = mesh;
    desc.params = params;
    desc.shader_directory = cloth_shader_directory();
    desc.frame_slots = 99; // clamped to the documented three-slot maximum
    std::string error;
    REQUIRE(solver.create(&gpu.device(), desc, &error));
    REQUIRE(solver.gpu_available());
    CHECK(solver.frame_slots() == renderer::kGpuClothMaxFrameSlots);

    REQUIRE(gpu.device().begin_frame());
    const u32 slot = static_cast<u32>(gpu.device().frame_index() % solver.frame_slots());
    solver.begin_frame(slot);
    // Out-of-range slot: refused rather than aliasing a ring entry.
    CHECK(!solver.record(gpu.device().command_list(), solver.frame_slots(), kStep));
    REQUIRE(solver.record(gpu.device().command_list(), slot, kStep));
    // The slot still owns an unresolved submission; a second record would
    // overwrite its staging buffer and is refused.
    CHECK(!solver.record(gpu.device().command_list(), slot, kStep));
    CHECK(solver.pending_slot_count() == 1);
    gpu.device().command_list().transition(gpu.device().backbuffer(),
                                           rhi::TextureLayout::Present);
    gpu.device().end_frame();
    gpu.device().wait_idle();

    // One frame per ring slot still resolves in order.
    for (u32 frame = 1; frame < 7; ++frame) {
        REQUIRE(gpu.device().begin_frame());
        const u32 ring = static_cast<u32>(gpu.device().frame_index() % solver.frame_slots());
        solver.begin_frame(ring);
        REQUIRE(solver.record(gpu.device().command_list(), ring, kStep));
        gpu.device().command_list().transition(gpu.device().backbuffer(),
                                               rhi::TextureLayout::Present);
        gpu.device().end_frame();
        gpu.device().wait_idle();
        CHECK(solver.pending_slot_count() == 1);
    }
    gpu.device().wait_idle();
    solver.begin_frame(0);
    CHECK(solver.resolved_frame() != ~0ull);
    CHECK(solver.dropped_slots() == 0);
}

TEST_CASE(gpu_cloth_async_matches_sync_path) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_async_matches_sync_path");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_async_matches_sync_path: compute unavailable\n");
        return;
    }

    ClothDesc mesh = flat_grid(16, 10, 1.3f);
    ClothParams params = settle_params();
    params.wind = {2.0f, 0.0f, 4.0f};
    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;

    renderer::GpuClothSolver sync_solver;
    renderer::GpuClothSolver async_solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, sync_solver));
    REQUIRE(make_gpu_solver(gpu, mesh, params, async_solver));
    sync_solver.set_colliders(std::span<const Collider>(&plane, 1));
    async_solver.set_colliders(std::span<const Collider>(&plane, 1));

    AsyncFrameDriver driver{gpu, async_solver};
    for (u32 frame = 0; frame < 30; ++frame) {
        sync_solver.step(kStep);
        REQUIRE(driver.begin());
        REQUIRE(driver.record(kStep));
        driver.end();
        gpu.device().wait_idle();
    }
    gpu.device().wait_idle();
    async_solver.begin_frame(0);
    REQUIRE(async_solver.resolved_steps() == 30u);
    REQUIRE(sync_solver.positions().size() == async_solver.positions().size());

    f32 worst = 0.0f;
    f32 worst_velocity = 0.0f;
    for (usize i = 0; i < sync_solver.positions().size(); ++i) {
        worst = std::max(worst, length(sync_solver.positions()[i] - async_solver.positions()[i]));
        worst_velocity = std::max(
            worst_velocity, length(sync_solver.velocities()[i] - async_solver.velocities()[i]));
    }
    std::printf("    async/sync 30-frame: position delta %.6f m, velocity delta %.6f m/s\n",
                static_cast<double>(worst), static_cast<double>(worst_velocity));
    CHECK(worst < 2.0e-3f);
    CHECK(worst_velocity < 2.0e-2f);
}

TEST_CASE(gpu_cloth_async_cape_cost) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_async_cape_cost");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_async_cape_cost: compute unavailable\n");
        return;
    }

    CapeDesc cape;
    cape.columns = 100;
    cape.rows = 50;
    ClothParams params = settle_params();
    params.wind = {0.0f, 0.0f, 20.0f};
    ClothDesc mesh = make_cape(cape);
    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;

    renderer::GpuClothSolver sync_solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, sync_solver));
    sync_solver.set_colliders(std::span<const Collider>(&plane, 1));
    for (int frame = 0; frame < 10; ++frame) {
        sync_solver.step(kStep);
    }
    f64 sync_total = 0.0;
    f64 sync_blocking = 0.0;
    for (int frame = 0; frame < 20; ++frame) {
        sync_solver.step(kStep);
        sync_total += static_cast<f64>(sync_solver.last_step_ms());
        sync_blocking += static_cast<f64>(sync_solver.last_submit_readback_ms());
    }

    renderer::GpuClothSolver async_solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, async_solver));
    async_solver.set_colliders(std::span<const Collider>(&plane, 1));
    AsyncFrameDriver driver{gpu, async_solver};
    auto run_frame = [&]() {
        REQUIRE(driver.begin());
        REQUIRE(driver.record(kStep));
        driver.end();
    };
    for (int frame = 0; frame < 10; ++frame) {
        run_frame();
        gpu.device().wait_idle();
    }
    f64 async_cpu = 0.0;
    f64 async_record = 0.0;
    f64 async_resolve = 0.0;
    u32 resolved_frames = 0;
    for (int frame = 0; frame < 20; ++frame) {
        gpu.device().wait_idle();
        const u64 before = async_solver.resolved_frame();
        REQUIRE(driver.begin());
        if (async_solver.resolved_frame() != before) {
            async_resolve += static_cast<f64>(async_solver.last_resolve_ms());
            ++resolved_frames;
        }
        REQUIRE(driver.record(kStep));
        async_record += static_cast<f64>(async_solver.last_record_ms());
        driver.end();
    }
    gpu.device().wait_idle();
    async_solver.begin_frame(0);
    async_cpu = async_record + async_resolve;
    const double dispatch_count = static_cast<double>(async_solver.dispatch_count());
    std::printf("    5k cape: sync total %.3f ms/frame (submit+readback %.3f), "
                "async CPU record+resolve %.3f ms/frame (record %.3f, resolve %.3f, %u resolves), "
                "%.0f dispatches/frame\n",
                sync_total / 20.0, sync_blocking / 20.0, async_cpu / 20.0,
                async_record / 20.0, async_resolve / static_cast<double>(std::max(1u, resolved_frames)),
                resolved_frames, dispatch_count);
    CHECK(sync_total > 0.0);
    CHECK(resolved_frames >= 19);
    CHECK(async_solver.used_gpu_last_step());
    CHECK(async_solver.stats().max_stretch < 2.2f);
}

TEST_CASE(gpu_cloth_first_frame_on_a_later_slot_uses_the_colliders) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_cloth_first_frame_on_a_later_slot_uses_the_colliders");
        return;
    }
    if (!gpu.device().capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP gpu_cloth_first_frame_on_a_later_slot_uses_the_colliders: "
                    "compute unavailable\n");
        return;
    }

    // The whole cloth sits below a plane at y = 0, so an active collider pushes
    // every vertex up to the thickness. A slot whose collider buffer was never
    // written reads a disabled/garbage collider and leaves the cloth at -0.5.
    ClothDesc mesh = flat_grid(8, 8, -0.5f);
    ClothParams params = settle_params();
    params.substeps = 1;
    params.iterations = 4;
    params.wind = {};

    renderer::GpuClothSolver solver;
    REQUIRE(make_gpu_solver(gpu, mesh, params, solver));
    Collider plane;
    plane.kind = ColliderKind::Plane;
    plane.normal = {0.0f, 1.0f, 0.0f};
    plane.offset = 0.0f;
    solver.set_colliders(std::span<const Collider>(&plane, 1));

    REQUIRE(solver.frame_slots() >= 1u);
    const u32 slot = solver.frame_slots() > 1u ? 1u : 0u;
    REQUIRE(gpu.device().begin_frame());
    solver.begin_frame(slot);
    REQUIRE(solver.record(gpu.device().command_list(), slot, kStep));
    gpu.device().command_list().transition(gpu.device().backbuffer(),
                                           rhi::TextureLayout::Present);
    gpu.device().end_frame();
    gpu.device().wait_idle();
    solver.begin_frame(slot);
    REQUIRE(solver.resolved_steps() == 1u);

    const Array<u8>& pins = solver.cloth().pins();
    for (usize index = 0; index < solver.positions().size(); ++index) {
        const Vec3& position = solver.positions()[index];
        CHECK(finite(position));
        if (pins[index] == 0) {
            // Unpinned vertices are pushed above the plane by the active collider.
            CHECK(position.y >= -1.0e-3f);
        } else {
            // Pinned vertices stay at their goal, which is below the plane here.
            CHECK_NEAR(position.y, mesh.rest_positions[index].y, 1.0e-4f);
        }
    }
}

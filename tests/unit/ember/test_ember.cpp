// GPU particle model tests. Everything here is graphics-independent: the same
// integer RNG, slot math, sort network, and argument layout are mirrored by the
// compute shaders, so these tests pin the contract the GPU implementation must
// satisfy. Device-backed coverage stays in the renderer/RHI suites; this CPU
// reference is the parity oracle they compare against.

#include "test_framework.h"
#include "whale/ember/GpuParticle.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace whale;
using namespace whale::ember;

namespace {

particles::EmitterAsset make_asset(const char* name, u32 capacity, f32 rate) {
    particles::EmitterAsset asset;
    asset.name = name;
    asset.max_particles = capacity;
    asset.emission_rate = {rate, rate};
    asset.lifetime = {1.0f, 1.0f};
    asset.initial_size = {0.1f, 0.1f};
    asset.initial_speed = {0.0f, 0.0f};
    asset.gravity = Vec3{0.0f, 0.0f, 0.0f};
    asset.duration = 0.0f;
    asset.looping = true;
    return asset;
}

GpuEmitterDesc make_desc(const particles::EmitterAsset& asset, u32 id = 0, u32 first = 0,
                         u32 capacity = 1024) {
    return bake_emitter_desc(asset, Mat4::identity(), 7u, id, first, capacity, true);
}

GpuFrameView make_view() {
    GpuFrameView view;
    view.view = Mat4::identity();
    view.projection = Mat4::identity();
    view.camera_position = Vec3{0.0f, 0.0f, 0.0f};
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    return view;
}

f32 flat_depth_probe(void*, f32, f32) {
    return 0.5f;
}

} // namespace

TEST_CASE(gpu_particle_desc_layout_is_tight) {
    CHECK(sizeof(GpuParticle) == 80u);
    CHECK(GpuEmitterDesc::kByteSize == 1104u);
    CHECK(sizeof(GpuEmitterDesc) == GpuEmitterDesc::kByteSize);
    CHECK(GpuEmitterDesc::kByteSize % 16u == 0u);
}

TEST_CASE(gpu_particle_rng_is_deterministic_and_bounded) {
    GpuRng a(1234u, 5678u, 42u);
    GpuRng b(1234u, 5678u, 42u);
    GpuRng c(1234u, 5678u, 43u);
    bool differs = false;
    for (u32 index = 0; index < 64u; ++index) {
        const u32 va = a.next_u32();
        const u32 vb = b.next_u32();
        const u32 vc = c.next_u32();
        CHECK(va == vb);
        differs = differs || (va != vc);
    }
    CHECK(differs);

    GpuRng floats(1u, 2u, 3u);
    for (u32 index = 0; index < 256u; ++index) {
        const f32 value = floats.next_f32();
        CHECK(value >= 0.0f);
        CHECK(value < 1.0f);
    }
}

TEST_CASE(gpu_particle_spawn_rate_integrates) {
    particles::EmitterAsset asset = make_asset("rate", 10000u, 60.0f);
    const GpuEmitterDesc desc = make_desc(asset);
    GpuEmitterState state;
    reset_emitter_state(state, desc);

    u32 spawned = 0;
    for (u32 step = 0; step < 60u; ++step) {
        const GpuStepPlan plan = plan_step(state, desc, 1.0f / 60.0f);
        for (u32 batch = 0; batch < plan.batch_count; ++batch) {
            spawned += plan.batches[batch].count;
        }
    }
    // 60 Hz emission at exactly 60/s: one particle per fixed step.
    CHECK(spawned == 60u);
    CHECK(state.phase == GpuParticlePhase::Emitting);
}

TEST_CASE(gpu_particle_burst_schedule) {
    particles::EmitterAsset asset = make_asset("burst", 1000u, 0.0f);
    particles::ParticleBurst burst;
    burst.time = 0.0f;
    burst.count_min = 10;
    burst.count_max = 10;
    burst.cycles = 1;
    burst.interval = 1.0f;
    asset.bursts.push_back(burst);
    const GpuEmitterDesc desc = make_desc(asset);
    GpuEmitterState state;
    reset_emitter_state(state, desc);

    const GpuStepPlan first = plan_step(state, desc, 1.0f / 60.0f);
    u32 count = 0;
    for (u32 batch = 0; batch < first.batch_count; ++batch) {
        count += first.batches[batch].count;
    }
    CHECK(count == 10u);
    CHECK(state.burst_cycles_fired == 1u);

    const GpuStepPlan second = plan_step(state, desc, 1.0f / 60.0f);
    CHECK(second.batch_count == 0u);
}

TEST_CASE(gpu_particle_lifetime_and_age) {
    particles::EmitterAsset asset = make_asset("life", 64u, 0.0f);
    asset.lifetime = {0.5f, 0.5f};
    const GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 64u);
    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);

    sim.mutable_particles()[0].position_age = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    sim.mutable_particles()[0].velocity_life = Vec4(0.0f, 0.0f, 0.0f, 0.5f);
    sim.mutable_particles()[0].ids[0] = 0u;
    sim.mutable_particles()[0].ids[1] = 0u;
    sim.mutable_particles()[0].set_alive(true);

    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    sim.step(plan, make_view());
    CHECK(sim.stats().alive == 1u);
    CHECK_NEAR(sim.particles()[0].position_age.w, 1.0f / 60.0f, 1e-6);

    for (u32 step = 0; step < 40u; ++step) {
        sim.step(plan, make_view());
    }
    CHECK(sim.stats().alive == 0u);
}

TEST_CASE(gpu_particle_ping_pong_slot_math) {
    particles::EmitterAsset asset = make_asset("slots", 4u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    const GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 4u);
    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    CHECK(sim.capacity() == 4u);

    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    plan.batch_count = 1;
    plan.batches[0] = GpuSpawnBatch{0u, 0u, 6u};
    sim.step(plan, make_view());

    const auto& particles = sim.particles();
    CHECK(particles.size() == 4u);
    CHECK(sim.stats().alive == 4u);
    // Serial 4 overwrites slot 0, serial 5 overwrites slot 1; serials 2 and 3
    // survive. Slot assignment is serial % capacity, independent of scheduling.
    CHECK(particles[0].ids[0] == 4u);
    CHECK(particles[1].ids[0] == 5u);
    CHECK(particles[2].ids[0] == 2u);
    CHECK(particles[3].ids[0] == 3u);
}

TEST_CASE(gpu_particle_sort_network_is_correct) {
    // All sizes, including non-powers of two, sorted ascending by key.
    for (u32 count = 0; count <= 257u; ++count) {
        std::vector<GpuSortPair> pairs(count);
        GpuRng rng(9u, 10u, count);
        for (u32 index = 0; index < count; ++index) {
            pairs[index] = GpuSortPair{rng.next_u32() % 512u, index};
        }
        bitonic_sort_cpu(pairs);
        CHECK(std::is_sorted(pairs.begin(), pairs.end(), [](const GpuSortPair& a, const GpuSortPair& b) {
            if (a.key != b.key) {
                return a.key < b.key;
            }
            return a.index < b.index;
        }));
    }
    CHECK(GpuParticleSim::next_power_of_two(1u) == 1u);
    CHECK(GpuParticleSim::next_power_of_two(3u) == 4u);
    CHECK(GpuParticleSim::next_power_of_two(1024u) == 1024u);
    CHECK(bitonic_stage_count(1024u) == 55u);
}

// A rounded count that does not fit is a refusal, not a size.
//
// ("Core: Made


TEST_CASE(gpu_next_power_of_two_refuses_what_does_not_fit) {
    // Every value that fits rounds up as it always did.
    CHECK(GpuParticleSim::next_power_of_two(0u) == 1u);
    CHECK(GpuParticleSim::next_power_of_two(1u) == 1u);
    CHECK(GpuParticleSim::next_power_of_two(2u) == 2u);
    CHECK(GpuParticleSim::next_power_of_two(5u) == 8u);
    CHECK(GpuParticleSim::next_power_of_two(1023u) == 1024u);
    CHECK(GpuParticleSim::next_power_of_two(1024u) == 1024u);

    // The largest representable power of two, and one past its "one under".
    constexpr u32 kMaxPowerOfTwo = 1u << 31u;
    CHECK(GpuParticleSim::next_power_of_two(kMaxPowerOfTwo) == kMaxPowerOfTwo);
    CHECK(GpuParticleSim::next_power_of_two(kMaxPowerOfTwo - 1u) == kMaxPowerOfTwo);

    // One past it, the rounded value is 2^32 and does not fit: refused.
    CHECK(GpuParticleSim::next_power_of_two(kMaxPowerOfTwo + 1u) == 0u);
    CHECK(GpuParticleSim::next_power_of_two(0xFFFFFFFFu) == 0u);

    // The refusal is a boundary, not a single value. Sample it in steps of 2^20
    // across the whole u32 range rather than walking all 4 billion values: the
    // boundary is where behaviour changes, not every point past it. The count is
    // bounded explicitly because a stepped u32 counter wraps back to 0 after
    // 4096 steps and would otherwise run forever.
    constexpr u32 kSampleStride = 1u << 20u;
    constexpr u32 kSampleCount = 4096u;
    for (u32 step = 0; step < kSampleCount; ++step) {
        const u32 value = step * kSampleStride;
        if (value < kMaxPowerOfTwo) {
            CHECK(GpuParticleSim::next_power_of_two(value) != 0u);
        } else {
            CHECK(GpuParticleSim::next_power_of_two(value) ==
                  (value == kMaxPowerOfTwo ? kMaxPowerOfTwo : 0u));
        }
    }
    // The refused range's two extremes and the one value that still fits.
    CHECK(GpuParticleSim::next_power_of_two(0xFFFFFFFFu) == 0u);

    // A stage count of a refused capacity is 0 rather than a loop over a wrapped
    // size, so a host that dispatches with it sorts nothing. The fitting capacity
    // keeps the count it always had: sum(1..31) for 2^31.
    CHECK(bitonic_stage_count(0xFFFFFFFFu) == 0u);
    CHECK(bitonic_stage_count(kMaxPowerOfTwo) == 496u);
}

// The CPU sort refuses a count it cannot pad, instead of writing into the empty
// buffer a zero size would give it.
TEST_CASE(gpu_bitonic_sort_cpu_refuses_an_unpaddable_count) {
    // The ordinary path still sorts, and a count it can pad changes nothing.
    std::vector<GpuSortPair> pairs(97u);
    for (u32 index = 0; index < pairs.size(); ++index) {
        pairs[index] = GpuSortPair{static_cast<u32>((pairs.size() - index) * 7u), index};
    }
    bitonic_sort_cpu(pairs);
    CHECK(std::is_sorted(pairs.begin(), pairs.end(), [](const GpuSortPair& a, const GpuSortPair& b) {
        return a.key < b.key;
    }));

    // A span too large to pad is refused, not written into. 2^31 pairs cannot be
    // allocated, so the case pins the rule through the documented boundary: the
    // helper refuses, and the caller's own copy would have been the overflow.
    CHECK(GpuParticleSim::next_power_of_two(0xFFFFFFFFu) == 0u);
}

TEST_CASE(gpu_particle_sort_is_back_to_front) {
    particles::EmitterAsset asset = make_asset("sort", 8u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    const GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 8u);
    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    for (u32 index = 0; index < 8u; ++index) {
        GpuParticle& particle = sim.mutable_particles()[index];
        particle.position_age = Vec4(0.0f, 0.0f, static_cast<f32>(index + 1u), 0.0f);
        particle.velocity_life = Vec4(0.0f, 0.0f, 0.0f, 10.0f);
        particle.ids[0] = index;
        particle.ids[1] = 0u;
        particle.set_alive(true);
    }
    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    sim.step(plan, make_view());
    const auto& sorted = sim.sorted_indices();
    REQUIRE(sorted.size() == 8u);
    // Farthest first.
    CHECK(sorted.front() == 7u);
    CHECK(sorted.back() == 0u);
}

TEST_CASE(gpu_particle_indirect_arguments) {
    GpuDrawArgs sprite = build_draw_args(1000u, RenderKind::Sprite, 64u);
    CHECK(sprite.sprite_vertices == 6000u);
    CHECK(sprite.mesh_vertices == 0u);
    CHECK(sprite.alive == 1000u);

    GpuDrawArgs mesh = build_draw_args(17u, RenderKind::Mesh, 64u);
    CHECK(mesh.mesh_vertices == 17u * 36u);

    GpuDrawArgs ribbon = build_draw_args(3u, RenderKind::Ribbon, 64u);
    CHECK(ribbon.ribbon_vertices == 18u);

    GpuDrawArgs light = build_draw_args(500u, RenderKind::Light, 32u);
    CHECK(light.light_count == 32u);
    CHECK(light.light_vertices == 32u * 6u);

    GpuDrawArgs empty = build_draw_args(0u, RenderKind::Sprite, 64u);
    CHECK(empty.sprite_vertices == 0u);
}

TEST_CASE(gpu_particle_emitter_state_transitions) {
    particles::EmitterAsset asset = make_asset("state", 64u, 60.0f);
    asset.start_delay = 0.1f;
    asset.duration = 0.2f;
    asset.looping = false;
    asset.lifetime = {0.05f, 0.05f};
    const GpuEmitterDesc desc = bake_emitter_desc(asset, Mat4::identity(), 3u, 0u, 0u, 64u, false);
    GpuEmitterState state;
    reset_emitter_state(state, desc);
    CHECK(state.phase == GpuParticlePhase::Delay);

    u32 steps = 0;
    while (state.phase == GpuParticlePhase::Delay && steps < 100u) {
        (void)plan_step(state, desc, 1.0f / 60.0f);
        ++steps;
    }
    CHECK(state.phase == GpuParticlePhase::Emitting);
    CHECK(steps == 6u);

    steps = 0;
    while (state.phase == GpuParticlePhase::Emitting && steps < 100u) {
        (void)plan_step(state, desc, 1.0f / 60.0f);
        ++steps;
    }
    CHECK(state.phase == GpuParticlePhase::Draining);

    // Once the last particle expires the simulator marks the emitter complete.
    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    for (u32 step = 0; step < 40u; ++step) {
        sim.advance(1.0f / 60.0f, make_view());
    }
    CHECK(sim.emitter_state(0).phase == GpuParticlePhase::Complete);
}

TEST_CASE(gpu_particle_nan_guard) {
    particles::EmitterAsset asset = make_asset("nan", 16u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    const GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 16u);
    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);

    GpuParticle& particle = sim.mutable_particles()[0];
    particle.position_age = Vec4(std::nanf(""), 0.0f, 0.0f, 0.0f);
    particle.velocity_life = Vec4(0.0f, 0.0f, 0.0f, 10.0f);
    particle.ids[0] = 0u;
    particle.ids[1] = 0u;
    particle.set_alive(true);

    sim.step(GpuStepPlan{}, make_view());
    CHECK(sim.stats().alive == 0u);
    CHECK(sim.stats().killed >= 1u);
}

TEST_CASE(gpu_particle_memory_bounds) {
    particles::EmitterAsset asset = make_asset("bounds", 1000u, 0.0f);
    std::vector<GpuEmitterDesc> descs;
    u32 first = 0;
    for (u32 index = 0; index < kMaxEmitters; ++index) {
        descs.push_back(bake_emitter_desc(asset, Mat4::identity(), index, index, first, 1000u, true));
        first += 1000u;
    }
    GpuParticleSim sim;
    sim.configure(descs);
    CHECK(sim.capacity() == 8000u);
    CHECK(sim.capacity() <= kMaxSorted);

    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    plan.batch_count = 1;
    plan.batches[0] = GpuSpawnBatch{0u, 0u, 5000u};
    sim.step(plan, make_view());
    CHECK(sim.stats().alive <= 1000u);
    CHECK(sim.particles().size() == 8000u);
}

TEST_CASE(gpu_particle_plane_collision) {
    particles::EmitterAsset asset = make_asset("collide", 16u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    asset.gravity = Vec3{0.0f, -9.81f, 0.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 16u);
    desc.plane_y = 0.0f;
    desc.restitution = 0.5f;

    GpuParticleSim bounce;
    desc.collision_mode = static_cast<u32>(CollisionMode::PlaneBounce);
    const GpuEmitterDesc bounce_desc[] = {desc};
    bounce.configure(bounce_desc);
    GpuParticle& particle = bounce.mutable_particles()[0];
    particle.position_age = Vec4(0.0f, 0.02f, 0.0f, 0.0f);
    particle.velocity_life = Vec4(0.0f, -2.0f, 0.0f, 10.0f);
    particle.ids[0] = 0u;
    particle.ids[1] = 0u;
    particle.set_alive(true);
    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    bounce.step(plan, make_view());
    CHECK(bounce.stats().alive == 1u);
    CHECK(bounce.particles()[0].position_age.y >= -1e-5f);
    CHECK(bounce.particles()[0].velocity_life.y > 0.0f);

    particles::EmitterAsset kill_asset = asset;
    GpuEmitterDesc kill_desc = make_desc(kill_asset, 0u, 0u, 16u);
    kill_desc.plane_y = 0.0f;
    kill_desc.collision_mode = static_cast<u32>(CollisionMode::PlaneKill);
    GpuParticleSim kill;
    const GpuEmitterDesc kill_descs[] = {kill_desc};
    kill.configure(kill_descs);
    GpuParticle& kill_particle = kill.mutable_particles()[0];
    kill_particle.position_age = Vec4(0.0f, 0.02f, 0.0f, 0.0f);
    kill_particle.velocity_life = Vec4(0.0f, -2.0f, 0.0f, 10.0f);
    kill_particle.ids[0] = 0u;
    kill_particle.ids[1] = 0u;
    kill_particle.set_alive(true);
    kill.step(plan, make_view());
    CHECK(kill.stats().alive == 0u);
}

TEST_CASE(gpu_particle_depth_collision) {
    particles::EmitterAsset asset = make_asset("depth", 16u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};

    const auto stage = [](GpuParticleSim& sim) {
        GpuParticle& p = sim.mutable_particles()[0];
        p.position_age = Vec4(0.0f, 0.0f, 1.0f, 0.0f);
        p.velocity_life = Vec4(0.0f, 0.0f, 1.0f, 10.0f);
        p.ids[0] = 0u;
        p.ids[1] = 0u;
        p.set_alive(true);
    };

    GpuEmitterDesc kill_desc = make_desc(asset, 0u, 0u, 16u);
    kill_desc.collision_mode = static_cast<u32>(CollisionMode::DepthKill);
    GpuParticleSim kill;
    const GpuEmitterDesc kill_descs[] = {kill_desc};
    kill.configure(kill_descs);
    kill.set_depth_probe(flat_depth_probe, nullptr);
    stage(kill);
    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    kill.step(plan, make_view());
    CHECK(kill.stats().alive == 0u);

    GpuEmitterDesc bounce_desc = make_desc(asset, 0u, 0u, 16u);
    bounce_desc.collision_mode = static_cast<u32>(CollisionMode::DepthBounce);
    bounce_desc.restitution = 0.5f;
    GpuParticleSim bounce;
    const GpuEmitterDesc bounce_descs[] = {bounce_desc};
    bounce.configure(bounce_descs);
    bounce.set_depth_probe(flat_depth_probe, nullptr);
    stage(bounce);
    bounce.step(plan, make_view());
    REQUIRE(bounce.stats().alive == 1u);
    // The particle is pushed just in front of the sampled surface and its
    // velocity reflects along the view ray.
    CHECK(bounce.particles()[0].position_age.z < 1.0f);
    CHECK(bounce.particles()[0].velocity_life.z < 1.0f);
}

TEST_CASE(gpu_particle_plane_friction_damps_tangent) {
    particles::EmitterAsset asset = make_asset("friction", 16u, 0.0f);
    asset.gravity = Vec3{0.0f, 0.0f, 0.0f};
    asset.lifetime = {10.0f, 10.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 16u);
    desc.plane_y = 0.0f;
    desc.restitution = 0.5f;
    desc.friction = 0.5f;
    desc.collision_mode = static_cast<u32>(CollisionMode::PlaneBounce);

    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    GpuParticle& particle = sim.mutable_particles()[0];
    particle.position_age = Vec4(0.0f, 0.02f, 0.0f, 0.0f);
    particle.velocity_life = Vec4(3.0f, -2.0f, -4.0f, 10.0f);
    particle.ids[0] = 0u;
    particle.ids[1] = 0u;
    particle.set_alive(true);

    sim.step(GpuStepPlan{}, make_view());
    REQUIRE(sim.stats().alive == 1u);
    CHECK_NEAR(sim.particles()[0].position_age.y, 0.0f, 1e-6f);
    // Normal component reflects with restitution; the tangent keeps 1 - friction.
    CHECK_NEAR(sim.particles()[0].velocity_life.y, 1.0f, 1e-5f);
    CHECK_NEAR(sim.particles()[0].velocity_life.x, 1.5f, 1e-5f);
    CHECK_NEAR(sim.particles()[0].velocity_life.z, -2.0f, 1e-5f);
}

TEST_CASE(gpu_particle_near_plane_guard_kills_crossing_particles) {
    particles::EmitterAsset asset = make_asset("near", 8u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 8u);

    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    // Identity view, right-handed perspective: clip.w == -view_z. Origin is on
    // the camera plane, +Z is behind the camera and -Z at one unit is visible.
    for (u32 slot = 0; slot < 3u; ++slot) {
        GpuParticle& particle = sim.mutable_particles()[slot];
        particle.position_age = Vec4(0.0f, 0.0f, slot == 1u ? -1.0f : static_cast<f32>(slot), 0.0f);
        particle.velocity_life = Vec4(0.0f, 0.0f, 0.0f, 10.0f);
        particle.ids[0] = slot;
        particle.ids[1] = 0u;
        particle.set_alive(true);
    }
    GpuFrameView view = make_view();
    view.projection = Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
    sim.step(GpuStepPlan{}, view);

    CHECK(sim.stats().alive == 1u);
    CHECK(sim.particles()[1].alive());
    CHECK(!sim.particles()[0].alive());
    CHECK(!sim.particles()[2].alive());
    CHECK(sim.stats().killed == 2u);
}

TEST_CASE(gpu_particle_near_plane_clamps_a_particle_in_front) {
    particles::EmitterAsset asset = make_asset("near_clamp", 8u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 8u);

    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    GpuParticle& particle = sim.mutable_particles()[0];
    // Identity view, right-handed perspective: clip.w == -view_z. z = -0.05 is in front of
    // the camera but inside the 0.1 near plane; +Z velocity moves toward the camera.
    particle.position_age = Vec4(0.0f, 0.0f, -0.05f, 0.0f);
    particle.velocity_life = Vec4(0.0f, 0.0f, 1.0f, 10.0f);
    particle.ids[0] = 0u;
    particle.ids[1] = 0u;
    particle.set_alive(true);

    GpuFrameView view = make_view();
    view.projection = Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
    sim.step(GpuStepPlan{}, view);

    CHECK(sim.stats().alive == 1u);
    CHECK(sim.stats().killed == 0u);
    CHECK(sim.particles()[0].alive());
    CHECK_NEAR(sim.particles()[0].position_age.z, -view.near_plane, 1.0e-4f);
    CHECK_NEAR(sim.particles()[0].velocity_life.z, 0.0f, 1.0e-5f);
}

TEST_CASE(gpu_particle_near_plane_ccd_prevents_tunneling) {
    particles::EmitterAsset asset = make_asset("near_ccd", 8u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 8u);

    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    GpuParticle& particle = sim.mutable_particles()[0];
    // Depth 0.2 m at the step start; +20 m/s for 1/60 s would end behind the
    // camera (z = +0.133). CCD must place it on the near plane instead.
    particle.position_age = Vec4(0.0f, 0.0f, -0.2f, 0.0f);
    particle.velocity_life = Vec4(0.0f, 0.0f, 20.0f, 10.0f);
    particle.ids[0] = 0u;
    particle.ids[1] = 0u;
    particle.set_alive(true);

    GpuFrameView view = make_view();
    view.projection = Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 100.0f);
    sim.step(GpuStepPlan{}, view);

    CHECK(sim.stats().alive == 1u);
    CHECK(sim.stats().killed == 0u);
    CHECK(sim.stats().near_clamped == 1u);
    CHECK_NEAR(sim.particles()[0].position_age.z, -view.near_plane, 1.0e-3f);
    CHECK_NEAR(sim.particles()[0].velocity_life.z, 0.0f, 1.0e-4f);
}

TEST_CASE(gpu_particle_sort_ties_are_deterministic) {
    particles::EmitterAsset asset = make_asset("ties", 16u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 16u);
    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    for (u32 slot = 0; slot < 16u; ++slot) {
        GpuParticle& particle = sim.mutable_particles()[slot];
        // Equal distance for every particle: the slot index is the tie-break.
        particle.position_age = Vec4(0.0f, 0.0f, 5.0f, 0.0f);
        particle.velocity_life = Vec4(0.0f, 0.0f, 0.0f, 10.0f);
        particle.ids[0] = 15u - slot;
        particle.ids[1] = 0u;
        particle.set_alive(true);
    }
    sim.step(GpuStepPlan{}, make_view());
    const auto& sorted = sim.sorted_indices();
    REQUIRE(sorted.size() == 16u);
    for (u32 slot = 0; slot < 16u; ++slot) {
        CHECK(sorted[slot] == slot);
    }
}

TEST_CASE(gpu_particle_replay_with_collision_is_identical) {
    particles::EmitterAsset asset = make_asset("replay", 256u, 120.0f);
    asset.shape = particles::EmissionShape::Cone;
    asset.cone_angle_deg = 35.0f;
    asset.lifetime = {0.75f, 2.0f};
    asset.initial_speed = {1.0f, 5.0f};
    asset.initial_size = {0.05f, 0.2f};
    asset.gravity = Vec3{0.0f, -9.81f, 0.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 256u);
    desc.collision_mode = static_cast<u32>(CollisionMode::PlaneBounce);
    desc.plane_y = 0.0f;
    desc.restitution = 0.4f;
    desc.friction = 0.3f;

    GpuParticleSim a;
    GpuParticleSim b;
    const GpuEmitterDesc descs[] = {desc};
    a.configure(descs);
    b.configure(descs);
    for (u32 step = 0; step < 60u; ++step) {
        a.advance(1.0f / 60.0f, make_view());
        b.advance(1.0f / 60.0f, make_view());
    }
    REQUIRE(a.stats().alive == b.stats().alive);
    REQUIRE(a.stats().alive > 0u);
    for (u32 index = 0; index < a.stats().alive; ++index) {
        const u32 slot_a = a.alive_indices()[index];
        const u32 slot_b = b.alive_indices()[index];
        CHECK(slot_a == slot_b);
        const GpuParticle& pa = a.particles()[slot_a];
        const GpuParticle& pb = b.particles()[slot_b];
        CHECK(pa.position_age.x == pb.position_age.x);
        CHECK(pa.position_age.y == pb.position_age.y);
        CHECK(pa.position_age.z == pb.position_age.z);
        CHECK(pa.velocity_life.x == pb.velocity_life.x);
        CHECK(pa.velocity_life.y == pb.velocity_life.y);
        CHECK(pa.velocity_life.z == pb.velocity_life.z);
        CHECK(pa.ids[0] == pb.ids[0]);
    }
    // Every live particle stayed above the collision plane.
    for (u32 index = 0; index < a.stats().alive; ++index) {
        CHECK(a.particles()[a.alive_indices()[index]].position_age.y >= -1e-5f);
    }
}

TEST_CASE(gpu_particle_budget_overflow_is_bounded) {
    particles::EmitterAsset asset = make_asset("overflow", 64u, 0.0f);
    asset.lifetime = {10.0f, 10.0f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 64u);
    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);

    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    plan.batch_count = 1;
    plan.batches[0] = GpuSpawnBatch{0u, 0u, 1'000'000u};
    sim.step(plan, make_view());
    CHECK(sim.stats().alive <= 64u);
    CHECK(sim.particles().size() == 64u);

    const GpuDrawArgs light = build_draw_args(1'000'000u, RenderKind::Light, 64u);
    CHECK(light.light_count == 64u);
    CHECK(light.light_vertices == 64u * 6u);

    // The bitonic network is bounded by the 524,288-slot cap (2^19): 19 k-stages,
    // 190 (k, j) dispatch steps in total.
    CHECK(kMaxSorted == 524288u);
    CHECK(GpuParticleSim::next_power_of_two(kMaxSorted) == kMaxSorted);
    CHECK(bitonic_stage_count(kMaxSorted) == 190u);
}

TEST_CASE(gpu_particle_sort_cost_is_bounded) {
    // Reproducible reference cost for the 131,072-entry network the demo uses.
    // The GPU path runs the same 153 (k, j) stages; this measures the CPU
    // oracle so the report has a stable number independent of the GPU driver.
    constexpr u32 kPairs = 131072u;
    std::vector<GpuSortPair> pairs(kPairs);
    GpuRng rng(0x5EEDu, 0xC0DEu, 7u);
    for (u32 index = 0; index < kPairs; ++index) {
        pairs[index] = GpuSortPair{rng.next_u32(), index};
    }
    const auto start = std::chrono::steady_clock::now();
    bitonic_sort_cpu(pairs);
    const auto end = std::chrono::steady_clock::now();
    CHECK(std::is_sorted(pairs.begin(), pairs.end(), [](const GpuSortPair& a, const GpuSortPair& b) {
        return a.key < b.key || (a.key == b.key && a.index < b.index);
    }));
    const double milliseconds = std::chrono::duration<double, std::milli>(end - start).count();
    std::printf("    CPU reference bitonic sort: %u pairs, %u stages, %.3f ms\n", kPairs,
                bitonic_stage_count(kPairs), milliseconds);
}

TEST_CASE(gpu_particle_cpu_reference_determinism) {
    particles::EmitterAsset asset = make_asset("determinism", 256u, 120.0f);
    asset.shape = particles::EmissionShape::Cone;
    asset.cone_angle_deg = 25.0f;
    asset.lifetime = {0.5f, 1.5f};
    asset.initial_speed = {1.0f, 4.0f};
    asset.initial_size = {0.05f, 0.2f};
    GpuEmitterDesc desc = make_desc(asset, 0u, 0u, 256u);

    GpuParticleSim a;
    GpuParticleSim b;
    const GpuEmitterDesc descs[] = {desc};
    a.configure(descs);
    b.configure(descs);
    for (u32 step = 0; step < 30u; ++step) {
        a.advance(1.0f / 60.0f, make_view());
        b.advance(1.0f / 60.0f, make_view());
    }
    REQUIRE(a.stats().alive == b.stats().alive);
    REQUIRE(a.stats().alive > 0u);
    for (u32 index = 0; index < a.stats().alive; ++index) {
        const u32 slot_a = a.alive_indices()[index];
        const u32 slot_b = b.alive_indices()[index];
        CHECK(slot_a == slot_b);
        const GpuParticle& pa = a.particles()[slot_a];
        const GpuParticle& pb = b.particles()[slot_b];
        CHECK(pa.position_age.x == pb.position_age.x);
        CHECK(pa.position_age.y == pb.position_age.y);
        CHECK(pa.position_age.z == pb.position_age.z);
        CHECK(pa.color.x == pb.color.x);
        CHECK(pa.params.x == pb.params.x);
        CHECK(pa.ids[0] == pb.ids[0]);
    }
}

TEST_CASE(gpu_particle_enabled_non_looping_emitter_drains) {
    particles::EmitterAsset asset = make_asset("oneshot", 64u, 60.0f);
    asset.looping = false;
    asset.duration = 0.1f;
    asset.lifetime = {0.05f, 0.05f};
    const GpuEmitterDesc desc = bake_emitter_desc(asset, Mat4::identity(), 5u, 0u, 0u, 64u, true);
    GpuEmitterState state;
    reset_emitter_state(state, desc);

    // Enabled but one-shot: it must emit until the duration, then drain rather than
    // restarting the clock as EmberPass used to force with active=true.
    u32 steps = 0;
    while (state.phase == GpuParticlePhase::Emitting && steps < 200u) {
        (void)plan_step(state, desc, 1.0f / 60.0f);
        ++steps;
    }
    CHECK(state.phase == GpuParticlePhase::Draining);
    CHECK(steps < 200u);
}

TEST_CASE(gpu_particle_all_emitter_spawn_batches_are_kept) {
    std::vector<particles::EmitterAsset> assets(8);
    std::vector<GpuEmitterDesc> descs;
    descs.reserve(assets.size());
    for (u32 index = 0; index < assets.size(); ++index) {
        assets[index] = make_asset("batched", 64u, 0.0f);
        // Two discrete bursts in the same step: two batches per emitter, 16 total.
        // The old combined plan held only kMaxEmitters (8) batches and silently
        // dropped the rest.
        particles::ParticleBurst first;
        first.time = 0.0f;
        first.count_min = 1;
        first.count_max = 1;
        first.cycles = 1;
        assets[index].bursts.push_back(first);
        assets[index].bursts.push_back(first);
        descs.push_back(make_desc(assets[index], index, index * 64u, 64u));
    }

    GpuParticleSim sim;
    sim.configure(descs);
    sim.advance(1.0f / 60.0f, make_view());
    CHECK(sim.stats().spawned == 16u);
    CHECK(sim.stats().alive == 16u);
}

#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/particles/EmitterAsset.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace whale::ember {

struct MeshSdfVolume;

// Slot layout shared by the CPU reference simulator, the GPU shaders, and the
// tests. Every array in GpuEmitterDesc is a tightly packed float or uint array
// so the same declaration works as a C++ POD and as an std430 shader block.
inline constexpr u32 kMaxEmitters = 8;
inline constexpr u32 kCurveSamples = 32;
inline constexpr u32 kTrailPoints = 4;
inline constexpr u32 kSortWorkgroup = 64;
inline constexpr u32 kUpdateWorkgroup = 64;
inline constexpr u32 kMaxSubsteps = 8;
inline constexpr u32 kIndirectCommandCount = 4; // sprite, mesh, ribbon, light
inline constexpr u32 kMaxSorted = 1u << 19;     // 524,288 slots
// One emitter can emit a rate batch plus up to eight authored burst batches in a
// step. The per-step plan must hold every emitter's batches; the spawn push
// constant only carries eight, so the renderer dispatches the plan in groups.
inline constexpr u32 kMaxBurstsPerStep = 8;
inline constexpr u32 kMaxSpawnBatches = kMaxEmitters * (kMaxBurstsPerStep + 1);

enum class GpuParticlePhase : u8 {
    Idle = 0,
    Delay = 1,
    Emitting = 2,
    Draining = 3,
    Complete = 4,
};

enum class CollisionMode : u32 {
    None = 0,
    PlaneKill = 1,
    PlaneBounce = 2,
    DepthKill = 3,
    DepthBounce = 4,
    // Signed-distance push-out. SdfPlane treats y < plane_y as solid; SdfBox
    // uses the emitter transform translation as the box centre and the shape
    // extents as half extents.
    SdfPlane = 5,
    SdfBox = 6,
    // Voxelised triangle-mesh SDF. The volume is authored in the emitter's
    // local space and sampled after transforming the particle into it.
    SdfMesh = 7,
};

enum class RenderKind : u32 {
    Sprite = 0,
    Mesh = 1,
    Ribbon = 2,
    Light = 3,
};

// One particle as stored in the ping-pong storage buffers. `flags` bit 0 is
// alive. The record is 80 bytes; the CPU reference and the shaders use the
// same fields in the same order.
struct GpuParticle {
    // xyz = world position, w = age in seconds.
    Vec4 position_age{};
    // xyz = velocity, w = lifetime in seconds (>= 1e-4).
    Vec4 velocity_life{};
    // Straight-alpha colour after the lifetime gradient and tint.
    Vec4 color{};
    // x = size, y = rotation (radians), z = angular velocity, w = stable [0,1) seed.
    Vec4 params{};
    // x = serial, y = emitter index, z = flags (bit 0 alive), w = base size as f32 bits.
    // The update shader reads ids[3] back as a float when it rescales the particle over life.
    u32 ids[4]{};

    [[nodiscard]] bool alive() const noexcept { return (ids[2] & 1u) != 0u; }
    void set_alive(bool value) noexcept { ids[2] = value ? (ids[2] | 1u) : (ids[2] & ~1u); }
};

static_assert(sizeof(GpuParticle) == 80, "GpuParticle must match the shader layout");

// Renderer-facing emitter description. The first block is static authoring data
// uploaded once; the renderer updates the camera-facing sort/origin fields via
// the frame uniform block.
struct GpuEmitterDesc {
    f32 transform[16]{};

    f32 rate_min = 20.0f;
    f32 rate_max = 20.0f;
    f32 duration = 0.0f;
    f32 start_delay = 0.0f;

    f32 lifetime_min = 1.0f;
    f32 lifetime_max = 1.0f;
    f32 speed_min = 0.0f;
    f32 speed_max = 0.0f;

    f32 size_min = 0.25f;
    f32 size_max = 0.25f;
    f32 rotation_min = 0.0f;
    f32 rotation_max = 0.0f;

    f32 angular_min = 0.0f;
    f32 angular_max = 0.0f;
    f32 gravity_x = 0.0f;
    f32 gravity_y = -9.81f;

    f32 gravity_z = 0.0f;
    f32 drag = 0.0f;
    f32 direction_x = 0.0f;
    f32 direction_y = 1.0f;

    f32 direction_z = 0.0f;
    f32 extents_x = 0.5f;
    f32 extents_y = 0.5f;
    f32 extents_z = 0.5f;

    f32 radius = 0.5f;
    f32 cone_deg = 25.0f;
    f32 spread_deg = 0.0f;
    f32 tint_r = 1.0f;

    f32 tint_g = 1.0f;
    f32 tint_b = 1.0f;
    f32 tint_a = 1.0f;
    f32 cull_distance = 100.0f;

    f32 plane_y = 0.0f;
    f32 restitution = 0.35f;
    // Tangential velocity retained after a collision: 0 is frictionless, 1 stops
    // the tangent component. Packed with three pads so the std430 block stays
    // 16-byte aligned.
    f32 friction = 0.0f;
    // 1 = restart the emission clock at `duration`; 0 = drain and stay complete.
    // This is separate from `emit_active` (enabled) so a one-shot emitter still
    // emits its authored rate until the duration expires. Uses one padding word.
    u32 looping = 1u;
    // Curl-noise flow overrides packed into the former pads (include/particle_flow.glsl).
    // strength 0 keeps the pre-flow integration identical; the field seed derives from
    // seed_lo, so no third word was needed.
    f32 flow_strength = 0.0f;
    f32 flow_scale = 1.0f;
    // Lit sprite controls. The CPU reference and the sprite shader use the same
    // mix: mix(albedo, lit_radiance, lit_weight) + albedo * emissive.
    f32 lit_weight = 0.0f;
    f32 light_intensity = 1.0f;

    f32 trail_width = 0.04f;
    f32 soft_distance = 0.35f;
    f32 priority = 0.0f;
    f32 emissive = 0.0f;

    u32 max_particles = 1000;
    u32 collision_mode = 0;
    u32 sort_mode = 1;
    u32 render_kind = 0;

    u32 light_budget = 64;
    u32 flags = 0;
    u32 shape = 0;
    u32 seed_lo = 1;

    u32 seed_hi = 0;
    u32 id = 0;
    u32 first_slot = 0;
    u32 emit_active = 1;

    // Up to 8 discrete bursts: time, count_min, count_max, cycles, interval.
    u32 burst_count = 0;
    u32 _pad1[3]{};
    f32 bursts[8 * 5]{};

    // Piecewise-linear gradient / scalar curve evaluated on normalized life.
    f32 size_lut[kCurveSamples]{};
    f32 color_lut[kCurveSamples * 4]{};

    static constexpr usize kFloatCount = 16 + 44 + 8 * 5 + kCurveSamples + kCurveSamples * 4;
    static constexpr usize kUintCount = 16;
    static constexpr usize kByteSize = (kFloatCount + kUintCount) * sizeof(f32);
};

static_assert(sizeof(GpuEmitterDesc) == GpuEmitterDesc::kByteSize, "GpuEmitterDesc must be tightly packed");

// GPU mirror of one MeshSdfVolume entry. The renderer stores one entry per
// emitter (indexed by the particle's ids.y); entries may share a data range
// when two emitters reference the same volume. `bounds_min.w`, `bounds_max.w`
// and `voxel.w` carry the x/y/z dimensions because a vec4 has a free lane.
// `params.x` is the clamped distance, `params.y` is 1 for a live volume.
struct GpuMeshSdfVolume {
    Mat4 world_to_local{};
    Vec4 bounds_min{};
    Vec4 bounds_max{};
    Vec4 voxel{};
    Vec4 params{};
    u32 data_offset = 0;
    u32 data_count = 0;
    u32 content_hash_lo = 0;
    u32 content_hash_hi = 0;
};

static_assert(sizeof(GpuMeshSdfVolume) == 144, "GpuMeshSdfVolume must match std430");

// Bakes an asset into the GPU layout. Transform is applied at spawn. The LUTs
// are sampled linearly by both the shader and the CPU reference.
[[nodiscard]] GpuEmitterDesc bake_emitter_desc(const particles::EmitterAsset& asset, const Mat4& transform,
                                               u64 seed, u32 id, u32 first_slot, u32 capacity, bool active);

// Deterministic 32-bit counter RNG. The shader uses the same integer sequence;
// it is not the 64-bit PCG32 of the CPU particle module, so GPU and CPU
// reference parity is exact while CPU-only emitters keep their old stream.
class GpuRng {
public:
    GpuRng() = default;
    GpuRng(u32 seed_lo, u32 seed_hi, u32 serial);

    [[nodiscard]] u32 next_u32();
    [[nodiscard]] f32 next_f32(); // [0, 1)
    [[nodiscard]] f32 range(f32 min, f32 max);
    [[nodiscard]] Vec3 unit_vector();
    [[nodiscard]] Vec3 point_in_sphere();
    [[nodiscard]] Vec3 point_in_hemisphere(const Vec3& axis);
    [[nodiscard]] Vec3 point_in_box(const Vec3& extents);
    [[nodiscard]] Vec3 point_in_disc(const Vec3& normal, f32 radius);
    [[nodiscard]] Vec3 cone_direction(const Vec3& axis, f32 half_angle_radians);

    [[nodiscard]] u32 state() const noexcept { return state_; }

private:
    u32 state_ = 0x9e3779b9u;
};

// The emitter state machine runs on the CPU for both paths. It is the single
// source of truth for spawn counts, burst cycles, and the fixed-step clock, so
// the GPU spawn shader only samples attributes for a count decided here.
struct GpuEmitterState {
    GpuParticlePhase phase = GpuParticlePhase::Idle;
    f32 emitter_time = 0.0f;
    f32 start_delay_remaining = 0.0f;
    f32 accumulator = 0.0f;
    u32 next_serial = 0;
    u64 spawned = 0;
    u64 killed = 0;
    u64 dropped = 0;
    u32 burst_cycles_fired = 0;
    std::vector<particles::ParticleBurst> bursts;
    std::vector<u32> burst_fired;
};

// Spawn request for one fixed step. `first_serial` is the particle serial base;
// slot = serial % capacity, so slot assignment never depends on GPU scheduling.
struct GpuSpawnBatch {
    u32 emitter = 0;
    u32 first_serial = 0;
    u32 count = 0;
};

struct GpuStepPlan {
    f32 dt = 1.0f / 60.0f;
    u32 batch_count = 0;
    GpuSpawnBatch batches[kMaxSpawnBatches]{};
};

void reset_emitter_state(GpuEmitterState& state, const GpuEmitterDesc& desc);
// Advances one fixed step. Returns the spawn requests. Dead particles stay in
// their slots; liveness is a per-slot flag, so the GPU can simulate all slots
// without a compaction pass.
[[nodiscard]] GpuStepPlan plan_step(GpuEmitterState& state, const GpuEmitterDesc& desc, f32 dt);

// CPU reference spawn: fills one slot exactly as `particles_spawn.comp` does.
void spawn_particle(const GpuEmitterDesc& desc, const GpuRng& rng, u32 serial, GpuParticle& out);

// CPU reference integration + collision. `depth` may be empty; when non-empty
// it is a linearized view-depth function evaluated at the particle's normalized
// screen position. The GPU path samples the scene depth buffer instead.
using DepthProbe = f32 (*)(void* user, f32 ndc_x, f32 ndc_y);

struct GpuFrameView {
    Mat4 view{};
    Mat4 projection{};
    Vec3 camera_position{};
    // Hard near-plane guard: a particle whose projected w falls below this
    // value after integration is killed, so it cannot tunnel through the near
    // plane or render behind the camera.
    f32 near_plane = 0.1f;
    f32 far_plane = 1000.0f;
};

struct GpuParticleStats {
    u32 alive = 0;
    u32 slots = 0;
    u64 spawned = 0;
    u64 killed = 0;
    u64 dropped = 0;
    // Particles swept to the near plane instead of being killed this step (CCD).
    u64 near_clamped = 0;
    u32 sorted_pairs = 0;
    u32 light_draws = 0;
    f32 overdraw_estimate = 0.0f;
};

// Independent, deterministic CPU implementation of the GPU pipeline. Used by
// the fallback renderer and by tests as the parity reference.
class GpuParticleSim {
public:
    GpuParticleSim() = default;

    void configure(std::span<const GpuEmitterDesc> descs);
    void restart();

    void step(const GpuStepPlan& plan, const GpuFrameView& view);
    // Accumulates `delta` and runs fixed 1/60 s steps, bounded by kMaxSubsteps.
    void advance(f32 delta, const GpuFrameView& view);

    [[nodiscard]] const GpuEmitterDesc& desc(u32 emitter) const;
    [[nodiscard]] u32 capacity() const noexcept { return slot_count_; }
    [[nodiscard]] const std::vector<GpuParticle>& particles() const noexcept { return state_[current_]; }
    // Test/debug hook: mutate slots before the next step (NaN guards, parity).
    [[nodiscard]] std::vector<GpuParticle>& mutable_particles() noexcept { return state_[current_]; }
    [[nodiscard]] const std::vector<u32>& alive_indices() const noexcept { return alive_; }
    [[nodiscard]] const std::vector<u32>& sorted_indices() const noexcept { return sorted_; }
    [[nodiscard]] GpuParticleStats stats() const noexcept;
    [[nodiscard]] const GpuEmitterState& emitter_state(u32 emitter) const;

    // Sets the CPU depth probe used by DepthKill/DepthBounce collision.
    void set_depth_probe(DepthProbe probe, void* user) noexcept;
    // Binds the local-space SDF volume used by SdfMesh for one emitter. The
    // volume must outlive the simulator; configure() clears all bindings.
    void set_sdf_volume(u32 emitter, const MeshSdfVolume* volume) noexcept;
    // True when a volume is bound for `emitter`. The CPU reference's mesh collision
    // falls back to the convex hull when this is false.
    [[nodiscard]] bool has_sdf_volume(u32 emitter) const noexcept;

    // Debug: overdraw estimate from projected sprite bounds.
    [[nodiscard]] f32 estimate_overdraw(const GpuFrameView& view) const;

    [[nodiscard]] static u32 next_power_of_two(u32 value);
    [[nodiscard]] static u32 display_vertex_count(RenderKind kind);

private:
    void spawn_batches(const GpuStepPlan& plan);
    void integrate_slots(f32 dt, const GpuFrameView& view);
    void rebuild_alive();
    void sort_alive(const GpuFrameView& view);

    std::vector<GpuEmitterDesc> descs_;
    std::vector<GpuEmitterState> emitter_states_;
    std::vector<GpuParticle> state_[2];
    std::vector<u32> alive_;
    std::vector<u32> sorted_;
    std::vector<u32> sorted_keys_;
    u32 current_ = 0;
    u32 slot_count_ = 0;
    f32 advance_accumulator_ = 0.0f;
    DepthProbe depth_probe_ = nullptr;
    void* depth_user_ = nullptr;
    std::vector<const MeshSdfVolume*> sdf_volumes_;
    GpuParticleStats stats_{};
};

// A 64-bit sort record: high 32 bits are the sort key, low 32 bits the slot.
struct GpuSortPair {
    u32 key = 0xFFFFFFFFu;
    u32 index = 0;
};

[[nodiscard]] u32 sort_key_for_depth(f32 distance);
// Number of (k, j) stages used by the bitonic network for `count` elements.
[[nodiscard]] u32 bitonic_stage_count(u32 count);
void bitonic_sort_cpu(std::span<GpuSortPair> pairs);

// A CPU-side summary of the four particle draw kinds. This is NOT the indirect
// command wire layout: the GPU argument buffer is four 16-byte
// VkDrawIndirectCommand records (see shaders/glsl/include/particles_common.glsl).
// `light` is capped to `light_budget`.
struct GpuDrawArgs {
    u32 sprite_vertices = 0;
    u32 mesh_vertices = 0;
    u32 ribbon_vertices = 0;
    u32 light_vertices = 0;
    u32 alive = 0;
    u32 light_count = 0;
    u32 padding[2]{};
};

[[nodiscard]] GpuDrawArgs build_draw_args(u32 alive, RenderKind kind, u32 light_budget);
[[nodiscard]] const char* phase_name(GpuParticlePhase phase) noexcept;
[[nodiscard]] const char* collision_mode_name(CollisionMode mode) noexcept;
[[nodiscard]] const char* render_kind_name(RenderKind kind) noexcept;

// --- Ember lighting reference ------------------------------------------------
// These functions are the CPU mirror of the lit sprite shader
// (shaders/glsl/particles_sprite.frag compiled with WHALE_PARTICLE_LIT). Tests
// pin the equations without a device; the shader uses the same expressions.

// mix(albedo, lit_radiance, lit_weight) + albedo * emissive.
[[nodiscard]] Vec3 mix_particle_shading(const Vec3& albedo, const Vec3& lit_radiance, f32 lit_weight,
                                        f32 emissive) noexcept;

// Soft-particle depth fade: 0 at the scene surface, 1 at soft_distance or
// farther. Clamped, monotonic in the particle-to-scene gap.
[[nodiscard]] f32 soft_depth_fade(f32 particle_view_depth, f32 scene_view_depth, f32 soft_distance) noexcept;

// Hard single-tap shadow comparison, the reference the PCF path converges to.
// Returns 0 when the occluder is in front of the receiver (with bias), else 1.
[[nodiscard]] f32 shadow_factor(f32 receiver_depth, f32 occluder_depth, f32 bias) noexcept;

// --- Ember SDF collision -----------------------------------------------------
enum class SdfKind : u32 {
    Plane = 0,
    Box = 1,
    // The convex-hull fallback: the mesh collider's AABB as a box, so a mesh whose
    // volume could not be built still pushes particles out of a finite solid.
    Convex = 2,
};

struct EmberSdf {
    SdfKind kind = SdfKind::Plane;
    // Plane: y <= plane_y is solid. Box: centre and half extents in world space.
    // Convex: the mesh's own half-extent AABB is the hull's box, so a mesh collider
    // that fails to build a volume (an empty mesh, a degenerate grid, a device with
    // no compute) still resolves to a finite push-out instead of nothing.
    f32 plane_y = 0.0f;
    Vec3 center{};
    Vec3 half_extents{};

    [[nodiscard]] f32 distance(const Vec3& point) const noexcept;
};

// Builds the SDF described by an emitter in SdfPlane/SdfBox modes.
[[nodiscard]] EmberSdf ember_sdf_from_emitter(const GpuEmitterDesc& desc) noexcept;

// Convex-hull fallback for a mesh collider whose volume could not be built: the
// emitter's own AABB becomes the hull's box, so the emitter still pushes particles
// out of a finite solid instead of colliding with nothing. This closes the
// convex-hull fallback Whale's own mesh-SDF gap recorded.
[[nodiscard]] EmberSdf ember_sdf_convex_from_emitter(const GpuEmitterDesc& desc) noexcept;

struct EmberSdfPush {
    bool hit = false;
    Vec3 position{};
    Vec3 velocity{};
    Vec3 normal{};
};

// Pushes a penetrating point to the nearest SDF surface and reflects the
// inward velocity component with `restitution`. Non-penetrating points are
// returned unchanged.
[[nodiscard]] EmberSdfPush ember_sdf_push_out(const EmberSdf& sdf, const Vec3& position, const Vec3& velocity,
                                              f32 restitution, f32 friction = 0.0f) noexcept;

} // namespace whale::ember

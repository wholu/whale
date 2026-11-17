#pragma once

// GPU Sprout scatter: one compute pass turns a jittered height-field grid into
// instance transforms with stable slot indices. The CPU sampler in
// `engine/sprout` stays authoritative and graphics-free; this facade mirrors
// that sampler's placement contract on the device and falls back to the same
// arithmetic on the host when compute is unavailable.
//
// Contract:
//   * the grid is anchored at `params.bounds.min`, exactly like the Sprout grid
//     and surface samplers, so adjacent streaming cells share one world lattice,
//   * every candidate slot seeds the reference stream tuple
//     `stream_seed(seed, node_id, 1, grid_x, grid_z, 0x53555246)` and draws the
//     same jitter, height, density and seed values as the CPU sampler,
//   * a point is rejected when its jittered position leaves the domain or the
//     height field, or when the density gate rejects it,
//   * three dispatches (count, prefix, place) compact accepted slots without
//     atomics; the point buffer holds at most `params.max_instances` records in
//     slot order,
//   * `commit_frame()` releases at most `max_instances` and stops at the wall
//     clock budget, so a finished cell never stalls the main thread.
//
// The shader is `shaders/glsl/sprout_scatter.comp` (SPIR-V
// `sprout_scatter.comp.spv`).

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <array>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer {

inline constexpr u32 kGpuSproutWorkgroup = 64;
inline constexpr u32 kGpuSproutMaxSlots = 1u << 22;

// Descriptor bindings of sprout_scatter.comp (set 0).
inline constexpr u32 kGpuSproutBindingHeights = 0;
inline constexpr u32 kGpuSproutBindingDensity = 1;
inline constexpr u32 kGpuSproutBindingSlotFlags = 2;
inline constexpr u32 kGpuSproutBindingGroupCounts = 3;
inline constexpr u32 kGpuSproutBindingGroupOffsets = 4;
inline constexpr u32 kGpuSproutBindingPoints = 5;
inline constexpr u32 kGpuSproutBindingCounts = 6;
inline constexpr u32 kGpuSproutBindingCount = 7;

// Compute pass mode, mirrored in the push block.
inline constexpr u32 kGpuSproutModeCount = 0;
inline constexpr u32 kGpuSproutModePrefix = 1;
inline constexpr u32 kGpuSproutModePlace = 2;

// Bilinear height field over `bounds` (XZ). Samples outside the rectangle are
// clamped to the edge; the scatter pass rejects placements outside `bounds`
// before sampling. `density` is optional and must either be empty or hold
// `width * height` values.
struct GpuSproutHeightField {
    u32 width = 0;
    u32 height = 0;
    AABB bounds{};
    std::span<const f32> heights;
    std::span<const f32> density;

    [[nodiscard]] bool valid() const;
};

// Deterministic mirror of the shader's bilinear sampler and central-difference
// normal (step 0.5). Exposed so hosts can build a Sprout `Surface` from the same
// field and tests can compare the graph against the GPU path.
[[nodiscard]] f32 gpu_sprout_field_height(const GpuSproutHeightField& field, f32 x, f32 z);
[[nodiscard]] Vec3 gpu_sprout_field_normal(const GpuSproutHeightField& field, f32 x, f32 z);

struct GpuSproutScatterParams {
    AABB bounds{};                 // placement domain, grid anchored at min
    f32 spacing = 6.5f;
    f32 jitter = 0.9f;             // clamp 0..1
    f32 density = 1.0f;            // placement density, clamp 0..1
    u64 seed = 1337;
    u32 node_id = 1;               // Sprout sampler node id
    bool align_to_normal = true;
    // Prefix cap in slot order. The existing spawner uses an even-stride trim;
    // this cap keeps the compacted list deterministic and is the runtime knob.
    u32 max_instances = 12000;

    // Spawner mapping applied by sprout_make_instance().
    bool foliage = true;
    u32 mesh = 1;
    u32 material = 0;
    u32 variant_count = 3;
    Vec4 color{0.30f, 0.52f, 0.24f, 1.0f};
    f32 max_distance = 480.0f;
    f32 wind = 0.18f;
};

// std430 record consumed by the compute shader and left in the point buffer.
struct GpuSproutPoint {
    Vec4 position{0.0f, 0.0f, 0.0f, 1.0f}; // xyz, density
    Vec4 rotation{0.0f, 0.0f, 0.0f, 1.0f}; // xyzw quaternion
    Vec4 scale{1.0f, 1.0f, 1.0f, 0.0f};
    std::array<u32, 4> meta{};             // stable slot, point seed, flags, reserved
};
static_assert(sizeof(GpuSproutPoint) == 64, "GpuSproutPoint must match the std430 shader record");

// Renderer-facing instance, independent of the Sprout point type.
struct GpuSproutInstance {
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};
    f32 density = 1.0f;
    u32 seed = 0;
    u32 stable_index = 0;
    u32 mesh = 0;
    u32 material = 0;
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 params{0.0f, 200.0f, 0.0f, 0.0f};
};

// Packed instanced-draw record documented in docs/sprout.md. Written into
// `draw_buffer()` as instances are committed.
struct GpuSproutDraw {
    Vec4 position_scale{};
    Vec4 rotation_params{}; // yaw, wind phase, mesh, seed
    Vec4 tint{};
    Vec4 params{};          // fade start, max distance, wind, flags
};
static_assert(sizeof(GpuSproutDraw) == 64, "GpuSproutDraw must stay 64 bytes");

// --- reference RNG --------------------------------------------------------
//
// The shader cannot use 64-bit integers (the RHI does not enable shaderInt64),
// so it carries the reference state as two 32-bit words. These helpers implement
// the identical arithmetic on the host; a unit test asserts they match
// `whale::sprout::Rng` and `stream_seed` bit for bit.

struct SproutScatterSeed {
    u32 lo = 0;
    u32 hi = 0;

    [[nodiscard]] constexpr bool operator==(const SproutScatterSeed& other) const {
        return lo == other.lo && hi == other.hi;
    }
};

[[nodiscard]] SproutScatterSeed sprout_scatter_mix64(SproutScatterSeed value);
[[nodiscard]] SproutScatterSeed sprout_scatter_combine_seed(SproutScatterSeed base,
                                                            SproutScatterSeed a,
                                                            SproutScatterSeed b,
                                                            SproutScatterSeed c);
[[nodiscard]] SproutScatterSeed sprout_scatter_stream_seed(u64 base, u32 node, u32 stream,
                                                           i32 cell_x, i32 cell_z, u64 element);

class SproutScatterRng {
public:
    explicit SproutScatterRng(SproutScatterSeed seed);

    [[nodiscard]] u32 next_u32();
    [[nodiscard]] f32 next_f32();

private:
    SproutScatterSeed state_{};
};

// Grid layout of the candidate lattice, anchored at `bounds.min` exactly like
// the Sprout samplers' grid range (one padded ring on each side). Returns false
// for an invalid domain or a grid above kGpuSproutMaxSlots.
struct GpuSproutGrid {
    i32 ix0 = 0;
    i32 iz0 = 0;
    u32 columns = 0;
    u32 rows = 0;

    [[nodiscard]] u32 slot_count() const { return columns * rows; }
};
[[nodiscard]] bool gpu_sprout_grid(const GpuSproutScatterParams& params, GpuSproutGrid& grid);

// CPU reference for the three-pass scatter. Produces accepted points in slot
// order, capped at `params.max_instances`.
[[nodiscard]] bool evaluate_sprout_scatter_cpu(const GpuSproutScatterParams& params,
                                               const GpuSproutHeightField& field,
                                               std::vector<GpuSproutPoint>& out,
                                               u32* accepted_total = nullptr,
                                               std::string* error = nullptr);

// Spawner mapping and draw packing, mirroring the in-tree Sprout spawner.
[[nodiscard]] GpuSproutInstance sprout_make_instance(const GpuSproutPoint& point,
                                                     const GpuSproutScatterParams& params);
[[nodiscard]] GpuSproutDraw sprout_make_draw(const GpuSproutInstance& instance);

// std430 push block of sprout_scatter.comp. 128 bytes is the guaranteed Vulkan
// minimum; the facade falls back to the CPU path if the pipeline rejects it.
struct GpuSproutPush {
    u32 seed_lo = 0;
    u32 seed_hi = 0;
    u32 node_id = 0;
    u32 mode = 0;
    Vec4 domain_min{0.0f, 0.0f, 0.0f, 1.0f}; // xyz minimum, w spacing
    Vec4 domain_max{0.0f, 0.0f, 0.0f, 0.0f}; // xyz maximum, w jitter
    Vec4 field_min{0.0f, 0.0f, 0.0f, 1.0f};  // x, y = field z minimum, w placement density
    u32 field_width = 0;
    u32 field_height = 0;
    u32 density_map = 0;
    u32 flags = 0; // bit 0: align to normal
    Vec4 field_max{0.0f, 0.0f, 0.0f, 0.0f}; // x, z
    u32 ix0 = 0;
    u32 iz0 = 0;
    u32 columns = 0;
    u32 rows = 0;
    u32 slot_count = 0;
    u32 group_count = 0;
    u32 max_instances = 0;
    u32 reserved = 0;
};
static_assert(sizeof(GpuSproutPush) == 128, "push block must stay one 128-byte block");

struct GpuSproutScatterDesc {
    GpuSproutScatterParams params;
    GpuSproutHeightField height_field;
    // SPIR-V of shaders/glsl/sprout_scatter.comp (sprout_scatter.comp.spv).
    std::span<const u8> compute_spirv;
    // When the device lacks compute, or pipeline creation fails, dispatch()
    // evaluates the CPU reference instead.
    bool allow_cpu_fallback = true;
    u32 commit_max_per_frame = 4096;
    f64 commit_budget_ms = 1.5;
};

class GpuSproutScatter {
public:
    GpuSproutScatter();
    ~GpuSproutScatter();

    GpuSproutScatter(const GpuSproutScatter&) = delete;
    GpuSproutScatter& operator=(const GpuSproutScatter&) = delete;
    GpuSproutScatter(GpuSproutScatter&&) = delete;
    GpuSproutScatter& operator=(GpuSproutScatter&&) = delete;

    // Builds (or rebuilds) the input state and, when `device` is non-null and
    // compute is available, the compute pipeline. Returns false only for
    // invalid input state; a missing GPU is reported through
    // `uses_cpu_fallback()`.
    [[nodiscard]] bool create(rhi::Device* device, const GpuSproutScatterDesc& desc,
                              std::string* error = nullptr);
    // Replaces the placement state and rebuilds the buffers when a device is
    // present. The pipeline is reused.
    [[nodiscard]] bool configure(const GpuSproutScatterDesc& desc, std::string* error = nullptr);
    void destroy();

    // Runs count/prefix/place and reads the accepted count and points back.
    // The CPU path evaluates the reference into the same host arrays. Resets
    // the commit cursor.
    [[nodiscard]] bool dispatch();

    [[nodiscard]] bool valid() const { return valid_; }
    [[nodiscard]] bool uses_cpu_fallback() const { return cpu_fallback_; }
    [[nodiscard]] bool used_gpu_last_dispatch() const { return used_gpu_; }
    [[nodiscard]] const std::string& error() const { return error_; }

    [[nodiscard]] u32 instance_count() const { return instance_count_; }
    [[nodiscard]] u32 instance_capacity() const { return instance_capacity_; }
    [[nodiscard]] u32 slot_count() const { return slot_count_; }
    [[nodiscard]] u32 group_count() const { return group_count_; }
    [[nodiscard]] u32 dispatch_count() const { return dispatch_count_; }

    // Instances that passed the density/bounds gates before the commit cap and
    // the prefix cap. `instance_count()` is the written (capped) count.
    [[nodiscard]] u32 accepted_count() const { return accepted_count_; }

    // Accepted points in slot order (GPU readback or CPU reference).
    [[nodiscard]] std::span<const GpuSproutPoint> points() const { return points_; }

    // Budgeted commit. Moves pending points into the committed instance list and
    // the 64-byte draw buffer. Never commits more than `max_instances` in one
    // call, and stops when `budget_ms` has elapsed (at least one instance is
    // committed when work is pending and the cap allows it). Returns the number
    // committed by this call.
    [[nodiscard]] u32 commit_frame(u32 max_instances, f64 budget_ms);
    [[nodiscard]] u32 commit_frame();
    [[nodiscard]] u32 pending_commit() const;
    [[nodiscard]] u32 committed_count() const { return static_cast<u32>(committed_.size()); }
    [[nodiscard]] std::span<const GpuSproutInstance> committed() const { return committed_; }

    // Device-local point storage produced by the compute pass. It can feed a
    // GPU-driven draw once the PBR path binds it.
    [[nodiscard]] const rhi::Buffer* point_buffer() const;
    // Host-visible 64-byte draw records for every committed instance, in commit
    // order. This is the buffer a renderer binds for instanced draws.
    [[nodiscard]] const rhi::Buffer* draw_buffer() const;
    // Host-visible accepted/written/group counters (4 x u32).
    [[nodiscard]] const rhi::Buffer* count_buffer() const;

private:
    struct Impl;

    [[nodiscard]] bool build_gpu(rhi::Device& device, std::string* error);
    [[nodiscard]] bool build_buffers(std::string* error);
    void destroy_gpu();
    void write_push(GpuSproutPush& push, u32 mode) const;
    [[nodiscard]] bool run_gpu();
    [[nodiscard]] bool run_cpu(std::string* error);
    [[nodiscard]] bool readback();

    GpuSproutScatterDesc desc_{};
    GpuSproutGrid grid_{};
    std::vector<f32> heights_;
    std::vector<f32> density_;
    std::vector<GpuSproutPoint> points_;
    std::vector<GpuSproutInstance> committed_;

    rhi::Device* device_ = nullptr;
    std::unique_ptr<Impl> gpu_;
    bool valid_ = false;
    bool cpu_fallback_ = true;
    bool used_gpu_ = false;
    u32 slot_count_ = 0;
    u32 group_count_ = 0;
    u32 instance_capacity_ = 0;
    u32 accepted_count_ = 0;
    u32 instance_count_ = 0;
    u32 commit_cursor_ = 0;
    u32 dispatch_count_ = 0;
    u32 draw_capacity_ = 0;
    std::string error_;
};

} // namespace whale::renderer

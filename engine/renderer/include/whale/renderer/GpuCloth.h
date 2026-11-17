#pragma once

#include "whale/cloth/Cloth.h"
#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer {

// Frame-slot ring used by the asynchronous cloth path. Two slots match the RHI's
// default frames in flight: while frame N records into slot N, slot N-1's
// staging buffer can be read once its fence retires. Three slots are supported
// for renderers that keep an extra frame queued; the extra slot only widens the
// window in which a readback is already complete, it does not add GPU work.
inline constexpr u32 kGpuClothFrameSlots = 2;
inline constexpr u32 kGpuClothMaxFrameSlots = 3;

// GPU XPBD cloth facade.
//
// The CPU solver in engine/cloth remains the source of truth for the mesh,
// constraint graph, material parameters and animated goal. When a compute
// device is available and the solver is enabled, the GPU path uploads that
// state, dispatches fixed substeps of the hot loop, and produces positions,
// normals and velocities.
//
// Two consumption models are available:
//
//   * step(dt) is the original synchronous path. It records one immediate
//     submit, waits for the queue, and reads the result back before returning.
//     It is kept for tools, tests and `--cloth-sync`.
//   * begin_frame(slot) + record(commands, slot, dt) + resolve_readback(slot)
//     is the frame-graph path. record() appends the dispatches and the staging
//     copy to the frame's own command list, so nothing is submitted or waited
//     on outside the renderer's frame. begin_frame()/resolve_readback() poll
//     Device::frame_completed() and adopt a retired slot's result without a
//     queue wait. A slot that has not retired is skipped; the solver keeps the
//     last resolved state for the frame and logs the drop once. The result is
//     therefore at least one frame old, which is the intended latency.
//
// The caller owns the slot index and must use the same numbering as the device
// frame slot (`frame_index() % frame_slots()`), and must call record() between
// Device::begin_frame() and Device::end_frame(). Host-visible goal/collider
// updates happen inside record(), after the slot fence has retired, so they
// cannot race an older submission. Destroy the solver (or call destroy()) before
// the rhi::Device it was created with: the teardown path waits for in-flight
// submissions through that device.
struct GpuClothSolverDesc {
    cloth::ClothDesc mesh;
    cloth::ClothParams params{};
    std::filesystem::path shader_directory;
    // Request the GPU path when a device is supplied. Failure still leaves a
    // valid CPU solver.
    bool enable_gpu = true;
    // Async ring size, clamped to [kGpuClothFrameSlots, kGpuClothMaxFrameSlots].
    u32 frame_slots = kGpuClothFrameSlots;
};

class GpuClothSolver {
public:
    GpuClothSolver();
    ~GpuClothSolver();

    GpuClothSolver(const GpuClothSolver&) = delete;
    GpuClothSolver& operator=(const GpuClothSolver&) = delete;
    GpuClothSolver(GpuClothSolver&&) = delete;
    GpuClothSolver& operator=(GpuClothSolver&&) = delete;

    // Builds the CPU cloth first. `device` may be null for a CPU-only solver.
    // Returns false only when the mesh itself is invalid.
    [[nodiscard]] bool create(rhi::Device* device, const GpuClothSolverDesc& desc,
                              std::string* error = nullptr);
    void destroy();

    // Selects the CPU or GPU path at runtime. Enabling succeeds only when the
    // GPU resources were created. Disabling adopts the latest GPU state back
    // into the CPU cloth so simulation can continue without a snap.
    [[nodiscard]] bool set_enabled(bool enabled);
    [[nodiscard]] bool enabled() const noexcept { return gpu_enabled_; }
    [[nodiscard]] bool gpu_available() const noexcept { return pipeline_ != nullptr; }
    [[nodiscard]] bool used_gpu_last_step() const noexcept { return used_gpu_; }

    void set_colliders(std::span<const cloth::Collider> colliders);
    void set_goal_positions(std::span<const Vec3> positions, bool teleport = false);
    void set_goal(std::span<const Mat4> skinning_matrices, bool teleport = false);
    void reset();

    // --- Synchronous path -----------------------------------------------------
    // Advances one frame through an immediate submit and readback. dt is
    // clamped to 1/30 s like the CPU solver.
    void step(f32 dt);

    // --- Asynchronous frame-slot path ----------------------------------------
    // Call once per frame after Device::begin_frame(), before record(). Tries
    // every pending slot, newest first: a pending slot whose submission has
    // retired is resolved; one that is older than the last resolved result is
    // released without adopting. A pending slot newer than the last resolved
    // result that has not retired is left for a later frame and counts as a
    // dropped slot. Never waits on the queue.
    void begin_frame(u32 slot);

    // Uploads this slot's goal and colliders and records all substeps plus the
    // position/state staging copies into `commands`. Returns false when the GPU
    // path is unavailable, `slot` is out of range, the slot still has an
    // unresolved submission (ring exhausted), or the import step failed. On
    // false the caller should keep displaying the last resolved state.
    [[nodiscard]] bool record(rhi::CommandList& commands, u32 slot, f32 dt);

    // Adopts one slot's retired readback. Returns false when the slot has no
    // pending submission or its fence has not retired; the last resolved state
    // stays current. Never blocks.
    [[nodiscard]] bool resolve_readback(u32 slot);

    [[nodiscard]] u32 frame_slots() const noexcept { return frame_slots_; }
    [[nodiscard]] u32 pending_slot_count() const noexcept;
    [[nodiscard]] u32 dropped_slots() const noexcept { return dropped_slots_; }
    // Number of explicit device waits issued by the solver (destroy, reset/import,
    // sync/async mixing, or disabling). A steady asynchronous frame loop leaves
    // this at zero.
    [[nodiscard]] u32 blocking_sync_count() const noexcept { return blocking_sync_count_; }
    // Frame index of the newest adopted result, or ~0 when none is available.
    [[nodiscard]] u64 resolved_frame() const noexcept { return resolved_valid_ ? resolved_frame_ : ~0ull; }
    // Number of simulation steps represented by the newest adopted result. Skipped
    // readbacks (a newer frame resolved first) do not make this lag behind: each
    // recorded frame carries its own step index.
    [[nodiscard]] u64 resolved_steps() const noexcept { return resolved_steps_; }
    [[nodiscard]] u64 recorded_frame(u32 slot) const noexcept;

    [[nodiscard]] const Array<Vec3>& positions() const noexcept;
    [[nodiscard]] const Array<Vec3>& normals() const noexcept;
    [[nodiscard]] const Array<Vec3>& velocities() const noexcept;

    [[nodiscard]] const cloth::Cloth& cloth() const noexcept { return cloth_; }
    [[nodiscard]] cloth::Cloth& cloth() noexcept { return cloth_; }
    [[nodiscard]] const cloth::ClothStats& stats() const noexcept { return cloth_.stats(); }
    [[nodiscard]] f32 last_step_ms() const noexcept { return last_step_ms_; }
    // Synchronous path: time spent in submit_immediate + staging readback.
    [[nodiscard]] f32 last_submit_readback_ms() const noexcept { return last_submit_readback_ms_; }
    // Asynchronous path: host time of the last record() and resolve_readback().
    [[nodiscard]] f32 last_record_ms() const noexcept { return last_record_ms_; }
    [[nodiscard]] f32 last_resolve_ms() const noexcept { return last_resolve_ms_; }
    [[nodiscard]] u32 dispatch_count() const noexcept { return dispatch_count_; }
    [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
    struct GpuState;

    void step_cpu(f32 dt);
    void step_gpu(f32 dt);
    [[nodiscard]] bool create_gpu(rhi::Device& device, const std::filesystem::path& shader_directory,
                                  std::string* error);
    void destroy_gpu();
    void build_constraint_buffers();
    void write_descriptor_sets();
    [[nodiscard]] bool import_cpu_state();
    void upload_goal(u32 slot);
    // Writes the current collider set into the slot being recorded. A slot is
    // only written when it is not pending, so this never races a submission.
    void upload_colliders(u32 slot);
    [[nodiscard]] bool record_commands(rhi::CommandList& commands, u32 slot, f32 dt,
                                       u32& dispatch_count);
    void note_dropped_slot(u32 slot);
    // Drops any pending readback that predates a teleport/reset and restarts the
    // display state from the CPU cloth. Does not wait; the next import waits once.
    void discard_pending_state();

    cloth::Cloth cloth_;
    cloth::ClothParams params_{};
    Array<Vec3> positions_;
    Array<Vec3> normals_;
    Array<Vec3> velocities_;

    rhi::Device* device_ = nullptr;
    std::unique_ptr<GpuState> gpu_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::vector<std::unique_ptr<rhi::DescriptorSet>> sets_;

    bool gpu_enabled_ = false;
    bool used_gpu_ = false;
    bool import_needed_ = true;
    bool force_wait_on_import_ = false;
    bool drop_logged_ = false;
    u32 frame_slots_ = kGpuClothFrameSlots;
    u32 current_slot_ = 0;
    u32 current_position_ = 0;
    u32 dispatch_count_ = 0;
    u32 dropped_slots_ = 0;
    u32 blocking_sync_count_ = 0;
    u64 resolved_frame_ = 0;
    u64 resolved_steps_ = 0;
    u64 recorded_steps_ = 0;
    bool resolved_valid_ = false;
    f32 last_step_ms_ = 0.0f;
    f32 last_submit_readback_ms_ = 0.0f;
    f32 last_record_ms_ = 0.0f;
    f32 last_resolve_ms_ = 0.0f;
    std::string error_;
};

} // namespace whale::renderer

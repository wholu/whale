#pragma once

#include "whale/visage/Morph.h"

#include <cmath>
#include <span>

// ---------------------------------------------------------------------------
// CPU morph-buffer first-update guard (header-only, opt-in, default OFF)
// ---------------------------------------------------------------------------
// from main commit.
//
// the reference's CPU morph path consumes the accumulated morph buffer through a
// shader-resource-style read every frame. A deformer therefore reads a buffer
// that nobody has authored on the very first frame of a mesh; when no morph
// target is active that buffer must be explicitly zeroed once. The GPU path
// takes a clear-style path instead. On later no-target frames the live buffer
// is left alone (v1 Whale semantics).
//
// This header models that lifecycle only:
// * CPU mode -> SrvLike access (no UAV is ever modeled).
// * GPU mode -> UavLike access, represented by a stat/flag; no RHI object is
// created, no GPU command is issued, and no asset format is changed.
//
// The overlay / StreamingMaterial / hit-proxy scene-proxy fixes that shipped in
// the same the reference commit are OUT OF SCOPE here: they overlap the already-ported
// a215940da4 morph-material fallback (see Morph.h), and this module deliberately
// does not touch draw-bucket or proxy behavior.
//
// Everything is inline: including this header creates no link dependency on
// whale_visage. With `set_morph_buffer_state_enabled(false)` (the default) the
// apply path in Morph.cpp is byte-for-byte the v1 path.

namespace whale::anim {

// Which modeled morph path owns the output buffer this frame.
enum class MorphBufferMode : u8 {
    Cpu, // CPU-blended morphs: buffer is read back through an SRV-like view.
    Gpu, // GPU-blended morphs: UAV-like access, modeled as a stat/flag only.
};

// Modeled access state for the buffer. This is telemetry, not an RHI handle.
enum class MorphBufferAccess : u8 {
    None = 0,
    SrvLike, // CPU path: read-only resource view; no UAV is created.
    UavLike, // GPU path: unordered access view; stat only, no real RHI object.
};

// Frame-entry settings. The state owns a mutable copy (`settings()`) plus a
// snapshot taken by `begin_frame()`; mutating the source after frame entry does
// not change the current solve.
struct MorphBufferSettings {
    MorphBufferMode mode = MorphBufferMode::Cpu;
    bool force_update = false;
 // Minimum |weight| that counts as an authored target for this guard.
    f32 weight_threshold = kMorphEpsilon;
};

// Additive counters. These never affect evaluation; they exist so tests and
// telemetry can observe which modeled path ran.
struct MorphBufferStats {
    u32 guard_frames = 0;                 // guard consulted on an apply call
    u32 initial_zero_fills = 0;           // CPU explicit-zero writes performed
    u32 initial_gpu_clears = 0;           // modeled GPU clear paths taken
    u32 steady_frames_preserved = 0;      // no-target frames that left the buffer untouched
    u32 first_updates_with_targets = 0;   // first real update that carried active targets
    u32 settings_snapshots = 0;           // begin_frame() calls
    u32 live_settings_frames = 0;         // guard frames with no captured snapshot
    u32 rearm_count = 0;                  // clear()/mesh-switch re-arms
    u32 srv_access_frames = 0;            // frames recorded as SrvLike
    u32 uav_access_frames = 0;            // frames recorded as UavLike
};

class MorphBufferState {
public:
 // Re-arm after a clear or a mesh switch. The next first update zero-fills
 // (CPU) or models a clear (GPU) again. Settings are kept, but the snapshot
 // is invalidated so the next frame re-captures the current source values.
    void clear() noexcept {
        needs_initial_clear_ = true;
        has_been_updated_ = false;
        access_ = MorphBufferAccess::None;
        snapshot_valid_ = false;
        ++stats_.rearm_count;
    }

 // Alias used by mesh-switch call sites.
    void on_mesh_switch() noexcept { clear(); }

 // Test/teardown convenience: full reset including the settings source.
    void reset() noexcept {
        settings_ = MorphBufferSettings{};
        snapshot_ = MorphBufferSettings{};
        snapshot_valid_ = false;
        needs_initial_clear_ = true;
        has_been_updated_ = false;
        access_ = MorphBufferAccess::None;
        stats_ = MorphBufferStats{};
    }

    void reset_stats() noexcept { stats_ = MorphBufferStats{}; }

 // The mutable source. Callers may change it at any time; only values
 // captured by begin_frame() affect the current solve.
    [[nodiscard]] MorphBufferSettings& settings() noexcept { return settings_; }
    [[nodiscard]] const MorphBufferSettings& settings() const noexcept { return settings_; }

 // Capture once at frame entry. The overload taking a source copies it by
 // value, so later mutation of that source cannot change the snapshot.
    void begin_frame() {
        snapshot_ = settings_;
        snapshot_valid_ = true;
        record_access(snapshot_.mode);
        ++stats_.settings_snapshots;
    }

    void begin_frame(const MorphBufferSettings& source) {
        settings_ = source;
        begin_frame();
    }

    [[nodiscard]] bool snapshot_valid() const noexcept { return snapshot_valid_; }
    [[nodiscard]] const MorphBufferSettings& snapshot() const noexcept { return snapshot_; }

 // Snapshot when captured; otherwise fall back to live settings. The
 // fallback keeps standalone callers (which do not have a frame-entry hook)
 // functional without changing the opt-in-off path.
    [[nodiscard]] const MorphBufferSettings& current_settings() const noexcept {
        return snapshot_valid_ ? snapshot_ : settings_;
    }

    [[nodiscard]] bool needs_initial_clear() const noexcept { return needs_initial_clear_; }
    [[nodiscard]] bool has_been_updated() const noexcept { return has_been_updated_; }
    [[nodiscard]] MorphBufferAccess access() const noexcept { return access_; }
    [[nodiscard]] const MorphBufferStats& stats() const noexcept { return stats_; }

 // Consumes the already-selected active set. Returns true when the guard
 // fully handled the frame (the ordinary selected apply/renormalize pass
 // must be skipped), false when the caller should run the normal apply.
    bool guard_update(const MorphActiveSet& active, std::span<MorphVertex> vertices,
                      MorphApplyStats* stats) {
        const MorphBufferSettings& settings = current_settings();
        if (!snapshot_valid_) {
            ++stats_.live_settings_frames;
        }
        ++stats_.guard_frames;

        bool has_authored_target = false;
        for (const f32 weight : active.weights) {
            if (std::isfinite(weight) && std::fabs(weight) > settings.weight_threshold) {
                has_authored_target = true;
                break;
            }
        }
        if (has_authored_target) {
            return false; // normal apply writes the deltas; finish_update() flips flags.
        }

        record_access(settings.mode);
        if (stats != nullptr) {
            stats->buffer_access = static_cast<u32>(access_);
        }

 // v1 semantics: once updated, a no-target frame leaves the live buffer
 // alone. force_update re-arms the initial clear for this frame only.
        if (!needs_initial_clear_ && !settings.force_update) {
            ++stats_.steady_frames_preserved;
            return true;
        }

        if (settings.mode == MorphBufferMode::Cpu) {
 // Explicit zero deltas, because the deformer reads the buffer every
 // frame even when nothing is authored. Renormalization is skipped
 // by the caller so these zeros survive verbatim.
            for (MorphVertex& vertex : vertices) {
                vertex = MorphVertex{Vec3::zero(), Vec3::zero(), Vec3::zero()};
            }
            ++stats_.initial_zero_fills;
            if (stats != nullptr) {
                stats->buffer_zero_fills = 1;
            }
        } else {
 // Modeled GPU clear: no CPU zero-write and no RHI call. The buffer
 // is intentionally left untouched on the CPU side.
            ++stats_.initial_gpu_clears;
            if (stats != nullptr) {
                stats->buffer_gpu_clears = 1;
            }
        }

        needs_initial_clear_ = false;
        has_been_updated_ = true;
        return true;
    }

 // Called after a normal (target-carrying) apply flips the lifecycle flags
 // on the first update. No effect on later frames.
    void finish_update(MorphApplyStats* stats) {
        const MorphBufferSettings& settings = current_settings();
        record_access(settings.mode);
        if (stats != nullptr) {
            stats->buffer_access = static_cast<u32>(access_);
        }
        if (needs_initial_clear_ || !has_been_updated_) {
            needs_initial_clear_ = false;
            has_been_updated_ = true;
            ++stats_.first_updates_with_targets;
        }
    }

private:
    void record_access(MorphBufferMode mode) noexcept {
        access_ = mode == MorphBufferMode::Cpu ? MorphBufferAccess::SrvLike
                                               : MorphBufferAccess::UavLike;
        if (access_ == MorphBufferAccess::SrvLike) {
            ++stats_.srv_access_frames;
        } else {
            ++stats_.uav_access_frames;
        }
    }

    MorphBufferSettings settings_{};
    MorphBufferSettings snapshot_{};
    bool snapshot_valid_ = false;
    bool needs_initial_clear_ = true;
    bool has_been_updated_ = false;
    MorphBufferAccess access_ = MorphBufferAccess::None;
    MorphBufferStats stats_{};
};

// Process-wide opt-in state, mirroring morph_material_fallback_state() in
// Morph.h. Off by default; no state is consulted by the apply path when off.
[[nodiscard]] inline MorphBufferState& morph_buffer_state() noexcept {
    static MorphBufferState state;
    return state;
}

inline bool& morph_buffer_state_enabled_flag() noexcept {
    static bool enabled = false;
    return enabled;
}

[[nodiscard]] inline bool is_morph_buffer_state_enabled() noexcept {
    return morph_buffer_state_enabled_flag();
}

inline void set_morph_buffer_state_enabled(bool enabled) noexcept {
    morph_buffer_state_enabled_flag() = enabled;
}

// Thin wrappers used by apply_morphs_selected. Both are no-ops when the opt-in
// is off, keeping v1 output byte-for-byte identical.
[[nodiscard]] inline bool guard_morph_buffer_update(const MorphActiveSet& active,
                                                    std::span<MorphVertex> vertices,
                                                    MorphApplyStats* stats) {
    if (!is_morph_buffer_state_enabled()) {
        return false;
    }
    return morph_buffer_state().guard_update(active, vertices, stats);
}

inline void finish_morph_buffer_update(MorphApplyStats* stats) {
    if (!is_morph_buffer_state_enabled()) {
        return;
    }
    morph_buffer_state().finish_update(stats);
}

} // namespace whale::anim

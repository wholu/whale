#pragma once

// M2 editor model for motion matching. This lives in editor core so the bake,
// preview, tuning, preset and live-reload behavior is unit-tested headless.
// The ImGui panel and the editor shell are thin views over this session.

#include "whale/animation/MotionBuild.h"
#include "whale/animation/MotionQuery.h"
#include "whale/animation/Player.h"
#include "whale/animation/Skeleton.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// One row in the database clip list. Rows are 1:1 with the source clip library.
struct MotionClipRow {
    std::string name;
    std::string path;
    u32 tag_mask = 0;
    bool mirror_variant = true;
    bool block_transition = false;
    bool looping = true;
    f32 duration = 0.0f;
};

// Reusable cost/search configuration. Weights are user weights applied before
// the bake's variance normalization; feature toggles set a group weight to zero.
struct MotionCostPreset {
    std::string name = "Balanced";
    f32 trajectory_weight = 1.0f;
    f32 pose_weight = 0.7f;
    f32 foot_weight = 1.2f;
    f32 velocity_weight = 1.0f;
    bool trajectory_enabled = true;
    bool pose_enabled = true;
    bool foot_enabled = true;
    bool velocity_enabled = true;

    f32 continuing_bias = anim::kMotionDefaultBias;
    f32 max_speed_error = anim::kMotionDefaultMaxSpeedError;
    f32 jump_threshold = anim::kMotionDefaultJump;
    f32 reselect_history = anim::kMotionDefaultReselect;
    f32 blend_time = anim::kMotionBlendTime;
    f32 min_play_rate = anim::kMotionDefaultMinPlayRate;
    f32 max_play_rate = anim::kMotionDefaultMaxPlayRate;
    u32 search_interval = 1;
    u32 required_tags = 0;
    u32 excluded_tags = 0;
    anim::MotionSearchBackend backend = anim::MotionSearchBackend::KdTree;
};

[[nodiscard]] std::vector<MotionCostPreset> default_motion_presets();
[[nodiscard]] std::string encode_motion_preset(const MotionCostPreset& preset);
[[nodiscard]] bool parse_motion_preset(std::string_view text, MotionCostPreset& preset,
                                       std::string* error = nullptr);
[[nodiscard]] bool save_motion_preset(const std::filesystem::path& path,
                                      const MotionCostPreset& preset, std::string* error = nullptr);
[[nodiscard]] bool load_motion_preset(const std::filesystem::path& path, MotionCostPreset& preset,
                                      std::string* error = nullptr);

// Loads a glTF/GLB and exposes its clips. Locomotion clips get a best-effort
// tag from their name and a mirror variant by default.
[[nodiscard]] bool load_motion_library_from_gltf(const std::filesystem::path& path,
                                                 anim::Skeleton& skeleton,
                                                 std::vector<anim::Clip>& clips,
                                                 std::vector<MotionClipRow>& rows,
                                                 std::string* error = nullptr);

// Demo library used by `--mm-demo` and headless bake. Starts from the character
// glTF and adds deterministic walk/run/strafe/turn variants so the database has
// more than two poses to select from.
[[nodiscard]] bool load_motion_demo_library(const std::filesystem::path& path,
                                            anim::Skeleton& skeleton,
                                            std::vector<anim::Clip>& clips,
                                            std::vector<MotionClipRow>& rows,
                                            std::string* error = nullptr);

struct MotionCandidateView {
    u32 pose = anim::kInvalidMotionPose;
    std::string clip_name;
    u16 clip = anim::kInvalidClip;
    u16 sample = 0;
    u32 tag_mask = 0;
    f32 cost = 0.0f;    // total cost including bias/addend
    f32 play_rate = 1.0f;
};

struct MotionDebugView {
    bool valid = false;
    u32 candidate_count = 0;
    u32 considered = 0;
    u32 filtered = 0;
    f32 pose_cost = 0.0f;
    f32 search_ms = 0.0f;
    u32 chosen_pose = anim::kInvalidMotionPose;
    u16 chosen_clip = anim::kInvalidClip;
    std::string chosen_clip_name;
    u16 chosen_sample = 0;
    bool continuing = false;
    f32 play_rate = 1.0f;
    Vec3 root_position{};
    f32 root_yaw = 0.0f;
    f32 speed = 0.0f;
    f32 blend_remaining = 0.0f;
    std::vector<anim::MotionTrajectoryPoint> predicted;
    std::vector<MotionCandidateView> top;
};

struct MotionPlaybackResult {
    std::vector<u64> frame_hashes;
    u64 final_hash = 0;
    u32 frames = 0;
};

// ---- Opt-in live-reload classification guard (default OFF) ----

// skeletonless sequences), Whale has no PoseSearch
// DDC or compression requests, so the skip + lazy satisfaction + terminal stamp
// latch below is the behavioural analogue; no DDC subsystem is faked. With the
// gate OFF, MotionEditorSession::load_database()/poll_live_reload() keep the v1
// path byte-identical and every counter stays zero.
enum class MotionReloadFailureReason : u8 {
    None = 0,
    UnsatisfiableSkeleton, // empty or foreign skeleton relative to the library
    MissingClip,           // no clip library can satisfy the database assets
    MalformedDatabase,     // .kmm image rejected by the loader
};

[[nodiscard]] inline const char*
motion_reload_failure_name(MotionReloadFailureReason reason) noexcept {
    switch (reason) {
    case MotionReloadFailureReason::UnsatisfiableSkeleton:
        return "unsatisfiable_skeleton";
    case MotionReloadFailureReason::MissingClip:
        return "missing_clip";
    case MotionReloadFailureReason::MalformedDatabase:
        return "malformed_database";
    case MotionReloadFailureReason::None:
    default:
        return "none";
    }
}

using MotionReloadObserver = void (*)(MotionReloadFailureReason reason);

struct MotionReloadGuardStats {
    u64 unsatisfiable_skips = 0; // unsatisfiable sources skipped before binding
    u64 terminal_failures = 0;   // one reported failure per impossible image
    u64 attempts_avoided = 0;    // poll ticks that reused a latched failure stamp
    u64 lazy_init_episodes = 0;  // expanded library bound from the first satisfiable source
};

namespace motion_reload_guard_detail {

inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
inline std::atomic<u64>& skipped_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& failures_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& avoided_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& lazy_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}

// The latch is main-thread state, like MotionEditorSession itself. It keeps the
// attempted stamp/path/skeleton so an impossible image is not retried every
// frame, while a newer stamp or a matching skeleton clears it.
struct LatchState {
    std::filesystem::path path;
    std::filesystem::file_time_type stamp{};
    u32 skeleton_hash = 0;
    MotionReloadFailureReason reason = MotionReloadFailureReason::None;
    bool active = false;
};
inline LatchState& latch() noexcept {
    static LatchState value;
    return value;
}
inline MotionReloadFailureReason& last_failure_reason() noexcept {
    static MotionReloadFailureReason value = MotionReloadFailureReason::None;
    return value;
}
inline MotionReloadObserver& observer() noexcept {
    static MotionReloadObserver value = nullptr;
    return value;
}

} // namespace motion_reload_guard_detail

inline void set_motion_reload_guard_enabled(bool enabled) noexcept {
    motion_reload_guard_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool motion_reload_guard_enabled() noexcept {
    return motion_reload_guard_detail::gate().load(std::memory_order_relaxed);
}

[[nodiscard]] inline MotionReloadGuardStats motion_reload_guard_stats() noexcept {
    return MotionReloadGuardStats{
        motion_reload_guard_detail::skipped_counter().load(std::memory_order_relaxed),
        motion_reload_guard_detail::failures_counter().load(std::memory_order_relaxed),
        motion_reload_guard_detail::avoided_counter().load(std::memory_order_relaxed),
        motion_reload_guard_detail::lazy_counter().load(std::memory_order_relaxed)};
}
[[nodiscard]] inline u64 motion_unsatisfiable_skips() noexcept {
    return motion_reload_guard_detail::skipped_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 motion_terminal_failures() noexcept {
    return motion_reload_guard_detail::failures_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 motion_attempts_avoided() noexcept {
    return motion_reload_guard_detail::avoided_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 motion_lazy_init_episodes() noexcept {
    return motion_reload_guard_detail::lazy_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline MotionReloadFailureReason motion_reload_last_failure_reason() noexcept {
    return motion_reload_guard_detail::last_failure_reason();
}
inline void set_motion_reload_observer(MotionReloadObserver value) noexcept {
    motion_reload_guard_detail::observer() = value;
}
[[nodiscard]] inline MotionReloadObserver motion_reload_observer() noexcept {
    return motion_reload_guard_detail::observer();
}
// Clears all counters, the failure latch, the last reason and the observer.
inline void reset_motion_reload_guard_stats() noexcept {
    motion_reload_guard_detail::skipped_counter().store(0, std::memory_order_relaxed);
    motion_reload_guard_detail::failures_counter().store(0, std::memory_order_relaxed);
    motion_reload_guard_detail::avoided_counter().store(0, std::memory_order_relaxed);
    motion_reload_guard_detail::lazy_counter().store(0, std::memory_order_relaxed);
    motion_reload_guard_detail::latch() = motion_reload_guard_detail::LatchState{};
    motion_reload_guard_detail::last_failure_reason() = MotionReloadFailureReason::None;
    motion_reload_guard_detail::observer() = nullptr;
}

class MotionEditorSession {
public:
    MotionEditorSession();
    ~MotionEditorSession();

    MotionEditorSession(const MotionEditorSession&) = delete;
    MotionEditorSession& operator=(const MotionEditorSession&) = delete;

    void clear();

    // Library and source rows.
    void set_library(anim::Skeleton skeleton, std::vector<anim::Clip> clips,
                     std::vector<MotionClipRow> rows);
    [[nodiscard]] const anim::Skeleton& skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] const std::vector<anim::Clip>& source_clips() const noexcept { return clips_; }
    [[nodiscard]] const std::vector<anim::Clip>& playback_clips() const noexcept {
        return playback_clips_;
    }
    [[nodiscard]] const std::vector<MotionClipRow>& rows() const noexcept { return rows_; }
    [[nodiscard]] std::vector<MotionClipRow>& rows() noexcept { return rows_; }
    [[nodiscard]] bool load_demo(const std::filesystem::path& gltf_path,
                                 std::string* error = nullptr);
    [[nodiscard]] bool load_gltf(const std::filesystem::path& gltf_path,
                                 std::string* error = nullptr);

    // Costs and bake.
    [[nodiscard]] MotionCostPreset& preset() noexcept { return preset_; }
    [[nodiscard]] const MotionCostPreset& preset() const noexcept { return preset_; }
    void set_preset(const MotionCostPreset& preset) noexcept;
    [[nodiscard]] const anim::MotionSchema& schema() const noexcept { return schema_; }
    [[nodiscard]] anim::MotionSchema schema_for_preset(const MotionCostPreset& preset) const;
    [[nodiscard]] bool bake(const anim::MotionBakeOptions& options = {},
                            std::string* error = nullptr);
    [[nodiscard]] bool save_bake(const std::filesystem::path& directory,
                                 const std::string& stem, std::string* error = nullptr);
    [[nodiscard]] bool dirty() const noexcept { return dirty_; }
    [[nodiscard]] double last_bake_ms() const noexcept { return bake_ms_; }
    [[nodiscard]] const anim::MotionBuildResult& build_result() const noexcept { return build_; }
    [[nodiscard]] const anim::MotionBuildManifest& manifest() const noexcept {
        return build_.manifest;
    }
    [[nodiscard]] const anim::MotionDatabase& database() const noexcept { return database_; }

    // Database load and live reload. Load keeps the preset, tuning, preview
    // pose time and selection when the new image is compatible.
    [[nodiscard]] bool load_database(const std::filesystem::path& path,
                                     std::string* error = nullptr);
    [[nodiscard]] bool reload_database(std::string* error = nullptr);
    [[nodiscard]] const std::filesystem::path& database_path() const noexcept {
        return database_path_;
    }
    void set_database_path(std::filesystem::path path) { database_path_ = std::move(path); }
    // Watches the last loaded/saved .kmm image. poll_live_reload() returns true
    // only when the timestamp moved and the reload succeeded; failures keep the
    // previous database and report through `error`.
    void set_live_reload(bool enabled) noexcept { live_reload_ = enabled; }
    [[nodiscard]] bool live_reload_enabled() const noexcept { return live_reload_; }
    [[nodiscard]] bool poll_live_reload(std::string* error = nullptr);

    // The opt-in live-reload classification guard API is at namespace scope
    // below; it is default OFF and never changes this session's v1 behavior.

    // Retained search-history depth; useful to verify a recovered reload resets it.
    [[nodiscard]] usize motion_history_size() const noexcept { return history_.size(); }

    // Presets.
    [[nodiscard]] bool save_preset(const std::filesystem::path& path,
                                   std::string* error = nullptr) const;
    [[nodiscard]] bool load_preset(const std::filesystem::path& path,
                                   std::string* error = nullptr);

    // Preview. `prepare_preview` binds the Player to the current playback clip
    // library; it is called automatically after a bake or a compatible load.
    [[nodiscard]] bool prepare_preview(std::string* error = nullptr);
    void reset_preview();
    [[nodiscard]] bool preview_ready() const noexcept { return preview_ready_; }
    void set_intent(const anim::MotionIntent& intent) noexcept { intent_ = intent; }
    [[nodiscard]] const anim::MotionIntent& intent() const noexcept { return intent_; }
    void set_intent_velocity(Vec3 velocity) noexcept { intent_.desired_velocity = velocity; }
    void set_intent_yaw_rate(f32 rate) noexcept { intent_.desired_yaw_rate = rate; }
    void set_paused(bool paused) noexcept { paused_ = paused; }
    [[nodiscard]] bool paused() const noexcept { return paused_; }
    void set_trajectory_scale(f32 scale) noexcept;
    [[nodiscard]] f32 trajectory_scale() const noexcept { return trajectory_scale_; }
    void set_step_dt(f32 dt) noexcept { step_dt_ = dt > 0.0f ? dt : 1.0f / 60.0f; }
    [[nodiscard]] f32 step_dt() const noexcept { return step_dt_; }
    // Number of ranked candidates kept for the overlay. Clamped to [1, 64].
    void set_top_candidates(u32 count) noexcept;
    [[nodiscard]] u32 top_candidates() const noexcept { return static_cast<u32>(top_count_); }
    void step();
    void advance(f32 dt); // no-op while paused; use step() for one fixed tick
    // Jumps the preview player to a clip time without searching. Used by the
    // scrub slider; the next advance searches from that pose. The clip index is
    // into playback_clips().
    [[nodiscard]] bool scrub(u16 clip, f32 time);
    // Camera/orbit state for the panel preview is presentation-only; it lives in
    // the session so headless tests can verify projection and control math.
    struct MotionPreviewCamera {
        f32 yaw = 0.65f;
        f32 pitch = 0.32f;
        f32 distance = 4.2f;
        Vec3 target{0.0f, 1.0f, 0.0f};
    };
    void orbit_preview(f32 delta_yaw, f32 delta_pitch) noexcept;
    void zoom_preview(f32 delta) noexcept;
    void pan_preview(f32 right, f32 up) noexcept;
    void reset_preview_camera() noexcept;
    [[nodiscard]] const MotionPreviewCamera& preview_camera() const noexcept {
        return preview_camera_;
    }
    // Projects a world point into the preview canvas [0,1] x [0,1] (y down).
    // Returns false for points behind the camera.
    [[nodiscard]] bool project_preview(const Vec3& world, f32 aspect, Vec2& out) const;
    [[nodiscard]] f32 preview_time() const noexcept { return clock_; }
    [[nodiscard]] const MotionDebugView& debug() const noexcept { return debug_; }
    [[nodiscard]] u64 state_hash() const;

    // Deterministic scripted playback used by the headless CLI and tests.
    [[nodiscard]] MotionPlaybackResult run_playback(
        u32 steps, const std::function<anim::MotionIntent(u32)>& script);

    [[nodiscard]] anim::Player& player() noexcept { return player_; }

private:
    void rebuild_schema_from_preset();
    // `satisfiable` is the gated asset mask: skipped assets do not take part in
    // library selection or the preview's start clip. nullptr is the v1 path.
    [[nodiscard]] bool refresh_preview_binding(
        std::string* error, const std::vector<bool>* satisfiable = nullptr);
    void capture_debug(const anim::MotionQuery& query, bool continuing, f32 pose_cost);
    void refresh_prediction();

    anim::Skeleton skeleton_;
    std::vector<anim::Clip> clips_;
    std::vector<MotionClipRow> rows_;
    std::vector<anim::Clip> playback_clips_;
    anim::MotionSchema schema_;
    anim::MotionDatabase database_;
    anim::MotionBuildResult build_;
    MotionCostPreset preset_;
    bool dirty_ = true;
    double bake_ms_ = 0.0;
    bool live_reload_ = false;
    std::filesystem::file_time_type database_write_time_{};
    std::filesystem::path database_path_;

    anim::Player player_;
    bool preview_ready_ = false;
    bool paused_ = true;
    f32 step_dt_ = 1.0f / 60.0f;
    f32 trajectory_scale_ = 1.0f;
    anim::MotionIntent intent_{};
    anim::MotionSearchResult selection_{};
    std::vector<anim::MotionHistoryEntry> history_;
    anim::Pose previous_pose_;
    bool have_previous_pose_ = false;
    anim::MotionQuery query_;
    anim::MotionSearchOptions options_{};
    std::vector<anim::MotionSearchResult> candidates_;
    anim::MotionSearchStats stats_{};
    f32 clock_ = 0.0f;
    u32 throttle_ = 0;
    u32 top_count_ = 8;
    f32 preview_yaw_ = 0.0f;
    Vec3 preview_root_{};
    MotionPreviewCamera preview_camera_{};
    MotionDebugView debug_;
};

} // namespace whale::editor

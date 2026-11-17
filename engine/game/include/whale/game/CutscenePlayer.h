#pragma once

#include "whale/asset/Cutscene.h"
#include "whale/core/Config.h"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>

namespace whale::game {

// Playback state of a cutscene. `Finished` is sticky until start() or stop() so
// a caller can show a "press any key" prompt without the sequence looping.
enum class CutsceneState : u8 {
    Idle,
    Playing,
    Paused,
    Finished,
};

// Temporal-sample tick budget, from, commit
// bb97f9b792b78f72b6207518dbaf7ed3b3fd9536, MoviePipeline.cpp:1506-1521,

// shutter angle." Whale-style re-derivation, pure f64 math, no engine coupling.
struct CutsceneTickBudget {
    f64 ticks_open = 0.0;
    f64 ticks_per_sample = 0.0;
};

// Pure helper: no player state, no side effects. `ticks_per_frame` is the tick
// count of one output frame, `temporal_samples` the sample count per output
// frame, and `shutter_angle` a 0..1 fraction of a full 360-degree shutter.
[[nodiscard]] CutsceneTickBudget cutscene_tick_budget(f64 ticks_per_frame,
                                                      u32 temporal_samples,
                                                      f64 shutter_angle);

struct CutscenePlayOptions {
    // Ramp applied to the drawn frame. 0 disables the ramp, which is what the
    // tests use to get exact alphas.
    f64 fade_in_seconds = 0.5;
    f64 fade_out_seconds = 0.5;
    // A skippable sequence ends on request_skip(); a non-skippable one ignores
    // it (a publisher logo is skippable, a legal notice is not).
    bool skippable = true;
    // When true the last frame stays on screen after the clock runs out
    // (`Finished` with alpha 1) instead of clearing.
    bool hold_last_frame = false;

    // the v1 clock path in update() stays byte-identical. The three fields
    // below are the inputs to cutscene_tick_budget(); they are inert while the
    // flag is off.
    bool use_tick_budget = false;
    f64 ticks_per_output_frame = 0.0;
    u32 temporal_sample_count = 1;
    f64 shutter_angle = 1.0;
};

// Drives one cutscene against a wall clock the caller owns, so it is fully
// testable without a window, a device or an audio thread. The renderer asks for
// the current frame's RGBA image; this class decodes each frame once and caches
// it until the frame index changes.
class CutscenePlayer {
public:
    CutscenePlayer() = default;

    [[nodiscard]] bool open(const std::filesystem::path& path, std::string* error = nullptr);
    [[nodiscard]] bool open_memory(std::span<const u8> bytes, std::string* error = nullptr);
    void close();

    [[nodiscard]] bool is_open() const { return cutscene_.valid(); }
    [[nodiscard]] const asset::Cutscene& cutscene() const { return cutscene_; }

    void set_options(const CutscenePlayOptions& options) { options_ = options; }
    [[nodiscard]] const CutscenePlayOptions& options() const { return options_; }

    // Restarts from the first frame and enters Playing.
    void start();
    void pause(bool paused);
    void stop();

    // Advances the clock. Returns true on the update that ends the sequence
    // (duration reached or a skip was honoured), and false on every other call,
    // so a caller runs its "cutscene finished" path exactly once.
    bool update(f64 delta_seconds);

    // Honours CutscenePlayOptions::skippable. Applied on the next update() so a
    // caller never observes a half-advanced sequence.
    void request_skip();
    [[nodiscard]] bool skip_requested() const { return skip_requested_; }

    [[nodiscard]] CutsceneState state() const { return state_; }
    // Playing or Paused: the caller should be drawing the frame and not ticking
    // gameplay.
    [[nodiscard]] bool active() const {
        return state_ == CutsceneState::Playing || state_ == CutsceneState::Paused;
    }

    [[nodiscard]] f64 time() const { return time_; }
    [[nodiscard]] u32 frame() const { return frame_; }
    // 0..1 multiplier for the drawn frame.
    [[nodiscard]] f32 alpha() const;
    // True once per frame-index change; the renderer uses it to re-upload.
    bool consume_frame_change();
    // RGBA8 of the current frame, decoded once per frame index. Null while the
    // sequence is idle or the frame failed to decode.
    [[nodiscard]] const asset::Image* image(std::string* error = nullptr);
    // Raw WAV bytes of the authored track (empty when there is none).
    [[nodiscard]] std::span<const u8> audio() const { return cutscene_.audio_track(); }
    // Last budget computed by update() when CutscenePlayOptions::use_tick_budget
    // is on. Zero-initialised and untouched while the opt-in is off.
    [[nodiscard]] const CutsceneTickBudget& tick_budget() const { return tick_budget_; }

private:
    void refresh_frame();

    asset::Cutscene cutscene_;
    CutscenePlayOptions options_;
    CutsceneTickBudget tick_budget_{};
    CutsceneState state_ = CutsceneState::Idle;
    f64 time_ = 0.0;
    u32 frame_ = 0;
    bool skip_requested_ = false;
    bool frame_changed_ = false;

    asset::Image image_;
    u32 image_frame_ = 0;
    bool image_failed_ = false;
    std::string image_error_;
};

} // namespace whale::game

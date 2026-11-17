#include "whale/game/CutscenePlayer.h"

#include "whale/core/Log.h"

#include <algorithm>

namespace whale::game {

CutsceneTickBudget cutscene_tick_budget(f64 ticks_per_frame, u32 temporal_samples, f64 shutter_angle) {


    //   ticks_while_shutter_open = ticks_per_output_frame * shutter_angle_percentage
    //   MinWholeTicks            = temporal_sample_count > 1 ? temporal_sample_count : 0
    //   min_ticks_open           = max(ticks_per_output_frame / 360.0, MinWholeTicks)
    //   if ticks_open < min_ticks_open: ticks_open = min(min_ticks_open, ticks_per_output_frame)
    //   ticks_per_sample         = ticks_open / temporal_sample_count
    // Keeping the explicit conditional (rather than a bare std::clamp) also
    // handles the degenerate min_ticks_open > ticks_per_frame case without
    // inverting a clamp's bounds.
    const f64 min_whole_ticks = temporal_samples > 1 ? static_cast<f64>(temporal_samples) : 0.0;
    const f64 min_ticks_open = std::max(ticks_per_frame / 360.0, min_whole_ticks);

    f64 ticks_open = ticks_per_frame * shutter_angle;
    if (ticks_open < min_ticks_open) {
        ticks_open = std::min(min_ticks_open, ticks_per_frame);
    }
    // Every caller supplies temporal_samples >= 1; guard 0 so the division can
    // never yield a non-finite value. This path is inert while the opt-in is off.
    const f64 divisor = temporal_samples > 0 ? static_cast<f64>(temporal_samples) : 1.0;
    const f64 ticks_per_sample = ticks_open / divisor;
    return CutsceneTickBudget{ticks_open, ticks_per_sample};
}

bool CutscenePlayer::open(const std::filesystem::path& path, std::string* error) {
    asset::Cutscene loaded;
    if (!asset::Cutscene::load_file(path, loaded, error)) {
        return false;
    }
    cutscene_ = std::move(loaded);
    state_ = CutsceneState::Idle;
    time_ = 0.0;
    frame_ = 0;
    skip_requested_ = false;
    frame_changed_ = true;
    image_.pixels.clear();
    image_frame_ = 0;
    image_failed_ = false;
    image_error_.clear();
    WHALE_LOG_INFO("game.cutscene", "'{}': {} frames, {}x{}, {:.2f} fps, {:.2f} s{}", path.string(),
                 cutscene_.frame_count(), cutscene_.width(), cutscene_.height(),
                 static_cast<double>(cutscene_.fps()), cutscene_.duration(),
                 cutscene_.audio_track().empty() ? "" : ", with audio");
    return true;
}

bool CutscenePlayer::open_memory(std::span<const u8> bytes, std::string* error) {
    asset::Cutscene loaded;
    if (!asset::Cutscene::load(bytes, loaded, error)) {
        return false;
    }
    cutscene_ = std::move(loaded);
    state_ = CutsceneState::Idle;
    time_ = 0.0;
    frame_ = 0;
    skip_requested_ = false;
    frame_changed_ = true;
    image_.pixels.clear();
    image_frame_ = 0;
    image_failed_ = false;
    image_error_.clear();
    return true;
}

void CutscenePlayer::close() {
    cutscene_ = asset::Cutscene{};
    state_ = CutsceneState::Idle;
    time_ = 0.0;
    frame_ = 0;
    skip_requested_ = false;
    frame_changed_ = false;
    image_ = asset::Image{};
    image_frame_ = 0;
    image_failed_ = false;
    image_error_.clear();
}

void CutscenePlayer::start() {
    if (!cutscene_.valid()) {
        return;
    }
    state_ = CutsceneState::Playing;
    time_ = 0.0;
    frame_ = 0;
    skip_requested_ = false;
    frame_changed_ = true;
    image_frame_ = 0;
    image_failed_ = false;
    image_error_.clear();
}

void CutscenePlayer::pause(bool paused) {
    if (state_ == CutsceneState::Playing && paused) {
        state_ = CutsceneState::Paused;
    } else if (state_ == CutsceneState::Paused && !paused) {
        state_ = CutsceneState::Playing;
    }
}

void CutscenePlayer::stop() {
    state_ = CutsceneState::Idle;
    time_ = 0.0;
    frame_ = 0;
    skip_requested_ = false;
}

void CutscenePlayer::request_skip() {
    if (options_.skippable && active()) {
        skip_requested_ = true;
    }
}

bool CutscenePlayer::update(f64 delta_seconds) {
    if (options_.use_tick_budget) {
        tick_budget_ = cutscene_tick_budget(options_.ticks_per_output_frame,
                                            options_.temporal_sample_count,
                                            options_.shutter_angle);
    }
    if (state_ != CutsceneState::Playing) {
        return false;
    }
    if (skip_requested_) {
        skip_requested_ = false;
        state_ = CutsceneState::Finished;
        frame_ = cutscene_.frame_count() > 0 ? cutscene_.frame_count() - 1 : 0;
        // A skip ends the sequence immediately; the frame index does not move
        // forward once, so a renderer that uploads on consume_frame_change()
        // shows the last frame before the fade completes.
        refresh_frame();
        return true;
    }

    // A negative or non-finite delta (a paused debugger, a clock jump) must not
    // rewind the sequence.
    if (delta_seconds > 0.0) {
        time_ += delta_seconds;
    }
    const f64 duration = cutscene_.duration();
    const bool ended = time_ >= duration;
    if (ended) {
        time_ = duration;
    }
    const u32 previous = frame_;
    frame_ = cutscene_.frame_at(time_);
    if (frame_ != previous) {
        refresh_frame();
    }
    if (ended) {
        state_ = CutsceneState::Finished;
        return true;
    }
    return false;
}

f32 CutscenePlayer::alpha() const {
    switch (state_) {
    case CutsceneState::Idle:
        return 0.0f;
    case CutsceneState::Paused:
    case CutsceneState::Playing:
        break;
    case CutsceneState::Finished:
        // Holding the last frame keeps it fully opaque; otherwise the caller
        // stops drawing, so the value is irrelevant and 0 is the honest answer.
        return options_.hold_last_frame ? 1.0f : 0.0f;
    }

    f32 value = 1.0f;
    if (options_.fade_in_seconds > 0.0 && time_ < options_.fade_in_seconds) {
        value = std::min(value, static_cast<f32>(time_ / options_.fade_in_seconds));
    }
    const f64 duration = cutscene_.duration();
    if (options_.fade_out_seconds > 0.0 && duration > 0.0) {
        const f64 remaining = duration - time_;
        if (remaining < options_.fade_out_seconds) {
            value = std::min(value, static_cast<f32>(std::max(remaining, 0.0) / options_.fade_out_seconds));
        }
    }
    return std::clamp(value, 0.0f, 1.0f);
}

bool CutscenePlayer::consume_frame_change() {
    const bool changed = frame_changed_;
    frame_changed_ = false;
    return changed;
}

void CutscenePlayer::refresh_frame() {
    frame_changed_ = true;
    image_failed_ = false;
    image_error_.clear();
    image_.pixels.clear();
    image_frame_ = frame_;
}

const asset::Image* CutscenePlayer::image(std::string* error) {
    if (!cutscene_.valid() || state_ == CutsceneState::Idle) {
        return nullptr;
    }
    if (image_.valid() && image_frame_ == frame_) {
        return &image_;
    }
    if (image_failed_ && image_frame_ == frame_) {
        if (error != nullptr) {
            *error = image_error_;
        }
        return nullptr;
    }
    if (!cutscene_.decode_frame(frame_, image_, &image_error_)) {
        image_failed_ = true;
        image_frame_ = frame_;
        WHALE_LOG_WARN("game.cutscene", "frame {} failed to decode: {}", frame_, image_error_);
        if (error != nullptr) {
            *error = image_error_;
        }
        return nullptr;
    }
    image_frame_ = frame_;
    image_failed_ = false;
    return &image_;
}

} // namespace whale::game

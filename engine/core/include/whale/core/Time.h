#pragma once

#include <chrono>

#include "whale/core/Config.h"

namespace whale {

// Monotonic wall-clock measurement. Never goes backwards.
class Clock {
public:
    Clock() { reset(); }

    void reset() { start_ = std::chrono::steady_clock::now(); }

    [[nodiscard]] f64 elapsed_seconds() const {
        const auto now = std::chrono::steady_clock::now();
        return std::chrono::duration<f64>(now - start_).count();
    }

    [[nodiscard]] f64 elapsed_milliseconds() const { return elapsed_seconds() * 1000.0; }

private:
    std::chrono::steady_clock::time_point start_{};
};

// Per-frame delta time with a smoothed value for display and a raw value for simulation.
class FrameTimer {
public:
    void tick() {
        const f64 now = clock_.elapsed_seconds();
        raw_delta_seconds_ = now - last_time_seconds_;
        last_time_seconds_ = now;
        total_seconds_ = now;

        // Exponential smoothing; keeps the HUD readable without hiding spikes in raw_delta.
        constexpr f64 kSmoothing = 0.1;
        smoothed_delta_seconds_ =
            (smoothed_delta_seconds_ <= 0.0)
                ? raw_delta_seconds_
                : smoothed_delta_seconds_ + (raw_delta_seconds_ - smoothed_delta_seconds_) * kSmoothing;

        ++frame_index_;
    }

    [[nodiscard]] f64 raw_delta_seconds() const { return raw_delta_seconds_; }
    [[nodiscard]] f64 smoothed_delta_seconds() const { return smoothed_delta_seconds_; }
    [[nodiscard]] f64 total_seconds() const { return total_seconds_; }
    [[nodiscard]] u64 frame_index() const { return frame_index_; }

    [[nodiscard]] f64 raw_fps() const {
        return raw_delta_seconds_ > 0.0 ? 1.0 / raw_delta_seconds_ : 0.0;
    }

private:
    Clock clock_{};
    f64 last_time_seconds_ = 0.0;
    f64 raw_delta_seconds_ = 0.0;
    f64 smoothed_delta_seconds_ = 0.0;
    f64 total_seconds_ = 0.0;
    u64 frame_index_ = 0;
};

} // namespace whale

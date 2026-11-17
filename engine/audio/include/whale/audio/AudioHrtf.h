#pragma once

#include "whale/core/Config.h"

#include <array>

namespace whale {

// HRTF-lite: a compact binaural renderer for a mono source. It is deliberately
// not a measured HRIR set. The model combines:
//
//   * interaural time difference (ITD) from the Woodworth approximation,
//   * interaural level difference and a contralateral head-shadow low-pass,
//   * a pinna peak/notch cue driven by elevation.
//
// The left/right outputs are normalized so a centred source is -3 dB per ear,
// matching the equal-power panner. Call prepare() once on the main thread and
// set_direction() at block granularity on the audio thread.
inline constexpr u32 kAudioHrtfMaxDelayFrames = 64;
inline constexpr f32 kAudioHrtfMaxItdSeconds = 0.00065f;

class AudioHrtfLite {
public:
    AudioHrtfLite() = default;
    ~AudioHrtfLite() = default;

    void prepare(u32 sample_rate) noexcept;
    void reset() noexcept;

    // azimuth is radians, positive to the listener's right. elevation is
    // radians, positive up. Values are clamped and sanitized.
    void set_direction(f32 azimuth, f32 elevation) noexcept;

    // Audio thread: mono in, interleaved stereo out.
    void process(const f32* input, f32* interleaved, u32 frames) noexcept;
    void process_sample(f32 input, f32& left, f32& right) noexcept;

    [[nodiscard]] f32 azimuth() const noexcept { return azimuth_; }
    [[nodiscard]] f32 elevation() const noexcept { return elevation_; }
    [[nodiscard]] f32 left_itd_frames() const noexcept { return delay_left_; }
    [[nodiscard]] f32 right_itd_frames() const noexcept { return delay_right_; }
    [[nodiscard]] f32 left_shadow_gain() const noexcept { return gain_left_; }
    [[nodiscard]] f32 right_shadow_gain() const noexcept { return gain_right_; }

    // Exposed only so the coefficient helpers in AudioHrtf.cpp can operate on
    // it without making this a nested implementation detail.
    struct Biquad {
        f32 b0 = 1.0f;
        f32 b1 = 0.0f;
        f32 b2 = 0.0f;
        f32 a1 = 0.0f;
        f32 a2 = 0.0f;
        f32 z1 = 0.0f;
        f32 z2 = 0.0f;
    };

private:
    void update_coefficients() noexcept;
    [[nodiscard]] f32 read_delay(f32 delay_frames) const noexcept;

    u32 sample_rate_ = 48000;
    f32 azimuth_ = 0.0f;
    f32 elevation_ = 0.0f;
    f32 delay_left_ = 0.0f;
    f32 delay_right_ = 0.0f;
    f32 gain_left_ = 0.70710678f;
    f32 gain_right_ = 0.70710678f;
    f32 lpf_coeff_left_ = 1.0f;
    f32 lpf_coeff_right_ = 1.0f;
    f32 lpf_left_ = 0.0f;
    f32 lpf_right_ = 0.0f;
    Biquad pinna_left_{};
    Biquad pinna_right_{};
    std::array<f32, kAudioHrtfMaxDelayFrames> delay_line_{};
    u32 write_ = 0;
};

} // namespace whale

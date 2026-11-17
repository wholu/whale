#include "whale/audio/AudioHrtf.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kTwoPi = 2.0f * kPi;
constexpr f32 kCenterGain = 0.70710678f;

[[nodiscard]] f32 sanitize(f32 sample) noexcept {
    if (!std::isfinite(sample)) {
        return 0.0f;
    }
    return std::fabs(sample) < 1.0e-20f ? 0.0f : sample;
}

[[nodiscard]] f32 clamp_finite(f32 value, f32 low, f32 high) noexcept {
    if (!std::isfinite(value)) {
        return value < 0.0f ? low : high;
    }
    return std::clamp(value, low, high);
}

void set_peaking(AudioHrtfLite::Biquad& filter, f32 frequency, f32 gain_db, f32 q,
                 f32 sample_rate) noexcept {
    const f32 rate = sample_rate < 8000.0f ? 8000.0f : sample_rate;
    const f32 clamped_frequency = clamp_finite(frequency, 20.0f, rate * 0.49f);
    const f32 a = std::pow(10.0f, clamp_finite(gain_db, -12.0f, 12.0f) / 40.0f);
    const f32 omega = kTwoPi * clamped_frequency / rate;
    const f32 sin_v = std::sin(omega);
    const f32 cos_v = std::cos(omega);
    const f32 alpha = sin_v / (2.0f * clamp_finite(q, 0.1f, 8.0f));
    const f32 a0 = 1.0f + alpha / a;

    filter.b0 = (1.0f + alpha * a) / a0;
    filter.b1 = (-2.0f * cos_v) / a0;
    filter.b2 = (1.0f - alpha * a) / a0;
    filter.a1 = (-2.0f * cos_v) / a0;
    filter.a2 = (1.0f - alpha / a) / a0;
}

[[nodiscard]] f32 process_biquad(AudioHrtfLite::Biquad& filter, f32 input) noexcept {
    const f32 output = filter.b0 * input + filter.z1;
    filter.z1 = filter.b1 * input - filter.a1 * output + filter.z2;
    filter.z2 = filter.b2 * input - filter.a2 * output;
    if (!std::isfinite(filter.z1) || !std::isfinite(filter.z2)) {
        filter.z1 = 0.0f;
        filter.z2 = 0.0f;
        return 0.0f;
    }
    filter.z1 = sanitize(filter.z1);
    filter.z2 = sanitize(filter.z2);
    return sanitize(output);
}

} // namespace

void AudioHrtfLite::prepare(u32 sample_rate) noexcept {
    sample_rate_ = sample_rate < 8000u ? 8000u : sample_rate;
    update_coefficients();
    reset();
}

void AudioHrtfLite::reset() noexcept {
    delay_line_.fill(0.0f);
    write_ = 0;
    lpf_left_ = 0.0f;
    lpf_right_ = 0.0f;
    pinna_left_.z1 = 0.0f;
    pinna_left_.z2 = 0.0f;
    pinna_right_.z1 = 0.0f;
    pinna_right_.z2 = 0.0f;
}

void AudioHrtfLite::set_direction(f32 azimuth, f32 elevation) noexcept {
    azimuth_ = clamp_finite(azimuth, -kPi, kPi);
    elevation_ = clamp_finite(elevation, -kPi * 0.5f, kPi * 0.5f);

    const f32 side = std::sin(azimuth_);
    const f32 rate = static_cast<f32>(sample_rate_);
    const f32 itd_frames = kAudioHrtfMaxItdSeconds * side * rate;
    constexpr f32 kMaxDelay = static_cast<f32>(kAudioHrtfMaxDelayFrames - 2u);
    delay_left_ = std::clamp(itd_frames, 0.0f, kMaxDelay);
    delay_right_ = std::clamp(-itd_frames, 0.0f, kMaxDelay);

    const f32 shadow_left = std::clamp(side, 0.0f, 1.0f);
    const f32 shadow_right = std::clamp(-side, 0.0f, 1.0f);
    gain_left_ = kCenterGain * (1.0f - 0.55f * shadow_left);
    gain_right_ = kCenterGain * (1.0f - 0.55f * shadow_right);

    const f32 cutoff_left = 20000.0f * std::pow(0.08f, shadow_left);
    const f32 cutoff_right = 20000.0f * std::pow(0.08f, shadow_right);
    lpf_coeff_left_ = std::clamp(1.0f - std::exp(-kTwoPi * cutoff_left / rate), 0.0f, 1.0f);
    lpf_coeff_right_ = std::clamp(1.0f - std::exp(-kTwoPi * cutoff_right / rate), 0.0f, 1.0f);

    update_coefficients();
}

void AudioHrtfLite::update_coefficients() noexcept {
    const f32 elevation_normalized =
        elevation_ / (kPi * 0.5f);
    const f32 pinna_gain_db = elevation_normalized * 6.0f;
    const f32 pinna_hz = 6500.0f + 1500.0f * elevation_normalized;
    set_peaking(pinna_left_, pinna_hz, pinna_gain_db, 1.2f, static_cast<f32>(sample_rate_));
    set_peaking(pinna_right_, pinna_hz, pinna_gain_db, 1.2f, static_cast<f32>(sample_rate_));
}

f32 AudioHrtfLite::read_delay(f32 delay_frames) const noexcept {
    constexpr f32 kMaxDelay = static_cast<f32>(kAudioHrtfMaxDelayFrames);
    f32 position = static_cast<f32>(write_) - delay_frames;
    while (position < 0.0f) {
        position += kMaxDelay;
    }
    while (position >= kMaxDelay) {
        position -= kMaxDelay;
    }
    const u32 first = static_cast<u32>(position);
    const u32 second = (first + 1u) % kAudioHrtfMaxDelayFrames;
    const f32 fraction = position - static_cast<f32>(first);
    return delay_line_[first] + (delay_line_[second] - delay_line_[first]) * fraction;
}

void AudioHrtfLite::process_sample(f32 input, f32& left, f32& right) noexcept {
    const f32 sample = sanitize(input);
    delay_line_[write_] = sample;

    f32 left_sample = read_delay(delay_left_);
    f32 right_sample = read_delay(delay_right_);

    lpf_left_ += lpf_coeff_left_ * (left_sample - lpf_left_);
    lpf_right_ += lpf_coeff_right_ * (right_sample - lpf_right_);
    left_sample = process_biquad(pinna_left_, sanitize(lpf_left_));
    right_sample = process_biquad(pinna_right_, sanitize(lpf_right_));

    left = sanitize(left_sample * gain_left_);
    right = sanitize(right_sample * gain_right_);
    write_ = (write_ + 1u) % kAudioHrtfMaxDelayFrames;
}

void AudioHrtfLite::process(const f32* input, f32* interleaved, u32 frames) noexcept {
    if (input == nullptr || interleaved == nullptr) {
        return;
    }
    for (u32 frame = 0; frame < frames; ++frame) {
        process_sample(input[frame], interleaved[static_cast<usize>(frame) * 2u],
                       interleaved[static_cast<usize>(frame) * 2u + 1u]);
    }
}

} // namespace whale

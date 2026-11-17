#include "whale/audio/AudioHrtfIr.h"

#include <algorithm>
#include <cmath>

namespace whale {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;

void set_impulse(f32* ir, u32 delay, f32 gain) {
    if (delay < AudioHrtfIr::kIrFrames) {
        ir[delay] += gain;
    }
}

} // namespace

void AudioHrtfIr::prepare(u32 sample_rate) noexcept {
    sample_rate_ = sample_rate == 0u ? 48000u : sample_rate;
    ir_.assign(kIrFrames, 0.0f);
}

void AudioHrtfIr::set_direction(AudioConvolutionStereo& convolver, f32 azimuth_rad,
                                f32 elevation_rad) noexcept {
    if (!std::isfinite(azimuth_rad) || !std::isfinite(elevation_rad)) {
        azimuth_rad = 0.0f;
        elevation_rad = 0.0f;
    }
    azimuth_rad = std::clamp(azimuth_rad, -kPi, kPi);
    elevation_rad = std::clamp(elevation_rad, -0.5f * kPi, 0.5f * kPi);

    const f32 sin_a = std::sin(azimuth_rad);
    const f32 itd_frames = kMaxItdSeconds * sample_rate_ * sin_a;
    const u32 delay = static_cast<u32>(std::fabs(itd_frames));
    const f32 left_gain = 1.0f - 0.35f * std::max(0.0f, sin_a);
    const f32 right_gain = 1.0f - 0.35f * std::max(0.0f, -sin_a);
    const f32 reflection = 0.18f * std::fabs(std::sin(elevation_rad));

    auto install = [&](AudioConvolutionStereo::Slot slot, u32 target_delay, f32 gain) {
        std::fill(ir_.begin(), ir_.end(), 0.0f);
        set_impulse(ir_.data(), target_delay, gain);
        set_impulse(ir_.data(), target_delay + 9u, -gain * reflection);
        (void)convolver.set_response(slot, ir_.data(), kIrFrames);
    };

    if (std::fabs(sin_a) < 0.02f) {
        install(AudioConvolutionStereo::Slot::LL, 0u, 0.70710678f);
        install(AudioConvolutionStereo::Slot::RR, 0u, 0.70710678f);
        convolver.set_response(AudioConvolutionStereo::Slot::LR, nullptr, 0u);
        convolver.set_response(AudioConvolutionStereo::Slot::RL, nullptr, 0u);
    } else if (sin_a > 0.0f) {
        // Source to the right: right output leads, left output is delayed.
        convolver.set_response(AudioConvolutionStereo::Slot::LL, nullptr, 0u);
        install(AudioConvolutionStereo::Slot::LR, delay, left_gain);
        install(AudioConvolutionStereo::Slot::RR, 0u, right_gain);
        convolver.set_response(AudioConvolutionStereo::Slot::RL, nullptr, 0u);
    } else {
        convolver.set_response(AudioConvolutionStereo::Slot::LL, 0u, left_gain);
        convolver.set_response(AudioConvolutionStereo::Slot::LR, nullptr, 0u);
        convolver.set_response(AudioConvolutionStereo::Slot::RR, nullptr, 0u);
        install(AudioConvolutionStereo::Slot::RL, delay, right_gain);
    }
}

} // namespace whale

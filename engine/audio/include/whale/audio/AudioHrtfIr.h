#pragma once

#include "whale/audio/AudioConvolutionStereo.h"

#include <vector>

namespace whale {

// Synthesized 2x2 HRIR for a direction and installs it into a stereo convolver.
// This is a *model*, not a measured dataset: a Woodworth-style interaural time
// difference, an interaural level difference and a small elevation-dependent
// early reflection. It gives the convolution path direction-dependent cues that
// the delay-based `AudioHrtfLite` approximates directly.
class AudioHrtfIr {
public:
    static constexpr u32 kIrFrames = 256; // ~5 ms at 48 kHz, direct convolution
    static constexpr f32 kMaxItdSeconds = 0.00065f;

    void prepare(u32 sample_rate) noexcept;

    // Main thread only: rewrites all four matrix slots of `convolver`. A null
    // slot renders silence for that cross-path.
    void set_direction(AudioConvolutionStereo& convolver, f32 azimuth_rad, f32 elevation_rad) noexcept;

    [[nodiscard]] u32 sample_rate() const noexcept { return sample_rate_; }

private:
    u32 sample_rate_ = 48000;
    std::vector<f32> ir_;
};

} // namespace whale

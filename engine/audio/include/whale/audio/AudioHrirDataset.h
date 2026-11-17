#pragma once

#include "whale/audio/AudioConvolutionStereo.h"

#include <span>
#include <string>
#include <vector>

namespace whale {

// One measured-HRIR direction in a dataset. The four paths are mono WAVs for
// the 2x2 convolution matrix (LL/LR/RL/RR).
struct HrirDirection {
    f32 azimuth_rad = 0.0f;
    f32 elevation_rad = 0.0f;
    std::string ll;
    std::string lr;
    std::string rl;
    std::string rr;
};

// Ingests a modeled-HRIR dataset and installs the nearest direction into a
// stereo convolver. Directions are compared by wrapped azimuth and clamped
// elevation, with ties resolved by dataset order (deterministic).
//
// only the buffer-lifetime mechanics
// are here and wired into the direction switch.
// MEASURED HRIR coefficients remain UNCLOSABLE: there is no local licensed
// measured dataset, so the shipped asset is modeled and the manifest loader's

class AudioHrirDataset {
public:
    bool load(std::span<const HrirDirection> entries);
    [[nodiscard]] bool set_nearest(AudioConvolutionStereo& convolver, f32 azimuth_rad,
                                   f32 elevation_rad) const;
    [[nodiscard]] usize size() const noexcept { return entries_.size(); }
    void clear() noexcept { entries_.clear(); }

    // Opt-in v2 poison guard
    // reference). Default false: the four set_response_file() calls below use
    // the original path, byte-for-byte identical to existing PCM/HRTF-lite
    // behaviour and with no extra storage. When true, the four replaced IR rows
    // are recycled through AudioBufferLifetimeGuard so a stale cached pointer
    // reads the quiet-NaN poison instead of plausible recycled audio.
    void set_poison_recycled_rows(bool enabled) noexcept { poison_recycled_rows_ = enabled; }
    [[nodiscard]] bool poison_recycled_rows() const noexcept { return poison_recycled_rows_; }

private:
    std::vector<HrirDirection> entries_;
    bool poison_recycled_rows_ = false;
};

} // namespace whale

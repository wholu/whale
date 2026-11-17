#include "whale/audio/AudioHrirDataset.h"

#include <algorithm>
#include <cmath>


// the guard wiring below is. MEASURED HRIR
// coefficients are unclosable here (no local licensed dataset) - the shipped

// untouched. Only lifetime mechanics are ported.

namespace whale {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;

f32 wrap_azimuth(f32 value) {
    if (!std::isfinite(value)) {
        return 0.0f;
    }
    while (value > kPi) {
        value -= 2.0f * kPi;
    }
    while (value < -kPi) {
        value += 2.0f * kPi;
    }
    return value;
}

} // namespace

bool AudioHrirDataset::load(std::span<const HrirDirection> entries) {
    entries_.assign(entries.begin(), entries.end());
    for (const HrirDirection& entry : entries_) {
        if (!std::isfinite(entry.azimuth_rad) || !std::isfinite(entry.elevation_rad) || entry.ll.empty() ||
            entry.lr.empty() || entry.rl.empty() || entry.rr.empty()) {
            entries_.clear();
            return false;
        }
    }
    return true;
}

bool AudioHrirDataset::set_nearest(AudioConvolutionStereo& convolver, f32 azimuth_rad,
                                   f32 elevation_rad) const {
    const f32 azimuth = wrap_azimuth(azimuth_rad);
    const f32 elevation =
        std::clamp(std::isfinite(elevation_rad) ? elevation_rad : 0.0f, -0.5f * kPi, 0.5f * kPi);
    const HrirDirection* best = nullptr;
    f32 best_distance = 0.0f;
    for (const HrirDirection& entry : entries_) {
        const f32 delta_azimuth = std::fabs(wrap_azimuth(azimuth - wrap_azimuth(entry.azimuth_rad)));
        const f32 delta_elevation = std::fabs(elevation - entry.elevation_rad);
        const f32 distance = delta_azimuth + delta_elevation;
        if (best == nullptr || distance < best_distance) {
            best = &entry;
            best_distance = distance;
        }
    }
    if (best == nullptr) {
        return false;
    }
    // v2 opt-in: forward the flag before the four-row swap so each replaced row
    // is recycled through the guard. With the flag off this is a no-op and the
    // original set_response_file() path runs unchanged.
    convolver.set_poison_recycled_rows(poison_recycled_rows_);
    bool installed = true;
    installed &= convolver.set_response_file(AudioConvolutionStereo::Slot::LL, best->ll);
    installed &= convolver.set_response_file(AudioConvolutionStereo::Slot::LR, best->lr);
    installed &= convolver.set_response_file(AudioConvolutionStereo::Slot::RL, best->rl);
    installed &= convolver.set_response_file(AudioConvolutionStereo::Slot::RR, best->rr);
    return installed;
}

} // namespace whale

#pragma once

// Full HRIR dataset baking pipeline: model -> four mono WAVs per direction ->
// AudioHrirDataset -> stereo convolver. The engine ships no measured HRTF data,
// so the coefficients here come from the same directional model as AudioHrtfIr
// (Woodworth ITD, ILD, elevation reflection). This closes the *ingestion and
// baking* capability; it is explicitly not a measured/individualised dataset.

#include "whale/audio/AudioHrirDataset.h"

#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace whale {

struct HrirIrSet {
    std::vector<f32> ll;
    std::vector<f32> lr;
    std::vector<f32> rl;
    std::vector<f32> rr;
};

// Synthesizes one 2x2 HRIR for a direction. All four arrays have the same
// length (AudioHrtfIr::kIrFrames). A null slot is represented by an all-zero
// array so a WAV can still be written for it.
[[nodiscard]] HrirIrSet synthesize_hrir_irs(f32 azimuth_rad, f32 elevation_rad,
                                            u32 sample_rate);

// Writes a 16-bit PCM mono RIFF/WAVE file. Samples are clamped to [-1, 1].
[[nodiscard]] bool write_mono_wav(const std::filesystem::path& path,
                                  std::span<const f32> samples, u32 sample_rate,
                                  std::string* error = nullptr);

// Bakes `directions` (azimuth, elevation pairs in radians) into WAV files under
// `directory` and returns entries ready for AudioHrirDataset::load(). Files are
// named hrir_<index>_ll.wav, _lr.wav, _rl.wav, _rr.wav.
[[nodiscard]] std::vector<HrirDirection> bake_hrir_dataset(
    const std::filesystem::path& directory,
    std::span<const std::pair<f32, f32>> directions, u32 sample_rate,
    std::string* error = nullptr);

} // namespace whale

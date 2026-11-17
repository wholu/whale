#pragma once

// Manifest loader for a baked HRIR dataset. Whale ships a *modeled* dataset:
// the coefficients come from the same directional model as AudioHrtfIr
// (Woodworth ITD, ILD, elevation reflection). No measured/individualised HRTF
// data is redistributed, and the loader rejects any manifest that claims


#include "whale/audio/AudioHrirDataset.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace whale {


// explicit so a shipped dataset can never be mistaken for a measurement.
struct HrirManifest {
    u32 version = 0;
    std::string provenance;
    u32 sample_rate = 0;
    u32 ir_frames = 0;
    std::vector<HrirDirection> directions;
};

// Parses and strictly validates `path` (a JSON manifest).
//
// Validation rules:
//   - version == 1
// - == "modeled"; "measured" is rejected with a clear error
//   - every azimuth_deg / elevation_deg is a finite number
//   - each of the four WAV paths is a relative path confined under the
//     manifest directory (no ".." components, no absolute/drive-qualified
//     paths) and the file exists
//   - optional byte/sha fields are tolerated but ignored
//
// HrirDirection paths in the returned struct are resolved against the manifest
// directory so AudioHrirDataset::set_nearest() works from any working
// directory. On failure `error`, when provided, receives the reason.
[[nodiscard]] std::optional<HrirManifest> load_hrir_manifest(
    const std::filesystem::path& path, std::string* error = nullptr);

} // namespace whale

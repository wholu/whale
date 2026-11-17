#pragma once

#include "whale/core/Config.h"

#include <string>

namespace whale::sgraph {

// Writes 16-bit PCM RIFF/WAVE. `samples` is stereo interleaved and is clamped
// to [-1, 1]. Returns false when the path cannot be opened.
[[nodiscard]] bool write_wav_file(const std::string& path, const f32* samples, u32 frames,
                                  u32 channels, u32 sample_rate, std::string* error = nullptr);

} // namespace whale::sgraph

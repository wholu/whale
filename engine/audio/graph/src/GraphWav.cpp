#include "whale/audio/graph/GraphWav.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>

namespace whale::sgraph {
namespace {

void write_u16(std::ofstream& file, u16 value) {
    const char bytes[2] = {static_cast<char>(value & 0xFFu),
                            static_cast<char>((value >> 8u) & 0xFFu)};
    file.write(bytes, 2);
}

void write_u32(std::ofstream& file, u32 value) {
    const char bytes[4] = {static_cast<char>(value & 0xFFu),
                            static_cast<char>((value >> 8u) & 0xFFu),
                            static_cast<char>((value >> 16u) & 0xFFu),
                            static_cast<char>((value >> 24u) & 0xFFu)};
    file.write(bytes, 4);
}

} // namespace

bool write_wav_file(const std::string& path, const f32* samples, u32 frames, u32 channels,
                    u32 sample_rate, std::string* error) {
    if (samples == nullptr || channels == 0 || frames == 0) {
        if (error != nullptr) {
            *error = "empty WAV request";
        }
        return false;
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error != nullptr) {
            *error = "cannot open '" + path + "' for writing";
        }
        return false;
    }
    const u32 data_bytes = frames * channels * 2u;
    const u32 riff_size = 36u + data_bytes;
    file.write("RIFF", 4);
    write_u32(file, riff_size);
    file.write("WAVE", 4);
    file.write("fmt ", 4);
    write_u32(file, 16);
    write_u16(file, 1); // PCM
    write_u16(file, static_cast<u16>(channels));
    write_u32(file, sample_rate);
    write_u32(file, sample_rate * channels * 2u);
    write_u16(file, static_cast<u16>(channels * 2u));
    write_u16(file, 16);
    file.write("data", 4);
    write_u32(file, data_bytes);
    for (u32 frame = 0; frame < frames; ++frame) {
        for (u32 channel = 0; channel < channels; ++channel) {
            const f32 raw = samples[static_cast<usize>(frame) * channels + channel];
            const f32 finite = std::isfinite(raw) ? raw : 0.0f;
            const f32 clamped = std::clamp(finite, -1.0f, 1.0f);
            const auto value = static_cast<i16>(std::lround(clamped * 32767.0f));
            write_u16(file, static_cast<u16>(value));
        }
    }
    if (!file) {
        if (error != nullptr) {
            *error = "write failed for '" + path + "'";
        }
        return false;
    }
    return true;
}

} // namespace whale::sgraph

#pragma once

#include "whale/audio/AudioClip.h"
#include "whale/core/Config.h"
#include "test_paths.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace audio_test {

using whale::f32;
using whale::i16;
using whale::u16;
using whale::u32;
using whale::usize;

inline std::filesystem::path temp_dir() {
    return test::process_temp_directory("whale_audio_tests");
}

inline void write_u16(std::ofstream& file, u16 value) {
    const char bytes[2] = {static_cast<char>(value & 0xFFu), static_cast<char>((value >> 8u) & 0xFFu)};
    file.write(bytes, 2);
}

inline void write_u32(std::ofstream& file, u32 value) {
    const char bytes[4] = {static_cast<char>(value & 0xFFu), static_cast<char>((value >> 8u) & 0xFFu),
                           static_cast<char>((value >> 16u) & 0xFFu),
                           static_cast<char>((value >> 24u) & 0xFFu)};
    file.write(bytes, 4);
}

// Generates a 16-bit PCM RIFF/WAVE file. The generator returns [-1, 1].
inline std::string write_wav(const std::string& name, u32 channels, u32 sample_rate, u32 frames,
                             const std::function<f32(u32, u32)>& generator) {
    const std::filesystem::path path = temp_dir() / name;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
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
            const f32 value = std::clamp(generator(frame, channel), -1.0f, 1.0f);
            const auto sample = static_cast<i16>(std::lround(value * 32767.0f));
            write_u16(file, static_cast<u16>(sample));
        }
    }
    file.close();
    return path.string();
}

inline std::vector<f32> sine_pcm(u32 frames, u32 channels, f32 frequency, f32 amplitude,
                                 u32 sample_rate = 48000) {
    std::vector<f32> pcm(static_cast<usize>(frames) * channels);
    const f32 omega = 2.0f * 3.14159265358979323846f * frequency / static_cast<f32>(sample_rate);
    for (u32 frame = 0; frame < frames; ++frame) {
        const f32 value = std::sin(omega * static_cast<f32>(frame)) * amplitude;
        for (u32 channel = 0; channel < channels; ++channel) {
            pcm[static_cast<usize>(frame) * channels + channel] = value;
        }
    }
    return pcm;
}

inline std::vector<f32> constant_pcm(u32 frames, u32 channels, f32 left, f32 right) {
    std::vector<f32> pcm(static_cast<usize>(frames) * channels);
    for (u32 frame = 0; frame < frames; ++frame) {
        pcm[static_cast<usize>(frame) * channels] = left;
        if (channels > 1) {
            pcm[static_cast<usize>(frame) * channels + 1] = right;
        }
    }
    return pcm;
}

} // namespace audio_test

#include "whale/audio/AudioHrirBake.h"

#include "whale/audio/AudioHrtfIr.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace whale {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;

void set_impulse(std::vector<f32>& ir, u32 delay, f32 gain) {
    if (delay < ir.size()) {
        ir[delay] += gain;
    }
}

void install(std::vector<f32>& ir, u32 target_delay, f32 gain, f32 reflection) {
    std::fill(ir.begin(), ir.end(), 0.0f);
    set_impulse(ir, target_delay, gain);
    set_impulse(ir, target_delay + 9u, -gain * reflection);
}

} // namespace

HrirIrSet synthesize_hrir_irs(f32 azimuth_rad, f32 elevation_rad, u32 sample_rate) {
    HrirIrSet out;
    const usize frames = static_cast<usize>(AudioHrtfIr::kIrFrames);
    out.ll.assign(frames, 0.0f);
    out.lr.assign(frames, 0.0f);
    out.rl.assign(frames, 0.0f);
    out.rr.assign(frames, 0.0f);

    if (!std::isfinite(azimuth_rad) || !std::isfinite(elevation_rad)) {
        azimuth_rad = 0.0f;
        elevation_rad = 0.0f;
    }
    azimuth_rad = std::clamp(azimuth_rad, -kPi, kPi);
    elevation_rad = std::clamp(elevation_rad, -0.5f * kPi, 0.5f * kPi);
    if (sample_rate == 0u) {
        sample_rate = 48000u;
    }

    const f32 sin_a = std::sin(azimuth_rad);
    const f32 itd_frames = AudioHrtfIr::kMaxItdSeconds * static_cast<f32>(sample_rate) * sin_a;
    const u32 delay = static_cast<u32>(std::fabs(itd_frames));
    const f32 left_gain = 1.0f - 0.35f * std::max(0.0f, sin_a);
    const f32 right_gain = 1.0f - 0.35f * std::max(0.0f, -sin_a);
    const f32 reflection = 0.18f * std::fabs(std::sin(elevation_rad));

    if (std::fabs(sin_a) < 0.02f) {
        // Centre: equal energy in both ears, no cross-path.
        install(out.ll, 0u, 0.70710678f, reflection);
        install(out.rr, 0u, 0.70710678f, reflection);
    } else if (sin_a > 0.0f) {
        // Source to the right: right output leads, left output is delayed.
        install(out.lr, delay, left_gain, reflection);
        install(out.rr, 0u, right_gain, reflection);
    } else {
        install(out.ll, 0u, left_gain, reflection);
        install(out.rl, delay, right_gain, reflection);
    }
    return out;
}

bool write_mono_wav(const std::filesystem::path& path, std::span<const f32> samples,
                    u32 sample_rate, std::string* error) {
    if (sample_rate == 0u) {
        if (error != nullptr) {
            *error = "wav sample rate is zero";
        }
        return false;
    }
    const u64 data_bytes = static_cast<u64>(samples.size()) * 2u;
    if (data_bytes > 0xFFFFFFFFull) {
        if (error != nullptr) {
            *error = "wav data exceeds 4 GiB";
        }
        return false;
    }

    std::vector<u8> bytes;
    bytes.reserve(static_cast<usize>(44u + data_bytes));
    const auto put_u32 = [&](u32 value) {
        bytes.push_back(static_cast<u8>(value & 0xFFu));
        bytes.push_back(static_cast<u8>((value >> 8u) & 0xFFu));
        bytes.push_back(static_cast<u8>((value >> 16u) & 0xFFu));
        bytes.push_back(static_cast<u8>((value >> 24u) & 0xFFu));
    };
    const auto put_u16 = [&](u16 value) {
        bytes.push_back(static_cast<u8>(value & 0xFFu));
        bytes.push_back(static_cast<u8>((value >> 8u) & 0xFFu));
    };

    // RIFF header, PCM fmt chunk, data chunk (little-endian).
    bytes.insert(bytes.end(), {'R', 'I', 'F', 'F'});
    put_u32(static_cast<u32>(36u + data_bytes));
    bytes.insert(bytes.end(), {'W', 'A', 'V', 'E'});
    bytes.insert(bytes.end(), {'f', 'm', 't', ' '});
    put_u32(16u);                                     // fmt chunk size
    put_u16(1u);                                      // PCM
    put_u16(1u);                                      // mono
    put_u32(sample_rate);
    put_u32(sample_rate * 2u);                        // byte rate
    put_u16(2u);                                      // block align
    put_u16(16u);                                     // bits per sample
    bytes.insert(bytes.end(), {'d', 'a', 't', 'a'});
    put_u32(static_cast<u32>(data_bytes));

    for (f32 sample : samples) {
        if (!std::isfinite(sample)) {
            sample = 0.0f;
        }
        sample = std::clamp(sample, -1.0f, 1.0f);
        const i32 pcm = static_cast<i32>(std::lround(sample * 32767.0f));
        put_u16(static_cast<u16>(static_cast<i16>(pcm)));
    }

    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) {
        if (error != nullptr) {
            *error = "failed to open wav for writing: " + path.string();
        }
        return false;
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    const bool ok = out.good();
    out.close();
    if (!ok && error != nullptr) {
        *error = "short write to wav: " + path.string();
    }
    return ok;
}

std::vector<HrirDirection> bake_hrir_dataset(const std::filesystem::path& directory,
                                             std::span<const std::pair<f32, f32>> directions,
                                             u32 sample_rate, std::string* error) {
    std::vector<HrirDirection> entries;
    entries.reserve(directions.size());
    for (usize index = 0; index < directions.size(); ++index) {
        const auto& [azimuth, elevation] = directions[index];
        const auto irs = synthesize_hrir_irs(azimuth, elevation, sample_rate);
        const std::string stem = "hrir_" + std::to_string(index);
        HrirDirection entry;
        entry.azimuth_rad = azimuth;
        entry.elevation_rad = elevation;
        const auto write = [&](const char* suffix, const std::vector<f32>& ir,
                               std::string& target) {
            target = (directory / (stem + "_" + suffix + ".wav")).string();
            return write_mono_wav(target, ir, sample_rate, error);
        };
        if (!write("ll", irs.ll, entry.ll) || !write("lr", irs.lr, entry.lr) ||
            !write("rl", irs.rl, entry.rl) || !write("rr", irs.rr, entry.rr)) {
            return {};
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

} // namespace whale


// explicit: Whale bakes coefficients from the directional model, never from a
// measured/individualised HRTF, and no third-party data is redistributed.
//
// The asset-dependent cases need WHALE_TEST_HRIR_ASSET_DIR (the directory
// produced by tools/hrir_bake). Without it they report SKIP; the rejection
// cases build their own fixtures and always run.

#include "test_framework.h"
#include "test_paths.h"
#include "whale/audio/AudioConvolutionStereo.h"
#include "whale/audio/AudioHrirBake.h"
#include "whale/audio/AudioHrirDataset.h"
#include "whale/audio/AudioHrirManifest.h"
#include "whale/audio/AudioHrtfIr.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace whale;

namespace {

#ifdef WHALE_TEST_HRIR_ASSET_DIR
const char* kHrirAssetDir = WHALE_TEST_HRIR_ASSET_DIR;
#else
const char* kHrirAssetDir = nullptr;
#endif

constexpr f32 kPi = 3.14159265358979323846f;

std::filesystem::path shipped_asset_dir() {
    if (kHrirAssetDir == nullptr) {
        return {};
    }
    return test::absolute_path(kHrirAssetDir);
}

bool shipped_available() {
    const std::filesystem::path dir = shipped_asset_dir();
    return !dir.empty() && std::filesystem::is_regular_file(dir / "manifest.json");
}

// Reads a 16-bit mono RIFF/WAVE into normalized f32 samples.
bool read_mono_wav(const std::filesystem::path& path, std::vector<f32>& out, std::string& error) {
    out.clear();
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        error = "cannot open " + path.string();
        return false;
    }
    char riff[12];
    input.read(riff, 12);
    if (input.gcount() != 12 || std::string(riff, 4) != "RIFF" ||
        std::string(riff + 8, 4) != "WAVE") {
        error = "not a RIFF/WAVE file: " + path.string();
        return false;
    }

    bool mono_pcm16 = false;
    while (input.good()) {
        char chunk[8];
        input.read(chunk, 8);
        if (input.gcount() != 8) {
            break;
        }
        const std::string id(chunk, 4);
        u32 size = 0;
        std::memcpy(&size, chunk + 4, 4);
        if (id == "fmt ") {
            char format[16];
            input.read(format, 16);
            if (input.gcount() != 16) {
                error = "short fmt chunk: " + path.string();
                return false;
            }
            u16 audio_format = 0;
            u16 channels = 0;
            u16 bits = 0;
            std::memcpy(&audio_format, format, 2);
            std::memcpy(&channels, format + 2, 2);
            std::memcpy(&bits, format + 14, 2);
            mono_pcm16 = audio_format == 1u && channels == 1u && bits == 16u;
            if (size > 16u) {
                input.seekg(static_cast<std::streamoff>(size - 16u), std::ios::cur);
            }
        } else if (id == "data") {
            if (!mono_pcm16) {
                error = "data chunk without 16-bit mono fmt: " + path.string();
                return false;
            }
            std::vector<u8> bytes(size / 2u * 2u);
            input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (input.gcount() != static_cast<std::streamsize>(bytes.size())) {
                error = "short data chunk: " + path.string();
                return false;
            }
            out.resize(bytes.size() / 2u);
            for (usize i = 0; i < out.size(); ++i) {
                i16 pcm = 0;
                std::memcpy(&pcm, bytes.data() + i * 2u, 2);
                out[i] = static_cast<f32>(pcm) / 32767.0f;
            }
            return true;
        } else {
            input.seekg(static_cast<std::streamoff>(size + (size & 1u)), std::ios::cur);
        }
    }
    error = "no data chunk: " + path.string();
    return false;
}

bool wav_matches_ir(const std::filesystem::path& path, const std::vector<f32>& expected,
                    f32 tolerance) {
    std::vector<f32> actual;
    std::string error;
    if (!read_mono_wav(path, actual, error) || actual.size() != expected.size()) {
        return false;
    }
    for (usize i = 0; i < expected.size(); ++i) {
        if (!std::isfinite(actual[i]) || std::fabs(actual[i] - expected[i]) > tolerance) {
            return false;
        }
    }
    return true;
}

struct ManifestSpec {
    std::string provenance = "modeled";
    std::string azimuth = "0.0";
    std::string elevation = "0.0";
    std::string ll = "hrir_0_ll.wav";
    bool create_wavs = true;
};

std::string build_manifest(const ManifestSpec& spec) {
    // "bytes"/"sha256"/"model" are optional metadata and must be ignored.
    return std::string("{\n"
                       "  \"version\": 1,\n"
                       "  \"provenance\": \"") +
           spec.provenance + "\",\n"
                             "  \"model\": \"unit test fixture\",\n"
                             "  \"sample_rate_hz\": 48000,\n"
                             "  \"ir_frames\": 256,\n"
                             "  \"bytes\": 4096,\n"
                             "  \"directions\": [{\n"
                             "    \"azimuth_deg\": " +
           spec.azimuth + ",\n"
                          "    \"elevation_deg\": " +
           spec.elevation + ",\n"
                            "    \"files\": {\n"
                            "      \"ll\": \"" +
           spec.ll + "\",\n"
                     "      \"lr\": \"hrir_0_lr.wav\",\n"
                     "      \"rl\": \"hrir_0_rl.wav\",\n"
                     "      \"rr\": \"hrir_0_rr.wav\",\n"
                     "      \"ll_bytes\": 64,\n"
                     "      \"ll_sha256\": \"deadbeef\"\n"
                     "    }\n"
                     "  }]\n"
                     "}\n";
}

std::filesystem::path write_manifest_fixture(const std::string& name, const ManifestSpec& spec) {
    const std::filesystem::path dir =
        test::process_temp_directory("whale_hrir_manifest") / name;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (spec.create_wavs) {
        const std::vector<f32> silent(AudioHrtfIr::kIrFrames, 0.0f);
        std::string wav_error;
        for (const char* suffix : {"ll", "lr", "rl", "rr"}) {
            const auto path = dir / (std::string("hrir_0_") + suffix + ".wav");
            CHECK(write_mono_wav(path, silent, 48000u, &wav_error));
        }
    }
    const std::filesystem::path path = dir / "manifest.json";
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << build_manifest(spec);
    return path;
}

enum class Source { Mono, Left, Right };

bool render_energy(const AudioHrirDataset& dataset, AudioConvolutionStereo& convolver,
                   f32 azimuth, f32 elevation, Source source, f32& left_energy,
                   f32& right_energy) {
    if (!dataset.set_nearest(convolver, azimuth, elevation)) {
        return false;
    }
    constexpr u32 kFrames = 256u;
    std::vector<f32> input(kFrames * 2u, 0.0f);
    std::vector<f32> output(kFrames * 2u, 0.0f);
    for (u32 i = 0; i < kFrames; ++i) {
        const bool feed_left = source == Source::Mono || source == Source::Left;
        const bool feed_right = source == Source::Mono || source == Source::Right;
        input[i * 2u] = feed_left ? 1.0f : 0.0f;
        input[i * 2u + 1u] = feed_right ? 1.0f : 0.0f;
    }
    convolver.process(input.data(), output.data(), kFrames);

    left_energy = 0.0f;
    right_energy = 0.0f;
    bool finite = true;
    for (u32 i = 0; i < kFrames; ++i) {
        const f32 left = output[i * 2u];
        const f32 right = output[i * 2u + 1u];
        finite = finite && std::isfinite(left) && std::isfinite(right);
        left_energy += left * left;
        right_energy += right * right;
    }
    return finite;
}

} // namespace

TEST_CASE(audio_hrir_manifest_shipped_dataset_renders_asymmetric_output) {
    if (!shipped_available()) {
        test::report_skip("audio_hrir_manifest_shipped_dataset_renders_asymmetric_output",
                          "WHALE_TEST_HRIR_ASSET_DIR is unset or the baked dataset is missing");
        return;
    }
    std::string error;
    const auto manifest = load_hrir_manifest(shipped_asset_dir() / "manifest.json", &error);
    if (!manifest.has_value()) {
        std::printf("    hrir manifest error: %s\n", error.c_str());
    }
    REQUIRE(manifest.has_value());
    CHECK(manifest->version == 1u);
    CHECK(manifest->provenance == "modeled");
    CHECK(manifest->sample_rate == 48000u);
    CHECK(manifest->ir_frames == AudioHrtfIr::kIrFrames);
    CHECK(manifest->directions.size() > 0u);

    AudioHrirDataset dataset;
    REQUIRE(dataset.load(manifest->directions));
    CHECK(dataset.size() == manifest->directions.size());

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(manifest->sample_rate, 256u));

    f32 left = 0.0f;
    f32 right = 0.0f;
    // Centre at +30 degrees elevation: the duplicated-source response is
    // symmetric and finite in both channels.
    REQUIRE(render_energy(dataset, convolver, 0.0f, 30.0f * kPi / 180.0f, Source::Mono, left,
                          right));
    CHECK(std::fabs(left - right) <= 1.0e-3f * std::max(left, right) + 1.0e-6f);

    // +90 degrees: a right-only source produces more energy on the right
    // (the right-ear path leads; the left path is delayed and attenuated).
    REQUIRE(render_energy(dataset, convolver, 0.5f * kPi, 0.0f, Source::Right, left, right));
    CHECK(right > left);
    CHECK(right > 0.0f);

    // -90 degrees: mirrored asymmetry for a left-only source.
    REQUIRE(render_energy(dataset, convolver, -0.5f * kPi, 30.0f * kPi / 180.0f, Source::Left,
                          left, right));
    CHECK(left > right);
    CHECK(left > 0.0f);
}

TEST_CASE(audio_hrir_manifest_rejects_deeply_nested_json) {
    // The manifest reader recurses; a file of a few thousand open brackets must be
    // rejected rather than overflow the stack.
    const std::filesystem::path dir =
        test::process_temp_directory("whale_hrir_manifest") / "deep";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path path = dir / "manifest.json";
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << std::string(5000, '[') << std::string(5000, ']');
    }
    std::string error;
    CHECK(!load_hrir_manifest(path, &error).has_value());
    CHECK(!error.empty());
}

TEST_CASE(audio_hrir_manifest_rejects_unsafe_and_mislabeled_inputs) {
    {
        ManifestSpec spec;
        spec.provenance = "measured";
        const auto path = write_manifest_fixture("measured", spec);
        std::string error;
        CHECK(!load_hrir_manifest(path, &error).has_value());
        CHECK(error.find("measured") != std::string::npos);
    }
    {
        ManifestSpec spec;
        spec.create_wavs = false;
        const auto path = write_manifest_fixture("missing_wav", spec);
        std::string error;
        CHECK(!load_hrir_manifest(path, &error).has_value());
        CHECK(error.find("missing WAV") != std::string::npos);
    }
    {
        ManifestSpec spec;
        spec.ll = "../escape.wav";
        const auto path = write_manifest_fixture("parent_path", spec);
        std::string error;
        CHECK(!load_hrir_manifest(path, &error).has_value());
        CHECK(error.find("escapes") != std::string::npos);
    }
    {
        ManifestSpec spec;
        spec.azimuth = "1e400"; // parses as infinity, not a finite angle
        const auto path = write_manifest_fixture("nan_angle", spec);
        std::string error;
        CHECK(!load_hrir_manifest(path, &error).has_value());
        CHECK(error.find("finite") != std::string::npos);
    }
    {
        ManifestSpec spec;
        spec.ll = "/absolute/hrir_0_ll.wav";
        const auto path = write_manifest_fixture("absolute_path", spec);
        std::string error;
        CHECK(!load_hrir_manifest(path, &error).has_value());
        CHECK(error.find("absolute") != std::string::npos);
    }
    {
        const auto path = test::process_temp_directory("whale_hrir_manifest") / "does_not_exist" /
                          "manifest.json";
        std::string error;
        CHECK(!load_hrir_manifest(path, &error).has_value());
        CHECK(!error.empty());
    }
}

TEST_CASE(audio_hrir_manifest_shipped_wavs_match_fresh_synthesis) {
    if (!shipped_available()) {
        test::report_skip("audio_hrir_manifest_shipped_wavs_match_fresh_synthesis",
                          "WHALE_TEST_HRIR_ASSET_DIR is unset or the baked dataset is missing");
        return;
    }
    std::string error;
    const auto manifest = load_hrir_manifest(shipped_asset_dir() / "manifest.json", &error);
    REQUIRE(manifest.has_value());

    // A 16-bit PCM round trip quantizes to 1/32767; allow one full step of
    // slack (the encoder's own error is at most half a step).
    const f32 tolerance = 2.0f / 32767.0f;
    usize matched = 0;
    for (const HrirDirection& entry : manifest->directions) {
        const HrirIrSet irs =
            synthesize_hrir_irs(entry.azimuth_rad, entry.elevation_rad, manifest->sample_rate);
        CHECK(wav_matches_ir(entry.ll, irs.ll, tolerance));
        CHECK(wav_matches_ir(entry.lr, irs.lr, tolerance));
        CHECK(wav_matches_ir(entry.rl, irs.rl, tolerance));
        CHECK(wav_matches_ir(entry.rr, irs.rr, tolerance));
        matched += 4u;
    }
    CHECK(matched == manifest->directions.size() * 4u);
}

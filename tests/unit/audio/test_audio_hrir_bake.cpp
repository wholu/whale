// Full HRIR dataset baking pipeline: directional model -> four mono WAVs per
// direction -> AudioHrirDataset -> stereo convolver. The coefficients are
// modeled (not measured), which the gap doc records honestly.

#include "test_framework.h"
#include "whale/audio/AudioConvolutionStereo.h"
#include "whale/audio/AudioHrirBake.h"
#include "whale/audio/AudioHrtfIr.h"
#include "whale/audio/AudioHrirDataset.h"

#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace whale;

namespace {

struct ScopedDir {
    std::filesystem::path path;
    ScopedDir() {
        path = std::filesystem::temp_directory_path() / "whale_hrir_bake_test";
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE(audio_hrir_bake_synthesizes_directional_matrix) {
    constexpr f32 kPi = 3.14159265358979323846f;
    const auto centre = synthesize_hrir_irs(0.0f, 0.0f, 48000u);
    REQUIRE(centre.ll.size() == AudioHrtfIr::kIrFrames);
    CHECK_NEAR(centre.ll[0], 0.70710678f, 1.0e-6);
    CHECK_NEAR(centre.rr[0], 0.70710678f, 1.0e-6);
    bool lr_silent = true;
    bool rl_silent = true;
    for (f32 value : centre.lr) {
        lr_silent = lr_silent && value == 0.0f;
    }
    for (f32 value : centre.rl) {
        rl_silent = rl_silent && value == 0.0f;
    }
    CHECK(lr_silent);
    CHECK(rl_silent);

    // Source to the right: LR carries the delayed left-ear signal, RR is undelayed.
    const auto right = synthesize_hrir_irs(0.5f * kPi, 0.0f, 48000u);
    f32 lr_peak = 0.0f;
    u32 lr_peak_delay = 0u;
    for (u32 i = 0; i < right.lr.size(); ++i) {
        if (std::fabs(right.lr[i]) > lr_peak) {
            lr_peak = std::fabs(right.lr[i]);
            lr_peak_delay = i;
        }
    }
    CHECK(lr_peak > 0.5f);
    CHECK(lr_peak_delay > 0u);
    CHECK(right.rr[0] > 0.0f);

    // Elevation adds the early reflection tap.
    const auto elevated = synthesize_hrir_irs(0.0f, 0.5f * kPi, 48000u);
    CHECK(std::fabs(elevated.ll[9u]) > 0.0f);
}

TEST_CASE(audio_hrir_bake_writes_valid_mono_wav) {
    ScopedDir dir;
    const std::vector<f32> impulse(256u, 0.0f);
    std::vector<f32> samples = impulse;
    samples[0] = 0.5f;
    samples[9] = -0.25f;
    const auto path = dir.path / "one.wav";
    std::string error;
    REQUIRE(write_mono_wav(path, samples, 48000u, &error));
    CHECK(std::filesystem::file_size(path) == 44u + samples.size() * 2u);

    // The convolver's own WAV loader must accept the baked file.
    AudioConvolution engine;
    REQUIRE(engine.prepare(48000u));
    REQUIRE(engine.set_impulse_response_file(path.string()));
    CHECK(engine.impulse_frames() == samples.size());

    const auto bad = dir.path / "bad.wav";
    CHECK(!write_mono_wav(bad, samples, 0u, &error));
}

TEST_CASE(audio_hrir_bake_dataset_round_trip) {
    ScopedDir dir;
    constexpr f32 kPi = 3.14159265358979323846f;
    const std::vector<std::pair<f32, f32>> directions{
        {0.0f, 0.0f}, {0.5f * kPi, 0.0f}, {-0.5f * kPi, 0.0f}, {0.0f, 0.25f * kPi},
    };
    std::string error;
    const auto entries = bake_hrir_dataset(dir.path, directions, 48000u, &error);
    REQUIRE(entries.size() == directions.size());
    for (const auto& entry : entries) {
        CHECK(std::filesystem::exists(entry.ll));
        CHECK(std::filesystem::exists(entry.lr));
        CHECK(std::filesystem::exists(entry.rl));
        CHECK(std::filesystem::exists(entry.rr));
    }

    AudioHrirDataset dataset;
    REQUIRE(dataset.load(entries));
    CHECK(dataset.size() == directions.size());

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(48000u, 128u));
    REQUIRE(dataset.set_nearest(convolver, 0.5f * kPi, 0.0f));

    // A mono right-only input must produce a louder right output than left
    // (the right-ear path leads; the left path is delayed + attenuated).
    std::vector<f32> input(128u * 2u, 0.0f);
    std::vector<f32> output(128u * 2u, 0.0f);
    for (u32 i = 0; i < 128u; ++i) {
        input[i * 2u + 1u] = 1.0f;
    }
    convolver.process(input.data(), output.data(), 128u);
    f32 left_energy = 0.0f;
    f32 right_energy = 0.0f;
    for (u32 i = 0; i < 128u; ++i) {
        left_energy += output[i * 2u] * output[i * 2u];
        right_energy += output[i * 2u + 1u] * output[i * 2u + 1u];
    }
    CHECK(right_energy > left_energy);
}

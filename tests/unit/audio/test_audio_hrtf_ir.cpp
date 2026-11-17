// Synthesized HRIR convolution: the 2x2 matrix carries ITD/ILD and an
// elevation-dependent early reflection. This is a model, not a measured dataset.

#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"
#include "whale/audio/AudioConvolution.h"
#include "whale/audio/AudioHrtfIr.h"
#include "whale/audio/AudioHrirDataset.h"

#include <array>
#include <cmath>
#include <span>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kRate = 48000u;
constexpr f32 kPi = 3.14159265358979323846f;

struct StereoRender {
    std::vector<f32> left;
    std::vector<f32> right;
};

StereoRender render_delta(AudioConvolutionStereo& convolver) {
    std::vector<f32> input(AudioHrtfIr::kIrFrames, 0.0f);
    input[0] = 1.0f;
    std::vector<f32> output(input.size() * 2u, 0.0f);
    convolver.process_mono(input.data(), output.data(), static_cast<u32>(input.size()));
    StereoRender result;
    result.left.resize(input.size());
    result.right.resize(input.size());
    for (usize frame = 0; frame < input.size(); ++frame) {
        result.left[frame] = output[frame * 2u];
        result.right[frame] = output[frame * 2u + 1u];
    }
    return result;
}

u32 peak_frame(const std::vector<f32>& signal) {
    u32 best = 0u;
    f32 magnitude = 0.0f;
    for (u32 frame = 0; frame < signal.size(); ++frame) {
        if (std::fabs(signal[frame]) > magnitude) {
            magnitude = std::fabs(signal[frame]);
            best = frame;
        }
    }
    return best;
}

} // namespace

TEST_CASE(audio_hrtf_ir_center_is_even) {
    AudioHrtfIr hrtf;
    hrtf.prepare(kRate);
    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(kRate, AudioHrtfIr::kIrFrames));

    hrtf.set_direction(convolver, 0.0f, 0.0f);
    const StereoRender rendered = render_delta(convolver);
    CHECK(std::abs(rendered.left[0] - 0.70710678f) < 1.0e-4f);
    CHECK(std::abs(rendered.right[0] - 0.70710678f) < 1.0e-4f);
    CHECK(peak_frame(rendered.left) == 0u);
    CHECK(peak_frame(rendered.right) == 0u);
}

TEST_CASE(audio_hrtf_ir_right_source_leads_the_left) {
    AudioHrtfIr hrtf;
    hrtf.prepare(kRate);
    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(kRate, AudioHrtfIr::kIrFrames));

    hrtf.set_direction(convolver, kPi * 0.5f, 0.0f);
    const StereoRender rendered = render_delta(convolver);
    const u32 left_peak = peak_frame(rendered.left);
    const u32 right_peak = peak_frame(rendered.right);
    CHECK(right_peak < left_peak);
    CHECK(rendered.right[right_peak] > rendered.left[left_peak]);
    CHECK(left_peak > 20u); // ~0.65 ms at 48 kHz
}

TEST_CASE(audio_hrtf_ir_elevation_colors_the_response) {
    AudioHrtfIr hrtf;
    hrtf.prepare(kRate);
    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(kRate, AudioHrtfIr::kIrFrames));

    hrtf.set_direction(convolver, 0.0f, 0.0f);
    const StereoRender flat = render_delta(convolver);
    hrtf.set_direction(convolver, 0.0f, kPi * 0.4f);
    const StereoRender raised = render_delta(convolver);
    CHECK(std::fabs(raised.left[9u] - flat.left[9u]) > 1.0e-4f);
}

TEST_CASE(audio_hrir_dataset_selects_nearest_direction) {
    const auto ir_pair = [](const std::string& prefix, u32 left_delay, u32 right_delay) {
        const auto mono = [&](const std::string& name, u32 delay) {
            return audio_test::write_wav(prefix + "_" + name + ".wav", 1u, kRate, 32u,
                                         [delay](u32 frame, u32) { return frame == delay ? 0.7f : 0.0f; });
        };
        HrirDirection entry;
        entry.ll = mono("ll", left_delay);
        entry.lr = mono("lr", right_delay);
        entry.rl = mono("rl", left_delay);
        entry.rr = mono("rr", right_delay);
        return entry;
    };

    HrirDirection center = ir_pair("center", 0u, 0u);
    center.azimuth_rad = 0.0f;
    HrirDirection right = ir_pair("right", 12u, 0u);
    right.azimuth_rad = kPi * 0.5f;
    const std::array<HrirDirection, 2> entries = {center, right};

    AudioHrirDataset dataset;
    REQUIRE(dataset.load(entries));
    CHECK(dataset.size() == 2u);

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(kRate, AudioHrtfIr::kIrFrames));
    REQUIRE(dataset.set_nearest(convolver, 0.0f, 0.0f));
    const StereoRender centered = render_delta(convolver);
    CHECK(std::abs(centered.left[0u] - centered.right[0u]) < 1.0e-3f);

    REQUIRE(dataset.set_nearest(convolver, kPi * 0.5f, 0.0f));
    const StereoRender turned = render_delta(convolver);
    CHECK(std::abs(turned.left[12u] - 0.7f) < 1.0e-3f);
    CHECK(std::abs(turned.right[0u] - 0.7f) < 1.0e-3f);

    HrirDirection invalid = center;
    invalid.ll.clear();
    CHECK(!dataset.load(std::span<const HrirDirection>(&invalid, 1u)));
}

TEST_CASE(audio_convolution_stereo_loads_measured_hrir_files) {
    const auto write_ir = [](const std::string& name, u32 delay, f32 gain) {
        return audio_test::write_wav(name, 1u, kRate, 32u,
                                     [delay, gain](u32 frame, u32) { return frame == delay ? gain : 0.0f; });
    };
    const std::string ll = write_ir("hrir_ll.wav", 0u, 0.8f);
    const std::string lr = write_ir("hrir_lr.wav", 4u, 0.4f);
    const std::string rl = write_ir("hrir_rl.wav", 8u, 0.3f);
    const std::string rr = write_ir("hrir_rr.wav", 0u, 0.9f);

    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(kRate, AudioHrtfIr::kIrFrames));
    REQUIRE(convolver.set_response_file(AudioConvolutionStereo::Slot::LL, ll));
    REQUIRE(convolver.set_response_file(AudioConvolutionStereo::Slot::LR, lr));
    REQUIRE(convolver.set_response_file(AudioConvolutionStereo::Slot::RL, rl));
    REQUIRE(convolver.set_response_file(AudioConvolutionStereo::Slot::RR, rr));
    const StereoRender rendered = render_delta(convolver);
    CHECK(std::abs(rendered.left[0u] - 0.8f) < 1.0e-3f);
    CHECK(std::abs(rendered.left[4u] - 0.4f) < 1.0e-3f);
    CHECK(std::abs(rendered.right[0u] - 0.9f) < 1.0e-3f);
    CHECK(std::abs(rendered.right[8u] - 0.3f) < 1.0e-3f);

    // A failed load clears only that slot, matching AudioConvolution's contract.
    CHECK(!convolver.set_response_file(AudioConvolutionStereo::Slot::LL, "missing_hrir.wav"));
    const StereoRender cleared = render_delta(convolver);
    CHECK(std::abs(cleared.left[0u]) < 1.0e-4f);
}

TEST_CASE(audio_hrtf_ir_is_realtime_safe_after_setup) {
    AudioHrtfIr hrtf;
    hrtf.prepare(kRate);
    AudioConvolutionStereo convolver;
    REQUIRE(convolver.prepare(kRate, AudioHrtfIr::kIrFrames));
    hrtf.set_direction(convolver, 0.7f, 0.3f);

    std::vector<f32> input(AudioHrtfIr::kIrFrames, 0.25f);
    std::vector<f32> output(input.size() * 2u, 0.0f);
    reset_audio_convolution_allocation_count();
    for (u32 pass = 0; pass < 16u; ++pass) {
        convolver.process_mono(input.data(), output.data(), static_cast<u32>(input.size()));
    }
    CHECK(audio_convolution_allocation_count() == 0u);
}

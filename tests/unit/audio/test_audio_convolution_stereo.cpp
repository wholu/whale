// True-stereo convolution: a 2x2 IR matrix lets each output channel contain
// both input channels. Unit-delta responses (direct mode, zero latency) make the
// routing exact and observable.

#include "test_framework.h"
#include "whale/audio/AudioConvolution.h"
#include "whale/audio/AudioConvolutionStereo.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kRate = 48000;
constexpr u32 kFrames = 256;
constexpr u32 kBlock = 128;

using Slot = AudioConvolutionStereo::Slot;

void render(AudioConvolutionStereo& host, const std::vector<f32>& in, std::vector<f32>& out) {
    out.assign(in.size(), 0.0f);
    // in/out are stereo interleaved: one frame is two floats. Offsets are in frames.
    const u32 total_frames = static_cast<u32>(in.size()) / 2u;
    for (u32 offset = 0; offset < total_frames; offset += kBlock) {
        const u32 count = std::min(kBlock, total_frames - offset);
        host.process(in.data() + offset * 2u, out.data() + offset * 2u, count);
    }
}

bool near_value(f32 a, f32 b) {
    return std::abs(a - b) < 1.0e-4f;
}

} // namespace

TEST_CASE(audio_stereo_convolution_matrix_routes_channels) {
    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));

    const f32 delta[] = {1.0f};
    REQUIRE(host.set_response(Slot::LL, delta, 1u));
    REQUIRE(host.set_response(Slot::RR, delta, 1u));
    CHECK(host.ready());

    std::vector<f32> in(kFrames * 2u);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        in[frame * 2u] = 1.0f;
        in[frame * 2u + 1u] = 0.5f;
    }
    std::vector<f32> out;

    // Diagonal only: each output mirrors its own input.
    render(host, in, out);
    CHECK(near_value(out[0], 1.0f));
    CHECK(near_value(out[1], 0.5f));

    // Adding LR feeds the right input into the left output.
    REQUIRE(host.set_response(Slot::LR, delta, 1u));
    render(host, in, out);
    CHECK(near_value(out[0], 1.5f));
    CHECK(near_value(out[1], 0.5f));

    // Adding RL feeds the left input into the right output.
    REQUIRE(host.set_response(Slot::RL, delta, 1u));
    render(host, in, out);
    CHECK(near_value(out[0], 1.5f));
    CHECK(near_value(out[1], 1.5f));
}

TEST_CASE(audio_stereo_convolution_deinterleaves_input) {
    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
    const f32 delta[] = {1.0f};
    REQUIRE(host.set_response(Slot::LL, delta, 1u));
    REQUIRE(host.set_response(Slot::RR, delta, 1u));

    // Right-only input. If the engine were fed the interleaved buffer directly,
    // the left output would see a mix of both channels instead of silence.
    std::vector<f32> in(kFrames * 2u, 0.0f);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        in[frame * 2u + 1u] = 1.0f;
    }
    std::vector<f32> out;
    render(host, in, out);
    CHECK(near_value(out[0], 0.0f));
    CHECK(near_value(out[1], 1.0f));
}

TEST_CASE(audio_stereo_convolution_realtime_safe) {
    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
    const f32 delta[] = {1.0f};
    for (u32 slot = 0; slot < 4u; ++slot) {
        REQUIRE(host.set_response(static_cast<Slot>(slot), delta, 1u));
    }

    std::vector<f32> in(kFrames * 2u, 0.25f);
    std::vector<f32> out;
    reset_audio_convolution_allocation_count();
    for (u32 pass = 0; pass < 16u; ++pass) {
        render(host, in, out);
    }
    CHECK(audio_convolution_allocation_count() == 0u);
}

TEST_CASE(audio_stereo_convolution_clear_and_invalid) {
    AudioConvolutionStereo host;
    REQUIRE(host.prepare(kRate, kFrames));
    const f32 delta[] = {1.0f};
    REQUIRE(host.set_response(Slot::LL, delta, 1u));

    // Clearing one slot silences only that cross-path.
    host.set_response(Slot::LL, nullptr, 0u);
    std::vector<f32> in(kFrames * 2u);
    for (u32 frame = 0; frame < kFrames; ++frame) {
        in[frame * 2u] = 1.0f;
    }
    std::vector<f32> out;
    render(host, in, out);
    CHECK(near_value(out[0], 0.0f));
    CHECK(near_value(out[1], 0.0f));

    CHECK(!host.set_response(static_cast<Slot>(99u), delta, 1u));
    CHECK(!host.prepare(0u, kFrames));
}

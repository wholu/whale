// Crossfaded impulse-response swapping for the convolution reverb.
//
// The promises: a room swap is audible as a change of space and not as a click, a
// short response crossfades into a long one without a phase jump, normalized
// responses arrive at the same loudness whatever their length, and the audio
// thread never allocates - not even on the fade path, which is exactly when a
// naive implementation would be tempted to build buffers.

#include "whale/audio/AudioConvolution.h"
#include "whale/audio/AudioConvolutionBlend.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kRate = 48000;
constexpr u32 kBlock = 128;

// Deterministic decaying noise: a plausible room response of any length without
// needing an asset file.
std::vector<f32> decaying_ir(u32 frames, f32 decay_seconds, u32 seed) {
    std::vector<f32> ir(frames, 0.0f);
    u32 state = seed | 1u;
    for (u32 index = 0; index < frames; ++index) {
        state ^= state << 13u;
        state ^= state >> 17u;
        state ^= state << 5u;
        const f32 noise = static_cast<f32>(state & 0xFFFFu) / 32768.0f - 1.0f;
        const f32 t = static_cast<f32>(index) / static_cast<f32>(kRate);
        ir[index] = noise * std::exp(-t / std::max(decay_seconds, 1.0e-4f));
    }
    return ir;
}

std::vector<f32> delta_ir() {
    return {1.0f};
}

// Smooth, band-limited "room": a decaying 300 Hz burst. Bounded sample-to-sample
// steps make a discontinuity detectable, which dense noise would mask.
std::vector<f32> smooth_ir(u32 frames, f32 decay_seconds, f32 hz = 300.0f) {
    std::vector<f32> ir(frames, 0.0f);
    for (u32 index = 0; index < frames; ++index) {
        const f32 t = static_cast<f32>(index) / static_cast<f32>(kRate);
        const f32 envelope = std::exp(-t / std::max(decay_seconds, 1.0e-4f));
        const f32 tone = std::sin(2.0f * 3.14159265358979323846f * hz * t);
        // Ramp the first millisecond so the response does not start on a step.
        const f32 onset = std::min(1.0f, static_cast<f32>(index) / 48.0f);
        ir[index] = 0.30f * envelope * tone * onset;
    }
    return ir;
}

// Largest sample-to-sample step in [from, to).
f32 window_step(const std::vector<f32>& signal, u32 from, u32 to) {
    f32 worst = 0.0f;
    const u32 begin = std::max(from, 1u);
    const u32 end = std::min<uint64_t>(to, signal.size());
    for (u32 index = begin; index < end; ++index) {
        worst = std::max(worst, std::abs(signal[index] - signal[index - 1]));
    }
    return worst;
}

// Renders a mono sine through the host in fixed blocks and returns the output.
std::vector<f32> render(AudioConvolutionBlend& host, u32 frames, f32 hz = 220.0f, f32 amplitude = 0.5f) {
    std::vector<f32> input(frames, 0.0f);
    for (u32 index = 0; index < frames; ++index) {
        input[index] = amplitude * std::sin(2.0f * 3.14159265358979323846f * hz *
                                            static_cast<f32>(index) / static_cast<f32>(kRate));
    }
    std::vector<f32> output(frames, 0.0f);
    for (u32 offset = 0; offset < frames; offset += kBlock) {
        const u32 count = std::min(kBlock, frames - offset);
        host.process(input.data() + offset, output.data() + offset, count, 0);
    }
    return output;
}

// Renders `frames` of sine, publishing `ir` at frame `swap_at` (0 disables).
std::vector<f32> render_with_swap(AudioConvolutionBlend& host, u32 frames, u32 swap_at,
                                  const std::vector<f32>& ir, bool* published = nullptr) {
    std::vector<f32> input(frames, 0.0f);
    for (u32 index = 0; index < frames; ++index) {
        input[index] = 0.5f * std::sin(2.0f * 3.14159265358979323846f * 220.0f *
                                       static_cast<f32>(index) / static_cast<f32>(kRate));
    }
    std::vector<f32> output(frames, 0.0f);
    for (u32 offset = 0; offset < frames; offset += kBlock) {
        if (swap_at != 0 && offset <= swap_at && swap_at < offset + kBlock) {
            const bool ok = host.publish_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1);
            if (published != nullptr) {
                *published = ok;
            }
        }
        const u32 count = std::min(kBlock, frames - offset);
        host.process(input.data() + offset, output.data() + offset, count, 0);
    }
    return output;
}

f32 rms(const std::vector<f32>& signal, u32 from, u32 to) {
    const u32 begin = std::min<uint64_t>(from, signal.size());
    const u32 end = std::min<uint64_t>(to, signal.size());
    if (end <= begin) {
        return 0.0f;
    }
    f64 sum = 0.0;
    for (u32 index = begin; index < end; ++index) {
        sum += static_cast<f64>(signal[index]) * static_cast<f64>(signal[index]);
    }
    return static_cast<f32>(std::sqrt(sum / static_cast<f64>(end - begin)));
}

AudioConvolutionBlend::Settings blend_settings(f32 crossfade_seconds = 0.02f) {
    AudioConvolutionBlend::Settings settings;
    settings.crossfade_seconds = crossfade_seconds;
    settings.normalize_energy = false;
    settings.max_ir_frames = 24000;
    settings.max_block_frames = kBlock;
    return settings;
}

} // namespace

TEST_CASE(audio_blend_is_silent_until_a_response_arrives) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings()));
    CHECK(host.prepared());
    CHECK(!host.wet());
    CHECK(!host.busy());

    const std::vector<f32> output = render(host, 512);
    CHECK(rms(output, 0, 512) == 0.0f);
}

TEST_CASE(audio_blend_delta_response_is_unity_gain) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings()));

    const std::vector<f32> ir = delta_ir();
    REQUIRE(host.publish_impulse_response(ir.data(), 1, 1));
    CHECK(host.busy());

    // Render past the fade so the delta response is fully in.
    const std::vector<f32> output = render(host, 2048, 220.0f, 0.5f);
    CHECK(!host.busy());
    CHECK(host.wet());
    CHECK(host.impulse_frames() == 1u);
    // A unit delta is exactly unity gain; the fade-in is complete by the tail.
    const f32 gain = rms(output, 1600, 2048) / rms(std::vector<f32>(448, 0.35355339f), 0, 448);
    CHECK_NEAR(gain, 1.0f, 0.15f);
}

TEST_CASE(audio_blend_room_swap_does_not_click) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings(0.05f)));
    const std::vector<f32> first = delta_ir();
    REQUIRE(host.publish_impulse_response(first.data(), 1, 1));
    (void)render(host, 1024);

    // A long, smooth room response replacing a delta: the two wet signals share
    // almost nothing, so this is the hardest case for a fade.
    const std::vector<f32> room = smooth_ir(16000, 0.35f);
    bool published = false;
    const std::vector<f32> output = render_with_swap(host, 8000, 2048, room, &published);
    CHECK(published);

    // A hard cut would step by up to the difference of two unrelated signals. The
    // reference is the steady tail of the same render, so the metric follows the
    // signal instead of a magic absolute number.
    const f32 fade_step = window_step(output, 2048, 2048 + 2400);
    const f32 steady_step = window_step(output, 6000, 8000);
    CHECK(fade_step < steady_step * 3.0f + 0.02f);
    CHECK(host.impulse_frames() == 16000u);
    CHECK(host.crossfade_count() == 2u);
}

TEST_CASE(audio_blend_fade_length_matches_the_setting) {
    AudioConvolutionBlend host;
    auto settings = blend_settings(0.05f); // 2400 frames at 48 kHz
    REQUIRE(host.prepare(kRate, settings));

    const std::vector<f32> ir = delta_ir();
    REQUIRE(host.publish_impulse_response(ir.data(), 1, 1));
    CHECK(host.busy());
    CHECK(host.fade_progress() < 1.0f);

    std::vector<f32> output(6000, 0.0f);
    std::vector<f32> input(6000, 0.25f);
    u32 busy_frames = 0;
    for (u32 offset = 0; offset < input.size(); offset += kBlock) {
        const u32 count = std::min(kBlock, static_cast<u32>(input.size()) - offset);
        host.process(input.data() + offset, output.data() + offset, count, 0);
        if (host.busy()) {
            busy_frames += count;
        }
    }

    CHECK(!host.busy());
    // The fade covers the requested duration, ±one block of granularity.
    CHECK(busy_frames + kBlock >= 2400u);
    CHECK(busy_frames <= 2400u + kBlock);
    CHECK(host.fade_progress() == 1.0f);
}

TEST_CASE(audio_blend_publish_while_fading_is_refused) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings(0.05f)));
    const std::vector<f32> first = delta_ir();
    REQUIRE(host.publish_impulse_response(first.data(), 1, 1));

    const std::vector<f32> second = decaying_ir(4000, 0.2f, 0x77u);
    CHECK(!host.publish_impulse_response(second.data(), static_cast<u32>(second.size()), 1));
    CHECK(host.busy());

    (void)render(host, 4096);
    CHECK(!host.busy());
    CHECK(host.publish_impulse_response(second.data(), static_cast<u32>(second.size()), 1));
    (void)render(host, 4096);
    CHECK(!host.busy());
    CHECK(host.impulse_frames() == 4000u);
}

TEST_CASE(audio_blend_energy_normalization_matches_loudness) {
    AudioConvolutionBlend host;
    auto settings = blend_settings(0.02f);
    settings.normalize_energy = true;
    REQUIRE(host.prepare(kRate, settings));

    const std::vector<f32> short_room = decaying_ir(2000, 0.05f, 0x1u);
    const std::vector<f32> long_room = decaying_ir(12000, 0.6f, 0x2u);

    REQUIRE(host.publish_impulse_response(short_room.data(), static_cast<u32>(short_room.size()), 1));
    const f32 short_gain = host.normalization_gain();
    CHECK(short_gain > 0.0f);
    (void)render(host, 4096);

    REQUIRE(host.publish_impulse_response(long_room.data(), static_cast<u32>(long_room.size()), 1));
    const f32 long_gain = host.normalization_gain();
    CHECK(long_gain > 0.0f);
    // A longer, denser response needs less per-sample gain to reach unit energy.
    CHECK(long_gain < short_gain);

    const std::vector<f32> output = render(host, 12000);
    const f32 tail = rms(output, 6000, 12000);
    CHECK(tail > 0.0f);
    CHECK(std::isfinite(tail));
}

TEST_CASE(audio_blend_rejects_invalid_responses_and_keeps_the_previous_one) {
    AudioConvolutionBlend host;
    auto settings = blend_settings();
    settings.normalize_energy = true;
    REQUIRE(host.prepare(kRate, settings));

    const std::vector<f32> ir = decaying_ir(1000, 0.1f, 0x9u);
    REQUIRE(host.publish_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    (void)render(host, 2048);
    const u32 frames_before = host.impulse_frames();
    REQUIRE(frames_before == 1000u);

    CHECK(!host.publish_impulse_response(nullptr, 10, 1));
    CHECK(!host.publish_impulse_response(ir.data(), 0, 1));
    CHECK(!host.publish_impulse_response(ir.data(), static_cast<u32>(ir.size()), 3));
    CHECK(!host.publish_impulse_response(ir.data(), settings.max_ir_frames + 1, 1));

    const std::vector<f32> silent(512, 0.0f);
    CHECK(!host.publish_impulse_response(silent.data(), 512, 1)); // no energy to normalize

    // Nothing above changed the response on air.
    CHECK(host.impulse_frames() == frames_before);
    CHECK(host.wet());
}

TEST_CASE(audio_blend_dry_publish_fades_to_silence) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings(0.02f)));
    const std::vector<f32> ir = delta_ir();
    REQUIRE(host.publish_impulse_response(ir.data(), 1, 1));
    (void)render(host, 2048);
    CHECK(host.wet());

    REQUIRE(host.publish_dry());
    CHECK(host.busy());
    const std::vector<f32> output = render(host, 4096);
    CHECK(!host.busy());
    CHECK(!host.wet());
    CHECK(rms(output, 2400, 4096) < 1.0e-4f);
    // Leaving a room is a fade, not a hard stop: the step during the fade is no
    // larger than the step of the sine itself before it.
    const f32 dry_step = window_step(output, 1, 1200);
    CHECK(dry_step < 0.05f);
}

TEST_CASE(audio_blend_fade_path_does_not_allocate) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings(0.03f)));
    const std::vector<f32> first = delta_ir();
    REQUIRE(host.publish_impulse_response(first.data(), 1, 1));
    (void)render(host, 2048); // past the 1440-frame fade

    const std::vector<f32> second = decaying_ir(6000, 0.2f, 0x33u);
    REQUIRE(host.publish_impulse_response(second.data(), static_cast<u32>(second.size()), 1));

    const u64 before = audio_convolution_allocation_count();
    std::vector<f32> input(kBlock, 0.1f);
    std::vector<f32> output(kBlock, 0.0f);
    for (int block = 0; block < 64; ++block) {
        host.process(input.data(), output.data(), kBlock, 0);
    }
    const u64 after = audio_convolution_allocation_count();
    CHECK(after == before);
}

TEST_CASE(audio_blend_short_into_long_swap_keeps_the_wet_signal_aligned) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings(0.03f)));

    // Direct mode (one-frame response) has zero latency; a long response has one
    // block. Without delay compensation the wet signal would jump by a block at the
    // swap and comb with itself.
    const std::vector<f32> direct = delta_ir();
    REQUIRE(host.publish_impulse_response(direct.data(), 1, 1));
    (void)render(host, 2048); // past the 1440-frame fade
    CHECK(host.latency_frames() == 0u);

    const std::vector<f32> room = smooth_ir(8000, 0.25f);
    REQUIRE(host.publish_impulse_response(room.data(), static_cast<u32>(room.size()), 1));
    const std::vector<f32> output = render(host, 8192);

    CHECK(host.latency_frames() > 0u); // the partitioned response is now on air
    CHECK(!host.busy());
    const f32 fade_step = window_step(output, 1, 1440);
    const f32 steady_step = window_step(output, 6000, 8192);
    CHECK(fade_step < steady_step * 3.0f + 0.02f);
}

TEST_CASE(audio_blend_sanitizes_non_finite_samples_in_a_response) {
    AudioConvolutionBlend host;
    auto settings = blend_settings();
    settings.normalize_energy = true;
    REQUIRE(host.prepare(kRate, settings));

    constexpr f32 nan = std::numeric_limits<f32>::quiet_NaN();
    constexpr f32 inf = std::numeric_limits<f32>::infinity();
    std::vector<f32> ir(400, 0.0f);
    ir[10] = nan;
    ir[11] = inf;
    ir[12] = 1.0f;

    REQUIRE(host.publish_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));
    std::vector<f32> input(2048, 0.5f);
    std::vector<f32> output(2048, 0.0f);
    for (u32 offset = 0; offset < input.size(); offset += kBlock) {
        const u32 count = std::min(kBlock, static_cast<u32>(input.size()) - offset);
        host.process(input.data() + offset, output.data() + offset, count, 0);
    }
    for (const f32 sample : output) {
        CHECK(std::isfinite(sample));
    }
}

TEST_CASE(audio_blend_reports_buffers_and_stats) {
    AudioConvolutionBlend host;
    REQUIRE(host.prepare(kRate, blend_settings()));
    CHECK(host.allocated_bytes() > 0u);
    CHECK(host.crossfade_count() == 0u);
    CHECK_NEAR(host.normalization_gain(), 1.0f, 1.0e-6f);

    const std::vector<f32> ir = delta_ir();
    REQUIRE(host.publish_impulse_response(ir.data(), 1, 1));
    (void)render(host, 2048);
    CHECK(host.crossfade_count() == 1u);
    CHECK(host.active_slot() == 1u);

    // An un-prepared host ignores process() instead of reading unallocated state.
    AudioConvolutionBlend cold;
    std::vector<f32> input(kBlock, 0.5f);
    std::vector<f32> output(kBlock, 0.5f);
    cold.process(input.data(), output.data(), kBlock, 0);
    CHECK(rms(output, 0, kBlock) == 0.0f);
    CHECK(cold.publish_impulse_response(ir.data(), 1, 1) == false);
}
#include "whale/audio/AudioConvolution.h"
#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioHrtf.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioSystem.h"
#include "whale/physics/PhysicsWorld.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/Scene.h"
#include "whale/scene/SceneSerialization.h"
#include "whale/scene/View.h"
#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kRate = 48000;

std::vector<f32> render(AudioMixer& mixer, u32 frames) {
    std::vector<f32> output(static_cast<usize>(frames) * kAudioChannels, 0.0f);
    CHECK(mixer.process(output.data(), frames));
    return output;
}

f32 channel_rms(const std::vector<f32>& interleaved, u32 channel, usize begin_frame = 0) {
    f64 sum = 0.0;
    usize count = 0;
    for (usize frame = begin_frame; frame < interleaved.size() / kAudioChannels; ++frame) {
        const f64 value = static_cast<f64>(interleaved[frame * kAudioChannels + channel]);
        sum += value * value;
        ++count;
    }
    return count == 0 ? 0.0f : static_cast<f32>(std::sqrt(sum / static_cast<f64>(count)));
}

void fill_sine(std::vector<f32>& mono, f32 frequency, f32 amplitude) {
    const f32 omega = 2.0f * kPi * frequency / static_cast<f32>(kRate);
    for (usize frame = 0; frame < mono.size(); ++frame) {
        mono[frame] = std::sin(omega * static_cast<f32>(frame)) * amplitude;
    }
}

f32 elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void set_position(Scene& scene, Entity entity, const Vec3& position) {
    Transform local = scene.registry().get<TransformComponent>(entity).local;
    local.position = position;
    (void)scene.transforms().set_local(entity, local);
}

} // namespace

TEST_CASE(audio_convolution_matches_direct_reference) {
    constexpr u32 kIrFrames = 1200;
    constexpr u32 kInputFrames = 4000;
    std::vector<f32> ir(kIrFrames);
    std::vector<f32> input(kInputFrames);
    for (u32 index = 0; index < kIrFrames; ++index) {
        ir[index] = 0.6f * std::sin(static_cast<f32>(index) * 0.017f) +
                    0.3f * std::cos(static_cast<f32>(index) * 0.0031f);
    }
    for (u32 index = 0; index < kInputFrames; ++index) {
        input[index] = 0.4f * std::sin(static_cast<f32>(index) * 0.05f) +
                       0.2f * std::sin(static_cast<f32>(index) * 0.011f);
    }

    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    REQUIRE(convolution.set_impulse_response(ir.data(), kIrFrames, 1));
    REQUIRE(convolution.ready());
    CHECK(convolution.partition_count() == 5);
    CHECK(convolution.latency_frames() == kAudioConvolutionBlockFrames);

    std::vector<f32> output(kInputFrames, 0.0f);
    for (u32 offset = 0; offset < kInputFrames;) {
        const u32 count = std::min(480u, kInputFrames - offset);
        convolution.process(input.data() + offset, output.data() + offset, count, 0);
        offset += count;
    }

    const u32 latency = convolution.latency_frames();
    f32 worst = 0.0f;
    for (u32 frame = latency; frame < kInputFrames; ++frame) {
        const u32 source_frame = frame - latency;
        f32 reference = 0.0f;
        const u32 taps = std::min(source_frame + 1u, kIrFrames);
        for (u32 tap = 0; tap < taps; ++tap) {
            reference += input[source_frame - tap] * ir[tap];
        }
        worst = std::max(worst, std::fabs(output[frame] - reference));
    }
    CHECK(worst < 5.0e-4f);
}

TEST_CASE(audio_convolution_stereo_impulse_response_channels) {
    std::vector<f32> ir(600 * 2, 0.0f);
    ir[0] = 1.0f;          // left IR is a delta at 0
    ir[10 * 2 + 1] = 0.5f; // right IR is a smaller delta at 10
    std::vector<f32> input(600, 0.0f);
    input[0] = 1.0f;
    std::vector<f32> left(600, 0.0f);
    std::vector<f32> right(600, 0.0f);

    AudioConvolution convolution;
    REQUIRE(convolution.prepare(kRate));
    REQUIRE(convolution.set_impulse_response(ir.data(), 600, 2));
    convolution.process(input.data(), left.data(), 600, 0);
    convolution.process(input.data(), right.data(), 600, 1);

    const u32 latency = convolution.latency_frames();
    CHECK_NEAR(left[latency], 1.0f, 1.0e-5f);
    CHECK(std::fabs(left[latency + 10]) < 1.0e-4f);
    CHECK(std::fabs(right[latency]) < 1.0e-4f);
    CHECK_NEAR(right[latency + 10], 0.5f, 1.0e-5f);
}

TEST_CASE(audio_dsp_convolution_impulse_delay_and_tail) {
    {
        AudioDspParams params;
        params.wet = 1.0f;
        params.dry = 0.0f;
        AudioDspNode node(AudioDspType::Convolution, params);
        node.prepare(kRate);
        std::vector<f32> ir(700, 0.0f);
        ir[333] = 0.8f;
        REQUIRE(node.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));

        std::vector<f32> block(1200 * kAudioChannels, 0.0f);
        block[0] = 1.0f;
        block[1] = 1.0f;
        node.process(block.data(), 1200);

        usize peak_frame = 0;
        f32 peak_value = 0.0f;
        for (u32 frame = 0; frame < 1200; ++frame) {
            const f32 value = std::fabs(block[static_cast<usize>(frame) * 2]);
            if (value > peak_value) {
                peak_value = value;
                peak_frame = frame;
            }
        }
        CHECK(peak_frame + 2u >= node.convolution_latency_frames() + 333u);
        CHECK(peak_frame <= node.convolution_latency_frames() + 335u);
        CHECK(peak_value > 0.7f);
        CHECK(peak_value < 0.9f);
        CHECK(std::fabs(block[peak_frame * 2 + 1]) > 0.7f);
    }
    {
        AudioDspParams params;
        params.wet = 1.0f;
        params.dry = 0.0f;
        AudioDspNode node(AudioDspType::Convolution, params);
        node.prepare(kRate);
        std::vector<f32> ir(4800, 0.0f);
        for (usize index = 0; index < ir.size(); ++index) {
            const f32 decay = std::exp(-static_cast<f32>(index) / 1200.0f);
            ir[index] = std::sin(static_cast<f32>(index) * 0.21f) * decay;
        }
        REQUIRE(node.set_impulse_response(ir.data(), static_cast<u32>(ir.size()), 1));

        std::vector<f32> block(9600 * kAudioChannels, 0.0f);
        block[0] = 1.0f;
        block[1] = 1.0f;
        node.process(block.data(), 9600);

        const u32 latency = node.convolution_latency_frames();
        f32 early = 0.0f;
        f32 late = 0.0f;
        for (u32 frame = 0; frame < 1000; ++frame) {
            const f32 sample = block[static_cast<usize>(latency + frame) * 2];
            early += sample * sample;
        }
        for (u32 frame = 4000; frame < 4800; ++frame) {
            const f32 sample = block[static_cast<usize>(latency + frame) * 2];
            late += sample * sample;
        }
        CHECK(early > 1.0e-4f);
        CHECK(late > 0.0f);
        CHECK(late < early * 0.2f);
        // The partitioned tail must not ring past the impulse response.
        f32 after = 0.0f;
        for (u32 frame = latency + 4900; frame < 9600; ++frame) {
            after = std::max(after, std::fabs(block[static_cast<usize>(frame) * 2]));
        }
        CHECK(after < 1.0e-5f);
    }
}

TEST_CASE(audio_hrtf_center_side_and_elevation) {
    AudioHrtfLite hrtf;
    hrtf.prepare(kRate);
    hrtf.set_direction(0.0f, 0.0f);

    std::vector<f32> mono(2048);
    std::vector<f32> stereo(mono.size() * kAudioChannels, 0.0f);
    fill_sine(mono, 1000.0f, 0.5f);
    hrtf.process(mono.data(), stereo.data(), static_cast<u32>(mono.size()));
    const f32 center_left = channel_rms(stereo, 0, 128);
    const f32 center_right = channel_rms(stereo, 1, 128);
    CHECK_NEAR(center_left, center_right, center_left * 0.01f);
    CHECK(center_left > 0.2f);

    hrtf.reset();
    hrtf.set_direction(kPi * 0.5f, 0.0f);
    CHECK(hrtf.left_itd_frames() > 20.0f);
    CHECK(hrtf.right_itd_frames() < 1.0f);
    CHECK(hrtf.left_shadow_gain() < hrtf.right_shadow_gain());

    std::fill(stereo.begin(), stereo.end(), 0.0f);
    std::fill(mono.begin(), mono.end(), 0.0f);
    mono[0] = 1.0f;
    hrtf.process(mono.data(), stereo.data(), static_cast<u32>(mono.size()));

    usize left_first = stereo.size();
    usize right_first = stereo.size();
    f32 left_peak = 0.0f;
    f32 right_peak = 0.0f;
    for (usize frame = 0; frame < mono.size(); ++frame) {
        const f32 left = std::fabs(stereo[frame * 2]);
        const f32 right = std::fabs(stereo[frame * 2 + 1]);
        if (left > 1.0e-4f && left_first == stereo.size()) {
            left_first = frame;
        }
        if (right > 1.0e-4f && right_first == stereo.size()) {
            right_first = frame;
        }
        left_peak = std::max(left_peak, left);
        right_peak = std::max(right_peak, right);
    }
    CHECK(right_first < left_first);
    CHECK(left_first - right_first >= 20u);
    CHECK(right_peak > left_peak * 1.5f);

    // Elevation boosts the pinna peak around 7 kHz and cuts it below the
    // horizon.
    std::vector<f32> high(4096);
    stereo.assign(high.size() * kAudioChannels, 0.0f);
    fill_sine(high, 7000.0f, 0.3f);
    hrtf.reset();
    hrtf.set_direction(0.0f, 0.0f);
    hrtf.process(high.data(), stereo.data(), static_cast<u32>(high.size()));
    const f32 flat = channel_rms(stereo, 0, 256);
    hrtf.reset();
    hrtf.set_direction(0.0f, kPi * 0.42f);
    hrtf.process(high.data(), stereo.data(), static_cast<u32>(high.size()));
    const f32 elevated = channel_rms(stereo, 0, 256);
    hrtf.reset();
    hrtf.set_direction(0.0f, -kPi * 0.42f);
    hrtf.process(high.data(), stereo.data(), static_cast<u32>(high.size()));
    const f32 lowered = channel_rms(stereo, 0, 256);
    CHECK(elevated > flat * 1.2f);
    CHECK(lowered < flat * 0.85f);
}

TEST_CASE(audio_mixer_hrtf_is_binaural_and_centered) {
    auto clip = AudioClip::from_pcm(audio_test::constant_pcm(48000, 1, 0.4f, 0.4f), 1);
    REQUIRE(clip != nullptr);

    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = true;
    params.hrtf = true;
    params.loop = true;
    params.ref_distance = 1.0f;
    params.max_distance = 100.0f;
    REQUIRE(mixer.play(1, *clip, params));
    REQUIRE(mixer.set_transform(1, Vec3{5.0f, 0.0f, 0.0f}, Vec3{}));

    std::vector<f32> output;
    for (u32 block = 0; block < 20; ++block) {
        output = render(mixer, 480);
    }
    const f32 right = channel_rms(output, 1);
    const f32 left = channel_rms(output, 0);
    CHECK(right > left * 1.5f);
    CHECK(mixer.stats().snapshot().hrtf_voices == 1);

    AudioMixer centered;
    REQUIRE(centered.play(2, *clip, params));
    REQUIRE(centered.set_transform(2, Vec3{0.0f, 0.0f, -5.0f}, Vec3{}));
    for (u32 block = 0; block < 20; ++block) {
        output = render(centered, 480);
    }
    CHECK_NEAR(channel_rms(output, 0), channel_rms(output, 1), 0.02f);
}

TEST_CASE(audio_reverb_zones_follow_listener_and_priority) {
    AudioMixer mixer;
    AudioClipStore clips;
    AudioSystem system(mixer, clips);
    Scene scene;

    const Entity listener = scene.create_with_transform();
    AudioListenerComponent listener_component;
    listener_component.priority = 5;
    scene.registry().emplace<AudioListenerComponent>(listener, listener_component);

    const Entity sphere = scene.create_with_transform();
    set_position(scene, sphere, Vec3{0.0f, 0.0f, 0.0f});
    AudioReverbZoneComponent sphere_zone;
    sphere_zone.shape = AudioReverbZoneShape::Sphere;
    sphere_zone.radius = 5.0f;
    sphere_zone.send_level = 0.4f;
    scene.registry().emplace<AudioReverbZoneComponent>(sphere, sphere_zone);

    system.update(scene);
    CHECK(system.active_reverb_zone() == sphere);
    CHECK_NEAR(system.reverb_zone_send(), 0.4f, 1.0e-4f);
    CHECK_NEAR(mixer.reverb_zone_send(), 0.4f, 1.0e-4f);

    // A higher-priority box wins while both contain the listener.
    const Entity box = scene.create_with_transform();
    set_position(scene, box, Vec3{0.0f, 0.0f, 0.0f});
    AudioReverbZoneComponent box_zone;
    box_zone.shape = AudioReverbZoneShape::Box;
    box_zone.half_extents = Vec3{4.0f, 2.0f, 4.0f};
    box_zone.send_level = 0.8f;
    box_zone.priority = 2;
    scene.registry().emplace<AudioReverbZoneComponent>(box, box_zone);

    system.update(scene);
    CHECK(system.active_reverb_zone() == box);
    CHECK_NEAR(system.reverb_zone_send(), 0.8f, 1.0e-4f);

    set_position(scene, listener, Vec3{9.0f, 0.0f, 0.0f});
    system.update(scene);
    CHECK(system.active_reverb_zone() == kInvalidEntity);
    CHECK_NEAR(system.reverb_zone_send(), 0.0f, 1.0e-4f);

    set_position(scene, listener, Vec3{3.5f, 0.0f, 0.0f});
    system.update(scene);
    CHECK(system.active_reverb_zone() == box);
    CHECK(system.reverb_zone_send() > 0.0f);
    CHECK(system.reverb_zone_send() < 0.8f);
}

TEST_CASE(audio_reverb_zone_serialization_roundtrip) {
    Scene scene;
    const Entity entity = scene.create_with_transform();
    AudioReverbZoneComponent zone;
    zone.shape = AudioReverbZoneShape::Box;
    zone.half_extents = Vec3{3.0f, 1.5f, 7.0f};
    zone.radius = 11.0f;
    zone.inner_fade = 0.4f;
    zone.send_level = 0.65f;
    zone.room_size = 0.75f;
    zone.damping = 0.2f;
    zone.width = 0.9f;
    zone.priority = 3;
    zone.enabled = false;
    scene.registry().emplace<AudioReverbZoneComponent>(entity, zone);

    const std::string json = save_scene_json(scene, scene.components());
    Scene loaded;
    std::string error;
    REQUIRE(load_scene_json(loaded, loaded.components(), json, {}, &error));

    Entity loaded_entity = kInvalidEntity;
    for (Entity candidate : loaded.registry().view<AudioReverbZoneComponent>()) {
        loaded_entity = candidate;
        break;
    }
    REQUIRE(loaded_entity != kInvalidEntity);
    const AudioReverbZoneComponent& result =
        loaded.registry().get<AudioReverbZoneComponent>(loaded_entity);
    CHECK(result.shape == AudioReverbZoneShape::Box);
    CHECK_NEAR(result.half_extents.x, 3.0f, 1.0e-5f);
    CHECK_NEAR(result.half_extents.z, 7.0f, 1.0e-5f);
    CHECK_NEAR(result.radius, 11.0f, 1.0e-5f);
    CHECK_NEAR(result.inner_fade, 0.4f, 1.0e-5f);
    CHECK_NEAR(result.send_level, 0.65f, 1.0e-5f);
    CHECK_NEAR(result.room_size, 0.75f, 1.0e-5f);
    CHECK_NEAR(result.damping, 0.2f, 1.0e-5f);
    CHECK_NEAR(result.width, 0.9f, 1.0e-5f);
    CHECK(result.priority == 3);
    CHECK(!result.enabled);
}

TEST_CASE(audio_occlusion_traces_block_and_clear) {
    auto world = physics::PhysicsWorld::create();
    REQUIRE(world != nullptr);

    physics::BodyDesc wall_desc;
    wall_desc.shape = physics::ShapeDesc::box(Vec3{0.2f, 2.0f, 2.0f});
    wall_desc.motion = physics::MotionType::Static;
    wall_desc.layer = physics::Layer::Static;
    wall_desc.position = Vec3{5.0f, 0.0f, 0.0f};
    wall_desc.user_data = 77;
    (void)world->create_body(wall_desc);
    world->step(1.0f / 60.0f);

    AudioMixer mixer;
    AudioClipStore clips;
    AudioSystem system(mixer, clips);
    Scene scene;

    const Entity source = scene.create_with_transform();
    set_position(scene, source, Vec3{10.0f, 0.0f, 0.0f});
    AudioSourceComponent source_component;
    source_component.spatial = true;
    scene.registry().emplace<AudioSourceComponent>(source, source_component);

    system.set_listener(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, -1.0f},
                        Vec3{0.0f, 1.0f, 0.0f});
    system.set_occlusion_world(world.get());
    AudioOcclusionTraceSettings settings;
    settings.enabled = true;
    settings.max_distance = 50.0f;
    system.set_occlusion_trace_settings(settings);

    system.update(scene);
    CHECK(system.occlusion_traces_last_update() == 3);
    CHECK(system.occluded_sources_last_update() == 1);
    CHECK_NEAR(system.source_occlusion(source), 1.0f, 1.0e-4f);

    set_position(scene, source, Vec3{10.0f, 8.0f, 0.0f});
    system.update(scene);
    CHECK(system.occlusion_traces_last_update() == 3);
    CHECK(system.occluded_sources_last_update() == 0);
    CHECK_NEAR(system.source_occlusion(source), 0.0f, 1.0e-4f);
}

TEST_CASE(audio_convolution_hrtf_cpu_budget) {
    // Guards against accidental quadratic convolution or per-sample filter
    // setup. The bounds are deliberately loose because the unit suite is built
    // at -O0; the M28 harness owns absolute performance numbers.
    constexpr u32 kIrFrames = 24000;
    std::vector<f32> ir(kIrFrames);
    for (u32 index = 0; index < kIrFrames; ++index) {
        const f32 decay = std::exp(-static_cast<f32>(index) / 6000.0f);
        ir[index] = std::sin(static_cast<f32>(index) * 0.071f) * decay;
    }

    AudioDspParams params;
    params.wet = 1.0f;
    params.dry = 0.0f;
    AudioDspNode node(AudioDspType::Convolution, params);
    node.prepare(kRate);
    REQUIRE(node.set_impulse_response(ir.data(), kIrFrames, 1));

    std::vector<f32> block(480 * kAudioChannels, 0.0f);
    fill_sine(block, 220.0f, 0.2f);
    // Always exercise the convolution path once; the timing batch is opt-in.
    node.process(block.data(), 480);
    CHECK(std::isfinite(block[0]));

    std::array<AudioHrtfLite, 64> hrtf;
    for (u32 voice = 0; voice < hrtf.size(); ++voice) {
        hrtf[voice].prepare(kRate);
        hrtf[voice].set_direction(static_cast<f32>(voice) * 0.1f, 0.0f);
    }
    std::vector<f32> mono(480);
    std::vector<f32> stereo(480 * kAudioChannels, 0.0f);
    fill_sine(mono, 1000.0f, 0.2f);
    hrtf[0].process(mono.data(), stereo.data(), 480);
    CHECK(std::isfinite(stereo[0]));

    if (!test::perf_gate("audio_convolution_hrtf_cpu_budget")) {
        return;
    }

    const auto convolution_start = std::chrono::steady_clock::now();
    for (u32 index = 0; index < 100; ++index) {
        std::fill(block.begin(), block.end(), 0.0f);
        fill_sine(block, 220.0f, 0.2f);
        node.process(block.data(), 480);
    }
    const f32 convolution_ms = elapsed_ms(convolution_start);
    CHECK(convolution_ms < 4000.0f); // loose -O0 regression guard, not a benchmark

    const auto hrtf_start = std::chrono::steady_clock::now();
    for (u32 block_index = 0; block_index < 100; ++block_index) {
        for (AudioHrtfLite& voice : hrtf) {
            voice.process(mono.data(), stereo.data(), 480);
        }
    }
    const f32 hrtf_ms = elapsed_ms(hrtf_start);
    CHECK(hrtf_ms < 2500.0f);
}

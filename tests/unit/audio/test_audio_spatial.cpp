#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"
#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/AudioSpatial.h"
#include "whale/audio/AudioSynth.h"
#include "whale/audio/graph/GraphAsset.h"
#include "whale/audio/graph/GraphRuntime.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::sgraph;

namespace {

constexpr u32 kRate = 48000;

f32 peak(const std::vector<f32>& samples) {
    f32 value = 0.0f;
    for (f32 sample : samples) {
        value = std::max(value, std::fabs(sample));
    }
    return value;
}

f64 rms(const std::vector<f32>& samples, usize begin, usize end) {
    if (begin >= end || end > samples.size()) {
        return 0.0;
    }
    f64 sum = 0.0;
    for (usize index = begin; index < end; ++index) {
        const f64 value = static_cast<f64>(samples[index]);
        sum += value * value;
    }
    return std::sqrt(sum / static_cast<f64>(end - begin));
}

u32 pcm_hash(const std::vector<f32>& samples) {
    u32 hash = 2166136261u;
    for (f32 sample : samples) {
        u32 bits = 0;
        std::memcpy(&bits, &sample, sizeof(bits));
        hash ^= bits;
        hash *= 16777619u;
    }
    return hash;
}

std::vector<f32> render_mixer(AudioMixer& mixer, u32 frames, u32 block = 480) {
    std::vector<f32> output(static_cast<usize>(frames) * kAudioChannels, 0.0f);
    u32 offset = 0;
    while (offset < frames) {
        const u32 count = std::min(block, frames - offset);
        CHECK(mixer.process(output.data() + static_cast<usize>(offset) * kAudioChannels, count));
        offset += count;
    }
    return output;
}

bool finite_all(const std::vector<f32>& samples) {
    for (f32 sample : samples) {
        if (!std::isfinite(sample)) {
            return false;
        }
    }
    return true;
}

void set_sine_params(AudioSynthParams& params) {
    params.waveform = AudioSynthWaveform::Sine;
    params.gain_db = 0.0f;
    params.attack_seconds = 0.01f;
    params.decay_seconds = 0.02f;
    params.sustain = 0.5f;
    params.release_seconds = 0.05f;
    params.gain_smoothing_seconds = 0.0f;
    params.max_voices = 4;
}

// A listener at the origin looking down -Z with a source 10 m ahead.
AudioSpatialSource make_spatial_source() {
    AudioSpatialSource source;
    AudioSpatialConfig config;
    config.ref_distance = 1.0f;
    config.max_distance = 100.0f;
    source.set_config(config);
    AudioListener listener;
    listener.position = Vec3{};
    listener.forward = Vec3{0.0f, 0.0f, -1.0f};
    listener.up = Vec3{0.0f, 1.0f, 0.0f};
    source.set_listener(listener);
    source.set_position(Vec3{0.0f, 0.0f, -10.0f});
    return source;
}

AudioOccluder make_sphere_occluder(Vec3 center, f32 radius) {
    AudioOccluder occluder;
    occluder.shape = AudioOccluderShape::Sphere;
    occluder.center = center;
    occluder.radius = radius;
    return occluder;
}

AudioOccluder make_box_occluder(Vec3 center, Vec3 half_extents) {
    AudioOccluder occluder;
    occluder.shape = AudioOccluderShape::Box;
    occluder.center = center;
    occluder.half_extents = half_extents;
    return occluder;
}

} // namespace

TEST_CASE(audio_spatial_attenuation_pan_and_air) {
    AudioSpatialSource source;
    AudioSpatialConfig config;
    config.ref_distance = 1.0f;
    config.max_distance = 100.0f;
    config.rolloff = 1.0f;
    config.curve = AudioAttenuationCurve::Inverse;
    config.air_absorption_distance = 50.0f;
    source.set_config(config);

    AudioListener listener;
    listener.position = Vec3{0.0f, 0.0f, 0.0f};
    listener.forward = Vec3{0.0f, 0.0f, -1.0f};
    listener.up = Vec3{0.0f, 1.0f, 0.0f};
    source.set_listener(listener);

    source.set_position(Vec3{0.0f, 0.0f, -2.0f});
    AudioSpatialState center = source.update(1.0f / 60.0f);
    CHECK_NEAR(center.distance, 2.0, 1.0e-5);
    CHECK_NEAR(center.azimuth, 0.0, 1.0e-5);
    CHECK_NEAR(center.left_gain, 0.70710678, 1.0e-4);
    CHECK_NEAR(center.right_gain, 0.70710678, 1.0e-4);
    CHECK_NEAR(center.gain, 1.0f / (1.0f + (2.0f - 1.0f)), 1.0e-4);
    CHECK(center.air_cutoff_hz < 20000.0f);
    CHECK(center.air_cutoff_hz > 1500.0f);

    source.set_position(Vec3{2.0f, 0.0f, 0.0f});
    AudioSpatialState right = source.update(1.0f / 60.0f);
    CHECK(right.azimuth > 1.55f);
    CHECK(right.left_gain < 0.02f);
    CHECK(right.right_gain > 0.99f);

    source.set_position(Vec3{-2.0f, 0.0f, 0.0f});
    AudioSpatialState left = source.update(1.0f / 60.0f);
    CHECK(left.azimuth < -1.55f);
    CHECK(left.left_gain > 0.99f);
    CHECK(left.right_gain < 0.02f);

    source.set_position(Vec3{0.0f, 0.0f, -10.0f});
    AudioSpatialState near_state = source.update(1.0f / 60.0f);
    source.set_position(Vec3{0.0f, 0.0f, -60.0f});
    AudioSpatialState far_state = source.update(1.0f / 60.0f);
    CHECK(far_state.air_cutoff_hz < near_state.air_cutoff_hz);
    CHECK(far_state.gain < near_state.gain);

    // Receding motion lowers the Doppler rate; the default pitch is 1.
    source.set_position(Vec3{0.0f, 0.0f, -10.0f});
    source.set_velocity(Vec3{0.0f, 0.0f, -40.0f});
    AudioSpatialState receding = source.update(1.0f / 60.0f);
    CHECK(receding.doppler_rate < 1.0f);
    CHECK(receding.doppler_rate >= 0.5f);
}

TEST_CASE(audio_spatial_occlusion_smoothing_and_no_occluders) {
    AudioSpatialSource source;
    AudioSpatialConfig config;
    config.ref_distance = 1.0f;
    config.max_distance = 100.0f;
    config.occlusion_attack_seconds = 0.04f;
    config.occlusion_release_seconds = 0.18f;
    source.set_config(config);

    AudioListener listener;
    listener.position = Vec3{};
    listener.forward = Vec3{0.0f, 0.0f, -1.0f};
    source.set_listener(listener);
    source.set_position(Vec3{0.0f, 0.0f, -10.0f});

    const AudioSpatialState open = source.update(1.0f / 60.0f);
    source.set_occluders(nullptr, 0);
    const AudioSpatialState still_open = source.update(1.0f / 60.0f);
    CHECK_NEAR(open.occlusion, 0.0, 1.0e-9);
    CHECK_NEAR(still_open.occlusion, 0.0, 1.0e-9);
    CHECK_NEAR(still_open.gain, open.gain, 1.0e-6);

    AudioOccluder sphere;
    sphere.shape = AudioOccluderShape::Sphere;
    sphere.center = Vec3{0.0f, 0.0f, -5.0f};
    sphere.radius = 1.0f;
    source.set_occluders(&sphere, 1);

    const AudioSpatialState first = source.update(0.02f);
    CHECK(first.occluded);
    CHECK(first.occlusion > 0.0f);
    CHECK(first.occlusion < 1.0f);

    AudioSpatialState occluded = first;
    for (u32 step = 0; step < 40; ++step) {
        occluded = source.update(0.02f);
    }
    CHECK(occluded.occlusion > 0.99f);
    CHECK(occluded.low_pass_hz < 800.0f);
    CHECK(occluded.gain < open.gain * 0.5f);

    AudioOccluder box;
    box.shape = AudioOccluderShape::Box;
    box.center = Vec3{0.0f, 0.0f, -5.0f};
    box.half_extents = Vec3{1.0f, 1.0f, 0.5f};
    source.set_occluders(&box, 1);
    const AudioSpatialState box_state = source.update(0.02f);
    CHECK(box_state.occluded);
    CHECK(box_state.occlusion > 0.9f);

    // A sphere off the listener-source segment must not block.
    AudioOccluder off_axis;
    off_axis.shape = AudioOccluderShape::Sphere;
    off_axis.center = Vec3{5.0f, 0.0f, -5.0f};
    off_axis.radius = 1.0f;
    source.set_occluders(&off_axis, 1);
    AudioSpatialState clear = source.update(0.1f);
    for (u32 step = 0; step < 30; ++step) {
        clear = source.update(0.1f);
    }
    CHECK(!clear.occluded);
    CHECK(clear.occlusion < 0.01f);
    CHECK(clear.gain > open.gain * 0.98f);

    CHECK(AudioSpatialSource::segment_hits_sphere(Vec3{}, Vec3{0.0f, 0.0f, -4.0f}, Vec3{0.0f, 0.0f, -2.0f},
                                                  0.5f));
    CHECK(!AudioSpatialSource::segment_hits_sphere(Vec3{}, Vec3{0.0f, 0.0f, -4.0f}, Vec3{2.0f, 0.0f, -2.0f},
                                                   0.5f));
    CHECK(AudioSpatialSource::segment_hits_box(Vec3{}, Vec3{0.0f, 0.0f, -4.0f}, Vec3{0.0f, 0.0f, -2.0f},
                                               Vec3{0.25f, 0.25f, 0.25f}));
    CHECK(!AudioSpatialSource::segment_hits_box(Vec3{}, Vec3{0.0f, 0.0f, -4.0f}, Vec3{3.0f, 0.0f, -2.0f},
                                                Vec3{0.25f, 0.25f, 0.25f}));

    // NaN inputs must not poison the state or produce non-finite output.
    AudioSpatialConfig bad_config;
    bad_config.ref_distance = std::numeric_limits<f32>::quiet_NaN();
    bad_config.air_absorption_distance = std::numeric_limits<f32>::infinity();
    AudioSpatialSource bad;
    bad.set_config(bad_config);
    AudioListener bad_listener;
    bad_listener.position = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    bad.set_listener(bad_listener);
    bad.set_position(Vec3{0.0f, std::numeric_limits<f32>::infinity(), -1.0f});
    AudioOccluder bad_occluder;
    bad_occluder.center = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, -1.0f};
    bad.set_occluders(&bad_occluder, 1);
    const AudioSpatialState bad_state = bad.update(std::numeric_limits<f32>::quiet_NaN());
    CHECK(std::isfinite(bad_state.gain));
    CHECK(std::isfinite(bad_state.left_gain));
    CHECK(std::isfinite(bad_state.right_gain));
    CHECK(std::isfinite(bad_state.low_pass_hz));
    CHECK(std::isfinite(bad_state.occlusion));
}

TEST_CASE(audio_spatial_occluder_thickness_math) {
    const Vec3 start{0.0f, 0.0f, 0.0f};
    const Vec3 end{0.0f, 0.0f, -10.0f};

    // A segment through the centre of a sphere traverses the full diameter.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, end, Vec3{0.0f, 0.0f, -5.0f}, 1.0f), 2.0f,
               1.0e-4);
    // An off-centre chord is shorter: 2 * sqrt(r^2 - d^2).
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, end, Vec3{0.5f, 0.0f, -5.0f}, 1.0f),
               2.0f * std::sqrt(0.75f), 1.0e-4);
    // A miss has no thickness.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, end, Vec3{2.0f, 0.0f, -5.0f}, 1.0f), 0.0f,
               1.0e-6);
    // A grazing contact is still a hit but has no measurable thickness.
    CHECK(AudioSpatialSource::segment_hits_sphere(start, end, Vec3{1.0f, 0.0f, -5.0f}, 1.0f));
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, end, Vec3{1.0f, 0.0f, -5.0f}, 1.0f), 0.0f,
               1.0e-6);
    // An occluder behind the listener is not on the segment.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, end, Vec3{0.0f, 0.0f, 5.0f}, 1.0f), 0.0f,
               1.0e-6);
    // A zero-length segment has no traversal depth even inside the sphere.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, start, Vec3{}, 1.0f), 0.0f, 1.0e-6);
    // A zero-radius sphere is degenerate.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, end, Vec3{0.0f, 0.0f, -5.0f}, 0.0f), 0.0f,
               1.0e-6);
    // Non-finite input is rejected instead of producing NaN.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, Vec3{nan, 0.0f, -10.0f},
                                                            Vec3{0.0f, 0.0f, -5.0f}, 1.0f),
               0.0f, 1.0e-6);
    CHECK_NEAR(AudioSpatialSource::segment_thickness_sphere(start, end, Vec3{0.0f, 0.0f, -5.0f}, nan), 0.0f,
               1.0e-6);

    // A box traversal is the slab interval along the segment.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_box(start, end, Vec3{0.0f, 0.0f, -5.0f},
                                                         Vec3{1.0f, 1.0f, 0.5f}),
               1.0f, 1.0e-4);
    CHECK_NEAR(AudioSpatialSource::segment_thickness_box(start, end, Vec3{0.0f, 0.0f, -5.0f},
                                                         Vec3{0.25f, 0.25f, 0.25f}),
               0.5f, 1.0e-4);
    // A miss has no thickness.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_box(start, end, Vec3{3.0f, 0.0f, -5.0f},
                                                         Vec3{0.25f, 0.25f, 0.25f}),
               0.0f, 1.0e-6);
    // A zero-extent box is a point: it can be hit but has no thickness.
    CHECK(AudioSpatialSource::segment_hits_box(start, end, Vec3{0.0f, 0.0f, -5.0f}, Vec3{0.0f, 0.0f, 0.0f}));
    CHECK_NEAR(AudioSpatialSource::segment_thickness_box(start, end, Vec3{0.0f, 0.0f, -5.0f},
                                                         Vec3{0.0f, 0.0f, 0.0f}),
               0.0f, 1.0e-6);
    // A segment that starts on a corner of the box leaves it immediately.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_box(Vec3{1.0f, 1.0f, 1.0f}, Vec3{2.0f, 2.0f, 2.0f},
                                                         Vec3{}, Vec3{1.0f, 1.0f, 1.0f}),
               0.0f, 1.0e-6);
    // A box behind the listener is not on the segment.
    CHECK_NEAR(
        AudioSpatialSource::segment_thickness_box(start, end, Vec3{0.0f, 0.0f, 5.0f}, Vec3{1.0f, 1.0f, 0.5f}),
        0.0f, 1.0e-6);
}

TEST_CASE(audio_spatial_occlusion_oriented_box_thickness) {
    const Vec3 start{0.0f, 0.0f, 0.0f};
    const Vec3 end{0.0f, 0.0f, -10.0f};
    const Vec3 center{0.0f, 0.0f, -5.0f};
    const Vec3 extents{1.0f, 1.0f, 0.5f};
    const Quat identity = Quat::identity();

    // Identity is the v1 axis-aligned path, byte-identical to the helper.
    CHECK_NEAR(AudioSpatialSource::segment_thickness_oriented_box(start, end, center, extents, identity),
               AudioSpatialSource::segment_thickness_box(start, end, center, extents), 1.0e-6);

    // A 90-degree yaw turns the 2 m wide box edge-on: a ray down -Z now crosses
    // A 90-degree yaw puts the box local X extent (1 m) along world Z, so a
    // ray down -Z crosses 2 m instead of the axis-aligned 1 m.
    const Quat yaw = Quat::from_axis_angle(Vec3::unit_y(), 1.5707963267948966f);
    CHECK_NEAR(AudioSpatialSource::segment_thickness_oriented_box(start, end, center, extents, yaw), 2.0f,
               1.0e-4);
    CHECK(AudioSpatialSource::segment_hits_oriented_box(start, end, center, extents, yaw));

    // At x = 0.8 the axis-aligned box (half width 1) is crossed while the
    // rotated one (world half width 0.5 from its local Z) is missed.
    const Vec3 side_start{0.8f, 0.0f, 0.0f};
    const Vec3 side_end{0.8f, 0.0f, -10.0f};
    CHECK_NEAR(AudioSpatialSource::segment_thickness_box(side_start, side_end, center, extents), 1.0f,
               1.0e-4);
    CHECK_NEAR(AudioSpatialSource::segment_thickness_oriented_box(side_start, side_end, center, extents, yaw),
               0.0f, 1.0e-6);

    // Non-finite transforms never report a hit or a traversal.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!AudioSpatialSource::segment_hits_oriented_box(start, end, center, extents,
                                                         Quat{nan, 0.0f, 0.0f, 1.0f}));
    CHECK_NEAR(AudioSpatialSource::segment_thickness_oriented_box(start, end, center, extents,
                                                                  Quat{nan, 0.0f, 0.0f, 1.0f}),
               0.0f, 1.0e-6);
}

TEST_CASE(audio_spatial_occlusion_material_presets) {
    const AudioOccluderMaterialInfo fabric =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Fabric);
    const AudioOccluderMaterialInfo glass =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Glass);
    const AudioOccluderMaterialInfo generic =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Generic);
    const AudioOccluderMaterialInfo wood =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Wood);
    const AudioOccluderMaterialInfo concrete =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Concrete);
    const AudioOccluderMaterialInfo metal =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Metal);

    // The presets are ordered from light to dense in both channels.
    CHECK(fabric.hf_loss_db_per_meter < glass.hf_loss_db_per_meter);
    CHECK(glass.hf_loss_db_per_meter < generic.hf_loss_db_per_meter);
    CHECK(generic.hf_loss_db_per_meter < wood.hf_loss_db_per_meter);
    CHECK(wood.hf_loss_db_per_meter < concrete.hf_loss_db_per_meter);
    CHECK(concrete.hf_loss_db_per_meter < metal.hf_loss_db_per_meter);
    CHECK(fabric.level_loss_db_per_meter < generic.level_loss_db_per_meter);
    CHECK(generic.level_loss_db_per_meter < wood.level_loss_db_per_meter);
    CHECK(wood.level_loss_db_per_meter < concrete.level_loss_db_per_meter);
    CHECK(concrete.level_loss_db_per_meter < metal.level_loss_db_per_meter);
    // An unknown preset falls back to the generic one.
    const AudioOccluderMaterialInfo unknown =
        AudioSpatialSource::occluder_material_info(static_cast<AudioOccluderMaterial>(200));
    CHECK_NEAR(unknown.hf_loss_db_per_meter, generic.hf_loss_db_per_meter, 1.0e-6);
    CHECK_NEAR(unknown.level_loss_db_per_meter, generic.level_loss_db_per_meter, 1.0e-6);

    AudioOccluder occluder = make_sphere_occluder(Vec3{0.0f, 0.0f, -5.0f}, 1.0f);
    const auto depth_for = [&occluder](AudioOccluderMaterial material) {
        AudioSpatialSource source = make_spatial_source();
        occluder.material = material;
        source.set_occluders(&occluder, 1);
        return source.update(0.0f).occlusion_depth_db;
    };

    // The same geometry attenuates more with a denser material.
    const f32 fabric_depth = depth_for(AudioOccluderMaterial::Fabric);
    const f32 concrete_depth = depth_for(AudioOccluderMaterial::Concrete);
    const f32 metal_depth = depth_for(AudioOccluderMaterial::Metal);
    CHECK_NEAR(fabric_depth, fabric.hf_loss_db_per_meter * 2.0f, 1.0e-4);
    CHECK_NEAR(concrete_depth, concrete.hf_loss_db_per_meter * 2.0f, 1.0e-4);
    CHECK(fabric_depth < concrete_depth);
    CHECK(concrete_depth < metal_depth);

    // An explicit per-occluder coefficient overrides the preset.
    AudioSpatialSource explicit_source = make_spatial_source();
    AudioOccluder explicit_occluder = occluder;
    explicit_occluder.material = AudioOccluderMaterial::Metal;
    explicit_occluder.attenuation_db_per_meter = 10.0f;
    explicit_source.set_occluders(&explicit_occluder, 1);
    CHECK_NEAR(explicit_source.update(0.0f).occlusion_depth_db, 20.0f, 1.0e-4);

    // Zero high-frequency attenuation makes the primitive transparent to high
    // frequencies; the broadband channel is still the preset unless it is
    // also zeroed.
    AudioSpatialSource transparent_source = make_spatial_source();
    AudioOccluder transparent = occluder;
    transparent.material = AudioOccluderMaterial::Generic;
    transparent.attenuation_db_per_meter = 0.0f;
    transparent.level_loss_db_per_meter = 0.0f;
    transparent_source.set_occluders(&transparent, 1);
    const AudioSpatialState transparent_state = transparent_source.update(0.0f);
    CHECK_NEAR(transparent_state.occlusion_depth_db, 0.0f, 1.0e-6);
    CHECK_NEAR(transparent_state.occlusion, 0.0f, 1.0e-6);
    CHECK(transparent_state.occluded);
    AudioSpatialState transparent_smoothed = transparent_state;
    for (u32 step = 0; step < 200; ++step) {
        transparent_smoothed = transparent_source.update(0.02f);
    }
    CHECK_NEAR(transparent_smoothed.occlusion_level_loss_db, 0.0f, 1.0e-6);
    CHECK_NEAR(transparent_smoothed.occlusion_gain_db, 0.0f, 1.0e-6);

    // A material with a broadband loss adds to the occlusion gain. The level
    // loss is smoothed, so a single update with no time step reports zero.
    AudioSpatialSource concrete_source = make_spatial_source();
    AudioOccluder concrete_occluder = make_box_occluder(Vec3{0.0f, 0.0f, -5.0f}, Vec3{1.0f, 1.0f, 0.5f});
    concrete_occluder.material = AudioOccluderMaterial::Concrete;
    concrete_source.set_occluders(&concrete_occluder, 1);
    // The box is 1.0 m deep on the path (half extent 0.5 on Z).
    const f32 concrete_level = concrete.level_loss_db_per_meter * 1.0f;
    AudioSpatialState concrete_state = concrete_source.update(0.0f);
    CHECK_NEAR(concrete_state.occlusion_level_loss_db, 0.0f, 1.0e-6);
    CHECK_NEAR(concrete_state.occlusion_gain_db, 0.0f, 1.0e-6);

    AudioSpatialSource generic_source = make_spatial_source();
    AudioOccluder generic_occluder = concrete_occluder;
    generic_occluder.material = AudioOccluderMaterial::Generic;
    generic_occluder.attenuation_db_per_meter = 0.0f;
    generic_occluder.level_loss_db_per_meter = 0.0f;
    generic_source.set_occluders(&generic_occluder, 1);
    AudioSpatialState generic_state = generic_source.update(0.0f);
    CHECK_NEAR(generic_state.occlusion_level_loss_db, 0.0f, 1.0e-6);

    // Once smoothed, the material level loss is subtracted from the gain, and
    // it reaches its per-meter value for the 1.0 m traversal.
    AudioSpatialState smoothed = concrete_state;
    AudioSpatialState generic_smoothed = generic_state;
    for (u32 step = 0; step < 200; ++step) {
        smoothed = concrete_source.update(0.02f);
        generic_smoothed = generic_source.update(0.02f);
    }
    CHECK(smoothed.occlusion > 0.9f);
    CHECK_NEAR(smoothed.occlusion_level_loss_db, concrete_level, 1.0e-3);
    CHECK_NEAR(generic_smoothed.occlusion_level_loss_db, 0.0f, 1.0e-6);
    CHECK(smoothed.occlusion_gain_db < generic_smoothed.occlusion_gain_db - 1.0f);
    // The gain is exactly the smoothed factor part minus the level loss.
    CHECK_NEAR(smoothed.occlusion_gain_db,
               concrete_source.config().occlusion_gain_db * smoothed.occlusion -
                   smoothed.occlusion_level_loss_db,
               1.0e-4);

    // A light wall in front of a heavy one attenuates MORE than the heavy one
    // alone: both channels are per meter, so the stack adds. An averaged
    // model would have made it lose, which is the bug this pins down.
    AudioOccluder light = make_box_occluder(Vec3{0.0f, 0.0f, -3.0f}, Vec3{0.5f, 0.5f, 0.5f});
    light.material = AudioOccluderMaterial::Fabric;
    const AudioOccluder light_wall = light;
    AudioOccluder heavy = light;
    heavy.center = Vec3{0.0f, 0.0f, -7.0f};
    heavy.material = AudioOccluderMaterial::Metal;
    AudioSpatialSource heavy_source = make_spatial_source();
    heavy_source.set_occluders(&heavy, 1);
    AudioSpatialSource stack_source = make_spatial_source();
    const AudioOccluder stack_pair[2] = {light_wall, heavy};
    stack_source.set_occluders(stack_pair, 2);
    AudioSpatialState heavy_state = heavy_source.update(0.0f);
    AudioSpatialState stack_state = stack_source.update(0.0f);
    // The stack adds the fabric's 1.0 m * 4 dB/m on top of the metal's
    // 1.0 m * 24 dB/m. A weighted-average model would have produced LESS
    // than the metal alone, which is what this pins down.
    CHECK_NEAR(heavy_state.occlusion_depth_db, 24.0f, 1.0e-4);
    CHECK_NEAR(stack_state.occlusion_depth_db, 28.0f, 1.0e-4);
    CHECK(stack_state.occlusion_depth_db > heavy_state.occlusion_depth_db);
    CHECK(stack_state.occlusion_depth_db > heavy_state.occlusion_depth_db * 1.1f);

    // The level loss follows its own smoothing, so it can never step the gain
    // when a wall leaves the path: the first frames are the deliberate fast
    // attack, and the wall disappearing is a slow one-pole release instead of
    // dropping the whole material loss in one frame.
    AudioSpatialSource stepping = make_spatial_source();
    stepping.set_occluders(&heavy, 1);
    // Settle so the release phase is measured, not the attack.
    for (u32 step = 0; step < 300; ++step) {
        (void)stepping.update(1.0f / 60.0f);
    }
    const f32 settled_gain_db = stepping.state().occlusion_gain_db;
    REQUIRE(stepping.state().occlusion > 0.99f);
    REQUIRE(stepping.state().occlusion_level_loss_db > 11.0f);
    stepping.clear_occluders();
    f32 largest_release_step = 0.0f;
    AudioSpatialState previous = stepping.state();
    for (u32 step = 0; step < 240; ++step) {
        const AudioSpatialState current = stepping.update(1.0f / 60.0f);
        const f32 delta = std::fabs(current.occlusion_gain_db - previous.occlusion_gain_db);
        largest_release_step = std::max(largest_release_step, delta);
        previous = current;
    }
    // A one-pole release over 1/60 s moves the factor by about 31%, so the
    // gain can never jump by the whole level loss: the design it replaced
    // removed 12 dB in a single frame.
    CHECK(largest_release_step < 5.0f);
    CHECK(largest_release_step < settled_gain_db * -0.4f);
    CHECK(stepping.state().occlusion_level_loss_db < 0.01f);
    CHECK(stepping.state().occlusion < 0.01f);
    CHECK(stepping.state().occlusion_gain_db > -0.5f);
}

TEST_CASE(audio_spatial_occlusion_material_calibration) {
    AudioSpatialSource::reset_occluder_material_overrides();
    const AudioOccluderMaterialInfo builtin =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Concrete);

    const AudioOccluderMaterialInfo calibrated{3.0f, 1.5f};
    REQUIRE(AudioSpatialSource::set_occluder_material_info(AudioOccluderMaterial::Concrete, calibrated));
    CHECK(AudioSpatialSource::occluder_material_overridden(AudioOccluderMaterial::Concrete));
    const AudioOccluderMaterialInfo read =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Concrete);
    CHECK_NEAR(read.hf_loss_db_per_meter, 3.0, 1.0e-6);
    CHECK_NEAR(read.level_loss_db_per_meter, 1.5, 1.0e-6);

    // Only the calibrated preset changes; the others keep their built-in values.
    CHECK(!AudioSpatialSource::occluder_material_overridden(AudioOccluderMaterial::Wood));
    const AudioOccluderMaterialInfo wood =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Wood);
    CHECK(wood.hf_loss_db_per_meter > 0.0f);

    // A calibrated preset feeds the same geometric depth path: a 2 m sphere
    // traversal at 3 dB/m gives 6 dB.
    AudioSpatialSource source = make_spatial_source();
    AudioOccluder occluder = make_sphere_occluder(Vec3{0.0f, 0.0f, -5.0f}, 1.0f);
    occluder.material = AudioOccluderMaterial::Concrete;
    source.set_occluders(&occluder, 1);
    CHECK_NEAR(source.update(0.0f).occlusion_depth_db, 6.0, 1.0e-4);

    // Invalid inputs are rejected and leave the installed override untouched.
    CHECK(!AudioSpatialSource::set_occluder_material_info(
        AudioOccluderMaterial::Concrete,
        AudioOccluderMaterialInfo{std::numeric_limits<f32>::quiet_NaN(), 1.0f}));
    CHECK(!AudioSpatialSource::set_occluder_material_info(
        AudioOccluderMaterial::Concrete,
        AudioOccluderMaterialInfo{std::numeric_limits<f32>::infinity(), 1.0f}));
    CHECK(!AudioSpatialSource::set_occluder_material_info(AudioOccluderMaterial::Concrete,
                                                          AudioOccluderMaterialInfo{-1.0f, 1.0f}));
    CHECK(
        !AudioSpatialSource::set_occluder_material_info(static_cast<AudioOccluderMaterial>(200), calibrated));
    CHECK_NEAR(
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Concrete).hf_loss_db_per_meter, 3.0,
        1.0e-6);

    AudioSpatialSource::reset_occluder_material_overrides();
    const AudioOccluderMaterialInfo restored =
        AudioSpatialSource::occluder_material_info(AudioOccluderMaterial::Concrete);
    CHECK_NEAR(restored.hf_loss_db_per_meter, builtin.hf_loss_db_per_meter, 1.0e-6);
    CHECK(!AudioSpatialSource::occluder_material_overridden(AudioOccluderMaterial::Concrete));
}

TEST_CASE(audio_spatial_occlusion_aggregates_occluders) {
    AudioSpatialSource source = make_spatial_source();
    const AudioOccluder sphere = make_sphere_occluder(Vec3{0.0f, 0.0f, -3.0f}, 1.0f);
    const AudioOccluder box = make_box_occluder(Vec3{0.0f, 0.0f, -7.0f}, Vec3{1.0f, 1.0f, 0.5f});

    source.set_occluders(&sphere, 1);
    const f32 sphere_depth = source.update(0.0f).occlusion_depth_db;
    source.set_occluders(&box, 1);
    const f32 box_depth = source.update(0.0f).occlusion_depth_db;
    CHECK(sphere_depth > 0.0f);
    CHECK(box_depth > 0.0f);

    // Two occluders on the path add their optical depths.
    const AudioOccluder pair[2] = {sphere, box};
    source.set_occluders(pair, 2);
    const f32 pair_depth = source.update(0.0f).occlusion_depth_db;
    CHECK_NEAR(pair_depth, sphere_depth + box_depth, 1.0e-3);

    // The broadband level loss adds too, and it is not averaged away.
    source.set_occluders(pair, 2);
    (void)source.update(0.0f);
    f32 pair_level = 0.0f;
    for (u32 step = 0; step < 200; ++step) {
        pair_level = source.update(0.02f).occlusion_level_loss_db;
    }
    source.set_occluders(&sphere, 1);
    f32 only_sphere_level = 0.0f;
    for (u32 step = 0; step < 200; ++step) {
        only_sphere_level = source.update(0.02f).occlusion_level_loss_db;
    }
    CHECK(pair_level > only_sphere_level);

    // A thicker path attenuates more than a thinner one.
    const AudioOccluder thin = make_box_occluder(Vec3{0.0f, 0.0f, -5.0f}, Vec3{1.0f, 1.0f, 0.25f});
    const AudioOccluder thick = make_box_occluder(Vec3{0.0f, 0.0f, -5.0f}, Vec3{1.0f, 1.0f, 2.0f});
    source.set_occluders(&thin, 1);
    const f32 thin_depth = source.update(0.0f).occlusion_depth_db;
    source.set_occluders(&thick, 1);
    const f32 thick_depth = source.update(0.0f).occlusion_depth_db;
    CHECK(thick_depth > thin_depth * 4.0f);

    // The saturating curve never leaves [0, 1].
    AudioSpatialState saturated = source.update(0.02f);
    for (u32 step = 0; step < 200; ++step) {
        saturated = source.update(0.02f);
    }
    CHECK(saturated.occlusion > 0.999f);
    CHECK(saturated.occlusion <= 1.0f);
    CHECK(saturated.occlusion_cutoff_hz >= source.config().occlusion_min_cutoff_hz);
    CHECK(saturated.occlusion_cutoff_hz <= 20000.0f);
}

TEST_CASE(audio_spatial_occlusion_attack_and_release_smoothing) {
    AudioSpatialSource source;
    AudioSpatialConfig config;
    config.occlusion_attack_seconds = 0.04f;
    config.occlusion_release_seconds = 0.18f;
    source.set_config(config);
    AudioListener listener;
    listener.position = Vec3{};
    listener.forward = Vec3{0.0f, 0.0f, -1.0f};
    source.set_listener(listener);
    source.set_position(Vec3{0.0f, 0.0f, -10.0f});

    const AudioOccluder sphere = make_sphere_occluder(Vec3{0.0f, 0.0f, -5.0f}, 1.0f);
    source.set_occluders(&sphere, 1);

    const f32 depth = source.update(0.0f).occlusion_depth_db;
    REQUIRE(depth > 0.0f);
    const f32 raw_target = 1.0f - std::exp(-depth / config.occlusion_depth_reference_db);
    CHECK(raw_target > 0.99f);
    CHECK(raw_target < 1.0f);

    // The attack follows the one-pole exactly and stays below the target.
    const AudioSpatialState attacked = source.update(0.02f);
    CHECK_NEAR(attacked.occlusion, raw_target * (1.0f - std::exp(-0.02f / 0.04f)), 1.0e-5);
    f32 previous = attacked.occlusion;
    for (u32 step = 0; step < 60; ++step) {
        const AudioSpatialState next = source.update(0.02f);
        CHECK(next.occlusion >= previous);
        CHECK(next.occlusion <= raw_target + 1.0e-6f);
        previous = next.occlusion;
    }
    CHECK_NEAR(previous, raw_target, 1.0e-4);

    // The derived cutoff follows the smoothed factor. The gain subtracts the
    // smoothed broadband loss, so the attack frame already carries part of the
    // material loss (the blanket value for the 1.0 m metal traversal is 12 dB).
    CHECK_NEAR(attacked.occlusion_cutoff_hz, occlusion_cutoff_hz(attacked.occlusion), 1.0e-3);
    CHECK_NEAR(attacked.occlusion_gain_db,
               config.occlusion_gain_db * attacked.occlusion - attacked.occlusion_level_loss_db, 1.0e-4);
    CHECK(attacked.occlusion_level_loss_db > 0.0f);
    CHECK(attacked.occlusion_level_loss_db < 12.0f);
    CHECK_NEAR(attacked.low_pass_hz, std::min(attacked.air_cutoff_hz, attacked.occlusion_cutoff_hz), 1.0e-3);

    // The release uses the slower time constant and decays monotonically.
    source.clear_occluders();
    const AudioSpatialState released = source.update(0.02f);
    CHECK_NEAR(released.occlusion, previous * std::exp(-0.02f / 0.18f), 1.0e-5);
    previous = released.occlusion;
    for (u32 step = 0; step < 100; ++step) {
        const AudioSpatialState next = source.update(0.02f);
        CHECK(next.occlusion <= previous);
        CHECK(next.occlusion >= 0.0f);
        previous = next.occlusion;
    }
    CHECK(previous < 1.0e-3f);
}

TEST_CASE(audio_spatial_occlusion_zero_and_extreme_parameters) {
    const AudioOccluder sphere = make_sphere_occluder(Vec3{0.0f, 0.0f, -5.0f}, 1.0f);

    // A source at the listener position has no path to occlude.
    AudioSpatialSource at_listener = make_spatial_source();
    at_listener.set_position(Vec3{});
    at_listener.set_occluders(&sphere, 1);
    const AudioSpatialState listener_state = at_listener.update(0.02f);
    CHECK_NEAR(listener_state.occlusion_depth_db, 0.0f, 1.0e-6);
    CHECK_NEAR(listener_state.occlusion, 0.0f, 1.0e-6);
    CHECK(!listener_state.occluded);

    // A zero-radius sphere is a point: it is hit but has no optical depth.
    AudioSpatialSource point_source = make_spatial_source();
    const AudioOccluder point = make_sphere_occluder(Vec3{0.0f, 0.0f, -5.0f}, 0.0f);
    point_source.set_occluders(&point, 1);
    const AudioSpatialState point_state = point_source.update(0.02f);
    CHECK_NEAR(point_state.occlusion_depth_db, 0.0f, 1.0e-6);
    CHECK_NEAR(point_state.occlusion, 0.0f, 1.0e-6);

    // A zero-extent box is a point as well.
    AudioSpatialSource slab_source = make_spatial_source();
    const AudioOccluder slab = make_box_occluder(Vec3{0.0f, 0.0f, -5.0f}, Vec3{0.0f, 0.0f, 0.0f});
    slab_source.set_occluders(&slab, 1);
    const AudioSpatialState slab_state = slab_source.update(0.02f);
    CHECK_NEAR(slab_state.occlusion_depth_db, 0.0f, 1.0e-6);
    CHECK_NEAR(slab_state.occlusion, 0.0f, 1.0e-6);

    // An occluder behind the listener does not block the path.
    AudioSpatialSource behind_source = make_spatial_source();
    const AudioOccluder behind = make_sphere_occluder(Vec3{0.0f, 0.0f, 5.0f}, 1.0f);
    behind_source.set_occluders(&behind, 1);
    const AudioSpatialState behind_state = behind_source.update(0.02f);
    CHECK(!behind_state.occluded);
    CHECK_NEAR(behind_state.occlusion_depth_db, 0.0f, 1.0e-6);
    CHECK_NEAR(behind_state.occlusion, 0.0f, 1.0e-6);

    // Non-finite configuration and occluder fields stay finite.
    AudioSpatialConfig bad_config;
    bad_config.occlusion_depth_reference_db = std::numeric_limits<f32>::quiet_NaN();
    bad_config.occlusion_min_cutoff_hz = std::numeric_limits<f32>::infinity();
    bad_config.occlusion_gain_db = -std::numeric_limits<f32>::infinity();
    AudioSpatialSource bad;
    bad.set_config(bad_config);
    AudioListener bad_listener;
    bad_listener.position = Vec3{};
    bad_listener.forward = Vec3{0.0f, 0.0f, -1.0f};
    bad.set_listener(bad_listener);
    bad.set_position(Vec3{0.0f, 0.0f, -10.0f});
    AudioOccluder bad_occluder = sphere;
    bad_occluder.attenuation_db_per_meter = std::numeric_limits<f32>::infinity();
    bad.set_occluders(&bad_occluder, 1);
    const AudioSpatialState bad_state = bad.update(0.02f);
    CHECK(std::isfinite(bad_state.gain));
    CHECK(std::isfinite(bad_state.occlusion));
    CHECK(std::isfinite(bad_state.occlusion_depth_db));
    CHECK(std::isfinite(bad_state.occlusion_level_loss_db));
    CHECK(std::isfinite(bad_state.occlusion_gain_db));
    CHECK(std::isfinite(bad_state.occlusion_cutoff_hz));
    CHECK(std::isfinite(bad_state.low_pass_hz));

    // An extreme distance stays finite and bounded.
    AudioSpatialSource far = make_spatial_source();
    far.set_position(Vec3{0.0f, 0.0f, -1.0e6f});
    far.set_occluders(&sphere, 1);
    const AudioSpatialState far_state = far.update(0.02f);
    CHECK(std::isfinite(far_state.occlusion_depth_db));
    CHECK(far_state.occlusion_depth_db >= 0.0f);
    CHECK(far_state.occlusion >= 0.0f);
    CHECK(far_state.occlusion <= 1.0f);
    CHECK(std::isfinite(far_state.low_pass_hz));
}

TEST_CASE(audio_spatial_occlusion_deterministic_fuzz) {
    // A seeded generator drives random occluder stacks. The same seed must
    // produce the same state, and every derived value must stay finite.
    const auto run = [](u32 seed) {
        u32 random = seed;
        const auto next = [&random]() {
            random = random * 1664525u + 1013904223u;
            return random;
        };
        const auto unit = [&next]() { return static_cast<f32>(next() % 1000u) / 1000.0f; };

        AudioSpatialSource source = make_spatial_source();
        u32 hash = 2166136261u;
        for (u32 step = 0; step < 64; ++step) {
            std::array<AudioOccluder, 8> occluders{};
            const u32 count = next() % 9u;
            for (u32 index = 0; index < count; ++index) {
                AudioOccluder& occluder = occluders[index];
                occluder.shape = (next() & 1u) != 0u ? AudioOccluderShape::Sphere : AudioOccluderShape::Box;
                occluder.center = Vec3{unit() * 12.0f - 6.0f, unit() * 12.0f - 6.0f, unit() * 12.0f - 6.0f};
                occluder.radius = unit() * 2.0f;
                occluder.half_extents = Vec3{unit() * 2.0f, unit() * 2.0f, unit() * 2.0f};
                occluder.material = static_cast<AudioOccluderMaterial>(next() % 6u);
                occluder.attenuation_db_per_meter =
                    (next() & 1u) != 0u ? static_cast<f32>(next() % 500u) / 10.0f : -1.0f;
                occluder.enabled = (next() & 3u) != 0u;
            }
            source.set_occluders(occluders.data(), count);
            const AudioSpatialState spatial = source.update(0.02f);
            CHECK(std::isfinite(spatial.gain));
            CHECK(std::isfinite(spatial.occlusion));
            CHECK(std::isfinite(spatial.occlusion_depth_db));
            CHECK(std::isfinite(spatial.occlusion_level_loss_db));
            CHECK(std::isfinite(spatial.occlusion_gain_db));
            CHECK(std::isfinite(spatial.occlusion_cutoff_hz));
            CHECK(std::isfinite(spatial.low_pass_hz));
            CHECK(spatial.occlusion >= 0.0f);
            CHECK(spatial.occlusion <= 1.0f);
            CHECK(spatial.occlusion_depth_db >= 0.0f);
            hash = hash * 16777619u ^ static_cast<u32>(spatial.occlusion * 100000.0f);
        }
        return hash;
    };

    const u32 first = run(12345u);
    const u32 second = run(12345u);
    CHECK(first == second);
    CHECK(run(54321u) != first);
}

TEST_CASE(audio_reverb_tail_is_bounded) {
    AudioDspParams params;
    params.room_size = 0.2f;
    params.damping = 0.6f;
    params.width = 1.0f;
    params.wet = 1.0f;
    params.dry = 0.0f;
    AudioDspNode reverb(AudioDspType::Reverb, params);
    reverb.prepare(kRate);

    std::vector<f32> block(480 * kAudioChannels, 0.0f);
    std::vector<f32> output;
    output.reserve(2u * kRate * kAudioChannels);
    for (u32 frame = 0; frame < 480; ++frame) {
        const f32 impulse = frame == 0 ? 1.0f : 0.0f;
        block[static_cast<usize>(frame) * kAudioChannels] = impulse;
        block[static_cast<usize>(frame) * kAudioChannels + 1] = impulse;
    }
    reverb.process(block.data(), 480);
    output.insert(output.end(), block.begin(), block.end());

    block.assign(480 * kAudioChannels, 0.0f);
    for (u32 index = 0; index < 2u * kRate / 480u - 1u; ++index) {
        std::fill(block.begin(), block.end(), 0.0f);
        reverb.process(block.data(), 480);
        output.insert(output.end(), block.begin(), block.end());
    }

    REQUIRE(finite_all(output));
    const usize early_end = static_cast<usize>(kRate * 0.25f) * kAudioChannels;
    const usize late_begin = static_cast<usize>(kRate * 1.75f) * kAudioChannels;
    const f64 early = rms(output, 0, early_end);
    const f64 late = rms(output, late_begin, output.size());
    CHECK(peak(output) <= 2.0f);
    CHECK(early > 0.0);
    CHECK(late < early * 0.2);
}

TEST_CASE(audio_synth_adsr_and_voice_stealing) {
    AudioSynth synth;
    synth.prepare(kRate);
    AudioSynthParams params;
    set_sine_params(params);
    synth.set_params(params);

    REQUIRE(synth.note_on(60, 1.0f));
    CHECK(synth.active_voices() == 1);
    std::vector<f32> output(static_cast<usize>(kRate / 2) * kAudioChannels, 0.0f);
    synth.render(output.data(), kRate / 2);

    REQUIRE(finite_all(output));
    const f64 attack_early = rms(output, 0, 96);
    const f64 sustain = rms(output, static_cast<usize>(kRate * 0.3f) * kAudioChannels,
                            static_cast<usize>(kRate * 0.4f) * kAudioChannels);
    CHECK(attack_early < sustain * 4.0);
    CHECK(sustain > 0.01);
    CHECK(peak(output) <= 0.67f);

    REQUIRE(synth.note_off(60));
    std::vector<f32> release(static_cast<usize>(kRate / 2) * kAudioChannels, 0.0f);
    synth.render(release.data(), kRate / 2);
    CHECK(synth.active_voices() == 0);
    const f64 released = rms(release, release.size() / 2, release.size());
    CHECK(released < sustain * 0.01);

    // Fill the four-voice cap, then steal the oldest voice deterministically.
    synth.reset();
    synth.set_params(params);
    REQUIRE(synth.note_on(48));
    REQUIRE(synth.note_on(52));
    REQUIRE(synth.note_on(55));
    REQUIRE(synth.note_on(59));
    CHECK(synth.active_voices() == 4);
    CHECK(synth.stolen_voices() == 0);
    REQUIRE(synth.note_on(62));
    CHECK(synth.active_voices() == 4);
    CHECK(synth.stolen_voices() == 1);
    CHECK(!synth.note_active(48));
    CHECK(synth.note_active(62));

    // A lower cap is honored by the allocator.
    params.max_voices = 2;
    synth.reset();
    synth.set_params(params);
    REQUIRE(synth.note_on(40));
    REQUIRE(synth.note_on(43));
    REQUIRE(synth.note_on(46));
    CHECK(synth.active_voices() == 2);
    CHECK(synth.stolen_voices() == 1);

    // Lowering the cap below sounding voices must retire them, not freeze them:
    // raising the cap again must not revive stale oscillators.
    params.max_voices = 8;
    synth.reset();
    synth.set_params(params);
    for (u32 note = 60; note < 68; ++note) {
        REQUIRE(synth.note_on(static_cast<u8>(note)));
    }
    CHECK(synth.active_voices() == 8);
    params.max_voices = 2;
    synth.set_params(params);
    CHECK(synth.active_voices() == 2);
    std::vector<f32> muted(static_cast<usize>(kRate / 10) * kAudioChannels, 0.0f);
    synth.render(muted.data(), kRate / 10);
    params.max_voices = 8;
    synth.set_params(params);
    CHECK(synth.active_voices() == 2);
}

TEST_CASE(audio_synth_graph_and_parameter_smoothing) {
    GraphAsset asset;
    asset.name = "synth_test";
    (void)asset.add_node("synth", "synth");
    (void)asset.add_node("out", "graph_out");
    (void)asset.set_node_param("synth", "waveform", 1.0f);
    (void)asset.set_node_param("synth", "gain_db", -6.0f);
    (void)asset.set_node_param("synth", "max_voices", 4.0f);
    (void)asset.add_connection("synth", "out", "out", "in");

    GraphRuntime runtime(48000, kGraphMaxBlockFrames, 1);
    std::string error;
    REQUIRE(runtime.add_program(asset, &error));
    const GraphVoiceHandle handle = runtime.play(asset.name, 1);
    REQUIRE(handle.valid());
    std::vector<f32> output(static_cast<usize>(kRate / 2) * kGraphChannels, 0.0f);
    u32 offset = 0;
    while (offset < kRate / 2) {
        const u32 block = std::min(kGraphMaxBlockFrames, kRate / 2 - offset);
        runtime.process(output.data() + static_cast<usize>(offset) * kGraphChannels, block);
        offset += block;
    }
    runtime.collect();
    CHECK(finite_all(output));
    CHECK(peak(output) > 0.001f);

    // Gain smoothing must move toward the new target rather than jump.
    AudioSynthParams params;
    set_sine_params(params);
    params.gain_db = -96.0f;
    params.gain_smoothing_seconds = 0.05f;
    AudioSynth smooth;
    smooth.prepare(kRate);
    smooth.set_params(params);
    REQUIRE(smooth.note_on(69));
    std::vector<f32> warmed(480 * kAudioChannels, 0.0f);
    smooth.render(warmed.data(), 480);
    params.gain_db = 0.0f;
    smooth.set_params(params);
    std::vector<f32> step(480 * kAudioChannels, 0.0f);
    smooth.render(step.data(), 480);
    const f32 first_peak = peak(std::vector<f32>(step.begin(), step.begin() + 64));
    const f32 last_peak = peak(std::vector<f32>(step.end() - 64, step.end()));
    CHECK(last_peak > first_peak);
}

// One AudioMixer is ~333 KiB, so each configuration gets its own call frame
// instead of five simultaneous stack locals in a single test function.
[[nodiscard]] f32 master_send_after_ramp(const AudioMixerConfig& config, f32 target, u32 pre_frames,
                                         u32 post_frames) {
    AudioMixer mixer(config);
    (void)render_mixer(mixer, pre_frames);
    if (!mixer.set_master_send(target)) {
        return -1.0f;
    }
    (void)render_mixer(mixer, post_frames);
    return mixer.master_send_smoothed();
}

TEST_CASE(audio_master_send_ramp_is_opt_in_and_stepped) {
    AudioMixerConfig config;
    // v1 path: the smoothed mirror jumps to the target in the same block.
    config.master_send_ramp_seconds = 0.0f;
    CHECK_NEAR(master_send_after_ramp(config, 0.25f, 480u, 480u), 0.25, 1.0e-6);

    // Opt-in ramp: 10 ms into a 50 ms ramp the send is between the old value
    // and the target; well past the ramp it settles exactly.
    config.master_send_ramp_seconds = 0.05f;
    const f32 partial = master_send_after_ramp(config, 0.0f, 480u, 480u);
    CHECK(partial > 0.0f);
    CHECK(partial < 1.0f);
    // One time constant is 2400 frames; ten of them settle within 1e-3.
    CHECK_NEAR(master_send_after_ramp(config, 0.0f, 480u, 24000u), 0.0, 1.0e-3);

    // Non-finite and negative ramp times clamp to zero (immediate).
    config.master_send_ramp_seconds = std::numeric_limits<f32>::quiet_NaN();
    CHECK_NEAR(master_send_after_ramp(config, 0.5f, 480u, 480u), 0.5, 1.0e-6);
    config.master_send_ramp_seconds = -1.0f;
    CHECK_NEAR(master_send_after_ramp(config, 0.5f, 480u, 480u), 0.5, 1.0e-6);

    // +Inf follows clamp_finite's non-finite rule and disables the ramp.
    config.master_send_ramp_seconds = std::numeric_limits<f32>::infinity();
    CHECK_NEAR(master_send_after_ramp(config, 0.5f, 480u, 480u), 0.5, 1.0e-6);
}

TEST_CASE(audio_master_send_ramp_smooths_bus_graph_send_scale) {
    AudioMixerConfig config;
    config.master_send_ramp_seconds = 0.0f;
    AudioMixer immediate(config);
    REQUIRE(immediate.set_master_send(0.25f));
    (void)render_mixer(immediate, 480);
    CHECK_NEAR(immediate.bus_graph().send_scale(), 0.25, 1.0e-6);

    config.master_send_ramp_seconds = 0.05f;
    AudioMixer ramped(config);
    (void)render_mixer(ramped, 480);
    REQUIRE(ramped.set_master_send(0.0f));
    (void)render_mixer(ramped, 480);
    const f32 bus_scale = ramped.bus_graph().send_scale();
    CHECK(bus_scale > 0.0f);
    CHECK(bus_scale < 1.0f);
    CHECK_NEAR(bus_scale, ramped.master_send_smoothed(), 1.0e-6);
    (void)render_mixer(ramped, 24000);
    CHECK_NEAR(ramped.bus_graph().send_scale(), 0.0, 1.0e-3);
}

TEST_CASE(audio_master_send_parity_and_nan_guard) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(48000, 1, 330.0f, 0.3f), 1);
    REQUIRE(clip != nullptr);

    AudioMixer wet_mixer;
    AudioMixer dry_mixer;
    AudioPlayParams params;
    params.spatial = false;
    params.loop = true;
    params.gain_db = -6.0f;
    REQUIRE(wet_mixer.play(1, *clip, params));
    REQUIRE(dry_mixer.play(1, *clip, params));
    for (u32 bus = 1; bus <= 5; ++bus) {
        REQUIRE(wet_mixer.set_bus_send(bus, kAudioBusGraphReverbReturn, 0.5f));
        REQUIRE(dry_mixer.set_bus_send(bus, kAudioBusGraphReverbReturn, 0.0f));
    }
    REQUIRE(wet_mixer.set_master_send(0.0f));
    REQUIRE(dry_mixer.set_master_send(1.0f));

    const std::vector<f32> wet = render_mixer(wet_mixer, 8192);
    const std::vector<f32> dry = render_mixer(dry_mixer, 8192);
    CHECK_NEAR(wet_mixer.master_send(), 0.0, 1.0e-9);
    REQUIRE(wet.size() == dry.size());
    for (usize index = 0; index < wet.size(); ++index) {
        CHECK_NEAR(wet[index], dry[index], 1.0e-9);
    }
    CHECK(finite_all(wet));

    // Positive control: with the master send at 1 the authored bus send must be audible,
    // otherwise the parity check above would pass even if set_bus_send were a no-op.
    AudioMixer audible_mixer;
    REQUIRE(audible_mixer.play(1, *clip, params));
    for (u32 bus = 1; bus <= 5; ++bus) {
        REQUIRE(audible_mixer.set_bus_send(bus, kAudioBusGraphReverbReturn, 0.5f));
    }
    REQUIRE(audible_mixer.set_master_send(1.0f));
    const std::vector<f32> audible = render_mixer(audible_mixer, 8192);
    REQUIRE(audible.size() == dry.size());
    f64 difference = 0.0;
    for (usize index = 0; index < audible.size(); ++index) {
        difference += std::fabs(static_cast<f64>(audible[index]) - static_cast<f64>(dry[index]));
    }
    CHECK(difference > 1.0e-3);
    CHECK(finite_all(audible));

    // Fuzz the public synth/spatial parameter entry points with non-finite
    // values; both must stay finite and bounded.
    AudioSynthParams bad;
    bad.gain_db = std::numeric_limits<f32>::quiet_NaN();
    bad.attack_seconds = std::numeric_limits<f32>::infinity();
    bad.decay_seconds = -std::numeric_limits<f32>::infinity();
    bad.sustain = std::numeric_limits<f32>::quiet_NaN();
    bad.release_seconds = std::numeric_limits<f32>::infinity();
    bad.max_voices = 0;
    AudioSynth synth;
    synth.prepare(kRate);
    synth.set_params(bad);
    REQUIRE(synth.note_on(60, std::numeric_limits<f32>::quiet_NaN()));
    std::vector<f32> noisy(1024 * kAudioChannels, 0.0f);
    synth.render(noisy.data(), 1024);
    CHECK(finite_all(noisy));
    CHECK(peak(noisy) <= 0.67f);
}

TEST_CASE(audio_synth_pcm_hash) {
    AudioSynth synth;
    synth.prepare(kRate);
    AudioSynthParams params;
    params.waveform = AudioSynthWaveform::Saw;
    params.gain_db = -6.0f;
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.02f;
    params.sustain = 0.6f;
    params.release_seconds = 0.1f;
    params.gain_smoothing_seconds = 0.005f;
    params.max_voices = 1;
    synth.set_params(params);
    REQUIRE(synth.note_on(69, 1.0f));
    std::vector<f32> pcm(static_cast<usize>(4096) * kAudioChannels, 0.0f);
    synth.render(pcm.data(), 4096);
    const u32 hash = pcm_hash(pcm);
    std::printf("      synth PCM FNV-1a: 0x%08x  peak=%.6f\n", hash, static_cast<double>(peak(pcm)));
    CHECK(hash == 0x2b569f5du); // captured from the deterministic 4096-frame run
}

TEST_CASE(audio_synth_pitch_bend_scales_the_voice_frequency) {
    AudioSynthParams params;
    set_sine_params(params);
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.0f;
    params.sustain = 1.0f;
    params.release_seconds = 0.0f;
    params.gain_smoothing_seconds = 0.0f;
    constexpr u32 kFrames = 4096;
    const auto crossings = [](const std::vector<f32>& pcm) {
        u32 count = 0;
        f32 previous = 0.0f;
        for (usize index = 0; index + 1u < pcm.size(); index += kAudioChannels) {
            const f32 value = pcm[index];
            if ((previous <= 0.0f && value > 0.0f) || (previous >= 0.0f && value < 0.0f)) {
                ++count;
            }
            previous = value;
        }
        return count;
    };

    AudioSynth plain;
    plain.prepare(kRate);
    plain.set_params(params);
    REQUIRE(plain.note_on(69));
    std::vector<f32> base(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
    plain.render(base.data(), kFrames);
    const u32 base_crossings = crossings(base);
    REQUIRE(base_crossings > 10u);

    params.pitch_bend_semitones = 12.0f;
    AudioSynth bent;
    bent.prepare(kRate);
    bent.set_params(params);
    REQUIRE(bent.note_on(69));
    std::vector<f32> shifted(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
    bent.render(shifted.data(), kFrames);
    const u32 bent_crossings = crossings(shifted);
    // One octave doubles the frequency; allow one crossing of boundary slack.
    CHECK(bent_crossings >= base_crossings * 19u / 10u);
    CHECK(bent_crossings <= base_crossings * 21u / 10u);

    // The bend applies to a held note, not just the next note_on.
    AudioSynth held;
    held.prepare(kRate);
    params.pitch_bend_semitones = 0.0f;
    held.set_params(params);
    REQUIRE(held.note_on(69));
    std::vector<f32> first(static_cast<usize>(kFrames / 2u) * kAudioChannels, 0.0f);
    held.render(first.data(), kFrames / 2u);
    params.pitch_bend_semitones = 12.0f;
    held.set_params(params);
    std::vector<f32> second(static_cast<usize>(kFrames / 2u) * kAudioChannels, 0.0f);
    held.render(second.data(), kFrames / 2u);
    CHECK(crossings(second) >= crossings(first) * 19u / 10u);
}

TEST_CASE(audio_synth_portamento_glides_between_notes) {
    AudioSynthParams params;
    set_sine_params(params);
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.0f;
    params.sustain = 1.0f;
    params.release_seconds = 0.0f;
    params.gain_smoothing_seconds = 0.0f;
    params.max_voices = 1u; // One voice keeps the glide origin unambiguous.
    constexpr u32 kWindow = 2048u;
    const auto crossings = [](const std::vector<f32>& pcm) {
        u32 count = 0;
        f32 previous = 0.0f;
        for (usize index = 0; index + 1u < pcm.size(); index += kAudioChannels) {
            const f32 value = pcm[index];
            if ((previous <= 0.0f && value > 0.0f) || (previous >= 0.0f && value < 0.0f)) {
                ++count;
            }
            previous = value;
        }
        return count;
    };

    // Without portamento the second note jumps straight to its pitch.
    AudioSynth immediate;
    immediate.prepare(kRate);
    immediate.set_params(params);
    REQUIRE(immediate.note_on(60));
    std::vector<f32> warm(static_cast<usize>(kWindow) * kAudioChannels, 0.0f);
    immediate.render(warm.data(), kWindow);
    const u32 source_crossings = crossings(warm);
    REQUIRE(immediate.note_on(72));
    std::vector<f32> target(static_cast<usize>(kWindow) * kAudioChannels, 0.0f);
    immediate.render(target.data(), kWindow);
    const u32 target_crossings = crossings(target);
    REQUIRE(target_crossings > source_crossings + 4u);

    // With a 50 ms glide the first window is already above the source note but
    // has not reached the destination; the settled window matches it again.
    params.portamento_seconds = 0.05f;
    AudioSynth gliding;
    gliding.prepare(kRate);
    gliding.set_params(params);
    REQUIRE(gliding.note_on(60));
    gliding.render(warm.data(), kWindow);
    REQUIRE(gliding.note_on(72));
    std::vector<f32> during(static_cast<usize>(kWindow) * kAudioChannels, 0.0f);
    gliding.render(during.data(), kWindow);
    const u32 during_crossings = crossings(during);
    CHECK(during_crossings > source_crossings);
    CHECK(during_crossings < target_crossings);
    std::vector<f32> settled(static_cast<usize>(kWindow) * kAudioChannels, 0.0f);
    gliding.render(settled.data(), kWindow);
    CHECK(crossings(settled) >= target_crossings * 9u / 10u);
    CHECK(crossings(settled) <= target_crossings * 11u / 10u);

    // Non-finite and negative times disable the glide; over-range times clamp
    // to the 10 s ceiling.
    params.portamento_seconds = std::numeric_limits<f32>::quiet_NaN();
    gliding.set_params(params);
    CHECK(gliding.params().portamento_seconds == 0.0f);
    params.portamento_seconds = -1.0f;
    gliding.set_params(params);
    CHECK(gliding.params().portamento_seconds == 0.0f);
    params.portamento_seconds = 100.0f;
    gliding.set_params(params);
    CHECK_NEAR(gliding.params().portamento_seconds, 10.0, 1.0e-6);

    // Disabling portamento mid-glide snaps a held voice to its note pitch.
    params.portamento_seconds = 0.05f;
    gliding.set_params(params);
    REQUIRE(gliding.note_on(60));
    gliding.render(warm.data(), kWindow);
    REQUIRE(gliding.note_on(72));
    gliding.render(during.data(), 256u);
    params.portamento_seconds = 0.0f;
    gliding.set_params(params);
    std::vector<f32> snapped(static_cast<usize>(kWindow) * kAudioChannels, 0.0f);
    gliding.render(snapped.data(), kWindow);
    CHECK(crossings(snapped) >= target_crossings * 9u / 10u);
}

TEST_CASE(audio_synth_per_voice_bend_is_independent) {
    AudioSynthParams params;
    set_sine_params(params);
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.0f;
    params.sustain = 1.0f;
    params.release_seconds = 0.0f;
    params.gain_smoothing_seconds = 0.0f;
    constexpr u32 kFrames = 4096;
    const auto crossings = [](const std::vector<f32>& pcm) {
        u32 count = 0;
        f32 previous = 0.0f;
        for (usize index = 0; index + 1u < pcm.size(); index += kAudioChannels) {
            const f32 value = pcm[index];
            if ((previous <= 0.0f && value > 0.0f) || (previous >= 0.0f && value < 0.0f)) {
                ++count;
            }
            previous = value;
        }
        return count;
    };
    const auto crossings_for = [&](bool bend_second) -> u32 {
        AudioSynth synth;
        synth.prepare(kRate);
        synth.set_params(params);
        CHECK(synth.note_on(60));
        CHECK(synth.note_on(60));
        if (bend_second) {
            CHECK(synth.set_voice_bend(1u, 12.0f));
        }
        std::vector<f32> pcm(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
        synth.render(pcm.data(), kFrames);
        return crossings(pcm);
    };
    const u32 both = crossings_for(false);
    REQUIRE(both > 10u);
    // One voice bends an octave: the mixed output has more zero crossings than
    // two identical voices.
    CHECK(crossings_for(true) > both * 11u / 10u);

    AudioSynth synth;
    synth.prepare(kRate);
    synth.set_params(params);
    CHECK(!synth.set_voice_bend(0u, 1.0f)); // no active voice yet
    REQUIRE(synth.note_on(60));
    CHECK(!synth.set_voice_bend(99u, 1.0f));
    CHECK(!synth.set_voice_bend(0u, std::numeric_limits<f32>::quiet_NaN()));
    CHECK(synth.set_voice_bend(0u, 100.0f));
    const u32 bent = crossings_for(true);
    CHECK(bent > both);
}

TEST_CASE(audio_synth_filter_cutoff_is_per_voice_and_bypassable) {
    AudioSynthParams params;
    set_sine_params(params);
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.0f;
    params.sustain = 1.0f;
    params.release_seconds = 0.0f;
    params.gain_smoothing_seconds = 0.0f;
    constexpr u32 kFrames = 8192;
    const auto voiced_rms = [&](u32 cutoff_hz, u32 note) -> f64 {
        AudioSynthParams local = params;
        local.filter_cutoff_hz = static_cast<f32>(cutoff_hz);
        AudioSynth synth;
        synth.prepare(kRate);
        synth.set_params(local);
        if (!synth.note_on(note)) {
            CHECK(false);
            return 0.0;
        }
        std::vector<f32> pcm(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
        synth.render(pcm.data(), kFrames);
        CHECK(finite_all(pcm));
        return rms(pcm, static_cast<usize>(kFrames / 2u) * kAudioChannels,
                   static_cast<usize>(kFrames) * kAudioChannels);
    };

    // Note 96 is about 2.1 kHz; a 200 Hz one-pole removes most of it.
    const f64 open_high = voiced_rms(0u, 96u);
    const f64 filtered_high = voiced_rms(200u, 96u);
    REQUIRE(open_high > 0.01);
    CHECK(filtered_high < open_high * 0.25);

    // A 110 Hz note survives the same cutoff; the filter is not a blanket mute.
    const f64 open_low = voiced_rms(0u, 45u);
    const f64 filtered_low = voiced_rms(200u, 45u);
    REQUIRE(open_low > 0.01);
    CHECK(filtered_low > open_low * 0.5);
}

TEST_CASE(audio_synth_filter_resonance_boosts_the_cutoff_band) {
    AudioSynthParams params;
    set_sine_params(params);
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.0f;
    params.sustain = 1.0f;
    params.release_seconds = 0.0f;
    params.gain_smoothing_seconds = 0.0f;
    params.filter_cutoff_hz = 440.0f; // note 69 is A4
    constexpr u32 kFrames = 8192;

    const auto voiced_rms = [&](f32 resonance) -> f64 {
        AudioSynthParams local = params;
        local.filter_resonance = resonance;
        AudioSynth synth;
        synth.prepare(kRate);
        synth.set_params(local);
        CHECK(synth.note_on(69u));
        std::vector<f32> pcm(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
        synth.render(pcm.data(), kFrames);
        CHECK(finite_all(pcm));
        return rms(pcm, static_cast<usize>(kFrames / 2u) * kAudioChannels,
                   static_cast<usize>(kFrames) * kAudioChannels);
    };

    const f64 flat = voiced_rms(0.0f);
    const f64 resonant = voiced_rms(0.9f);
    REQUIRE(flat > 0.01);
    // A resonant peak at the cutoff passes more of the note than the v1 one-pole.
    CHECK(resonant > flat * 1.2);

    params.filter_resonance = std::numeric_limits<f32>::quiet_NaN();
    AudioSynth synth;
    synth.prepare(kRate);
    synth.set_params(params);
    CHECK(std::isfinite(synth.params().filter_resonance));
    CHECK(synth.params().filter_resonance >= 0.0f);
    CHECK(synth.params().filter_resonance <= 0.95f);
}

TEST_CASE(audio_synth_ladder_filter_is_opt_in_and_steeper) {
    AudioSynthParams params;
    set_sine_params(params);
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.0f;
    params.sustain = 1.0f;
    params.release_seconds = 0.0f;
    params.gain_smoothing_seconds = 0.0f;
    params.filter_cutoff_hz = 200.0f;
    constexpr u32 kFrames = 8192;

    const auto voiced_rms = [&](bool ladder, u32 note) -> f64 {
        AudioSynthParams local = params;
        local.filter_ladder = ladder;
        AudioSynth synth;
        synth.prepare(kRate);
        synth.set_params(local);
        if (!synth.note_on(note)) {
            CHECK(false);
            return 0.0;
        }
        std::vector<f32> pcm(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
        synth.render(pcm.data(), kFrames);
        CHECK(finite_all(pcm));
        return rms(pcm, static_cast<usize>(kFrames / 2u) * kAudioChannels,
                   static_cast<usize>(kFrames) * kAudioChannels);
    };

    // Default path is unchanged; the ladder is a separate opt-in.
    CHECK(!params.filter_ladder);
    const f64 one_pole = voiced_rms(false, 96u); // ~2.1 kHz
    const f64 ladder = voiced_rms(true, 96u);
    REQUIRE(one_pole > 0.001);
    CHECK(ladder < one_pole * 0.5); // 24 dB/oct removes more than 6 dB/oct
    CHECK(ladder > 0.0);

    // A low note still passes, so the ladder is a filter, not a mute.
    const f64 low_ladder = voiced_rms(true, 45u);
    CHECK(low_ladder > ladder * 2.0);

    // Resonance stays bounded and output finite at the cap.
    AudioSynthParams extreme = params;
    extreme.filter_ladder = true;
    extreme.filter_resonance = 0.95f;
    AudioSynth synth;
    synth.prepare(kRate);
    synth.set_params(extreme);
    REQUIRE(synth.note_on(69u));
    std::vector<f32> pcm(static_cast<usize>(kFrames) * kAudioChannels, 0.0f);
    synth.render(pcm.data(), kFrames);
    CHECK(finite_all(pcm));
}

TEST_CASE(audio_synth_enabling_the_filter_does_not_step_the_output) {
    AudioSynthParams params;
    set_sine_params(params);
    params.attack_seconds = 0.0f;
    params.decay_seconds = 0.0f;
    params.sustain = 1.0f;
    params.release_seconds = 0.0f;
    params.gain_smoothing_seconds = 0.0f;
    params.filter_cutoff_hz = 0.0f;
    AudioSynth synth;
    synth.prepare(kRate);
    synth.set_params(params);
    REQUIRE(synth.note_on(69));
    std::vector<f32> warm(512 * kAudioChannels, 0.0f);
    synth.render(warm.data(), 512);
    const f32 previous = warm[warm.size() - kAudioChannels];

    // Enabling the cutoff mid-note must not restart the one-pole from zero. The bypass path keeps
    // the state primed, so the first filtered sample stays near the previous raw sample instead of
    // dropping to roughly coefficient * raw.
    params.filter_cutoff_hz = 5000.0f;
    synth.set_params(params);
    std::vector<f32> step(16 * kAudioChannels, 0.0f);
    synth.render(step.data(), 16);
    CHECK(std::fabs(step[0] - previous) < 0.10f);
    CHECK(std::fabs(step[0]) > 0.01f);

    // A stolen voice keeps its filter state as well as its envelope.
    params.max_voices = 1;
    synth.set_params(params);
    REQUIRE(synth.note_on(72));
    std::vector<f32> retrigger(8 * kAudioChannels, 0.0f);
    synth.render(retrigger.data(), 8);
    CHECK(std::fabs(retrigger[0]) > 0.05f);
}

TEST_CASE(audio_synth_non_finite_bend_and_cutoff_are_clamped) {
    AudioSynthParams params;
    set_sine_params(params);
    params.filter_cutoff_hz = std::numeric_limits<f32>::quiet_NaN();
    params.pitch_bend_semitones = std::numeric_limits<f32>::infinity();
    AudioSynth synth;
    synth.prepare(kRate);
    synth.set_params(params);
    // set_params clamps both fields and leaves the synth usable.
    CHECK(std::isfinite(synth.params().filter_cutoff_hz));
    CHECK(synth.params().filter_cutoff_hz >= 0.0f);
    CHECK(std::isfinite(synth.params().pitch_bend_semitones));
    CHECK(synth.params().pitch_bend_semitones <= 24.0f);
    CHECK(synth.params().pitch_bend_semitones >= -24.0f);

    REQUIRE(synth.note_on(60));
    REQUIRE(synth.note_on(120));
    std::vector<f32> pcm(2048 * kAudioChannels, 0.0f);
    synth.render(pcm.data(), 2048);
    CHECK(finite_all(pcm));
    CHECK(peak(pcm) <= 0.67f);
}

#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioMixer.h"
#include "whale/audio/Cadence.h"
#include "whale/audio/CadencePlayer.h"
#include "whale/audio/SoundClass.h"
#include "test_framework.h"
#include "unit/audio/audio_test_utils.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>

using namespace whale;

namespace {

std::vector<f32> render(AudioMixer& mixer, u32 frames = 480) {
    std::vector<f32> output(static_cast<usize>(frames) * kAudioChannels, 0.0f);
    CHECK(mixer.process(output.data(), frames));
    return output;
}

f32 peak(const std::vector<f32>& samples) {
    f32 value = 0.0f;
    for (f32 sample : samples) {
        value = std::max(value, std::fabs(sample));
    }
    return value;
}

std::unique_ptr<AudioClip> constant_clip(f32 amplitude, u32 frames = 4800) {
    return AudioClip::from_pcm(audio_test::constant_pcm(frames, 1, amplitude, amplitude), 1);
}

AudioPlayParams flat_params() {
    AudioPlayParams params;
    params.spatial = false;
    params.loop = true;
    return params;
}

Cadence make_layered_cue(const AudioClip& accent, const AudioClip& body, SoundParamId accent_id) {
    Cadence sound("footstep");
    sound.gain_db = 0.0f;
    sound.spatial = false;
    sound.loop = true;
    CHECK(sound.add_parameter(accent_id, "Intensity", 1.0f, 0.0f, 1.0f));

    SoundLayer accent_layer;
    accent_layer.name = "accent";
    accent_layer.mode = SoundContainerMode::Single;
    accent_layer.gain_db = 0.0f;
    accent_layer.variations.push_back(SoundVariation{&accent, 1.0f, 0.0f, 1.0f, 0.0f});
    SoundParameterBinding gain;
    gain.parameter = accent_id;
    gain.target = SoundParameterTarget::GainDb;
    gain.input_min = 0.0f;
    gain.input_max = 1.0f;
    gain.output_min = -60.0f;
    gain.output_max = 0.0f;
    gain.attack_seconds = 0.01f;
    gain.release_seconds = 0.01f;
    accent_layer.bindings.push_back(gain);
    CHECK(sound.add_layer(std::move(accent_layer)) != kInvalidVariation);

    SoundLayer body_layer;
    body_layer.name = "body";
    body_layer.mode = SoundContainerMode::Single;
    body_layer.variations.push_back(SoundVariation{&body, 1.0f, 0.0f, 1.0f, 0.0f});
    CHECK(sound.add_layer(std::move(body_layer)) != kInvalidVariation);
    return sound;
}

} // namespace

TEST_CASE(cadence_parameter_id_and_binding_math) {
    const SoundParamId speed = sound_parameter_id("Speed");
    CHECK(speed != kInvalidSoundParam);
    CHECK(speed == sound_parameter_id("Speed"));
    CHECK(speed != sound_parameter_id("speed"));
    CHECK(sound_parameter_id("") == kInvalidSoundParam);

    SoundParameterBinding binding;
    binding.input_min = 0.0f;
    binding.input_max = 1.0f;
    binding.output_min = -12.0f;
    binding.output_max = 0.0f;
    CHECK_NEAR(binding.map(0.0f), -12.0, 1.0e-6);
    CHECK_NEAR(binding.map(0.5f), -6.0, 1.0e-6);
    CHECK_NEAR(binding.map(1.0f), 0.0, 1.0e-6);
    CHECK_NEAR(binding.map(2.0f), 0.0, 1.0e-6);
    CHECK_NEAR(binding.map(-2.0f), -12.0, 1.0e-6);
    CHECK_NEAR(binding.map(std::numeric_limits<f32>::quiet_NaN()), -12.0, 1.0e-6);

 // Degenerate input range becomes a step at input_max.
    SoundParameterBinding step;
    step.input_min = 0.5f;
    step.input_max = 0.5f;
    step.output_min = 1.0f;
    step.output_max = 2.0f;
    CHECK_NEAR(step.map(0.0f), 1.0, 1.0e-6);
    CHECK_NEAR(step.map(0.5f), 2.0, 1.0e-6);

    Cadence sound("params");
    CHECK(sound.add_parameter("Speed", 0.25f, 0.0f, 1.0f));
    CHECK(!sound.add_parameter("Speed", 0.0f, 0.0f, 1.0f)); // duplicate name/id
    CHECK(!sound.add_parameter("Broken", 0.0f, 1.0f, 0.0f));
    CHECK(!sound.add_parameter("NaN", std::numeric_limits<f32>::quiet_NaN()));
    REQUIRE(sound.find_parameter("Speed") != nullptr);
    CHECK(sound.find_parameter("Missing") == nullptr);
    CHECK_NEAR(sound.find_parameter("Speed")->default_value, 0.25, 1.0e-6);
}

TEST_CASE(cadence_container_modes_are_deterministic) {
    auto clip_a = constant_clip(0.1f, 480);
    auto clip_b = constant_clip(0.2f, 480);
    auto clip_c = constant_clip(0.3f, 480);
    REQUIRE(clip_a != nullptr);
    REQUIRE(clip_b != nullptr);
    REQUIRE(clip_c != nullptr);

    SoundLayer layer;
    layer.variations.push_back(SoundVariation{clip_a.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    layer.variations.push_back(SoundVariation{clip_b.get(), 0.0f, 0.0f, 1.0f, 0.0f});
    layer.variations.push_back(SoundVariation{clip_c.get(), 2.0f, 0.0f, 1.0f, 0.0f});

    layer.mode = SoundContainerMode::Sequence;
    SoundVariationPicker sequence(1234);
    CHECK(sequence.pick(0, layer) == 0);
    CHECK(sequence.pick(0, layer) == 2);
    CHECK(sequence.pick(0, layer) == 0);
    CHECK(sequence.pick(0, layer) == 2);

    layer.mode = SoundContainerMode::RandomNoRepeat;
    SoundVariationPicker repeats(999);
    usize previous = kInvalidVariation;
    for (u32 iteration = 0; iteration < 32; ++iteration) {
        const usize picked = repeats.pick(0, layer);
        CHECK(picked == 0 || picked == 2);
        CHECK(picked != previous);
        previous = picked;
    }

    layer.mode = SoundContainerMode::Random;
    SoundVariationPicker random_a(777);
    SoundVariationPicker random_b(777);
    bool differs_somewhere = false;
    for (u32 iteration = 0; iteration < 16; ++iteration) {
        const usize a = random_a.pick(0, layer);
        const usize b = random_b.pick(0, layer);
        CHECK(a == b);
        CHECK(a == 0 || a == 2);
    }
    SoundVariationPicker random_c(778);
    for (u32 iteration = 0; iteration < 32; ++iteration) {
        if (random_c.pick(0, layer) != random_a.pick(0, layer)) {
            differs_somewhere = true;
        }
    }
    CHECK(random_c.state() != random_a.state());
    CHECK(differs_somewhere);

    layer.mode = SoundContainerMode::Single;
    layer.variations[0].clip = nullptr;
    SoundVariationPicker single(1);
    CHECK(single.pick(0, layer) == 2);

    layer.variations[1].clip = nullptr;
    layer.variations[2].clip = nullptr;
    CHECK(single.pick(0, layer) == kInvalidVariation);
}

TEST_CASE(cadence_validate_rejects_bad_assets) {
    auto clip = constant_clip(0.1f, 480);
    REQUIRE(clip != nullptr);

    std::string error;
    Cadence unnamed;
    CHECK(!unnamed.validate(&error));
    CHECK(!error.empty());

    Cadence empty("empty");
    CHECK(!empty.validate(&error));

    Cadence missing_clip("missing");
    SoundLayer bad;
    bad.variations.push_back(SoundVariation{nullptr, 1.0f, 0.0f, 1.0f, 0.0f});
    REQUIRE(missing_clip.add_layer(std::move(bad)) != kInvalidVariation);
    CHECK(!missing_clip.validate(&error));

    Cadence bad_binding("binding");
    SoundLayer good;
    good.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    SoundParameterBinding unknown;
    unknown.parameter = sound_parameter_id("Missing");
    good.bindings.push_back(unknown);
    REQUIRE(bad_binding.add_layer(std::move(good)) != kInvalidVariation);
    CHECK(!bad_binding.validate(&error));

    Cadence too_many_bindings("bindings");
    REQUIRE(too_many_bindings.add_parameter("Value", 0.5f));
    SoundLayer crowded;
    crowded.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    for (u32 index = 0; index < kMaxCadenceBindings + 1u; ++index) {
        SoundParameterBinding binding;
        binding.parameter = sound_parameter_id("Value");
        crowded.bindings.push_back(binding);
    }
    REQUIRE(too_many_bindings.add_layer(std::move(crowded)) != kInvalidVariation);
    CHECK(!too_many_bindings.validate(&error));

    Cadence valid("valid");
    SoundLayer layer;
    layer.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    REQUIRE(valid.add_layer(std::move(layer)) != kInvalidVariation);
    CHECK(valid.validate(&error));
    CHECK(error.empty());

    Cadence layer_cap("cap");
    for (usize index = 0; index < kMaxCadenceLayers; ++index) {
        SoundLayer filler;
        filler.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
        CHECK(layer_cap.add_layer(std::move(filler)) != kInvalidVariation);
    }
    SoundLayer extra;
    extra.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    CHECK(layer_cap.add_layer(std::move(extra)) == kInvalidVariation);
}

TEST_CASE(audio_custom_attenuation_curve_math) {
    AudioAttenuationCurveData curve;
    CHECK(curve.add_point(1.0f, 0.0f));
    CHECK(curve.add_point(0.0f, 1.0f));
    CHECK(curve.add_point(0.5f, 0.25f));
    CHECK(curve.count == 3);
    CHECK_NEAR(curve.points[0].x, 0.0, 1.0e-6);
    CHECK_NEAR(curve.points[1].x, 0.5, 1.0e-6);
    CHECK_NEAR(curve.points[2].x, 1.0, 1.0e-6);

    CHECK_NEAR(curve.evaluate_normalized(-1.0f), 1.0, 1.0e-6);
    CHECK_NEAR(curve.evaluate_normalized(0.0f), 1.0, 1.0e-6);
    CHECK_NEAR(curve.evaluate_normalized(0.25f), 0.625, 1.0e-6);
    CHECK_NEAR(curve.evaluate_normalized(0.5f), 0.25, 1.0e-6);
    CHECK_NEAR(curve.evaluate_normalized(0.75f), 0.125, 1.0e-6);
    CHECK_NEAR(curve.evaluate_normalized(1.0f), 0.0, 1.0e-6);
    CHECK_NEAR(curve.evaluate_normalized(2.0f), 0.0, 1.0e-6);

    CHECK_NEAR(curve.evaluate(1.0f, 1.0f, 37.0f), 1.0, 1.0e-6);
    CHECK_NEAR(curve.evaluate(19.0f, 1.0f, 37.0f), 0.25, 1.0e-6);
    CHECK_NEAR(curve.evaluate(100.0f, 1.0f, 37.0f), 0.0, 1.0e-6);

    CHECK(!curve.add_point(std::numeric_limits<f32>::quiet_NaN(), 0.5f));
    CHECK(!curve.add_point(1.5f, 0.5f));
    AudioAttenuationCurveData full;
    for (u32 index = 0; index < kAudioMaxAttenuationPoints; ++index) {
        CHECK(full.add_point(static_cast<f32>(index) / 8.0f, 1.0f));
    }
    CHECK(!full.add_point(0.5f, 0.5f));

 // Custom without data degrades to linear; with data it evaluates points.
    CHECK_NEAR(attenuation_gain_curve(19.0f, 1.0f, 37.0f, 1.0f, AudioAttenuationCurve::Custom),
               0.5, 1.0e-6);
    CHECK_NEAR(attenuation_gain_curve_data(19.0f, 1.0f, 37.0f, 1.0f,
                                           AudioAttenuationCurve::Custom, &curve),
               0.25, 1.0e-6);
    CHECK_NEAR(attenuation_gain_curve_data(19.0f, 1.0f, 37.0f, 1.0f,
                                           AudioAttenuationCurve::Inverse, &curve),
               attenuation_gain(19.0f, 1.0f, 37.0f, 1.0f), 1.0e-6);
}

TEST_CASE(audio_mixer_uses_custom_attenuation_curve) {
    auto clip = constant_clip(0.5f, 48000);
    REQUIRE(clip != nullptr);

    AudioAttenuationCurveData curve;
    REQUIRE(curve.add_point(0.0f, 1.0f));
    REQUIRE(curve.add_point(1.0f, 0.0f));

    AudioMixer mixer;
    AudioPlayParams params;
    params.spatial = true;
    params.loop = true;
    params.ref_distance = 1.0f;
    params.max_distance = 37.0f;
    params.curve = AudioAttenuationCurve::Custom;
    params.attenuation_curve = &curve;
    REQUIRE(mixer.play(1, *clip, params));
    REQUIRE(mixer.set_transform(1, Vec3{0.0f, 0.0f, -19.0f}, Vec3{}));
    (void)render(mixer);
    const std::vector<f32> output = render(mixer);
    const f32 expected = soft_clip(0.5f * 0.5f * 0.70710678f);
    CHECK_NEAR(output[output.size() - 2], expected, 0.01);
    CHECK_NEAR(output[output.size() - 1], expected, 0.01);

 // The custom model holds its final value past max_distance instead of
 // being forced silent.
    AudioAttenuationCurveData held;
    REQUIRE(held.add_point(0.0f, 1.0f));
    REQUIRE(held.add_point(1.0f, 0.25f));
    AudioMixer held_mixer;
    params.attenuation_curve = &held;
    REQUIRE(held_mixer.play(2, *clip, params));
    REQUIRE(held_mixer.set_transform(2, Vec3{0.0f, 0.0f, -100.0f}, Vec3{}));
    (void)render(held_mixer);
    const std::vector<f32> held_output = render(held_mixer);
    const f32 held_expected = soft_clip(0.5f * 0.25f * 0.70710678f);
    CHECK_NEAR(held_output[held_output.size() - 2], held_expected, 0.01);
}

TEST_CASE(audio_low_pass_applies_to_2d_sources) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(48000, 1, 2000.0f, 0.5f), 1);
    REQUIRE(clip != nullptr);

    AudioMixer mixer;
    AudioPlayParams params = flat_params();
    params.loop = true;
    REQUIRE(mixer.play(5, *clip, params));
    (void)render(mixer);
    const std::vector<f32> open = render(mixer);
    const f32 open_peak = peak(open);
    CHECK(open_peak > 0.3f);

    REQUIRE(mixer.set_low_pass(5, 100.0f));
    for (u32 block = 0; block < 8; ++block) {
        (void)render(mixer);
    }
    const std::vector<f32> filtered = render(mixer);
    CHECK(peak(filtered) < open_peak * 0.15f);

    REQUIRE(mixer.set_low_pass(5, 20000.0f));
    for (u32 block = 0; block < 8; ++block) {
        (void)render(mixer);
    }
    const std::vector<f32> reopened = render(mixer);
    CHECK(peak(reopened) > open_peak * 0.8f);
}

TEST_CASE(sound_class_hierarchy_semantics) {
    SoundClassRegistry classes;
    const u32 root = classes.add("Root");
    REQUIRE(root != kInvalidSoundClass);
    const u32 child = classes.add("Child", root);
    REQUIRE(child != kInvalidSoundClass);
    CHECK(classes.add("Root") == kInvalidSoundClass);
    CHECK(classes.add("Orphan", 99) == kInvalidSoundClass);
    CHECK(classes.find("Root") == root);
    CHECK(classes.find("Missing") == kInvalidSoundClass);
    CHECK(classes.parent(child) == root);

    SoundClassProperties root_props;
    root_props.volume_db = -6.0f;
    root_props.pitch = 2.0f;
    root_props.low_pass_hz = 500.0f;
    root_props.attenuation_distance_scale = 2.0f;
    root_props.bus = AudioBus::Music;
    root_props.bus_override = true;
    root_props.is_music = true;
    REQUIRE(classes.set_properties(root, root_props));

    SoundClassProperties child_props;
    child_props.volume_db = -6.0f;
    child_props.pitch = 1.5f;
    child_props.is_ui = true;
    REQUIRE(classes.set_properties(child, child_props));

    ResolvedSoundClass resolved = classes.resolve(child);
    CHECK_NEAR(resolved.volume_db, -12.0, 0.01);
    CHECK_NEAR(resolved.volume_linear, 0.2511886, 1.0e-4);
    CHECK_NEAR(resolved.pitch, 3.0, 1.0e-6);
    CHECK(resolved.is_music);
    CHECK(resolved.is_ui);
    CHECK(resolved.bus_overridden);
    CHECK(resolved.bus == AudioBus::Music);
 // Low-pass and distance scale are authored on the class itself in the reference.
    CHECK_NEAR(resolved.low_pass_hz, 20000.0, 1.0e-3);
    CHECK_NEAR(resolved.attenuation_distance_scale, 1.0, 1.0e-6);

    child_props.low_pass_hz = 1000.0f;
    child_props.attenuation_distance_scale = 3.0f;
    REQUIRE(classes.set_properties(child, child_props));
    resolved = classes.resolve("Child");
    CHECK_NEAR(resolved.low_pass_hz, 1000.0, 1.0e-3);
    CHECK_NEAR(resolved.attenuation_distance_scale, 3.0, 1.0e-6);

 // Parent edits are visible immediately.
    root_props.volume_db = 0.0f;
    REQUIRE(classes.set_properties(root, root_props));
    CHECK_NEAR(classes.resolve(child).volume_db, -6.0, 0.01);

 // Child bus override wins over the parent.
    child_props.bus = AudioBus::SFX;
    child_props.bus_override = true;
    REQUIRE(classes.set_properties(child, child_props));
    CHECK(classes.resolve(child).bus == AudioBus::SFX);

 // Cycles and self-parenting are rejected; the old hierarchy survives.
    CHECK(!classes.set_parent(root, child));
    CHECK(!classes.set_parent(root, root));
    CHECK(!classes.set_parent(99, root));
    CHECK(classes.parent(root) == kInvalidSoundClass);
    CHECK(classes.parent(child) == root);
    CHECK(classes.resolve(root).volume_db == 0.0f);

 // Non-finite authored values are sanitized.
    SoundClassProperties wild;
    wild.volume_db = 1000.0f;
    wild.pitch = std::numeric_limits<f32>::quiet_NaN();
    wild.low_pass_hz = 1.0f;
    wild.attenuation_distance_scale = -5.0f;
    REQUIRE(classes.set_properties(child, wild));
    const SoundClassProperties* stored = classes.properties(child);
    REQUIRE(stored != nullptr);
    CHECK_NEAR(stored->volume_db, 24.0, 1.0e-6);
    CHECK_NEAR(stored->pitch, 1.0, 1.0e-6);
    CHECK_NEAR(stored->low_pass_hz, 20.0, 1.0e-6);
    CHECK_NEAR(stored->attenuation_distance_scale, 0.0, 1.0e-6);

    ResolvedSoundClass unknown = classes.resolve(kInvalidSoundClass);
    CHECK_NEAR(unknown.volume_db, 0.0, 1.0e-6);
    CHECK_NEAR(unknown.pitch, 1.0, 1.0e-6);
    CHECK_NEAR(unknown.low_pass_hz, 20000.0, 1.0e-3);
}

TEST_CASE(cadence_player_mixes_layers_and_parameters) {
    auto accent = constant_clip(0.25f);
    auto body = constant_clip(0.125f);
    REQUIRE(accent != nullptr);
    REQUIRE(body != nullptr);

    const SoundParamId intensity = sound_parameter_id("Intensity");
    Cadence sound = make_layered_cue(*accent, *body, intensity);
    std::string error;
    REQUIRE(sound.validate(&error));

    AudioMixer mixer;
    SoundClassRegistry classes;
    CadencePlayer player(mixer, classes);
    CadencePlayOptions options;
    options.params = flat_params();
    options.seed = 42;
    REQUIRE(player.play(1, sound, options));
    CHECK(player.active_instances() == 1);

    CadenceInstanceInfo info;
    REQUIRE(player.instance_info(1, info));
    CHECK(info.layer_count == 2);
    CHECK(info.looping);
    CHECK(info.seed == 42);

    CadenceLayerInfo accent_info;
    CadenceLayerInfo body_info;
    REQUIRE(player.layer_info(1, 0, accent_info));
    REQUIRE(player.layer_info(1, 1, body_info));
    CHECK(accent_info.voice != body_info.voice);
    CHECK((accent_info.voice & 0xFFFF000000000000ull) == kCadenceVoiceTag);
    CHECK(accent_info.variation == 0);
    CHECK(body_info.variation == 0);

    (void)render(mixer);
    const std::vector<f32> layered = render(mixer);
    const f32 layered_expected = soft_clip((0.25f + 0.125f) * 0.70710678f);
    CHECK_NEAR(peak(layered), layered_expected, 0.01);

 // Drop the accent layer to -60 dB through the parameter binding.
    f32 value = 0.0f;
    REQUIRE(player.parameter_value(1, intensity, value));
    CHECK_NEAR(value, 1.0, 1.0e-6);
    REQUIRE(player.set_parameter(1, "Intensity", 0.0f));
    player.update(0.05f);
    (void)render(mixer);
    const std::vector<f32> quiet_accent = render(mixer);
    const f32 quiet_expected = soft_clip(0.125f * 0.70710678f);
    CHECK_NEAR(peak(quiet_accent), quiet_expected, 0.01);
    CHECK(peak(quiet_accent) < peak(layered) * 0.6f);

 // Restore and confirm the layer ramps back.
    REQUIRE(player.set_parameter(1, intensity, 1.0f));
    player.update(0.05f);
    (void)render(mixer);
    const std::vector<f32> restored = render(mixer);
    CHECK_NEAR(peak(restored), layered_expected, 0.01);

 // Unknown parameters and sources are rejected.
    CHECK(!player.set_parameter(1, sound_parameter_id("Missing"), 0.0f));
    CHECK(!player.set_parameter(9, intensity, 0.0f));
    CHECK(!player.layer_info(1, 2, accent_info));
    CHECK(!player.instance_info(9, info));

    REQUIRE(player.pause(1, true));
    player.update(0.05f);
    (void)render(mixer);
    const std::vector<f32> paused = render(mixer);
    CHECK(peak(paused) < 0.01f);
    REQUIRE(player.pause(1, false));
    (void)render(mixer);
    CHECK(peak(render(mixer)) > 0.1f);

    REQUIRE(player.stop(1));
    CHECK(player.active_instances() == 0);
    CHECK(!player.stop(1));
}

TEST_CASE(cadence_parameter_targets_pitch_and_low_pass) {
    auto clip = AudioClip::from_pcm(audio_test::sine_pcm(48000, 1, 1000.0f, 0.5f), 1);
    REQUIRE(clip != nullptr);

    Cadence sound("targets");
    sound.spatial = false;
    sound.loop = true;
    const SoundParamId rate = sound_parameter_id("Rate");
    const SoundParamId tone = sound_parameter_id("Tone");
    REQUIRE(sound.add_parameter(rate, "Rate", 0.0f, 0.0f, 1.0f));
    REQUIRE(sound.add_parameter(tone, "Tone", 0.0f, 0.0f, 1.0f));

    SoundLayer layer;
    layer.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    SoundParameterBinding speed;
    speed.parameter = rate;
    speed.target = SoundParameterTarget::Pitch;
    speed.output_min = 0.5f;
    speed.output_max = 2.0f;
    speed.attack_seconds = 0.01f;
    speed.release_seconds = 0.01f;
    layer.bindings.push_back(speed);
    SoundParameterBinding brightness;
    brightness.parameter = tone;
    brightness.target = SoundParameterTarget::LowPassHz;
    brightness.output_min = 200.0f;
    brightness.output_max = 20000.0f;
    brightness.attack_seconds = 0.01f;
    brightness.release_seconds = 0.01f;
    layer.bindings.push_back(brightness);
    REQUIRE(sound.add_layer(std::move(layer)) != kInvalidVariation);
    REQUIRE(sound.validate(nullptr));

    AudioMixer mixer;
    SoundClassRegistry classes;
    CadencePlayer player(mixer, classes);
    CadencePlayOptions options;
    options.params = flat_params();
    options.seed = 7;
    REQUIRE(player.play(60, sound, options));

    CadenceLayerInfo info;
    REQUIRE(player.layer_info(60, 0, info));
    CHECK_NEAR(info.pitch, 0.5, 1.0e-5);
    CHECK_NEAR(info.low_pass_hz, 200.0, 1.0e-3);

    REQUIRE(player.set_parameter(60, rate, 1.0f));
    REQUIRE(player.set_parameter(60, tone, 1.0f));
    player.update(0.02f);
    REQUIRE(player.layer_info(60, 0, info));
    CHECK_NEAR(info.pitch, 2.0, 1.0e-5);
    CHECK_NEAR(info.low_pass_hz, 20000.0, 1.0e-3);
    (void)render(mixer);
    CHECK(peak(render(mixer)) > 0.1f);
}

TEST_CASE(cadence_player_global_parameters_and_one_shot_release) {
    auto clip = constant_clip(0.2f, 480);
    REQUIRE(clip != nullptr);

    Cadence sound("one-shot");
    sound.spatial = false;
    sound.loop = false;
    const SoundParamId gain_id = sound_parameter_id("Gain");
    REQUIRE(sound.add_parameter(gain_id, "Gain", 0.0f, -24.0f, 0.0f));
    SoundLayer layer;
    layer.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    SoundParameterBinding binding;
    binding.parameter = gain_id;
    binding.target = SoundParameterTarget::GainDb;
    binding.input_min = -24.0f;
    binding.input_max = 0.0f;
    binding.output_min = -24.0f;
    binding.output_max = 0.0f;
    binding.attack_seconds = 0.0f;
    binding.release_seconds = 0.0f;
    layer.bindings.push_back(binding);
    REQUIRE(sound.add_layer(std::move(layer)) != kInvalidVariation);
    REQUIRE(sound.validate(nullptr));

    AudioMixer mixer;
    SoundClassRegistry classes;
    CadencePlayer player(mixer, classes);
    CadencePlayOptions options;
    options.params = flat_params();
    options.params.loop = false;
    REQUIRE(player.play(10, sound, options));
    REQUIRE(player.play(11, sound, options));

    player.set_global_parameter(gain_id, -24.0f);
    f32 value = 0.0f;
    REQUIRE(player.parameter_value(10, gain_id, value));
    CHECK_NEAR(value, -24.0, 1.0e-6);
    REQUIRE(player.parameter_value(11, gain_id, value));
    CHECK_NEAR(value, -24.0, 1.0e-6);

    CadenceInstanceInfo info;
    REQUIRE(player.instance_info(10, info));
    CHECK(!info.looping);
    CHECK(info.duration_seconds > 0.05f);

 // One-shots release themselves after their authored duration.
    player.update(0.5f);
    CHECK(player.active_instances() == 0);
    CHECK(!player.instance_info(10, info));
    for (u32 block = 0; block < 3; ++block) {
        (void)render(mixer);
    }
    CHECK(peak(render(mixer)) < 0.01f);
}

TEST_CASE(cadence_player_sequence_persists_across_plays) {
    auto quiet = constant_clip(0.1f, 480);
    auto medium = constant_clip(0.2f, 480);
    auto loud = constant_clip(0.3f, 480);
    REQUIRE(quiet != nullptr);
    REQUIRE(medium != nullptr);
    REQUIRE(loud != nullptr);

    Cadence sound("sequence");
    sound.spatial = false;
    sound.loop = true;
    SoundLayer layer;
    layer.mode = SoundContainerMode::Sequence;
    layer.variations.push_back(SoundVariation{quiet.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    layer.variations.push_back(SoundVariation{medium.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    layer.variations.push_back(SoundVariation{loud.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    REQUIRE(sound.add_layer(std::move(layer)) != kInvalidVariation);
    REQUIRE(sound.validate(nullptr));

    AudioMixer mixer;
    SoundClassRegistry classes;
    CadencePlayer player(mixer, classes);
    CadencePlayOptions options;
    options.params = flat_params();
    options.seed = 12345;

    const usize expected[4] = {0, 1, 2, 0};
    for (u32 play = 0; play < 4; ++play) {
        options.seed = play == 0 ? 12345 : 0;
        REQUIRE(player.play(20, sound, options));
        CadenceLayerInfo info;
        REQUIRE(player.layer_info(20, 0, info));
        CHECK(info.variation == expected[play]);
        (void)render(mixer);
        REQUIRE(player.stop(20));
        (void)render(mixer);
    }

 // Random-no-repeat never repeats the previous shot across plays.
    sound.layers()[0].mode = SoundContainerMode::RandomNoRepeat;
    options.seed = 555;
    usize previous = kInvalidVariation;
    for (u32 play = 0; play < 12; ++play) {
        options.seed = play == 0 ? 555 : 0;
        REQUIRE(player.play(20, sound, options));
        CadenceLayerInfo info;
        REQUIRE(player.layer_info(20, 0, info));
        CHECK(info.variation < 3);
        CHECK(info.variation != previous);
        previous = info.variation;
        REQUIRE(player.stop(20));
    }
}

TEST_CASE(cadence_player_random_is_reproducible_per_seed) {
    auto a = constant_clip(0.1f, 480);
    auto b = constant_clip(0.2f, 480);
    auto c = constant_clip(0.3f, 480);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(c != nullptr);

    Cadence sound("random");
    sound.spatial = false;
    sound.loop = true;
    SoundLayer layer;
    layer.mode = SoundContainerMode::Random;
    layer.variations.push_back(SoundVariation{a.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    layer.variations.push_back(SoundVariation{b.get(), 2.0f, 0.0f, 1.0f, 0.0f});
    layer.variations.push_back(SoundVariation{c.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    REQUIRE(sound.add_layer(std::move(layer)) != kInvalidVariation);
    REQUIRE(sound.validate(nullptr));

    AudioMixer mixer_a;
    AudioMixer mixer_b;
    SoundClassRegistry classes;
    CadencePlayer player_a(mixer_a, classes);
    CadencePlayer player_b(mixer_b, classes);
    CadencePlayOptions options;
    options.params = flat_params();

    usize sequence_a[10] = {};
    usize sequence_b[10] = {};
    for (u32 play = 0; play < 10; ++play) {
        options.seed = play == 0 ? 2024 : 0;
        REQUIRE(player_a.play(30, sound, options));
        REQUIRE(player_b.play(30, sound, options));
        CadenceLayerInfo info_a;
        CadenceLayerInfo info_b;
        REQUIRE(player_a.layer_info(30, 0, info_a));
        REQUIRE(player_b.layer_info(30, 0, info_b));
        sequence_a[play] = info_a.variation;
        sequence_b[play] = info_b.variation;
        REQUIRE(player_a.stop(30));
        REQUIRE(player_b.stop(30));
    }
    for (u32 play = 0; play < 10; ++play) {
        CHECK(sequence_a[play] == sequence_b[play]);
        CHECK(sequence_a[play] < 3);
    }
}

TEST_CASE(cadence_player_applies_live_sound_class_changes) {
    auto clip = constant_clip(0.25f);
    REQUIRE(clip != nullptr);

    SoundClassRegistry classes;
    const u32 root = classes.add("Root");
    const u32 game = classes.add("Game", root);
    REQUIRE(root != kInvalidSoundClass);
    REQUIRE(game != kInvalidSoundClass);
    SoundClassProperties root_props;
    root_props.volume_db = -6.0f;
    root_props.pitch = 2.0f;
    REQUIRE(classes.set_properties(root, root_props));
    SoundClassProperties game_props;
    game_props.volume_db = -6.0f;
    game_props.pitch = 2.0f;
    game_props.low_pass_hz = 20000.0f;
    game_props.attenuation_distance_scale = 2.0f;
    game_props.bus = AudioBus::Music;
    game_props.bus_override = true;
    REQUIRE(classes.set_properties(game, game_props));

    Cadence sound("class cue");
    sound.spatial = false;
    sound.loop = true;
    sound.sound_class = "Game";
    sound.ref_distance = 1.0f;
    sound.max_distance = 10.0f;
    sound.curve = AudioAttenuationCurve::Linear;
    SoundLayer layer;
    layer.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    REQUIRE(sound.add_layer(std::move(layer)) != kInvalidVariation);
    REQUIRE(sound.validate(nullptr));

    AudioMixer mixer;
    CadencePlayer player(mixer, classes);
    CadencePlayOptions options;
    options.params = flat_params();
    REQUIRE(player.play(40, sound, options));

    CadenceInstanceInfo info;
    REQUIRE(player.instance_info(40, info));
    CHECK(info.bus == AudioBus::Music);
    CadenceLayerInfo layer_info;
    REQUIRE(player.layer_info(40, 0, layer_info));
    CHECK_NEAR(layer_info.pitch, 4.0, 1.0e-5);
    const f32 class_gain = db_to_linear(-12.0f);

    (void)render(mixer);
    const std::vector<f32> initial = render(mixer);
    CHECK_NEAR(peak(initial), soft_clip(0.25f * class_gain * 0.70710678f), 0.01);

 // Parent edit halves the volume live.
    root_props.volume_db = -12.0f;
    REQUIRE(classes.set_properties(root, root_props));
    player.update(0.016f);
    (void)render(mixer);
    const std::vector<f32> quieter = render(mixer);
    CHECK(peak(quieter) < peak(initial) * 0.75f);
    CHECK_NEAR(peak(quieter), soft_clip(0.25f * db_to_linear(-18.0f) * 0.70710678f), 0.01);

 // Bus override changes reach the live instance.
    game_props.bus = AudioBus::SFX;
    REQUIRE(classes.set_properties(game, game_props));
    player.update(0.016f);
    REQUIRE(player.instance_info(40, info));
    CHECK(info.bus == AudioBus::SFX);

 // Low-pass changes reach the layer.
    game_props.low_pass_hz = 750.0f;
    REQUIRE(classes.set_properties(game, game_props));
    player.update(0.016f);
    REQUIRE(player.layer_info(40, 0, layer_info));
    CHECK_NEAR(layer_info.low_pass_hz, 750.0, 1.0e-3);

 // Unknown sound classes are rejected at play time.
    Cadence unknown("unknown class");
    unknown.sound_class = "DoesNotExist";
    SoundLayer unknown_layer;
    unknown_layer.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    REQUIRE(unknown.add_layer(std::move(unknown_layer)) != kInvalidVariation);
    CHECK(!player.play(41, unknown, options));
}

TEST_CASE(cadence_player_uses_class_distance_scale) {
    auto clip = constant_clip(0.25f);
    REQUIRE(clip != nullptr);

    SoundClassRegistry classes;
    const u32 footsteps = classes.add("Footsteps");
    REQUIRE(footsteps != kInvalidSoundClass);
    SoundClassProperties props;
    props.attenuation_distance_scale = 2.0f;
    REQUIRE(classes.set_properties(footsteps, props));

    Cadence sound("scaled");
    sound.spatial = true;
    sound.loop = true;
    sound.sound_class = "Footsteps";
    sound.ref_distance = 1.0f;
    sound.max_distance = 10.0f;
    sound.curve = AudioAttenuationCurve::Linear;
    SoundLayer layer;
    layer.variations.push_back(SoundVariation{clip.get(), 1.0f, 0.0f, 1.0f, 0.0f});
    REQUIRE(sound.add_layer(std::move(layer)) != kInvalidVariation);
    REQUIRE(sound.validate(nullptr));

    AudioMixer mixer;
    CadencePlayer player(mixer, classes);
    CadencePlayOptions options;
    options.params.loop = true;
    options.params.spatial = true;
    REQUIRE(player.play(50, sound, options));
    REQUIRE(player.set_transform(50, Vec3{0.0f, 0.0f, -8.0f}, Vec3{}));
    (void)render(mixer);
    const std::vector<f32> audible = render(mixer);
    CHECK(peak(audible) > 0.01f);

 // Shrinking the scale to 0.5 puts the 8 m source beyond the 5 m cutoff.
    props.attenuation_distance_scale = 0.5f;
    REQUIRE(classes.set_properties(footsteps, props));
    player.update(0.016f);
    for (u32 block = 0; block < 3; ++block) {
        (void)render(mixer);
    }
    const std::vector<f32> silent = render(mixer);
    CHECK(peak(silent) < 0.01f);
}

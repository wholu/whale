#include "whale/audio/CadencePlayer.h"

#include "whale/audio/AudioClip.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

constexpr f32 kTinyGain = 0.01f;
constexpr f32 kTinyPitch = 1.0e-4f;
constexpr f32 kTinyLowPass = 0.5f;

[[nodiscard]] f32 sanitize_finite(f32 value, f32 fallback) noexcept {
    return std::isfinite(value) ? value : fallback;
}

[[nodiscard]] u64 mix_seed(u64 value) noexcept {
    value += 0x9E3779B97F4A7C15ull;
    value = (value ^ (value >> 30u)) * 0xBF58476D1CE4E5B9ull;
    value = (value ^ (value >> 27u)) * 0x94D049BB133111EBull;
    return value ^ (value >> 31u);
}

[[nodiscard]] u64 meta_voice_id(u64 source, usize layer) noexcept {
    const u64 mixed = mix_seed(source ^ (0x9E3779B97F4A7C15ull * static_cast<u64>(layer + 1u)));
    return kCadenceVoiceTag | (mixed & 0x0000FFFFFFFFFFFFull);
}

} // namespace

CadencePlayer::CadencePlayer(AudioMixer& mixer, const SoundClassRegistry& classes)
    : mixer_(mixer), classes_(classes) {}

const CadencePlayer::Instance* CadencePlayer::find_instance(u64 source) const noexcept {
    const auto found = instances_.find(source);
    return found == instances_.end() ? nullptr : &found->second;
}

CadencePlayer::Instance* CadencePlayer::find_instance(u64 source) noexcept {
    const auto found = instances_.find(source);
    return found == instances_.end() ? nullptr : &found->second;
}

usize CadencePlayer::parameter_index(const Cadence& sound, SoundParamId id) const noexcept {
    const std::vector<SoundParameter>& parameters = sound.parameters();
    for (usize index = 0; index < parameters.size(); ++index) {
        if (parameters[index].id == id) {
            return index;
        }
    }
    return kInvalidVariation;
}

AudioBus CadencePlayer::resolve_bus(const Instance& instance) const noexcept {
    if (instance.options.override_bus) {
        return instance.options.params.bus;
    }
    if (instance.resolved.bus_overridden) {
        return instance.resolved.bus;
    }
    return instance.sound->bus;
}

f32 CadencePlayer::resolve_ref_distance(const Instance& instance) const noexcept {
    if (instance.options.override_distance) {
        return instance.options.params.ref_distance;
    }
    const f32 scale = instance.resolved.attenuation_distance_scale;
    return instance.sound->ref_distance * scale;
}

f32 CadencePlayer::resolve_max_distance(const Instance& instance) const noexcept {
    if (instance.options.override_distance) {
        return instance.options.params.max_distance;
    }
    const f32 scale = instance.resolved.attenuation_distance_scale;
    return instance.sound->max_distance * scale;
}

void CadencePlayer::compute_layer(const Instance& instance, usize layer_index, f32& gain_db,
                                    f32& pitch, f32& start_offset, f32& low_pass_hz) const noexcept {
    const Cadence& sound = *instance.sound;
    if (layer_index >= sound.layers().size() || layer_index >= instance.layers.size()) {
        gain_db = instance.options.params.gain_db + sound.gain_db + instance.resolved.volume_db;
        pitch = std::clamp(
            sanitize_finite(instance.options.params.pitch * sound.pitch * instance.resolved.pitch,
                            1.0f),
            0.25f, 4.0f);
        start_offset = std::max(0.0f, sanitize_finite(instance.options.params.start_offset, 0.0f));
        low_pass_hz = std::clamp(
            std::min({instance.options.params.low_pass_hz, sound.low_pass_hz,
                      instance.resolved.low_pass_hz}),
            20.0f, 20000.0f);
        return;
    }
    const SoundLayer& layer = sound.layers()[layer_index];
    const LayerRuntime& runtime = instance.layers[layer_index];
    gain_db = instance.options.params.gain_db + sound.gain_db + instance.resolved.volume_db +
              layer.gain_db + runtime.variation_gain_db + runtime.smoothed_gain_db;
    pitch = instance.options.params.pitch * sound.pitch * instance.resolved.pitch * layer.pitch *
            runtime.variation_pitch * runtime.smoothed_pitch;
    // Match AudioMixer's supported playback range so reported values are the
    // ones the voice actually uses.
    pitch = std::clamp(sanitize_finite(pitch, 1.0f), 0.25f, 4.0f);
    start_offset = std::max(
        0.0f, sanitize_finite(instance.options.params.start_offset + runtime.variation_offset +
                                  runtime.smoothed_offset,
                              0.0f));
    low_pass_hz = std::min(instance.options.params.low_pass_hz, sound.low_pass_hz);
    low_pass_hz = std::min(low_pass_hz, instance.resolved.low_pass_hz);
    low_pass_hz = std::min(low_pass_hz, layer.low_pass_hz);
    low_pass_hz = std::min(low_pass_hz, runtime.smoothed_low_pass);
    low_pass_hz = std::clamp(sanitize_finite(low_pass_hz, 20000.0f), 20.0f, 20000.0f);
}

void CadencePlayer::apply_layer_targets(Instance& instance, bool force) noexcept {
    for (usize index = 0; index < instance.layers.size(); ++index) {
        LayerRuntime& runtime = instance.layers[index];
        f32 gain = 0.0f;
        f32 pitch = 1.0f;
        f32 offset = 0.0f;
        f32 low_pass = 20000.0f;
        compute_layer(instance, index, gain, pitch, offset, low_pass);
        (void)offset;
        if (force || std::fabs(gain - runtime.applied_gain_db) > kTinyGain) {
            (void)mixer_.set_gain(runtime.voice, gain);
            runtime.applied_gain_db = gain;
        }
        if (force || std::fabs(pitch - runtime.applied_pitch) > kTinyPitch) {
            (void)mixer_.set_pitch(runtime.voice, pitch);
            runtime.applied_pitch = pitch;
        }
        if (force || std::fabs(low_pass - runtime.applied_low_pass) > kTinyLowPass) {
            (void)mixer_.set_low_pass(runtime.voice, low_pass);
            runtime.applied_low_pass = low_pass;
        }
    }
}

bool CadencePlayer::play(u64 source, const Cadence& sound,
                           const CadencePlayOptions& options) {
    if (source == kInvalidAudioSourceId || !sound.validate(nullptr)) {
        return false;
    }

    ResolvedSoundClass resolved;
    if (!sound.sound_class.empty()) {
        const u32 class_index = classes_.find(sound.sound_class);
        if (class_index == kInvalidSoundClass) {
            return false;
        }
        resolved = classes_.resolve(class_index);
    }

    release_instance(source, true);

    Instance instance;
    instance.sound = &sound;
    instance.options = options;
    instance.resolved = resolved;
    instance.effective_bus = resolve_bus(instance);

    CueState& cue = cue_states_[&sound];
    if (!cue.seeded) {
        play_serial_ += 1u;
        cue.seed = options.seed != 0
                       ? options.seed
                       : mix_seed(source ^ (play_serial_ * 0x9E3779B97F4A7C15ull));
        if (cue.seed == 0) {
            cue.seed = 0x9E3779B97F4A7C15ull;
        }
        cue.picker.reset(cue.seed);
        cue.seeded = true;
    } else if (options.seed != 0 && options.seed != cue.seed) {
        // An explicit seed restarts the container state, which makes replays
        // reproducible.
        cue.seed = options.seed;
        cue.picker.reset(cue.seed);
    }
    instance.seed = cue.seed;

    const std::vector<SoundParameter>& parameters = sound.parameters();
    for (usize index = 0; index < parameters.size(); ++index) {
        const SoundParameter& parameter = parameters[index];
        f32 value = parameter.default_value;
        const auto global = globals_.find(parameter.id);
        if (global != globals_.end() && std::isfinite(global->second)) {
            value = std::clamp(global->second, parameter.min_value, parameter.max_value);
        }
        instance.values[index] = value;
    }

    const std::vector<SoundLayer>& layers = sound.layers();
    instance.layers.resize(layers.size());

    auto stop_started = [this, &instance]() {
        for (const LayerRuntime& runtime : instance.layers) {
            if (runtime.voice != 0) {
                (void)mixer_.stop(runtime.voice);
            }
        }
    };

    f32 longest = 0.0f;
    bool looping = false;
    for (usize layer_index = 0; layer_index < layers.size(); ++layer_index) {
        const SoundLayer& layer = layers[layer_index];
        LayerRuntime runtime;
        runtime.voice = meta_voice_id(source, layer_index);
        runtime.variation = cue.picker.pick(layer_index, layer);
        if (runtime.variation == kInvalidVariation ||
            runtime.variation >= layer.variations.size()) {
            stop_started();
            return false;
        }
        const SoundVariation& variation = layer.variations[runtime.variation];
        runtime.variation_gain_db = sanitize_finite(variation.gain_db, 0.0f);
        runtime.variation_pitch =
            std::clamp(sanitize_finite(variation.pitch, 1.0f), 0.01f, 8.0f);
        runtime.variation_offset = std::max(0.0f, sanitize_finite(variation.start_offset, 0.0f));
        runtime.spatial = options.params.spatial && sound.spatial && layer.spatial;
        runtime.loop = layer.loop || sound.loop || options.params.loop;
        runtime.bindings.resize(layer.bindings.size());

        f32 gain_sum = 0.0f;
        f32 pitch_product = 1.0f;
        f32 offset_sum = 0.0f;
        f32 low_pass_min = 20000.0f;
        for (usize binding_index = 0; binding_index < layer.bindings.size(); ++binding_index) {
            const SoundParameterBinding& binding = layer.bindings[binding_index];
            const usize parameter = parameter_index(sound, binding.parameter);
            const f32 mapped =
                binding.map(parameter == kInvalidVariation ? 0.0f : instance.values[parameter]);
            runtime.bindings[binding_index] = BindingRuntime{mapped, mapped, mapped, 0.0f, 0.0f};
            switch (binding.target) {
            case SoundParameterTarget::GainDb:
                gain_sum += mapped;
                break;
            case SoundParameterTarget::Pitch:
                pitch_product *= std::max(mapped, 0.01f);
                break;
            case SoundParameterTarget::StartOffset:
                offset_sum += std::max(mapped, 0.0f);
                break;
            case SoundParameterTarget::LowPassHz:
                low_pass_min = std::min(low_pass_min, mapped);
                break;
            }
        }
        runtime.smoothed_gain_db = gain_sum;
        runtime.smoothed_pitch = pitch_product;
        runtime.smoothed_offset = offset_sum;
        runtime.smoothed_low_pass = low_pass_min;

        // Move the runtime into the instance before evaluating so the binding
        // defaults are part of the first play parameters.
        instance.layers[layer_index] = std::move(runtime);
        LayerRuntime& stored = instance.layers[layer_index];

        f32 gain = 0.0f;
        f32 pitch = 1.0f;
        f32 offset = 0.0f;
        f32 low_pass = 20000.0f;
        compute_layer(instance, layer_index, gain, pitch, offset, low_pass);

        AudioPlayParams params = options.params;
        params.bus = instance.effective_bus;
        params.gain_db = gain;
        params.pitch = pitch;
        params.start_offset = offset;
        params.low_pass_hz = low_pass;
        params.loop = stored.loop;
        params.spatial = stored.spatial;
        params.priority = sound.priority + options.params.priority;
        if (options.override_distance) {
            params.ref_distance = options.params.ref_distance;
            params.max_distance = options.params.max_distance;
            params.rolloff = options.params.rolloff;
            params.curve = options.params.curve;
            params.attenuation_curve = options.params.attenuation_curve;
        } else {
            params.ref_distance = resolve_ref_distance(instance);
            params.max_distance = resolve_max_distance(instance);
            params.rolloff = sound.rolloff;
            params.curve = sound.curve;
            params.attenuation_curve =
                sound.curve == AudioAttenuationCurve::Custom ? &sound.attenuation : nullptr;
        }

        if (!mixer_.play(stored.voice, *variation.clip, params)) {
            stop_started();
            return false;
        }
        stored.applied_gain_db = gain;
        stored.applied_pitch = pitch;
        stored.applied_low_pass = low_pass;
        if (!stored.loop) {
            const f32 rate = static_cast<f32>(variation.clip->sample_rate());
            const f32 seconds =
                rate > 0.0f ? static_cast<f32>(variation.clip->frames()) / (rate * pitch) : 0.0f;
            longest = std::max(longest, offset + seconds);
        } else {
            looping = true;
        }
    }

    instance.looping = looping;
    instance.duration = looping ? 0.0f : longest + 0.05f;
    instances_.emplace(source, std::move(instance));
    return true;
}

void CadencePlayer::release_instance(u64 source, bool stop_voices) noexcept {
    const auto found = instances_.find(source);
    if (found == instances_.end()) {
        return;
    }
    if (stop_voices) {
        for (LayerRuntime& runtime : found->second.layers) {
            if (runtime.voice != 0) {
                (void)mixer_.stop(runtime.voice);
            }
        }
    }
    instances_.erase(found);
}

bool CadencePlayer::stop(u64 source) noexcept {
    if (find_instance(source) == nullptr) {
        return false;
    }
    release_instance(source, true);
    return true;
}

bool CadencePlayer::pause(u64 source, bool paused) noexcept {
    Instance* instance = find_instance(source);
    if (instance == nullptr) {
        return false;
    }
    instance->paused = paused;
    for (const LayerRuntime& runtime : instance->layers) {
        (void)mixer_.pause(runtime.voice, paused);
    }
    return true;
}

bool CadencePlayer::seek(u64 source, u32 frame) noexcept {
    Instance* instance = find_instance(source);
    if (instance == nullptr) {
        return false;
    }
    instance->elapsed = 0.0f;
    for (const LayerRuntime& runtime : instance->layers) {
        (void)mixer_.seek(runtime.voice, frame);
    }
    return true;
}

bool CadencePlayer::set_transform(u64 source, const Vec3& position,
                                    const Vec3& velocity) noexcept {
    Instance* instance = find_instance(source);
    if (instance == nullptr) {
        return false;
    }
    for (const LayerRuntime& runtime : instance->layers) {
        (void)mixer_.set_transform(runtime.voice, position, velocity);
    }
    return true;
}

bool CadencePlayer::set_parameter(u64 source, SoundParamId id, f32 value) noexcept {
    Instance* instance = find_instance(source);
    if (instance == nullptr || !std::isfinite(value)) {
        return false;
    }
    const usize index = parameter_index(*instance->sound, id);
    if (index == kInvalidVariation) {
        return false;
    }
    const SoundParameter* parameter = instance->sound->find_parameter(id);
    if (parameter == nullptr) {
        return false;
    }
    instance->values[index] = std::clamp(value, parameter->min_value, parameter->max_value);
    return true;
}

bool CadencePlayer::set_parameter(u64 source, std::string_view name, f32 value) noexcept {
    const SoundParamId id = sound_parameter_id(name);
    return id != kInvalidSoundParam && set_parameter(source, id, value);
}

void CadencePlayer::set_global_parameter(SoundParamId id, f32 value) noexcept {
    if (id == kInvalidSoundParam || !std::isfinite(value)) {
        return;
    }
    globals_[id] = value;
    for (auto& [source, instance] : instances_) {
        (void)source;
        const usize index = parameter_index(*instance.sound, id);
        if (index == kInvalidVariation) {
            continue;
        }
        const SoundParameter* parameter = instance.sound->find_parameter(id);
        if (parameter != nullptr) {
            instance.values[index] = std::clamp(value, parameter->min_value, parameter->max_value);
        }
    }
}

void CadencePlayer::clear_global_parameter(SoundParamId id) noexcept {
    globals_.erase(id);
}

void CadencePlayer::update(f32 dt) {
    const f32 step = std::isfinite(dt) && dt > 0.0f ? std::min(dt, 1.0f) : 0.0f;

    for (auto iterator = instances_.begin(); iterator != instances_.end();) {
        Instance& instance = iterator->second;
        const Cadence& sound = *instance.sound;

        // Re-resolve the sound class every update so a parent edit is applied
        // live. Volume/pitch feed the per-layer targets below; distance scale
        // and bus need explicit commands.
        if (!sound.sound_class.empty()) {
            const u32 class_index = classes_.find(sound.sound_class);
            if (class_index != kInvalidSoundClass) {
                const ResolvedSoundClass next = classes_.resolve(class_index);
                const bool distance_changed =
                    std::fabs(next.attenuation_distance_scale -
                              instance.resolved.attenuation_distance_scale) > 1.0e-6f;
                instance.resolved = next;

                const AudioBus bus = resolve_bus(instance);
                if (bus != instance.effective_bus) {
                    instance.effective_bus = bus;
                    for (const LayerRuntime& runtime : instance.layers) {
                        (void)mixer_.set_bus(runtime.voice, bus);
                    }
                }
                if (distance_changed && !instance.options.override_distance) {
                    AudioPlayParams params = instance.options.params;
                    params.ref_distance = resolve_ref_distance(instance);
                    params.max_distance = resolve_max_distance(instance);
                    params.rolloff = sound.rolloff;
                    params.curve = sound.curve;
                    params.attenuation_curve =
                        sound.curve == AudioAttenuationCurve::Custom ? &sound.attenuation : nullptr;
                    for (const LayerRuntime& runtime : instance.layers) {
                        (void)mixer_.set_attenuation(runtime.voice, params);
                    }
                }
            }
        }

        const std::vector<SoundLayer>& layers = sound.layers();
        const usize layer_count = std::min(instance.layers.size(), layers.size());
        for (usize layer_index = 0; layer_index < layer_count; ++layer_index) {
            LayerRuntime& runtime = instance.layers[layer_index];
            const SoundLayer& layer = layers[layer_index];
            f32 gain_sum = 0.0f;
            f32 pitch_product = 1.0f;
            f32 offset_sum = 0.0f;
            f32 low_pass_min = 20000.0f;
            const usize binding_count = std::min(layer.bindings.size(), runtime.bindings.size());
            for (usize binding_index = 0; binding_index < binding_count; ++binding_index) {
                const SoundParameterBinding& binding = layer.bindings[binding_index];
                const usize parameter = parameter_index(sound, binding.parameter);
                const f32 mapped =
                    binding.map(parameter == kInvalidVariation ? 0.0f : instance.values[parameter]);
                BindingRuntime& state = runtime.bindings[binding_index];
                if (std::fabs(mapped - state.target) > 1.0e-6f) {
                    state.start = state.current;
                    state.target = mapped;
                    state.elapsed = 0.0f;
                    state.duration =
                        mapped >= state.start ? binding.attack_seconds : binding.release_seconds;
                    if (state.duration <= 0.0f) {
                        state.current = mapped;
                    }
                }
                if (state.duration > 0.0f && state.current != state.target) {
                    state.elapsed += step;
                    const f32 t = std::clamp(state.elapsed / state.duration, 0.0f, 1.0f);
                    state.current = state.start + (state.target - state.start) * t;
                    if (t >= 1.0f) {
                        state.current = state.target;
                        state.duration = 0.0f;
                    }
                }
                switch (binding.target) {
                case SoundParameterTarget::GainDb:
                    gain_sum += state.current;
                    break;
                case SoundParameterTarget::Pitch:
                    pitch_product *= std::max(state.current, 0.01f);
                    break;
                case SoundParameterTarget::StartOffset:
                    offset_sum += std::max(state.current, 0.0f);
                    break;
                case SoundParameterTarget::LowPassHz:
                    low_pass_min = std::min(low_pass_min, state.current);
                    break;
                }
            }
            runtime.smoothed_gain_db = gain_sum;
            runtime.smoothed_pitch = pitch_product;
            runtime.smoothed_offset = offset_sum;
            runtime.smoothed_low_pass = low_pass_min;
        }
        apply_layer_targets(instance, false);

        if (!instance.paused) {
            instance.elapsed += step;
        }
        if (!instance.looping && instance.duration > 0.0f &&
            instance.elapsed >= instance.duration) {
            const u64 source = iterator->first;
            ++iterator;
            release_instance(source, true);
            continue;
        }
        ++iterator;
    }
}

bool CadencePlayer::instance_info(u64 source, CadenceInstanceInfo& info) const noexcept {
    const Instance* instance = find_instance(source);
    if (instance == nullptr) {
        return false;
    }
    info.source = source;
    info.sound = instance->sound;
    info.seed = instance->seed;
    info.layer_count = instance->layers.size();
    info.elapsed_seconds = instance->elapsed;
    info.duration_seconds = instance->duration;
    info.bus = instance->effective_bus;
    info.paused = instance->paused;
    info.looping = instance->looping;
    return true;
}

bool CadencePlayer::layer_info(u64 source, usize layer, CadenceLayerInfo& info) const noexcept {
    const Instance* instance = find_instance(source);
    if (instance == nullptr || layer >= instance->layers.size()) {
        return false;
    }
    const LayerRuntime& runtime = instance->layers[layer];
    info.voice = runtime.voice;
    info.variation = runtime.variation;
    info.gain_db = runtime.applied_gain_db;
    info.pitch = runtime.applied_pitch;
    info.low_pass_hz = runtime.applied_low_pass;
    info.spatial = runtime.spatial;
    info.loop = runtime.loop;
    return true;
}

bool CadencePlayer::parameter_value(u64 source, SoundParamId id, f32& value) const noexcept {
    const Instance* instance = find_instance(source);
    if (instance == nullptr) {
        return false;
    }
    const usize index = parameter_index(*instance->sound, id);
    if (index == kInvalidVariation) {
        return false;
    }
    value = instance->values[index];
    return true;
}

} // namespace whale

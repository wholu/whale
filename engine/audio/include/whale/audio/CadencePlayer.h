#pragma once

#include "whale/audio/AudioMixer.h"
#include "whale/audio/Cadence.h"
#include "whale/audio/SoundClass.h"

#include <string_view>
#include <unordered_map>
#include <vector>

namespace whale {

// High 16 bits tag Cadence child voices so they can never collide with
// caller-supplied source ids. Each layer owns one mixer voice.
inline constexpr u64 kCadenceVoiceTag = 0x4D50ull << 48u;

struct CadencePlayOptions {
    AudioPlayParams params{};
    // When true, params.bus wins over the sound class/cue bus.
    bool override_bus = false;
    // When true, params.ref_distance/max_distance/rolloff/curve replace the
    // cue-authored attenuation. By default the cue wins so a sound asset stays
    // self-contained.
    bool override_distance = false;
    // 0 derives a per-play seed from the source id and an internal counter;
    // non-zero makes container picks reproducible.
    u64 seed = 0;
};

struct CadenceInstanceInfo {
    u64 source = kInvalidAudioSourceId;
    const Cadence* sound = nullptr;
    u64 seed = 0;
    usize layer_count = 0;
    f32 elapsed_seconds = 0.0f;
    f32 duration_seconds = 0.0f;
    AudioBus bus = AudioBus::SFX;
    bool paused = false;
    bool looping = false;
};

struct CadenceLayerInfo {
    u64 voice = 0;
    usize variation = kInvalidVariation;
    f32 gain_db = 0.0f;
    f32 pitch = 1.0f;
    f32 low_pass_hz = 20000.0f;
    bool spatial = true;
    bool loop = false;
};

// Main-thread bridge between Cadence assets and AudioMixer. A cue instance
// expands into one mixer voice per layer, evaluates parameter bindings every
// update with linear attack/release, applies live sound-class changes (volume,
// pitch, low-pass, distance scale, bus), and releases one-shot instances after
// their authored duration.
//
// Call update() once per frame before AudioMixer::process(). The player never
// allocates while ramping; play() allocates the instance, layer and binding
// tables on the main thread.
class CadencePlayer {
public:
    CadencePlayer(AudioMixer& mixer, const SoundClassRegistry& classes);
    ~CadencePlayer() = default;
    CadencePlayer(const CadencePlayer&) = delete;
    CadencePlayer& operator=(const CadencePlayer&) = delete;

    // Restarts `source` if it is already playing. Returns false for an invalid
    // cue, an unknown sound class, or a full command ring.
    [[nodiscard]] bool play(u64 source, const Cadence& sound,
                            const CadencePlayOptions& options = {});
    bool stop(u64 source) noexcept;
    bool pause(u64 source, bool paused) noexcept;
    bool seek(u64 source, u32 frame) noexcept;
    bool set_transform(u64 source, const Vec3& position, const Vec3& velocity) noexcept;

    // Clamps to the authored parameter range. Returns false for an unknown
    // parameter or source.
    bool set_parameter(u64 source, SoundParamId id, f32 value) noexcept;
    bool set_parameter(u64 source, std::string_view name, f32 value) noexcept;
    // Applies to every live instance that declares the parameter.
    void set_global_parameter(SoundParamId id, f32 value) noexcept;
    void clear_global_parameter(SoundParamId id) noexcept;

    void update(f32 dt);

    [[nodiscard]] usize active_instances() const noexcept { return instances_.size(); }
    [[nodiscard]] bool instance_info(u64 source, CadenceInstanceInfo& info) const noexcept;
    [[nodiscard]] bool layer_info(u64 source, usize layer, CadenceLayerInfo& info) const noexcept;
    [[nodiscard]] bool parameter_value(u64 source, SoundParamId id, f32& value) const noexcept;

    [[nodiscard]] AudioMixer& mixer() noexcept { return mixer_; }

private:
    struct BindingRuntime {
        f32 current = 0.0f;
        f32 start = 0.0f;
        f32 target = 0.0f;
        f32 elapsed = 0.0f;
        f32 duration = 0.0f;
    };

    struct LayerRuntime {
        u64 voice = 0;
        usize variation = kInvalidVariation;
        f32 variation_gain_db = 0.0f;
        f32 variation_pitch = 1.0f;
        f32 variation_offset = 0.0f;
        f32 applied_gain_db = 0.0f;
        f32 applied_pitch = 1.0f;
        f32 applied_low_pass = 20000.0f;
        f32 smoothed_gain_db = 0.0f;
        f32 smoothed_pitch = 1.0f;
        f32 smoothed_offset = 0.0f;
        f32 smoothed_low_pass = 20000.0f;
        bool spatial = true;
        bool loop = false;
        std::vector<BindingRuntime> bindings;
    };

    struct Instance {
        const Cadence* sound = nullptr;
        CadencePlayOptions options{};
        std::array<f32, kMaxCadenceParameters> values{};
        std::vector<LayerRuntime> layers;
        ResolvedSoundClass resolved{};
        AudioBus effective_bus = AudioBus::SFX;
        u64 seed = 0;
        f32 elapsed = 0.0f;
        f32 duration = 0.0f;
        bool paused = false;
        bool looping = false;
    };

    [[nodiscard]] const Instance* find_instance(u64 source) const noexcept;
    [[nodiscard]] Instance* find_instance(u64 source) noexcept;
    [[nodiscard]] usize parameter_index(const Cadence& sound, SoundParamId id) const noexcept;
    [[nodiscard]] AudioBus resolve_bus(const Instance& instance) const noexcept;
    [[nodiscard]] f32 resolve_ref_distance(const Instance& instance) const noexcept;
    [[nodiscard]] f32 resolve_max_distance(const Instance& instance) const noexcept;
    void compute_layer(const Instance& instance, usize layer_index, f32& gain_db, f32& pitch,
                       f32& start_offset, f32& low_pass_hz) const noexcept;
    void apply_layer_targets(Instance& instance, bool force) noexcept;
    void release_instance(u64 source, bool stop_voices) noexcept;

    // Container state is per cue, not per instance: a sequence container keeps
    // cycling across repeated one-shot plays (footsteps), and random-no-repeat
    // remembers the previous shot. Keyed by asset address, so assets must
    // outlive the player.
    struct CueState {
        SoundVariationPicker picker;
        u64 seed = 0;
        bool seeded = false;
    };

    AudioMixer& mixer_;
    const SoundClassRegistry& classes_;
    std::unordered_map<u64, Instance> instances_;
    std::unordered_map<const Cadence*, CueState> cue_states_;
    std::unordered_map<SoundParamId, f32> globals_;
    u64 play_serial_ = 0;
};

} // namespace whale

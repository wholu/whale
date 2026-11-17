#pragma once

#include "whale/audio/AudioTypes.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace whale {

class AudioClip;

// Stable parameter key derived from the authored name. Zero is reserved for
// "not a parameter", so an empty name is rejected.
using SoundParamId = u32;
inline constexpr SoundParamId kInvalidSoundParam = 0;
[[nodiscard]] SoundParamId sound_parameter_id(std::string_view name) noexcept;

inline constexpr usize kMaxCadenceLayers = 16;
inline constexpr usize kMaxCadenceParameters = 32;
inline constexpr usize kMaxCadenceBindings = 8;
inline constexpr usize kInvalidVariation = static_cast<usize>(-1);

struct SoundParameter {
    SoundParamId id = kInvalidSoundParam;
    std::string name;
    f32 default_value = 0.0f;
    f32 min_value = 0.0f;
    f32 max_value = 1.0f;
};

enum class SoundParameterTarget : u8 {
    GainDb = 0,
    Pitch,
    StartOffset,
    LowPassHz,
};

// Maps a parameter value into a layer property. The mapping is a linear
// normalization followed by a lerp into the output range, like the
// normalized/unit ranges the reference uses for modulation destinations. Attack/release
// are applied by CadencePlayer as linear ramps toward the mapped target.
struct SoundParameterBinding {
    SoundParamId parameter = kInvalidSoundParam;
    SoundParameterTarget target = SoundParameterTarget::GainDb;
    f32 input_min = 0.0f;
    f32 input_max = 1.0f;
    f32 output_min = 0.0f;
    f32 output_max = 1.0f;
    f32 attack_seconds = 0.05f;
    f32 release_seconds = 0.10f;

    [[nodiscard]] f32 map(f32 value) const noexcept;
};

enum class SoundContainerMode : u8 {
    Single = 0,     // first valid variation
    Random,         // weighted random
    RandomNoRepeat, // weighted random excluding the previous pick
    Sequence,       // weighted order, cycling
};

struct SoundVariation {
    const AudioClip* clip = nullptr;
    f32 weight = 1.0f;
    f32 gain_db = 0.0f;
    f32 pitch = 1.0f;
    f32 start_offset = 0.0f;
};

struct SoundLayer {
    std::string name;
    SoundContainerMode mode = SoundContainerMode::Single;
    std::vector<SoundVariation> variations;
    std::vector<SoundParameterBinding> bindings;
    f32 gain_db = 0.0f;
    f32 pitch = 1.0f;
    f32 low_pass_hz = 20000.0f;
    bool loop = false;
    bool spatial = true;
};

// Parameter-driven, layered sound asset (Cadence cue layer). Layers are mixed by
// the CadencePlayer as separate mixer voices; each layer picks one variation
// through its container and evaluates its parameter bindings every update.
class Cadence {
public:
    explicit Cadence(std::string name = {});

    [[nodiscard]] const std::string& name() const noexcept { return name_; }

 // Duplicate ids/names are rejected. Returns false when the parameter table
 // is full or the range is invalid.
    [[nodiscard]] bool add_parameter(SoundParamId id, std::string name, f32 default_value,
                                     f32 min_value = 0.0f, f32 max_value = 1.0f);
    [[nodiscard]] bool add_parameter(std::string name, f32 default_value,
                                     f32 min_value = 0.0f, f32 max_value = 1.0f);
    [[nodiscard]] const SoundParameter* find_parameter(SoundParamId id) const noexcept;
    [[nodiscard]] const SoundParameter* find_parameter(std::string_view name) const noexcept;

 // Returns kInvalidVariation when the layer budget is exhausted.
    [[nodiscard]] usize add_layer(SoundLayer layer);
    [[nodiscard]] const std::vector<SoundParameter>& parameters() const noexcept { return parameters_; }
    [[nodiscard]] const std::vector<SoundLayer>& layers() const noexcept { return layers_; }
    [[nodiscard]] std::vector<SoundLayer>& layers() noexcept { return layers_; }

 // Main-thread validation used by the importer/editor and by play(). On
 // failure `error` receives a short reason when provided.
    [[nodiscard]] bool validate(std::string* error = nullptr) const;

 // Authored cue defaults. The player combines these with the sound class,
 // caller overrides, layer values, and parameter bindings.
    f32 gain_db = 0.0f;
    f32 pitch = 1.0f;
    f32 low_pass_hz = 20000.0f;
    f32 ref_distance = 1.0f;
    f32 max_distance = 30.0f;
    f32 rolloff = 1.0f;
    u32 priority = 0;
    AudioBus bus = AudioBus::SFX;
    AudioAttenuationCurve curve = AudioAttenuationCurve::Inverse;
    AudioAttenuationCurveData attenuation{};
    std::string sound_class;
    bool spatial = true;
    bool loop = false;

private:
    std::string name_;
    std::vector<SoundParameter> parameters_;
    std::vector<SoundLayer> layers_;
};

// Deterministic weighted variation picker with per-layer sequence/no-repeat
// state. Seeded so tests and replays are reproducible.
class SoundVariationPicker {
public:
    SoundVariationPicker() noexcept = default;
    explicit SoundVariationPicker(u64 seed) noexcept { reset(seed); }

    void reset(u64 seed) noexcept;
    [[nodiscard]] usize pick(usize layer_index, const SoundLayer& layer) noexcept;

    [[nodiscard]] u64 state() const noexcept { return state_; }

private:
    [[nodiscard]] u64 next_u64() noexcept;
    [[nodiscard]] f32 next_unit() noexcept;
    [[nodiscard]] usize weighted_pick(const SoundLayer& layer, usize exclude, bool has_exclude) noexcept;

    u64 state_ = 0x9E3779B97F4A7C15ull;
    std::array<usize, kMaxCadenceLayers> cursor_{};
    std::array<usize, kMaxCadenceLayers> last_{};
    std::array<bool, kMaxCadenceLayers> has_last_{};
};

} // namespace whale

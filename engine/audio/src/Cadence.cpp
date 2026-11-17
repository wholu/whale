#include "whale/audio/Cadence.h"

#include "whale/audio/AudioClip.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale {

namespace {

[[nodiscard]] bool valid_variation(const SoundVariation& variation) noexcept {
    return variation.clip != nullptr && variation.clip->valid() && std::isfinite(variation.weight) &&
           variation.weight > 0.0f;
}

[[nodiscard]] f32 finite_or(f32 value, f32 fallback) noexcept {
    return std::isfinite(value) ? value : fallback;
}

} // namespace

SoundParamId sound_parameter_id(std::string_view name) noexcept {
    if (name.empty()) {
        return kInvalidSoundParam;
    }
    u32 hash = 2166136261u;
    for (char character : name) {
        hash ^= static_cast<u8>(character);
        hash *= 16777619u;
    }
    return hash == 0 ? 1u : hash;
}

f32 SoundParameterBinding::map(f32 value) const noexcept {
    const f32 safe_min = finite_or(input_min, 0.0f);
    const f32 safe_max = finite_or(input_max, 1.0f);
    const f32 safe_out_min = finite_or(output_min, 0.0f);
    const f32 safe_out_max = finite_or(output_max, safe_out_min);
    if (!std::isfinite(value)) {
        value = safe_min;
    }
    f32 normalized = 0.0f;
    if (safe_max > safe_min) {
        normalized = std::clamp((value - safe_min) / (safe_max - safe_min), 0.0f, 1.0f);
    } else {
        normalized = value >= safe_max ? 1.0f : 0.0f;
    }
    return safe_out_min + (safe_out_max - safe_out_min) * normalized;
}

Cadence::Cadence(std::string name) : name_(std::move(name)) {}

bool Cadence::add_parameter(SoundParamId id, std::string name, f32 default_value, f32 min_value,
                              f32 max_value) {
    if (id == kInvalidSoundParam || name.empty() || parameters_.size() >= kMaxCadenceParameters) {
        return false;
    }
    if (!std::isfinite(min_value) || !std::isfinite(max_value) || min_value > max_value) {
        return false;
    }
    if (!std::isfinite(default_value)) {
        return false;
    }
    for (const SoundParameter& existing : parameters_) {
        if (existing.id == id || existing.name == name) {
            return false;
        }
    }
    parameters_.push_back(SoundParameter{id, std::move(name),
                                         std::clamp(default_value, min_value, max_value), min_value,
                                         max_value});
    return true;
}

bool Cadence::add_parameter(std::string name, f32 default_value, f32 min_value, f32 max_value) {
    const SoundParamId id = sound_parameter_id(name);
    return add_parameter(id, std::move(name), default_value, min_value, max_value);
}

const SoundParameter* Cadence::find_parameter(SoundParamId id) const noexcept {
    for (const SoundParameter& parameter : parameters_) {
        if (parameter.id == id) {
            return &parameter;
        }
    }
    return nullptr;
}

const SoundParameter* Cadence::find_parameter(std::string_view name) const noexcept {
    const SoundParamId id = sound_parameter_id(name);
    return id == kInvalidSoundParam ? nullptr : find_parameter(id);
}

usize Cadence::add_layer(SoundLayer layer) {
    if (layers_.size() >= kMaxCadenceLayers) {
        return kInvalidVariation;
    }
    layers_.push_back(std::move(layer));
    return layers_.size() - 1u;
}

bool Cadence::validate(std::string* error) const {
    auto fail = [error](const char* reason) {
        if (error != nullptr) {
            *error = reason;
        }
        return false;
    };
    if (name_.empty()) {
        return fail("meta sound name is empty");
    }
    if (parameters_.size() > kMaxCadenceParameters) {
        return fail("too many parameters");
    }
    if (layers_.empty()) {
        return fail("meta sound has no layers");
    }
    if (layers_.size() > kMaxCadenceLayers) {
        return fail("too many layers");
    }
    if (attenuation.count > kAudioMaxAttenuationPoints) {
        return fail("too many attenuation points");
    }
    for (const SoundLayer& layer : layers_) {
        if (layer.variations.empty()) {
            return fail("layer has no variations");
        }
        if (layer.bindings.size() > kMaxCadenceBindings) {
            return fail("layer has too many parameter bindings");
        }
        for (const SoundParameterBinding& binding : layer.bindings) {
            if (find_parameter(binding.parameter) == nullptr) {
                return fail("binding references an unknown parameter");
            }
            if (!std::isfinite(binding.attack_seconds) || !std::isfinite(binding.release_seconds) ||
                binding.attack_seconds < 0.0f || binding.release_seconds < 0.0f) {
                return fail("binding attack/release is invalid");
            }
        }
        bool any_valid = false;
        for (const SoundVariation& variation : layer.variations) {
            if (!std::isfinite(variation.weight) || variation.weight < 0.0f) {
                return fail("variation weight is invalid");
            }
            if (variation.weight > 0.0f) {
                if (variation.clip == nullptr || !variation.clip->valid()) {
                    return fail("variation clip is invalid");
                }
                any_valid = true;
            }
        }
        if (!any_valid) {
            return fail("layer has no playable variation");
        }
    }
    if (error != nullptr) {
        error->clear();
    }
    return true;
}

void SoundVariationPicker::reset(u64 seed) noexcept {
    state_ = seed == 0 ? 0x9E3779B97F4A7C15ull : seed;
    cursor_.fill(0);
    last_.fill(0);
    has_last_.fill(false);
}

u64 SoundVariationPicker::next_u64() noexcept {
    state_ += 0x9E3779B97F4A7C15ull;
    u64 value = state_;
    value = (value ^ (value >> 30u)) * 0xBF58476D1CE4E5B9ull;
    value = (value ^ (value >> 27u)) * 0x94D049BB133111EBull;
    return value ^ (value >> 31u);
}

f32 SoundVariationPicker::next_unit() noexcept {
    return static_cast<f32>(next_u64() >> 40u) * (1.0f / 16777216.0f);
}

usize SoundVariationPicker::weighted_pick(const SoundLayer& layer, usize exclude, bool has_exclude) noexcept {
    f32 total = 0.0f;
    for (usize index = 0; index < layer.variations.size(); ++index) {
        if (has_exclude && index == exclude) {
            continue;
        }
        const SoundVariation& variation = layer.variations[index];
        if (valid_variation(variation)) {
            total += variation.weight;
        }
    }
    if (total <= 0.0f) {
        return kInvalidVariation;
    }
    const f32 roll = next_unit() * total;
    f32 cumulative = 0.0f;
    usize fallback = kInvalidVariation;
    for (usize index = 0; index < layer.variations.size(); ++index) {
        if (has_exclude && index == exclude) {
            continue;
        }
        const SoundVariation& variation = layer.variations[index];
        if (!valid_variation(variation)) {
            continue;
        }
        fallback = index;
        cumulative += variation.weight;
        if (cumulative > roll) {
            return index;
        }
    }
    return fallback;
}

usize SoundVariationPicker::pick(usize layer_index, const SoundLayer& layer) noexcept {
    const usize scope = layer_index < kMaxCadenceLayers ? layer_index : 0;
    const usize count = layer.variations.size();
    if (count == 0) {
        return kInvalidVariation;
    }

    usize first_valid = kInvalidVariation;
    usize valid_count = 0;
    for (usize index = 0; index < count; ++index) {
        if (valid_variation(layer.variations[index])) {
            if (first_valid == kInvalidVariation) {
                first_valid = index;
            }
            ++valid_count;
        }
    }
    if (first_valid == kInvalidVariation) {
        return kInvalidVariation;
    }

    usize selected = kInvalidVariation;
    switch (layer.mode) {
    case SoundContainerMode::Single:
        selected = first_valid;
        break;
    case SoundContainerMode::Sequence: {
        usize cursor = cursor_[scope] % count;
        for (usize attempt = 0; attempt < count; ++attempt) {
            if (valid_variation(layer.variations[cursor])) {
                selected = cursor;
                cursor_[scope] = (cursor + 1u) % count;
                break;
            }
            cursor = (cursor + 1u) % count;
        }
        break;
    }
    case SoundContainerMode::RandomNoRepeat: {
        if (valid_count <= 1) {
            selected = first_valid;
        } else {
            const bool exclude = has_last_[scope] && last_[scope] < count;
            selected = weighted_pick(layer, exclude ? last_[scope] : 0, exclude);
            if (selected == kInvalidVariation) {
                selected = weighted_pick(layer, 0, false);
            }
        }
        break;
    }
    case SoundContainerMode::Random:
    default:
        selected = weighted_pick(layer, 0, false);
        break;
    }
    if (selected == kInvalidVariation) {
        selected = first_valid;
    }
    last_[scope] = selected;
    has_last_[scope] = true;
    return selected;
}

} // namespace whale

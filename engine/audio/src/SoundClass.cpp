#include "whale/audio/SoundClass.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale {

namespace {

[[nodiscard]] f32 clamp_finite(f32 value, f32 low, f32 high, f32 fallback) noexcept {
    if (!std::isfinite(value)) {
        return fallback;
    }
    return std::clamp(value, low, high);
}

} // namespace

u32 SoundClassRegistry::add(std::string name, u32 parent) {
    if (name.empty()) {
        return kInvalidSoundClass;
    }
    if (parent != kInvalidSoundClass && parent >= nodes_.size()) {
        return kInvalidSoundClass;
    }
    if (find(name) != kInvalidSoundClass) {
        return kInvalidSoundClass;
    }
    nodes_.push_back(Node{std::move(name), parent, SoundClassProperties{}});
    return static_cast<u32>(nodes_.size() - 1u);
}

u32 SoundClassRegistry::find(std::string_view name) const noexcept {
    for (usize index = 0; index < nodes_.size(); ++index) {
        if (std::string_view(nodes_[index].name) == name) {
            return static_cast<u32>(index);
        }
    }
    return kInvalidSoundClass;
}

bool SoundClassRegistry::set_parent(u32 index, u32 parent) noexcept {
    if (index >= nodes_.size()) {
        return false;
    }
    if (parent != kInvalidSoundClass) {
        if (parent >= nodes_.size() || parent == index) {
            return false;
        }
 // Walking up from the candidate parent must never reach the class we
 // are re-parenting. The node count bounds the walk even if the table
 // were somehow corrupted.
        u32 cursor = parent;
        for (usize step = 0; step < nodes_.size(); ++step) {
            if (cursor == index) {
                return false;
            }
            if (cursor == kInvalidSoundClass || cursor >= nodes_.size()) {
                break;
            }
            cursor = nodes_[cursor].parent;
        }
        if (cursor == index) {
            return false;
        }
    }
    nodes_[index].parent = parent;
    return true;
}

bool SoundClassRegistry::set_properties(u32 index, const SoundClassProperties& properties) noexcept {
    if (index >= nodes_.size()) {
        return false;
    }
    SoundClassProperties sanitized = properties;
    sanitized.volume_db = clamp_finite(sanitized.volume_db, -96.0f, 24.0f, 0.0f);
    sanitized.pitch = clamp_finite(sanitized.pitch, 0.01f, 8.0f, 1.0f);
    sanitized.low_pass_hz = clamp_finite(sanitized.low_pass_hz, 20.0f, 20000.0f, 20000.0f);
    sanitized.attenuation_distance_scale =
        clamp_finite(sanitized.attenuation_distance_scale, 0.0f, 100.0f, 1.0f);
    if (static_cast<u8>(sanitized.bus) >= kAudioBusCount) {
        sanitized.bus = AudioBus::SFX;
    }
    nodes_[index].properties = sanitized;
    return true;
}

const SoundClassProperties* SoundClassRegistry::properties(u32 index) const noexcept {
    if (index >= nodes_.size()) {
        return nullptr;
    }
    return &nodes_[index].properties;
}

std::string_view SoundClassRegistry::name(u32 index) const noexcept {
    if (index >= nodes_.size()) {
        return {};
    }
    return nodes_[index].name;
}

u32 SoundClassRegistry::parent(u32 index) const noexcept {
    if (index >= nodes_.size()) {
        return kInvalidSoundClass;
    }
    return nodes_[index].parent;
}

ResolvedSoundClass SoundClassRegistry::resolve(u32 index) const noexcept {
    ResolvedSoundClass resolved;
    if (index >= nodes_.size()) {
        return resolved;
    }

 // Collect the chain leaf -> root, then apply root -> leaf.
    u32 chain[64] = {};
    usize depth = 0;
    u32 cursor = index;
    while (cursor != kInvalidSoundClass && cursor < nodes_.size() && depth < 64) {
        chain[depth++] = cursor;
        cursor = nodes_[cursor].parent;
    }

    f32 volume_linear = 1.0f;
    for (usize position = depth; position > 0; --position) {
        const SoundClassProperties& properties = nodes_[chain[position - 1]].properties;
        volume_linear *= db_to_linear(properties.volume_db);
        resolved.pitch *= std::clamp(properties.pitch, 0.01f, 8.0f);
        resolved.is_music = resolved.is_music || properties.is_music;
        resolved.is_ui = resolved.is_ui || properties.is_ui;
        if (properties.bus_override) {
            resolved.bus = properties.bus;
            resolved.bus_overridden = true;
        }
 // Not propagated in the reference: the leaf class authors the effective value.
        resolved.low_pass_hz = std::clamp(properties.low_pass_hz, 20.0f, 20000.0f);
        resolved.attenuation_distance_scale =
            std::clamp(properties.attenuation_distance_scale, 0.0f, 100.0f);
    }

    resolved.volume_linear = volume_linear;
    resolved.volume_db = linear_to_db(volume_linear);
    resolved.pitch = std::clamp(resolved.pitch, 0.01f, 8.0f);
    return resolved;
}

ResolvedSoundClass SoundClassRegistry::resolve(std::string_view name) const noexcept {
    return resolve(find(name));
}

} // namespace whale

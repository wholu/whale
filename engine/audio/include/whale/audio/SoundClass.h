#pragma once

#include "whale/audio/AudioTypes.h"

#include <string>
#include <string_view>
#include <vector>

namespace whale {

inline constexpr u32 kInvalidSoundClass = 0xFFFFFFFFu;

// Authored properties of one sound class. Volume and pitch multiply down the
// hierarchy (the reference caches these as products in
// FAudioDevice::RecursivelyCacheSoundClassProperties); the music/UI flags
// propagate with OR. Low-pass frequency and attenuation distance scale are
// *not* propagated in the reference, so the effective value is the one authored on the
// class itself.
struct SoundClassProperties {
    f32 volume_db = 0.0f;
    f32 pitch = 1.0f;
    f32 low_pass_hz = 20000.0f;
    f32 attenuation_distance_scale = 1.0f;
 // Sound classes have no bus in the reference; this is our bridge into the fixed bus
 // graph. A class only wins when bus_override is set on an ancestor.
    AudioBus bus = AudioBus::SFX;
    bool bus_override = false;
    bool is_music = false;
    bool is_ui = false;
};

// Fully composed values for one class, ready to feed AudioPlayParams.
struct ResolvedSoundClass {
    f32 volume_db = 0.0f;
    f32 volume_linear = 1.0f;
    f32 pitch = 1.0f;
    f32 low_pass_hz = 20000.0f;
    f32 attenuation_distance_scale = 1.0f;
    AudioBus bus = AudioBus::SFX;
    bool bus_overridden = false;
    bool is_music = false;
    bool is_ui = false;
};

// Main-thread registry. Names are the stable authored key; indices are only
// handles. Resolution is computed on demand so a parent edit is visible to
// every child immediately (the Cadence player re-resolves each update).
class SoundClassRegistry {
public:
    SoundClassRegistry() = default;

 // Returns kInvalidSoundClass for an empty/duplicate name or an unknown
 // parent.
    [[nodiscard]] u32 add(std::string name, u32 parent = kInvalidSoundClass);
    [[nodiscard]] u32 find(std::string_view name) const noexcept;

 // Re-parents a class. Returns false for unknown indices or when the move
 // would create a cycle.
    [[nodiscard]] bool set_parent(u32 index, u32 parent) noexcept;
    [[nodiscard]] bool set_properties(u32 index, const SoundClassProperties& properties) noexcept;

    [[nodiscard]] const SoundClassProperties* properties(u32 index) const noexcept;
    [[nodiscard]] std::string_view name(u32 index) const noexcept;
    [[nodiscard]] u32 parent(u32 index) const noexcept;

 // Walks to the root and composes volume/pitch/flags with the reference semantics.
 // Unknown indices resolve to neutral defaults.
    [[nodiscard]] ResolvedSoundClass resolve(u32 index) const noexcept;
    [[nodiscard]] ResolvedSoundClass resolve(std::string_view name) const noexcept;

    [[nodiscard]] usize size() const noexcept { return nodes_.size(); }
    void clear() noexcept { nodes_.clear(); }

private:
    struct Node {
        std::string name;
        u32 parent = kInvalidSoundClass;
        SoundClassProperties properties{};
    };

    std::vector<Node> nodes_;
};

} // namespace whale

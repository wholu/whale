#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <string>

namespace whale {

// Fixed M15 bus set. A later send graph can add user buses without changing
// the audio thread's DSP, but the authored data must never depend on the
// numeric order of this enum.
enum class AudioBus : u8 {
    Music = 0,
    SFX = 1,
    UI = 2,
    Ambient = 3,
    Voice = 4,
};

inline constexpr usize kAudioBusCount = 5;
inline constexpr u32 kInvalidAudioVoice = 0xFFFFFFFFu;

[[nodiscard]] constexpr const char* audio_bus_name(AudioBus bus) noexcept {
    switch (bus) {
    case AudioBus::Music:
        return "Music";
    case AudioBus::SFX:
        return "SFX";
    case AudioBus::UI:
        return "UI";
    case AudioBus::Ambient:
        return "Ambient";
    case AudioBus::Voice:
        return "Voice";
    }
    return "SFX";
}

// Playback state published by the audio system. Only Stopped is serialized:
// the mixer owns the real state and the main thread learns about it through
// events.
enum class AudioState : u8 {
    Stopped = 0,
    Playing = 1,
    Paused = 2,
    Virtual = 3,
};

// Authored emitter. Mono clips are spatialized; stereo clips are forced 2D.
// Runtime fields (state, voice) are not written to disk.
struct AudioSourceComponent {
    std::string clip_uri;
    AudioBus bus = AudioBus::SFX;
    f32 gain_db = 0.0f;
    f32 pitch = 1.0f;
    bool loop = false;
    bool play_on_awake = false;
    bool spatial = true;
    f32 ref_distance = 1.0f;
    f32 max_distance = 30.0f;
    f32 rolloff = 1.0f;
    // Cone parameters are authored now so save files survive a later cone
    // implementation. M15 does not apply them.
    f32 inner_angle = 360.0f;
    f32 outer_angle = 360.0f;
    f32 outer_gain = 1.0f;
    f32 start_offset = 0.0f;

    AudioState state = AudioState::Stopped;
    u32 voice = kInvalidAudioVoice;

    // Binaural rendering for mono spatial sources. Serialized as an optional
    // trailing byte so version-1 scenes without it still load.
    bool hrtf = false;
};

// One active listener wins: highest priority, then lowest entity index. Put it
// on the camera entity, or call AudioSystem::set_listener for a non-ECS camera.
struct AudioListenerComponent {
    f32 gain_db = 0.0f;
    i32 priority = 0;
    bool active = true;
};

enum class AudioReverbZoneShape : u8 {
    Sphere = 0,
    Box = 1,
};

// Authored reverb volume. The listener selects the highest-priority enabled
// zone that contains it; `inner_fade` controls how much of the radius/extent
// is a fade band, and `send_level` is blended by that factor. A selected zone
// also retunes the wet Freeverb return via AudioSystem.
struct AudioReverbZoneComponent {
    AudioReverbZoneShape shape = AudioReverbZoneShape::Sphere;
    Vec3 half_extents{10.0f, 4.0f, 10.0f};
    f32 radius = 10.0f;
    f32 inner_fade = 0.25f; // fraction of the radius/extent used as the fade band
    f32 send_level = 0.35f;
    f32 room_size = 0.6f;
    f32 damping = 0.45f;
    f32 width = 0.8f;
    i32 priority = 0;
    bool enabled = true;
};

} // namespace whale

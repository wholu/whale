#pragma once

#include "whale/audio/AudioTypes.h"

#include <type_traits>

namespace whale {

class AudioClip;

enum class AudioEventType : u8 {
    VoiceStarted = 0,
    VoiceEnded,
    ClipRetired,
    Underrun,
    DeviceLost,
    Stats,
};

struct AudioEvent {
    AudioEventType type = AudioEventType::Stats;
    u8 reserved8 = 0;
    u16 reserved16 = 0;
    u32 voice = 0;
    u64 source = kInvalidAudioSourceId;
    const AudioClip* clip = nullptr;
    AudioStatsSnapshot stats_snapshot{};

    [[nodiscard]] static AudioEvent voice_started(u32 voice, u64 source) {
        AudioEvent event;
        event.type = AudioEventType::VoiceStarted;
        event.voice = voice;
        event.source = source;
        return event;
    }

    [[nodiscard]] static AudioEvent voice_ended(u32 voice, u64 source) {
        AudioEvent event;
        event.type = AudioEventType::VoiceEnded;
        event.voice = voice;
        event.source = source;
        return event;
    }

    [[nodiscard]] static AudioEvent clip_retired(const AudioClip& clip) {
        AudioEvent event;
        event.type = AudioEventType::ClipRetired;
        event.clip = &clip;
        return event;
    }

    [[nodiscard]] static AudioEvent underrun(u32 voice, u64 source) {
        AudioEvent event;
        event.type = AudioEventType::Underrun;
        event.voice = voice;
        event.source = source;
        return event;
    }

    [[nodiscard]] static AudioEvent device_lost() {
        AudioEvent event;
        event.type = AudioEventType::DeviceLost;
        return event;
    }

    [[nodiscard]] static AudioEvent stats_event(const AudioStatsSnapshot& snapshot) {
        AudioEvent event;
        event.type = AudioEventType::Stats;
        event.stats_snapshot = snapshot;
        return event;
    }
};

static_assert(std::is_trivially_copyable_v<AudioEvent>, "AudioEvent crosses the realtime ring");

} // namespace whale

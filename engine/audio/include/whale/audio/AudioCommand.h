#pragma once

#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioTypes.h"

#include <algorithm>
#include <type_traits>

namespace whale {

class AudioClip;
class StreamSource;

enum class AudioCommandType : u8 {
    Play = 0,
    Stop,
    Pause,
    Resume,
    Seek,
    SetGain,
    SetPitch,
    SetLoop,
    SetBusGain,
    SetBusMute,
    SetMasterGain,
    SetMasterSend,
    SetBus,
    SetSpatial,
    SetListener,
    SetSourceTransform,
    RetireClip,
    SetBusSolo,
    SetBusSend,
    SetVoiceSend,
    SetOcclusion,
    SetLowPass,
    SetAttenuation,
    SetHrtf,
    SetReverbParams,
};

// Fixed-size POD command. Strings, paths, handles to engine containers, and
// allocations are forbidden here; the callback only sees stable raw pointers
// whose lifetime the main thread extends until it receives ClipRetired.
struct AudioCommand {
    AudioCommandType type = AudioCommandType::Stop;
    u8 bus = 0;
    u8 flags = 0;
    u16 reserved16 = 0;
    u32 frame = 0;
    u32 priority = 0;
    u32 voice = 0;
    u64 source = kInvalidAudioSourceId;
    const AudioClip* clip = nullptr;
    StreamSource* stream = nullptr;
    AudioPlayParams params{};
    AudioTransform transform{};
    AudioListener listener{};
    AudioDspParams dsp_params{};
    f32 value = 0.0f;
    bool flag = false;

    [[nodiscard]] static AudioCommand play(u64 source, const AudioClip& clip, const AudioPlayParams& params,
                                           StreamSource* stream = nullptr) {
        AudioCommand command;
        command.type = AudioCommandType::Play;
        command.source = source;
        command.clip = &clip;
        command.stream = stream;
        command.params = params;
        return command;
    }

    [[nodiscard]] static AudioCommand stop(u64 source) {
        AudioCommand command;
        command.type = AudioCommandType::Stop;
        command.source = source;
        return command;
    }

    [[nodiscard]] static AudioCommand pause(u64 source, bool paused) {
        AudioCommand command;
        command.type = paused ? AudioCommandType::Pause : AudioCommandType::Resume;
        command.source = source;
        return command;
    }

    [[nodiscard]] static AudioCommand seek(u64 source, u32 frame) {
        AudioCommand command;
        command.type = AudioCommandType::Seek;
        command.source = source;
        command.frame = frame;
        return command;
    }

    [[nodiscard]] static AudioCommand set_gain(u64 source, f32 gain_db) {
        AudioCommand command;
        command.type = AudioCommandType::SetGain;
        command.source = source;
        command.value = gain_db;
        return command;
    }

    [[nodiscard]] static AudioCommand set_pitch(u64 source, f32 pitch) {
        AudioCommand command;
        command.type = AudioCommandType::SetPitch;
        command.source = source;
        command.value = pitch;
        return command;
    }

    [[nodiscard]] static AudioCommand set_loop(u64 source, bool loop) {
        AudioCommand command;
        command.type = AudioCommandType::SetLoop;
        command.source = source;
        command.flag = loop;
        return command;
    }

    [[nodiscard]] static AudioCommand set_transform(u64 source, const AudioTransform& transform) {
        AudioCommand command;
        command.type = AudioCommandType::SetSourceTransform;
        command.source = source;
        command.transform = transform;
        return command;
    }

    [[nodiscard]] static AudioCommand set_bus_gain(AudioBus bus, f32 linear_gain) {
        AudioCommand command;
        command.type = AudioCommandType::SetBusGain;
        command.bus = static_cast<u8>(bus);
        command.value = linear_gain;
        return command;
    }

    [[nodiscard]] static AudioCommand set_bus_mute(AudioBus bus, bool mute) {
        AudioCommand command;
        command.type = AudioCommandType::SetBusMute;
        command.bus = static_cast<u8>(bus);
        command.flag = mute;
        return command;
    }

    [[nodiscard]] static AudioCommand set_source_bus(u64 source, AudioBus bus) {
        AudioCommand command;
        command.type = AudioCommandType::SetBus;
        command.source = source;
        command.bus = static_cast<u8>(bus);
        return command;
    }

    [[nodiscard]] static AudioCommand set_spatial(u64 source, bool spatial) {
        AudioCommand command;
        command.type = AudioCommandType::SetSpatial;
        command.source = source;
        command.flag = spatial;
        return command;
    }

    [[nodiscard]] static AudioCommand set_master_gain(f32 linear_gain) {
        AudioCommand command;
        command.type = AudioCommandType::SetMasterGain;
        command.value = linear_gain;
        return command;
    }

    [[nodiscard]] static AudioCommand set_master_send(f32 linear_gain) {
        AudioCommand command;
        command.type = AudioCommandType::SetMasterSend;
        command.value = linear_gain;
        return command;
    }

    [[nodiscard]] static AudioCommand set_listener(const AudioListener& listener) {
        AudioCommand command;
        command.type = AudioCommandType::SetListener;
        command.listener = listener;
        return command;
    }

    [[nodiscard]] static AudioCommand retire_clip(const AudioClip& clip) {
        AudioCommand command;
        command.type = AudioCommandType::RetireClip;
        command.clip = &clip;
        return command;
    }

    [[nodiscard]] static AudioCommand set_bus_solo(AudioBus bus, bool solo) {
        AudioCommand command;
        command.type = AudioCommandType::SetBusSolo;
        command.bus = static_cast<u8>(bus);
        command.flag = solo;
        return command;
    }

    [[nodiscard]] static AudioCommand set_bus_send(u32 bus, u32 target, f32 level) {
        AudioCommand command;
        command.type = AudioCommandType::SetBusSend;
        command.bus = static_cast<u8>(std::min(bus, 255u));
        command.frame = target;
        command.value = level;
        return command;
    }

    [[nodiscard]] static AudioCommand set_voice_send(u64 source, f32 level) {
        AudioCommand command;
        command.type = AudioCommandType::SetVoiceSend;
        command.source = source;
        command.value = level;
        return command;
    }

    [[nodiscard]] static AudioCommand set_occlusion(u64 source, f32 occlusion) {
        AudioCommand command;
        command.type = AudioCommandType::SetOcclusion;
        command.source = source;
        command.value = occlusion;
        return command;
    }

    [[nodiscard]] static AudioCommand set_low_pass(u64 source, f32 hz) {
        AudioCommand command;
        command.type = AudioCommandType::SetLowPass;
        command.source = source;
        command.value = hz;
        return command;
    }

    // Only the distance/curve fields of `params` are read. Used when a sound
    // class changes its attenuation distance scale while a voice is playing.
    [[nodiscard]] static AudioCommand set_attenuation(u64 source, const AudioPlayParams& params) {
        AudioCommand command;
        command.type = AudioCommandType::SetAttenuation;
        command.source = source;
        command.params = params;
        return command;
    }

    [[nodiscard]] static AudioCommand set_hrtf(u64 source, bool enabled) {
        AudioCommand command;
        command.type = AudioCommandType::SetHrtf;
        command.source = source;
        command.flag = enabled;
        return command;
    }

    [[nodiscard]] static AudioCommand set_reverb_params(const AudioDspParams& params) {
        AudioCommand command;
        command.type = AudioCommandType::SetReverbParams;
        command.dsp_params = params;
        return command;
    }
};

static_assert(std::is_trivially_copyable_v<AudioCommand>, "AudioCommand crosses the realtime ring");

} // namespace whale

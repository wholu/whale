#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/scene/AudioComponents.h"

#include <array>
#include <atomic>

namespace whale {

inline constexpr u32 kAudioSampleRate = 48000;
inline constexpr u32 kAudioChannels = 2;
inline constexpr f32 kAudioSpeedOfSound = 343.0f;
inline constexpr f32 kAudioFadeSeconds = 0.005f;
inline constexpr u32 kAudioFadeFrames = 240; // 5 ms at 48 kHz
inline constexpr u32 kAudioStreamChunkFrames = 1024;
inline constexpr u32 kAudioStreamChunkCount = 4;
inline constexpr u32 kAudioStreamCrossfadeFrames = 480;
inline constexpr usize kAudioMaxLogicalVoices = 128;
inline constexpr usize kAudioMaxRealVoices = 64;
inline constexpr u32 kAudioMaxStreams = 8;
inline constexpr usize kAudioResidentBudgetBytes = 32u * 1024u * 1024u;
inline constexpr usize kAudioMaxResidentClipBytes = 8u * 1024u * 1024u;

// Stable identity for a playback request. ECS callers use the packed entity,
// but direct users may pass any non-zero key.
using AudioSourceId = u64;
inline constexpr AudioSourceId kInvalidAudioSourceId = 0;

struct AudioTransform {
    Vec3 position{};
    Vec3 velocity{};
};

struct AudioListener {
    Vec3 position{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    Vec3 velocity{};
    f32 gain_db = 0.0f;
};

// Distance attenuation models. Inverse is the legacy M15 curve; linear and
// logarithmic are normalized to reach zero at max_distance. Custom evaluates
// an authored AudioAttenuationCurveData supplied by AudioPlayParams.
enum class AudioAttenuationCurve : u8 {
    Linear = 0,
    Inverse,
    Logarithmic,
    Custom,
};

inline constexpr u32 kAudioMaxAttenuationPoints = 8;

struct AudioAttenuationPoint {
    f32 x = 0.0f; // normalized distance in [0, 1]
    f32 gain = 1.0f;
};

// Custom distance attenuation, mirroring the reference's CustomAttenuationCurve: X is the
// distance normalized between ref_distance (0) and max_distance (1), Y is a
// linear gain clamped to [0, 1]. Points are kept sorted by X; the curve holds
// its last value past the final point. The owner must keep the data alive for
// as long as any voice references it, exactly like AudioClip.
struct AudioAttenuationCurveData {
    std::array<AudioAttenuationPoint, kAudioMaxAttenuationPoints> points{};
    u32 count = 0;

 // Returns false when the point is non-finite, the curve is full, or the
 // point is outside the normalized domain. Keeps points sorted by X.
    [[nodiscard]] bool add_point(f32 x, f32 gain) noexcept;
    void clear() noexcept { count = 0; }

    [[nodiscard]] f32 evaluate_normalized(f32 x) const noexcept;
 // x = (distance - ref) / (max - ref), clamped. Returns the value at x=0
 // for degenerate or non-finite ranges.
    [[nodiscard]] f32 evaluate(f32 distance, f32 ref_distance, f32 max_distance) const noexcept;
};

struct AudioPlayParams {
    AudioBus bus = AudioBus::SFX;
    f32 gain_db = 0.0f;
    f32 pitch = 1.0f;
    f32 ref_distance = 1.0f;
    f32 max_distance = 30.0f;
    f32 rolloff = 1.0f;
    f32 start_offset = 0.0f;
    u32 priority = 0;
    f32 send_level = 0.0f; // pre-fader send into the bus's send target
    f32 occlusion = 0.0f;  // 0 = open, 1 = fully occluded
    f32 low_pass_hz = 20000.0f; // authored sound-class / layer filter
    AudioAttenuationCurve curve = AudioAttenuationCurve::Inverse;
    const AudioAttenuationCurveData* attenuation_curve = nullptr;
    bool loop = false;
    bool spatial = true;
    bool hrtf = false; // binaural head-shadow/ITD renderer for mono spatial clips
};

struct AudioStatsSnapshot {
    u32 logical_voices = 0;
    u32 real_voices = 0;
    u32 virtual_voices = 0;
    u32 active_voices = 0;
    u32 underruns = 0;
    u64 frames_rendered = 0;
    f32 callback_ms_last = 0.0f;
    f32 callback_ms_p50 = 0.0f;
    f32 callback_ms_p99 = 0.0f;
    f32 callback_ms_peak = 0.0f;
    std::array<f32, kAudioBusCount> bus_peak_db{};
    std::array<f32, kAudioBusCount> bus_gain{};
    f32 dsp_ms_last = 0.0f;
    f32 dsp_ms_peak = 0.0f;
    u32 effect_nodes = 0;
    u32 hrtf_voices = 0;
    u32 resident_bytes = 0;
    u32 stream_bytes = 0;
    u32 device_sample_rate = kAudioSampleRate;
    u32 period_frames = 480;
    bool device_lost = false;
};

// Atomics are written once per callback and read by debug UI / logs. Floating
// point atomics are lock-free on the supported 64-bit targets.
class AudioStats {
public:
    AudioStats() noexcept {
        for (u32 bus = 0; bus < kAudioBusCount; ++bus) {
            bus_peak_db_[bus].store(-120.0f, std::memory_order_relaxed);
            bus_gain_[bus].store(1.0f, std::memory_order_relaxed);
        }
    }

    void publish(const AudioStatsSnapshot& values) noexcept;
    [[nodiscard]] AudioStatsSnapshot snapshot() const noexcept;

    void set_device_lost(bool lost) noexcept { device_lost_.store(lost, std::memory_order_release); }
    [[nodiscard]] bool device_lost() const noexcept { return device_lost_.load(std::memory_order_acquire); }
    void set_resident_bytes(u32 bytes) noexcept { resident_bytes_.store(bytes, std::memory_order_relaxed); }
    void set_stream_bytes(u32 bytes) noexcept { stream_bytes_.store(bytes, std::memory_order_relaxed); }

private:
    std::atomic<u32> logical_voices_{0};
    std::atomic<u32> real_voices_{0};
    std::atomic<u32> virtual_voices_{0};
    std::atomic<u32> active_voices_{0};
    std::atomic<u32> underruns_{0};
    std::atomic<u64> frames_rendered_{0};
    std::atomic<f32> callback_ms_last_{0.0f};
    std::atomic<f32> callback_ms_p50_{0.0f};
    std::atomic<f32> callback_ms_p99_{0.0f};
    std::atomic<f32> callback_ms_peak_{0.0f};
    std::array<std::atomic<f32>, kAudioBusCount> bus_peak_db_;
    std::array<std::atomic<f32>, kAudioBusCount> bus_gain_;
    std::atomic<f32> dsp_ms_last_{0.0f};
    std::atomic<f32> dsp_ms_peak_{0.0f};
    std::atomic<u32> effect_nodes_{0};
    std::atomic<u32> hrtf_voices_{0};
    std::atomic<u32> resident_bytes_{0};
    std::atomic<u32> stream_bytes_{0};
    std::atomic<u32> device_sample_rate_{kAudioSampleRate};
    std::atomic<u32> period_frames_{480};
    std::atomic<bool> device_lost_{false};
};

[[nodiscard]] f32 db_to_linear(f32 db) noexcept;
[[nodiscard]] f32 linear_to_db(f32 linear) noexcept;

// Distance gain for the inverse rolloff model. References <= 0 are treated as
// a point source; max_distance <= ref_distance disables the cutoff.
[[nodiscard]] f32 attenuation_gain(f32 distance, f32 ref_distance, f32 max_distance, f32 rolloff) noexcept;

// Curve-aware attenuation. Linear and logarithmic reach zero at max_distance;
// inverse keeps the historical 1/(1+rolloff*(d-ref)) falloff and also respects
// max_distance when it is finite. Custom without data falls back to linear.
[[nodiscard]] f32 attenuation_gain_curve(f32 distance, f32 ref_distance, f32 max_distance,
                                         f32 rolloff, AudioAttenuationCurve curve) noexcept;

// Full variant used by the mixer. Custom with non-null data evaluates the
// authored curve; every other case is identical to attenuation_gain_curve.
[[nodiscard]] f32 attenuation_gain_curve_data(f32 distance, f32 ref_distance, f32 max_distance,
                                              f32 rolloff, AudioAttenuationCurve curve,
                                              const AudioAttenuationCurveData* data) noexcept;

// One-pole low-pass cutoff implied by an occlusion factor in [0, 1].
[[nodiscard]] f32 occlusion_cutoff_hz(f32 occlusion) noexcept;

// Equal-power stereo pan. azimuth is radians, positive to the listener's
// right. At 0 both gains are sqrt(1/2).
void equal_power_pan(f32 azimuth, f32& out_left, f32& out_right) noexcept;

// Computes the azimuth from listener basis and direction to the source.
[[nodiscard]] f32 source_azimuth(const Vec3& listener_forward, const Vec3& listener_right,
                                 const Vec3& direction_to_source) noexcept;

// Positive relative velocity means the source recedes, so pitch falls.
[[nodiscard]] f32 doppler_rate(f32 relative_radial_velocity, f32 pitch) noexcept;

// Unity slope at zero, bounded to [-1, 1].
[[nodiscard]] f32 soft_clip(f32 sample) noexcept;
[[nodiscard]] f32 flush_denormal(f32 sample) noexcept;

} // namespace whale

#pragma once

#include "whale/audio/AudioConvolution.h"
#include "whale/core/Config.h"

#include <array>
#include <vector>

namespace whale {

// Fixed DSP node set used by the bus graph. Every node is allocation-free
// after prepare(). Processing never throws, never locks, and flushes NaN,
// infinity, and denormals so a bad parameter cannot poison the mix.
enum class AudioDspType : u8 {
    Gain = 0,
    Eq3,
    Compressor,
    Limiter,
    Reverb,
    Delay,
    Convolution,
};

inline constexpr u32 kAudioDspReverbCombs = 8;
inline constexpr u32 kAudioDspReverbAllpasses = 4;
inline constexpr f32 kAudioDspMaxDelaySeconds = 2.0f;
inline constexpr f32 kAudioDspMaxPreDelaySeconds = 0.25f;
inline constexpr f32 kAudioDspMinCutoffHz = 20.0f;
inline constexpr f32 kAudioDspMaxFrequencyHz = 20000.0f;

// Parameters are a single POD so commands, serialization, and tests can copy
// them without branching on the node type. Each node reads only its fields.
struct AudioDspParams {
    f32 gain_db = 0.0f;

    f32 eq_low_gain_db = 0.0f;
    f32 eq_mid_gain_db = 0.0f;
    f32 eq_high_gain_db = 0.0f;
    f32 eq_low_hz = 200.0f;
    f32 eq_mid_hz = 1000.0f;
    f32 eq_high_hz = 4000.0f;
    f32 eq_q = 0.70710678f;

    f32 threshold_db = -18.0f;
    f32 ratio = 4.0f;
    f32 attack_ms = 10.0f;
    f32 release_ms = 100.0f;
    f32 makeup_db = 0.0f;
    f32 mix = 1.0f;

    f32 ceiling_db = -0.3f;
    f32 limiter_release_ms = 50.0f;

    f32 room_size = 0.5f;
    f32 damping = 0.5f;
    f32 width = 1.0f;
    f32 wet = 0.33f;
    f32 dry = 0.67f;

    f32 delay_ms = 250.0f;
    f32 feedback = 0.35f;

    f32 pre_delay_ms = 0.0f; // convolution only, up to kAudioDspMaxPreDelaySeconds
};

// Direct Form II transposed biquad. This is an implementation detail of the
// three-band EQ node, exposed only because the node keeps three of them by
// value.
struct AudioBiquad {
    f32 b0 = 1.0f;
    f32 b1 = 0.0f;
    f32 b2 = 0.0f;
    f32 a1 = 0.0f;
    f32 a2 = 0.0f;
    f32 z1[2]{};
    f32 z2[2]{};
};

// One node instance owns all of its state. It is movable (the bus graph stores
// nodes by value) but not copyable, so delay/reverb buffers move instead of
// being duplicated through a command ring.
class AudioDspNode {
public:
    AudioDspNode() = default;
    explicit AudioDspNode(AudioDspType type, const AudioDspParams& params = {});
    ~AudioDspNode() = default;

    AudioDspNode(const AudioDspNode&) = delete;
    AudioDspNode& operator=(const AudioDspNode&) = delete;
    AudioDspNode(AudioDspNode&&) noexcept = default;
    AudioDspNode& operator=(AudioDspNode&&) noexcept = default;

    // Main thread only: sizes reverb/delay buffers and resets state. All other
    // methods below are safe on the audio callback.
    void prepare(u32 sample_rate);
    void reset() noexcept;

    void set_type(AudioDspType type) noexcept { type_ = type; }
    void set_params(const AudioDspParams& params) noexcept;
    [[nodiscard]] const AudioDspParams& params() const noexcept { return params_; }

    // Main thread only, convolution nodes only. `interleaved` is mono or
    // stereo. The IR is copied; preparing after a sample-rate change reuses it.
    // Returns false for a non-convolution node or an invalid response, and
    // clears any previous response so the node falls back to dry.
    bool set_impulse_response(const f32* interleaved, u32 frames, u32 channels);
    [[nodiscard]] u32 impulse_response_frames() const noexcept { return ir_frames_; }
    [[nodiscard]] u32 convolution_latency_frames() const noexcept {
        return convolution_.latency_frames();
    }
    [[nodiscard]] bool convolution_ready() const noexcept { return convolution_.ready(); }
    [[nodiscard]] bool convolution_direct() const noexcept { return convolution_.direct_mode(); }
    [[nodiscard]] usize convolution_allocated_bytes() const noexcept {
        return convolution_.allocated_bytes() + pre_delay_buffer_.capacity() * sizeof(f32);
    }

    void set_enabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }
    [[nodiscard]] bool prepared() const noexcept { return prepared_; }
    [[nodiscard]] AudioDspType type() const noexcept { return type_; }
    [[nodiscard]] u32 sample_rate() const noexcept { return sample_rate_; }

    // Stereo interleaved in-place processing.
    void process(f32* interleaved, u32 frames) noexcept;

    // Diagnostics: positive dB of gain reduction applied by the last sample of
    // the compressor or limiter. Zero for every other node type.
    [[nodiscard]] f32 gain_reduction_db() const noexcept;

private:
    struct ReverbState {
        std::array<std::vector<f32>, kAudioDspReverbCombs * 2> comb;
        std::array<u32, kAudioDspReverbCombs * 2> comb_pos{};
        std::array<f32, kAudioDspReverbCombs * 2> comb_store{};
        std::array<std::vector<f32>, kAudioDspReverbAllpasses * 2> allpass;
        std::array<u32, kAudioDspReverbAllpasses * 2> allpass_pos{};
    };

    void rebuild_coefficients() noexcept;
    void process_gain(f32* interleaved, u32 frames) noexcept;
    void process_eq(f32* interleaved, u32 frames) noexcept;
    void process_compressor(f32* interleaved, u32 frames) noexcept;
    void process_limiter(f32* interleaved, u32 frames) noexcept;
    void process_reverb(f32* interleaved, u32 frames) noexcept;
    void process_delay(f32* interleaved, u32 frames) noexcept;
    void process_convolution(f32* interleaved, u32 frames) noexcept;

    AudioDspType type_ = AudioDspType::Gain;
    AudioDspParams params_{};
    u32 sample_rate_ = 48000;
    bool prepared_ = false;
    bool enabled_ = true;
    bool dirty_ = true;

    AudioBiquad eq_low_{};
    AudioBiquad eq_mid_{};
    AudioBiquad eq_high_{};

    f32 comp_gr_db_ = 0.0f;
    f32 comp_attack_coeff_ = 0.0f;
    f32 comp_release_coeff_ = 0.0f;
    f32 comp_makeup_ = 1.0f;
    f32 comp_mix_ = 1.0f;

    f32 limiter_gain_ = 1.0f;
    f32 limiter_ceiling_ = 1.0f;
    f32 limiter_release_coeff_ = 0.0f;

    ReverbState reverb_{};
    std::vector<f32> delay_buffer_; // interleaved stereo
    u32 delay_pos_ = 0;
    u32 delay_frames_ = 1;

    AudioConvolution convolution_{};
    std::vector<f32> ir_interleaved_;
    u32 ir_frames_ = 0;
    u32 ir_channels_ = 0;
    // Rate the stored IR was authored at, so a device-rate change can resample it instead of
    // reinterpreting the taps at the new rate.
    u32 ir_sample_rate_ = 48000;

    // Convolution-only pre-delay ring and one-pole smoothed controls. All buffers
    // are sized by prepare(); the audio thread only reads and writes them.
    std::vector<f32> pre_delay_buffer_; // interleaved stereo
    u32 pre_delay_frames_ = 1;
    u32 pre_delay_pos_ = 0;
    f32 conv_pre_delay_frames_ = 0.0f;
    f32 conv_pre_delay_coeff_ = 0.0f;
    f32 conv_control_coeff_ = 0.0f;
    f32 conv_gain_ = 1.0f;
    f32 conv_wet_ = 1.0f;
    f32 conv_dry_ = 0.0f;
};

[[nodiscard]] const char* audio_dsp_type_name(AudioDspType type) noexcept;

} // namespace whale

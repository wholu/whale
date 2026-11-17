#pragma once

#include "whale/audio/AudioTypes.h"

#include <array>

namespace whale {

inline constexpr u32 kAudioSynthMaxVoices = 16;

enum class AudioSynthWaveform : u8 {
    Sine = 0,
    Saw,
    Noise,
};

// Small subtractive-style voice bank. All voices use the same waveform and
// envelope; per-note velocity scales the voice. Times are seconds, gain is dB.
struct AudioSynthParams {
    AudioSynthWaveform waveform = AudioSynthWaveform::Sine;
    f32 gain_db = -12.0f;
    f32 attack_seconds = 0.01f;
    f32 decay_seconds = 0.10f;
    f32 sustain = 0.70f;
    f32 release_seconds = 0.20f;
    f32 gain_smoothing_seconds = 0.005f;
    u32 max_voices = 8;
    // One-pole per-voice low-pass cutoff in Hz. 0 disables the filter (bit-identical bypass).
    // Clamped to [0, 0.45 * sample_rate] in set_params().
    f32 filter_cutoff_hz = 0.0f;
    // v2: resonance of the per-voice low-pass, clamped to [0, 0.95]. 0 keeps the
    // v1 one-pole response exactly; above 0 the voice uses a 2-pole state-variable
    // filter with a peak at the cutoff. Only meaningful with a nonzero cutoff.
    f32 filter_resonance = 0.0f;
    // v2 opt-in: cascade four one-pole sections with resonance feedback for a
    // steeper (24 dB/oct) low-pass. False keeps the 1-pole / 2-pole SVF paths
    // exactly; only meaningful with a nonzero filter_cutoff_hz.
    bool filter_ladder = false;
    // Global pitch bend in semitones, clamped to [-24, 24]. It scales every voice's increment.
    f32 pitch_bend_semitones = 0.0f;
    // v2: per-note portamento in seconds. A new note glides exponentially in
    // semitone space from the previously played note; 0 keeps the v1 immediate
    // pitch change and leaves the output bit-identical. Clamped to [0, 10].
    f32 portamento_seconds = 0.0f;
};

// Deterministic polyphonic synth. note_on/note_off/render are safe on the audio
// thread after prepare(); no allocation, locks, or logging. The voice steal
// policy is: released voice with the lowest envelope, then the quietest voice,
// then the oldest voice. Output is the voice sum through the mixer soft clip.
class AudioSynth {
public:
    AudioSynth() = default;

    void prepare(u32 sample_rate) noexcept;
    void reset() noexcept;

    void set_params(const AudioSynthParams& params) noexcept;
    [[nodiscard]] const AudioSynthParams& params() const noexcept { return params_; }
    // v2: per-voice bend wheel, in semitones on top of the global bend.
    // Returns false for an out-of-range voice index or a non-finite value.
    [[nodiscard]] bool set_voice_bend(u32 voice_index, f32 semitones) noexcept;

    // Returns false only when the note is outside [0, 127].
    bool note_on(u32 note, f32 velocity = 1.0f) noexcept;
    bool note_off(u32 note) noexcept;
    void all_notes_off() noexcept;

    void render(f32* interleaved, u32 frames) noexcept;

    [[nodiscard]] u32 active_voices() const noexcept;
    [[nodiscard]] u32 stolen_voices() const noexcept { return stolen_voices_; }
    [[nodiscard]] bool note_active(u32 note) const noexcept;
    [[nodiscard]] f32 smoothed_gain() const noexcept { return smoothed_gain_; }
    [[nodiscard]] u32 sample_rate() const noexcept { return sample_rate_; }

private:
    enum class Stage : u8 {
        Idle = 0,
        Attack,
        Decay,
        Sustain,
        Release,
    };

    struct Voice {
        Stage stage = Stage::Idle;
        u8 note = 0;
        u8 pad0 = 0;
        u16 pad1 = 0;
        f32 velocity = 1.0f;
        f32 bend_semitones = 0.0f;
        f32 level = 0.0f;
        f32 stage_start = 0.0f;
        u32 stage_pos = 0;
        u32 attack_samples = 0;
        u32 decay_samples = 0;
        u32 release_samples = 0;
        u64 serial = 0;
        u64 rng = 1;
        f64 phase = 0.0;
        f64 increment = 0.0;
        // Portamento state, in semitones (including bend). Unused when the
        // portamento time is zero.
        f64 glide_start = 0.0;
        f64 glide_target = 0.0;
        f64 glide_note = 0.0;
        u32 glide_samples = 0;
        u32 glide_pos = 0;
        // One-pole low-pass state; unused when the cutoff is 0.
        f32 filter_state = 0.0f;
        // Band state of the resonant (2-pole) path; unused when resonance is 0.
        f32 filter_band = 0.0f;
        // Four one-pole states of the opt-in ladder path.
        f32 ladder[4]{};
    };

    void start_attack(Voice& voice) noexcept;
    void start_release(Voice& voice) noexcept;
    void advance(Voice& voice) noexcept;
    [[nodiscard]] Voice& allocate_voice() noexcept;
    [[nodiscard]] u32 seconds_to_samples(f32 seconds) const noexcept;
    [[nodiscard]] f32 next_noise(Voice& voice) noexcept;
    [[nodiscard]] f32 voice_sample(Voice& voice) noexcept;
    [[nodiscard]] f64 note_increment(u32 note) const noexcept;
    [[nodiscard]] f64 voice_increment(const Voice& voice) const noexcept;
    [[nodiscard]] f64 increment_for_note(f64 note) const noexcept;
    void update_filter_coefficient() noexcept;

    std::array<Voice, kAudioSynthMaxVoices> voices_{};
    AudioSynthParams params_{};
    u32 sample_rate_ = kAudioSampleRate;
    u32 stolen_voices_ = 0;
    u64 serial_ = 0;
    // Previous triggered note, used as the portamento origin.
    u8 last_note_ = 0;
    bool has_last_note_ = false;
    f32 smoothed_gain_ = 0.0f;
    f32 filter_coefficient_ = 0.0f;
    // Chamberlin SVF coefficient and damping derived from cutoff/resonance.
    f32 filter_svf_f_ = 0.0f;
    f32 filter_svf_damping_ = 2.0f;
    bool prepared_ = false;
};

} // namespace whale

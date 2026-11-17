#include "whale/audio/AudioSynth.h"

#include <algorithm>
#include <cmath>

namespace whale {
namespace {

constexpr f32 kTwoPi = 6.28318530717958647692f;
constexpr f32 kPi = 3.14159265358979323846f;

[[nodiscard]] f32 clamp_finite(f32 value, f32 low, f32 high) noexcept {
    if (!std::isfinite(value)) {
        return low > 0.0f ? low : 0.0f;
    }
    return std::clamp(value, low, high);
}

[[nodiscard]] u64 splitmix64(u64 value) noexcept {
    value += 0x9E3779B97F4A7C15ull;
    value = (value ^ (value >> 30u)) * 0xBF58476D1CE4E5B9ull;
    value = (value ^ (value >> 27u)) * 0x94D049BB133111EBull;
    return value ^ (value >> 31u);
}

// Two-sample polynomial band-limited step. It removes most of the aliasing
// from the naive saw discontinuity without a wavetable.
[[nodiscard]] f32 poly_blep(f64 phase, f64 increment) noexcept {
    if (increment <= 0.0 || increment >= 1.0) {
        return 0.0f;
    }
    if (phase < increment) {
        const f64 t = phase / increment;
        return static_cast<f32>(t + t - t * t - 1.0);
    }
    if (phase > 1.0 - increment) {
        const f64 t = (phase - 1.0) / increment;
        return static_cast<f32>(t * t + t + t + 1.0);
    }
    return 0.0f;
}

} // namespace

void AudioSynth::prepare(u32 sample_rate) noexcept {
    sample_rate_ = sample_rate < 1000u ? kAudioSampleRate : sample_rate;
    if (sample_rate_ > 384000u) {
        sample_rate_ = 384000u;
    }
    prepared_ = true;
    reset();
    smoothed_gain_ = db_to_linear(params_.gain_db);
    update_filter_coefficient();
}

void AudioSynth::update_filter_coefficient() noexcept {
    const f32 maximum = static_cast<f32>(sample_rate_) * 0.45f;
    const f32 cutoff = clamp_finite(params_.filter_cutoff_hz, 0.0f, maximum);
    params_.filter_cutoff_hz = cutoff;
    filter_coefficient_ =
        cutoff <= 0.0f ? 0.0f : 1.0f - std::exp(-kTwoPi * cutoff / static_cast<f32>(sample_rate_));
    filter_coefficient_ = clamp_finite(filter_coefficient_, 0.0f, 1.0f);

    params_.filter_resonance = clamp_finite(params_.filter_resonance, 0.0f, 0.95f);
    const f32 resonance = params_.filter_resonance;
    // Chamberlin SVF: f = 2*sin(pi*fc/fs), damping = 2 for no resonance and
    // approaches 0.1 at the cap. The cap keeps the filter stable at 48 kHz.
    filter_svf_f_ = cutoff <= 0.0f ? 0.0f : 2.0f * std::sin(kPi * cutoff / static_cast<f32>(sample_rate_));
    filter_svf_damping_ = std::max(0.1f, 2.0f * (1.0f - resonance));
}

f64 AudioSynth::increment_for_note(f64 note) const noexcept {
    const f64 frequency = 440.0 * std::pow(2.0, (note - 69.0) / 12.0);
    return std::clamp(frequency / static_cast<f64>(sample_rate_), 1.0e-6, 0.49);
}

f64 AudioSynth::note_increment(u32 note) const noexcept {
    return increment_for_note(static_cast<f64>(note) + static_cast<f64>(params_.pitch_bend_semitones));
}

f64 AudioSynth::voice_increment(const Voice& voice) const noexcept {
    return increment_for_note(static_cast<f64>(voice.note) + static_cast<f64>(params_.pitch_bend_semitones) +
                              static_cast<f64>(voice.bend_semitones));
}

bool AudioSynth::set_voice_bend(u32 voice_index, f32 semitones) noexcept {
    if (voice_index >= params_.max_voices || !std::isfinite(semitones)) {
        return false;
    }
    Voice& voice = voices_[voice_index];
    if (voice.stage == Stage::Idle) {
        return false;
    }
    voice.bend_semitones = std::clamp(semitones, -24.0f, 24.0f);
    if (params_.portamento_seconds <= 0.0f || voice.glide_samples == 0u ||
        voice.glide_pos >= voice.glide_samples) {
        voice.increment = voice_increment(voice);
    }
    return true;
}

void AudioSynth::reset() noexcept {
    for (Voice& voice : voices_) {
        voice = Voice{};
    }
    stolen_voices_ = 0;
    serial_ = 0;
    last_note_ = 0;
    has_last_note_ = false;
    smoothed_gain_ = db_to_linear(params_.gain_db);
}

void AudioSynth::set_params(const AudioSynthParams& params) noexcept {
    params_ = params;
    params_.gain_db = clamp_finite(params_.gain_db, -96.0f, 24.0f);
    params_.attack_seconds = clamp_finite(params_.attack_seconds, 0.0f, 10.0f);
    params_.decay_seconds = clamp_finite(params_.decay_seconds, 0.0f, 10.0f);
    params_.sustain = clamp_finite(params_.sustain, 0.0f, 1.0f);
    params_.release_seconds = clamp_finite(params_.release_seconds, 0.0f, 10.0f);
    params_.gain_smoothing_seconds = clamp_finite(params_.gain_smoothing_seconds, 0.0f, 1.0f);
    params_.max_voices = std::clamp(params_.max_voices, 1u, kAudioSynthMaxVoices);
    params_.pitch_bend_semitones = clamp_finite(params_.pitch_bend_semitones, -24.0f, 24.0f);
    params_.portamento_seconds = clamp_finite(params_.portamento_seconds, 0.0f, 10.0f);
    update_filter_coefficient();
    // A bend or cutoff change applies to the voices already sounding; note-on alone is not
    // enough because the host updates the bend while a key is held.
    for (u32 index = 0; index < params_.max_voices; ++index) {
        Voice& voice = voices_[index];
        if (voice.stage == Stage::Idle) {
            continue;
        }
        if (params_.portamento_seconds <= 0.0f) {
            voice.glide_samples = 0u;
            voice.glide_pos = 0u;
            voice.increment = voice_increment(voice);
            continue;
        }
        if (voice.glide_samples != 0u && voice.glide_pos < voice.glide_samples) {
            // A bend change during a glide re-targets the endpoint without
            // snapping the pitch to the destination.
            voice.glide_start = voice.glide_note;
            voice.glide_target = static_cast<f64>(voice.note) +
                                 static_cast<f64>(params_.pitch_bend_semitones) +
                                 static_cast<f64>(voice.bend_semitones);
            voice.increment = increment_for_note(voice.glide_note);
        } else {
            voice.increment = voice_increment(voice);
        }
    }
    // Voices above the new cap must not stay frozen and revive when the cap is raised.
    for (u32 index = params_.max_voices; index < voices_.size(); ++index) {
        voices_[index] = Voice{};
    }
    const u32 waveform = static_cast<u32>(params_.waveform);
    if (waveform > static_cast<u32>(AudioSynthWaveform::Noise)) {
        params_.waveform = AudioSynthWaveform::Sine;
    }
}

u32 AudioSynth::seconds_to_samples(f32 seconds) const noexcept {
    if (!(seconds > 0.0f)) {
        return 0;
    }
    const f32 samples = seconds * static_cast<f32>(sample_rate_);
    if (!(samples >= 1.0f)) {
        return 1;
    }
    return static_cast<u32>(samples);
}

void AudioSynth::start_attack(Voice& voice) noexcept {
    voice.stage = Stage::Attack;
    voice.stage_pos = 0;
    voice.stage_start = clamp_finite(voice.level, 0.0f, 1.0f);
    voice.attack_samples = seconds_to_samples(params_.attack_seconds);
    voice.decay_samples = seconds_to_samples(params_.decay_seconds);
    if (voice.attack_samples == 0) {
        voice.level = 1.0f;
        voice.stage = Stage::Decay;
        if (voice.decay_samples == 0) {
            voice.level = params_.sustain;
            voice.stage = Stage::Sustain;
        }
    }
}

void AudioSynth::start_release(Voice& voice) noexcept {
    if (voice.stage == Stage::Idle) {
        return;
    }
    voice.stage = Stage::Release;
    voice.stage_pos = 0;
    voice.stage_start = clamp_finite(voice.level, 0.0f, 1.0f);
    voice.release_samples = seconds_to_samples(params_.release_seconds);
    if (voice.release_samples == 0) {
        voice.level = 0.0f;
        voice.stage = Stage::Idle;
    }
}

void AudioSynth::advance(Voice& voice) noexcept {
    // Portamento advances in semitone space so a glide sounds the same at any
    // octave; the destination pitch is reached exactly at the scheduled sample.
    if (voice.glide_samples != 0u && voice.glide_pos < voice.glide_samples) {
        ++voice.glide_pos;
        const f64 t = static_cast<f64>(voice.glide_pos) / static_cast<f64>(voice.glide_samples);
        voice.glide_note = voice.glide_start + (voice.glide_target - voice.glide_start) * t;
        voice.increment = increment_for_note(voice.glide_note);
    }
    switch (voice.stage) {
    case Stage::Idle:
        voice.level = 0.0f;
        break;
    case Stage::Attack: {
        ++voice.stage_pos;
        const f32 progress =
            voice.attack_samples == 0
                ? 1.0f
                : std::min(1.0f, static_cast<f32>(voice.stage_pos) / static_cast<f32>(voice.attack_samples));
        voice.level = voice.stage_start + (1.0f - voice.stage_start) * progress;
        if (voice.stage_pos >= voice.attack_samples) {
            voice.level = 1.0f;
            voice.stage = Stage::Decay;
            voice.stage_pos = 0;
            if (voice.decay_samples == 0) {
                voice.level = params_.sustain;
                voice.stage = Stage::Sustain;
            }
        }
        break;
    }
    case Stage::Decay: {
        ++voice.stage_pos;
        const f32 progress =
            voice.decay_samples == 0
                ? 1.0f
                : std::min(1.0f, static_cast<f32>(voice.stage_pos) / static_cast<f32>(voice.decay_samples));
        voice.level = 1.0f - (1.0f - params_.sustain) * progress;
        if (voice.stage_pos >= voice.decay_samples) {
            voice.level = params_.sustain;
            voice.stage = Stage::Sustain;
        }
        break;
    }
    case Stage::Sustain:
        voice.level = params_.sustain;
        break;
    case Stage::Release: {
        ++voice.stage_pos;
        const f32 progress =
            voice.release_samples == 0
                ? 1.0f
                : std::min(1.0f, static_cast<f32>(voice.stage_pos) / static_cast<f32>(voice.release_samples));
        voice.level = voice.stage_start * (1.0f - progress);
        if (voice.stage_pos >= voice.release_samples) {
            voice.level = 0.0f;
            voice.stage = Stage::Idle;
        }
        break;
    }
    }
    voice.level = clamp_finite(voice.level, 0.0f, 1.0f);
}

AudioSynth::Voice& AudioSynth::allocate_voice() noexcept {
    const u32 cap = std::min(params_.max_voices, kAudioSynthMaxVoices);
    for (u32 index = 0; index < cap; ++index) {
        if (voices_[index].stage == Stage::Idle) {
            return voices_[index];
        }
    }

    ++stolen_voices_;
    // Prefer a voice that is already releasing, then the quietest, then the
    // oldest. The serial comparison makes equal-level ties deterministic.
    u32 best = 0;
    bool best_releasing = voices_[0].stage == Stage::Release;
    f32 best_level = voices_[0].level;
    u64 best_serial = voices_[0].serial;
    for (u32 index = 1; index < cap; ++index) {
        const Voice& voice = voices_[index];
        const bool releasing = voice.stage == Stage::Release;
        bool better = false;
        if (releasing != best_releasing) {
            better = releasing;
        } else if (voice.level < best_level) {
            better = true;
        } else if (voice.level == best_level && voice.serial < best_serial) {
            better = true;
        }
        if (better) {
            best = index;
            best_releasing = releasing;
            best_level = voice.level;
            best_serial = voice.serial;
        }
    }
    return voices_[best];
}

bool AudioSynth::note_on(u32 note, f32 velocity) noexcept {
    if (note > 127u) {
        return false;
    }
    if (!prepared_) {
        prepare(sample_rate_);
    }
    Voice& voice = allocate_voice();
    const f32 previous_level = voice.level;
    const bool was_active = voice.stage != Stage::Idle;
    voice.note = static_cast<u8>(note);
    voice.velocity = clamp_finite(velocity, 0.0f, 1.0f);
    voice.serial = ++serial_;
    voice.phase = 0.0;
    if (!was_active) {
        // Keep a stolen voice's filter state: snapping it to zero would click exactly like
        // snapping the envelope would.
        voice.filter_state = 0.0f;
        voice.filter_band = 0.0f;
        for (f32& stage : voice.ladder) {
            stage = 0.0f;
        }
    }
    const f64 target_note = static_cast<f64>(note) + static_cast<f64>(params_.pitch_bend_semitones);
    voice.glide_samples = 0u;
    voice.glide_pos = 0u;
    voice.glide_note = target_note;
    voice.glide_start = target_note;
    voice.glide_target = target_note;
    if (params_.portamento_seconds > 0.0f && has_last_note_) {
        voice.glide_start = static_cast<f64>(last_note_) + static_cast<f64>(params_.pitch_bend_semitones);
        voice.glide_target = target_note;
        voice.glide_note = voice.glide_start;
        voice.glide_samples = seconds_to_samples(params_.portamento_seconds);
        voice.increment = increment_for_note(voice.glide_start);
    } else {
        voice.bend_semitones = 0.0f;
        voice.increment = voice_increment(voice);
    }
    last_note_ = static_cast<u8>(note);
    has_last_note_ = true;
    voice.stage = Stage::Idle;
    voice.level = was_active ? clamp_finite(previous_level, 0.0f, 1.0f) : 0.0f;
    voice.rng = splitmix64(serial_ * 131u + note);
    if (voice.rng == 0u) {
        voice.rng = 1u;
    }
    start_attack(voice);
    return true;
}

bool AudioSynth::note_off(u32 note) noexcept {
    if (note > 127u) {
        return false;
    }
    bool found = false;
    const u32 cap = std::min(params_.max_voices, kAudioSynthMaxVoices);
    for (u32 index = 0; index < cap; ++index) {
        Voice& voice = voices_[index];
        if (voice.stage != Stage::Idle && voice.stage != Stage::Release &&
            voice.note == static_cast<u8>(note)) {
            start_release(voice);
            found = true;
        }
    }
    return found;
}

void AudioSynth::all_notes_off() noexcept {
    const u32 cap = std::min(params_.max_voices, kAudioSynthMaxVoices);
    for (u32 index = 0; index < cap; ++index) {
        Voice& voice = voices_[index];
        if (voice.stage != Stage::Idle && voice.stage != Stage::Release) {
            start_release(voice);
        }
    }
}

f32 AudioSynth::next_noise(Voice& voice) noexcept {
    u64 state = voice.rng;
    state ^= state >> 12u;
    state ^= state << 25u;
    state ^= state >> 27u;
    voice.rng = state;
    const u64 mantissa = (state * 2685821657736338717ull) >> 40u;
    return static_cast<f32>(mantissa) * (2.0f / 16777216.0f) - 1.0f;
}

f32 AudioSynth::voice_sample(Voice& voice) noexcept {
    const f64 increment = voice.increment;
    f32 sample = 0.0f;
    switch (params_.waveform) {
    case AudioSynthWaveform::Sine:
        sample = static_cast<f32>(std::sin(voice.phase * static_cast<f64>(kTwoPi)));
        break;
    case AudioSynthWaveform::Saw: {
        const f32 naive = static_cast<f32>(voice.phase * 2.0 - 1.0);
        sample = naive - poly_blep(voice.phase, increment);
        break;
    }
    case AudioSynthWaveform::Noise:
        sample = next_noise(voice);
        break;
    }
    voice.phase += increment;
    if (voice.phase >= 1.0) {
        voice.phase -= std::floor(voice.phase);
    }
    if (params_.filter_ladder && filter_coefficient_ > 0.0f) {
        // Four cascaded one-pole sections with a bounded feedback path. The
        // feedback taps the last stage so resonance emphasises the cutoff band
        // without a separate biquad; per-voice state prevents cross-talk.
        const f32 feedback = std::clamp(params_.filter_resonance * 0.9f, 0.0f, 0.85f);
        f32 input = sample - feedback * voice.ladder[3];
        for (f32& stage : voice.ladder) {
            stage += (input - stage) * filter_coefficient_;
            input = stage;
        }
        sample = flush_denormal(voice.ladder[3]);
        voice.filter_state = sample;
    } else if (filter_svf_f_ > 0.0f && params_.filter_resonance > 0.0f) {
        // Resonant 2-pole low-pass. The band state lives per voice so two notes
        // never share a filter tail; damping caps the peak for stability.
        voice.filter_state += filter_svf_f_ * voice.filter_band;
        const f32 high = sample - voice.filter_state - filter_svf_damping_ * voice.filter_band;
        voice.filter_band += filter_svf_f_ * high;
        sample = flush_denormal(voice.filter_state);
    } else if (filter_coefficient_ > 0.0f) {
        // v1 one-pole low-pass, bit-identical when resonance is zero.
        voice.filter_state += (sample - voice.filter_state) * filter_coefficient_;
        sample = flush_denormal(voice.filter_state);
    } else {
        // Keep the state primed while bypassed so enabling the cutoff does not step the output;
        // the returned sample stays bit-identical to the unfiltered path.
        voice.filter_state = sample;
    }
    return sample;
}

void AudioSynth::render(f32* interleaved, u32 frames) noexcept {
    if (interleaved == nullptr || frames == 0) {
        return;
    }
    if (!prepared_) {
        prepare(sample_rate_);
    }
    const f32 target_gain = db_to_linear(params_.gain_db);
    const f32 smoothing = clamp_finite(params_.gain_smoothing_seconds, 0.0f, 1.0f);
    const f32 coefficient =
        smoothing <= 0.0f ? 1.0f : 1.0f - std::exp(-1.0f / (smoothing * static_cast<f32>(sample_rate_)));
    const u32 cap = std::min(params_.max_voices, kAudioSynthMaxVoices);

    for (u32 frame = 0; frame < frames; ++frame) {
        f32 sum = 0.0f;
        for (u32 index = 0; index < cap; ++index) {
            Voice& voice = voices_[index];
            if (voice.stage == Stage::Idle) {
                continue;
            }
            sum += voice_sample(voice) * voice.level * voice.velocity;
            advance(voice);
        }
        smoothed_gain_ += (target_gain - smoothed_gain_) * coefficient;
        f32 output = soft_clip(sum * smoothed_gain_);
        if (!std::isfinite(output)) {
            output = 0.0f;
        }
        output = flush_denormal(output);
        const usize offset = static_cast<usize>(frame) * kAudioChannels;
        interleaved[offset] = output;
        interleaved[offset + 1] = output;
    }
}

u32 AudioSynth::active_voices() const noexcept {
    u32 count = 0;
    const u32 cap = std::min(params_.max_voices, kAudioSynthMaxVoices);
    for (u32 index = 0; index < cap; ++index) {
        if (voices_[index].stage != Stage::Idle) {
            ++count;
        }
    }
    return count;
}

bool AudioSynth::note_active(u32 note) const noexcept {
    if (note > 127u) {
        return false;
    }
    const u32 cap = std::min(params_.max_voices, kAudioSynthMaxVoices);
    for (u32 index = 0; index < cap; ++index) {
        if (voices_[index].stage != Stage::Idle && voices_[index].note == static_cast<u8>(note)) {
            return true;
        }
    }
    return false;
}

} // namespace whale

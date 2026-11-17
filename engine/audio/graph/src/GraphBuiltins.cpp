#include "whale/audio/graph/GraphNode.h"

#include "whale/audio/AudioClip.h"
#include "whale/audio/AudioDsp.h"
#include "whale/audio/AudioSynth.h"
#include "whale/audio/AudioTypes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace whale::sgraph {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kTwoPi = 2.0f * kPi;

[[nodiscard]] f32 clamp_sample_rate_frequency(f32 hz, f32 sample_rate) noexcept {
    return graph_clamp_finite(hz, 10.0f, sample_rate * 0.49f);
}

[[nodiscard]] f32 one_pole_coefficient(f32 seconds, f32 sample_rate) noexcept {
    if (seconds <= 0.0f || sample_rate <= 0.0f) {
        return 0.0f;
    }
    return static_cast<f32>(1.0 - std::exp(-1.0 / (static_cast<f64>(seconds) *
                                                  static_cast<f64>(sample_rate))));
}

[[nodiscard]] f32 read_stereo(const f32* buffer, u32 frame, u32 channel) noexcept {
    return buffer[static_cast<usize>(frame) * kGraphChannels + channel];
}

void write_stereo(f32* buffer, u32 frame, f32 value) noexcept {
    buffer[static_cast<usize>(frame) * kGraphChannels] = value;
    buffer[static_cast<usize>(frame) * kGraphChannels + 1] = value;
}

[[nodiscard]] f32 wrap01(f32 value) noexcept {
    value -= std::floor(value);
    return value;
}

// --- oscillators -----------------------------------------------------------

class SineOscillator final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        sample_rate_ = static_cast<f32>(info.sample_rate);
        base_frequency_ = info.params[0];
        amplitude_ = info.params[1];
        phase_offset_ = wrap01(info.params[2]);
        phase_ = phase_offset_;
        frequency_ = base_frequency_;
    }

    void reset(u64 seed) override {
        (void)seed;
        phase_ = phase_offset_;
        frequency_ = base_frequency_;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const bool frequency_connected = context.connected(0);
        const bool sync_connected = context.connected(1);
        const GraphTriggerEvent sync = context.trigger(1);
        const f32 coefficient = one_pole_coefficient(0.005f, context.sample_rate);
        f64 phase = phase_;
        f32 frequency = frequency_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            if (sync_connected && sync.active != 0 && sync.frame == frame) {
                phase = static_cast<f64>(phase_offset_);
            }
            const f32 target = clamp_sample_rate_frequency(
                frequency_connected ? context.control_in[0] : base_frequency_, context.sample_rate);
            frequency += (target - frequency) * coefficient;
            const f32 value = static_cast<f32>(std::sin(phase * static_cast<f64>(kTwoPi))) *
                              amplitude_;
            write_stereo(context.audio_out[0], frame, value);
            phase += static_cast<f64>(frequency) / static_cast<f64>(context.sample_rate);
            if (phase >= 1.0) {
                phase -= std::floor(phase);
            }
        }
        phase_ = phase;
        frequency_ = frequency;
    }

private:
    f32 sample_rate_ = 48000.0f;
    f32 base_frequency_ = 440.0f;
    f32 amplitude_ = 0.2f;
    f32 phase_offset_ = 0.0f;
    f64 phase_ = 0.0;
    f32 frequency_ = 440.0f;
};

class NoiseOscillator final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        amplitude_ = info.params[0];
        pink_ = graph_clamp_finite(info.params[1], 0.0f, 1.0f);
        seed_param_ = static_cast<u64>(std::max(0.0f, info.params[2]));
        base_seed_ = info.seed ^ (seed_param_ * 0xD1B54A32D192ED03ull);
        rng_left_.reset(base_seed_);
        rng_right_.reset(base_seed_ ^ 0xA24BAED4963EE407ull);
        pink_left_ = 0.0f;
        pink_right_ = 0.0f;
    }

    void reset(u64 seed) override {
        base_seed_ = seed ^ (seed_param_ * 0xD1B54A32D192ED03ull);
        rng_left_.reset(base_seed_);
        rng_right_.reset(base_seed_ ^ 0xA24BAED4963EE407ull);
        pink_left_ = 0.0f;
        pink_right_ = 0.0f;
    }

    void process(const GraphNodeContext& context) noexcept override {
        for (u32 frame = 0; frame < context.frames; ++frame) {
            const f32 white_left = rng_left_.next_unit();
            const f32 white_right = rng_right_.next_unit();
            pink_left_ += 0.04f * (white_left - pink_left_);
            pink_right_ += 0.04f * (white_right - pink_right_);
            const f32 left = white_left + (pink_left_ * 4.0f - white_left) * pink_;
            const f32 right = white_right + (pink_right_ * 4.0f - white_right) * pink_;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels] =
                graph_clamp_finite(left * amplitude_, -4.0f, 4.0f);
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + 1] =
                graph_clamp_finite(right * amplitude_, -4.0f, 4.0f);
        }
    }

private:
    f32 amplitude_ = 0.5f;
    f32 pink_ = 0.0f;
    u64 seed_param_ = 1;
    u64 base_seed_ = 1;
    GraphRng rng_left_;
    GraphRng rng_right_;
    f32 pink_left_ = 0.0f;
    f32 pink_right_ = 0.0f;
};

// --- gain / mixing ---------------------------------------------------------

class GainNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        gain_db_ = info.params[0];
        smoothing_seconds_ = info.params[1] * 0.001f;
        current_gain_ = db_to_linear(gain_db_);
    }

    void reset(u64 seed) override {
        (void)seed;
        current_gain_ = db_to_linear(gain_db_);
    }

    void process(const GraphNodeContext& context) noexcept override {
        const bool connected = context.connected(1);
        const f32 coefficient = one_pole_coefficient(smoothing_seconds_, context.sample_rate);
        const f32 target = db_to_linear(connected ? context.control_in[1] : gain_db_);
        f32 gain = current_gain_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            gain += (target - gain) * coefficient;
            const f32 left = read_stereo(context.audio_in[0], frame, 0) * gain;
            const f32 right = read_stereo(context.audio_in[0], frame, 1) * gain;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels] = left;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + 1] = right;
        }
        current_gain_ = gain;
    }

private:
    f32 gain_db_ = 0.0f;
    f32 smoothing_seconds_ = 0.005f;
    f32 current_gain_ = 1.0f;
};

class VcaNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        gain_ = info.params[0];
        smoothing_seconds_ = info.params[1] * 0.001f;
        current_gain_ = gain_;
    }

    void reset(u64 seed) override {
        (void)seed;
        current_gain_ = gain_;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const bool connected = context.connected(1);
        const f32 coefficient = one_pole_coefficient(smoothing_seconds_, context.sample_rate);
        const f32 target = graph_clamp_finite(connected ? context.control_in[1] : gain_, 0.0f, 8.0f);
        f32 gain = current_gain_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            gain += (target - gain) * coefficient;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels] =
                read_stereo(context.audio_in[0], frame, 0) * gain;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + 1] =
                read_stereo(context.audio_in[0], frame, 1) * gain;
        }
        current_gain_ = gain;
    }

private:
    f32 gain_ = 1.0f;
    f32 smoothing_seconds_ = 0.005f;
    f32 current_gain_ = 1.0f;
};

class MixNode : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        for (u32 index = 0; index < 4; ++index) {
            gains_[index] = db_to_linear(info.params[index]);
        }
        master_ = 1.0f;
    }

    void reset(u64 seed) override { (void)seed; }

    void process(const GraphNodeContext& context) noexcept override {
        for (u32 frame = 0; frame < context.frames; ++frame) {
            f32 left = 0.0f;
            f32 right = 0.0f;
            for (u32 input = 0; input < 4; ++input) {
                if (context.input_connected[input] == 0) {
                    continue;
                }
                left += read_stereo(context.audio_in[input], frame, 0) * gains_[input];
                right += read_stereo(context.audio_in[input], frame, 1) * gains_[input];
            }
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels] = left * master_;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + 1] = right * master_;
        }
    }

protected:
    f32 gains_[4]{1.0f, 1.0f, 1.0f, 1.0f};
    f32 master_ = 1.0f;
};

class SubmixNode final : public MixNode {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        MixNode::prepare(info);
        master_ = db_to_linear(info.params[4]);
    }
};

// --- envelope --------------------------------------------------------------

class AdsrEnvelope final : public GraphNodeState {
public:
    enum class Stage : u8 { Idle = 0, Attack, Decay, Sustain, Release };

    void prepare(const GraphNodePrepareInfo& info) override {
        attack_seconds_ = info.params[0];
        decay_seconds_ = info.params[1];
        sustain_ = graph_clamp_finite(info.params[2], 0.0f, 1.0f);
        release_seconds_ = info.params[3];
        curve_ = graph_clamp_finite(info.params[4], 0.1f, 4.0f);
        sample_rate_ = static_cast<f32>(info.sample_rate);
        level_ = 0.0f;
        stage_ = Stage::Idle;
    }

    void reset(u64 seed) override {
        (void)seed;
        stage_ = Stage::Idle;
        level_ = 0.0f;
        stage_pos_ = 0;
        stage_start_ = 0.0f;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const GraphTriggerEvent attack_trigger = context.trigger(0);
        const GraphTriggerEvent release_trigger = context.trigger(1);
        const bool gate_connected = context.connected(2);
        const f32 gate = gate_connected ? context.control_in[2] : 0.0f;
        const bool auto_start = !context.connected(0) && !context.connected(1) &&
                                !gate_connected && context.first_block;

        const u32 attack_frame =
            attack_trigger.active != 0 ? std::min(attack_trigger.frame, context.frames - 1u)
                                       : (auto_start ? 0u : kGraphInvalidIndex);
        const u32 release_frame =
            release_trigger.active != 0 ? std::min(release_trigger.frame, context.frames - 1u)
                                        : kGraphInvalidIndex;
        const bool gate_fell = gate_connected && gate < 0.5f;
        const bool gate_high = gate_connected && gate >= 0.5f;

        f32 last_level = level_;
        GraphTriggerEvent done{};
        for (u32 frame = 0; frame < context.frames; ++frame) {
            if (frame == attack_frame || (gate_high && stage_ == Stage::Idle && frame == 0)) {
                start_attack(context.sample_rate);
            }
            if (frame == release_frame ||
                (gate_fell && frame == 0 && stage_ != Stage::Idle && stage_ != Stage::Release)) {
                start_release();
            }
            advance(context.sample_rate);
            if (stage_ == Stage::Idle && level_ <= 0.0f && !done.active) {
                done.active = 1;
                done.frame = frame;
            }
            write_stereo(context.audio_out[0], frame, level_);
            last_level = level_;
        }
        context.control_out[0] = last_level;
        context.trigger_out[2] = done;
    }

private:
    void start_attack(f32 sample_rate) noexcept {
        stage_ = Stage::Attack;
        stage_pos_ = 0;
        stage_start_ = level_;
        attack_samples_ = seconds_to_samples(attack_seconds_, sample_rate);
        if (attack_samples_ == 0) {
            level_ = 1.0f;
            stage_ = Stage::Decay;
            stage_pos_ = 0;
            decay_samples_ = seconds_to_samples(decay_seconds_, sample_rate);
            if (decay_samples_ == 0) {
                level_ = sustain_;
                stage_ = Stage::Sustain;
            }
        }
    }

    void start_release() noexcept {
        if (stage_ == Stage::Idle) {
            return;
        }
        stage_ = Stage::Release;
        stage_pos_ = 0;
        stage_start_ = level_;
        release_samples_ = seconds_to_samples(release_seconds_, sample_rate_);
        if (release_samples_ == 0) {
            level_ = 0.0f;
            stage_ = Stage::Idle;
        }
    }

    void advance(f32 sample_rate) noexcept {
        (void)sample_rate;
        switch (stage_) {
        case Stage::Idle:
            level_ = 0.0f;
            break;
        case Stage::Attack: {
            ++stage_pos_;
            const f32 progress = attack_samples_ == 0
                                     ? 1.0f
                                     : std::min(1.0f, static_cast<f32>(stage_pos_) /
                                                           static_cast<f32>(attack_samples_));
            const f32 shaped = curve_ == 1.0f ? progress : std::pow(progress, curve_);
            level_ = stage_start_ + (1.0f - stage_start_) * shaped;
            if (stage_pos_ >= attack_samples_) {
                level_ = 1.0f;
                stage_ = Stage::Decay;
                stage_pos_ = 0;
                decay_samples_ = seconds_to_samples(decay_seconds_, sample_rate_);
                if (decay_samples_ == 0) {
                    level_ = sustain_;
                    stage_ = Stage::Sustain;
                }
            }
            break;
        }
        case Stage::Decay: {
            ++stage_pos_;
            const f32 progress = decay_samples_ == 0
                                     ? 1.0f
                                     : std::min(1.0f, static_cast<f32>(stage_pos_) /
                                                           static_cast<f32>(decay_samples_));
            const f32 shaped = curve_ == 1.0f ? progress : std::pow(progress, curve_);
            level_ = 1.0f - (1.0f - sustain_) * shaped;
            if (stage_pos_ >= decay_samples_) {
                level_ = sustain_;
                stage_ = Stage::Sustain;
            }
            break;
        }
        case Stage::Sustain:
            level_ = sustain_;
            break;
        case Stage::Release: {
            ++stage_pos_;
            const f32 progress = release_samples_ == 0
                                     ? 1.0f
                                     : std::min(1.0f, static_cast<f32>(stage_pos_) /
                                                           static_cast<f32>(release_samples_));
            const f32 shaped = curve_ == 1.0f ? progress : std::pow(progress, curve_);
            level_ = stage_start_ * (1.0f - shaped);
            if (stage_pos_ >= release_samples_) {
                level_ = 0.0f;
                stage_ = Stage::Idle;
            }
            break;
        }
        }
        level_ = graph_clamp_finite(level_, 0.0f, 1.0f);
    }

    [[nodiscard]] static u32 seconds_to_samples(f32 seconds, f32 sample_rate) noexcept {
        if (!(seconds > 0.0f)) {
            return 0;
        }
        return static_cast<u32>(std::max(1.0f, seconds * sample_rate));
    }

    f32 attack_seconds_ = 0.01f;
    f32 decay_seconds_ = 0.1f;
    f32 sustain_ = 0.7f;
    f32 release_seconds_ = 0.2f;
    f32 curve_ = 1.0f;
    f32 sample_rate_ = 48000.0f;
    Stage stage_ = Stage::Idle;
    f32 level_ = 0.0f;
    f32 stage_start_ = 0.0f;
    u32 stage_pos_ = 0;
    u32 attack_samples_ = 0;
    u32 decay_samples_ = 0;
    u32 release_samples_ = 0;
};

// --- procedural synth ------------------------------------------------------

class SynthNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        AudioSynthParams params;
        const u32 waveform = static_cast<u32>(
            std::lround(graph_clamp_finite(info.params[0], 0.0f, 2.0f)));
        params.waveform = static_cast<AudioSynthWaveform>(std::min(waveform, 2u));
        params.gain_db = info.params[1];
        params.attack_seconds = info.params[2];
        params.decay_seconds = info.params[3];
        params.sustain = info.params[4];
        params.release_seconds = info.params[5];
        params.max_voices = static_cast<u32>(std::lround(
            graph_clamp_finite(info.params[6], 1.0f, static_cast<f32>(kAudioSynthMaxVoices))));
        params.gain_smoothing_seconds =
            graph_clamp_finite(info.params[7], 0.0f, 100.0f) * 0.001f;
        params.filter_cutoff_hz = graph_clamp_finite(info.params[8], 0.0f, 21600.0f);
        params.pitch_bend_semitones = graph_clamp_finite(info.params[9], -24.0f, 24.0f);
        synth_.prepare(info.sample_rate);
        synth_.set_params(params);
        gate_ = false;
        note_ = 60u;
        started_ = false;
    }

    void reset(u64 seed) override {
        (void)seed;
        synth_.reset();
        gate_ = false;
        note_ = 60u;
        started_ = false;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const bool gate_connected = context.connected(0);
        const bool note_connected = context.connected(1);
        const bool trigger_connected = context.connected(2);
        const GraphTriggerEvent trigger = context.trigger(2);
        const u32 note = note_connected
                             ? static_cast<u32>(std::lround(
                                   graph_clamp_finite(context.control_in[1], 0.0f, 127.0f)))
                             : 60u;
        const bool gate = gate_connected && context.control_in[0] >= 0.5f;

        if (trigger_connected && trigger.active != 0) {
            (void)synth_.note_on(note, 1.0f);
            started_ = true;
        } else if (gate_connected) {
            if (gate && (!gate_ || note != note_)) {
                if (gate_) {
                    (void)synth_.note_off(note_);
                }
                (void)synth_.note_on(note, 1.0f);
                started_ = true;
            } else if (!gate && gate_) {
                (void)synth_.note_off(note_);
            }
        } else if (context.first_block && !started_ && !trigger_connected) {
            (void)synth_.note_on(note, 1.0f);
            started_ = true;
        }

        synth_.render(context.audio_out[0], context.frames);
        gate_ = gate;
        note_ = note;
    }

private:
    AudioSynth synth_{};
    bool gate_ = false;
    bool started_ = false;
    u32 note_ = 60;
};

// --- filters ---------------------------------------------------------------

class StateVariableFilter final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        sample_rate_ = static_cast<f32>(info.sample_rate);
        cutoff_ = info.params[0];
        resonance_ = info.params[1];
        mode_ = static_cast<u32>(std::lround(graph_clamp_finite(info.params[2], 0.0f, 2.0f)));
        current_cutoff_ = cutoff_;
        for (u32 channel = 0; channel < kGraphChannels; ++channel) {
            ic1_[channel] = 0.0f;
            ic2_[channel] = 0.0f;
        }
    }

    void reset(u64 seed) override {
        (void)seed;
        current_cutoff_ = cutoff_;
        for (u32 channel = 0; channel < kGraphChannels; ++channel) {
            ic1_[channel] = 0.0f;
            ic2_[channel] = 0.0f;
        }
    }

    void process(const GraphNodeContext& context) noexcept override {
        const f32 cutoff_target =
            clamp_sample_rate_frequency(context.connected(1) ? context.control_in[1] : cutoff_,
                                        context.sample_rate);
        const f32 q_target = graph_clamp_finite(context.connected(2) ? context.control_in[2]
                                                                    : resonance_,
                                                0.1f, 20.0f);
        const f32 coefficient = one_pole_coefficient(0.005f, context.sample_rate);
        f32 cutoff = current_cutoff_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            cutoff += (cutoff_target - cutoff) * coefficient;
            const f32 g = std::tan(kPi * cutoff / context.sample_rate);
            const f32 k = 1.0f / q_target;
            const f32 a1 = 1.0f / (1.0f + g * (g + k));
            const f32 a2 = g * a1;
            const f32 a3 = g * a2;
            for (u32 channel = 0; channel < kGraphChannels; ++channel) {
                const f32 input = read_stereo(context.audio_in[0], frame, channel);
                const f32 v3 = input - ic2_[channel];
                const f32 v1 = a1 * ic1_[channel] + a2 * v3;
                const f32 v2 = ic2_[channel] + a2 * ic1_[channel] + a3 * v3;
                ic1_[channel] = 2.0f * v1 - ic1_[channel];
                ic2_[channel] = 2.0f * v2 - ic2_[channel];
                if (!std::isfinite(ic1_[channel]) || !std::isfinite(ic2_[channel])) {
                    ic1_[channel] = 0.0f;
                    ic2_[channel] = 0.0f;
                }
                f32 output = v2;
                if (mode_ == 1) {
                    output = input - k * v1 - v2;
                } else if (mode_ == 2) {
                    output = v1;
                }
                context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + channel] =
                    graph_sanitize(output);
            }
        }
        current_cutoff_ = cutoff;
    }

private:
    f32 sample_rate_ = 48000.0f;
    f32 cutoff_ = 1000.0f;
    f32 resonance_ = 0.707f;
    f32 current_cutoff_ = 1000.0f;
    u32 mode_ = 0;
    f32 ic1_[kGraphChannels]{};
    f32 ic2_[kGraphChannels]{};
};

// --- time-based effects ----------------------------------------------------

class DelayNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        sample_rate_ = static_cast<f32>(info.sample_rate);
        time_ms_ = info.params[0];
        feedback_ = info.params[1];
        wet_ = info.params[2];
        dry_ = info.params[3];
        current_time_ms_ = time_ms_;
        max_frames_ = static_cast<u32>(sample_rate_ * 2.0f) + 4u;
        buffer_.assign(static_cast<usize>(max_frames_) * kGraphChannels, 0.0f);
        write_pos_ = 0;
    }

    void reset(u64 seed) override {
        (void)seed;
        std::fill(buffer_.begin(), buffer_.end(), 0.0f);
        write_pos_ = 0;
        current_time_ms_ = time_ms_;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const f32 target_time = graph_clamp_finite(time_ms_, 1.0f, 2000.0f);
        const f32 feedback = graph_clamp_finite(feedback_, 0.0f, 0.95f);
        const f32 wet = graph_clamp_finite(wet_, 0.0f, 1.0f);
        const f32 dry = graph_clamp_finite(dry_, 0.0f, 1.0f);
        const f32 coefficient = one_pole_coefficient(0.02f, context.sample_rate);
        f32 time_ms = current_time_ms_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            time_ms += (target_time - time_ms) * coefficient;
            f32 delay_frames = time_ms * 0.001f * context.sample_rate;
            delay_frames = graph_clamp_finite(delay_frames, 1.0f,
                                              static_cast<f32>(max_frames_ - 2u));
            // Wrap in f64. A tiny negative read position (delay time equal to
            // the write cursor plus f32 error) added to max_frames_ can round
            // to exactly max_frames_ in f32, which would index one past the
            // ring. Keep the final index in range even if that ever happens.
            const f64 read_position = static_cast<f64>(write_pos_) -
                                      static_cast<f64>(delay_frames);
            f64 wrapped = std::fmod(read_position, static_cast<f64>(max_frames_));
            if (wrapped < 0.0) {
                wrapped += static_cast<f64>(max_frames_);
            }
            if (!(wrapped >= 0.0) || wrapped >= static_cast<f64>(max_frames_)) {
                wrapped = 0.0;
            }
            const u32 index0 = static_cast<u32>(wrapped);
            const u32 index1 = (index0 + 1u) % max_frames_;
            const f32 fraction = static_cast<f32>(wrapped - static_cast<f64>(index0));
            for (u32 channel = 0; channel < kGraphChannels; ++channel) {
                const f32 delayed = buffer_[static_cast<usize>(index0) * kGraphChannels + channel] *
                                        (1.0f - fraction) +
                                    buffer_[static_cast<usize>(index1) * kGraphChannels + channel] *
                                        fraction;
                const f32 input = read_stereo(context.audio_in[0], frame, channel);
                context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + channel] =
                    graph_sanitize(dry * input + wet * delayed);
                buffer_[static_cast<usize>(write_pos_) * kGraphChannels + channel] =
                    graph_sanitize(input + feedback * delayed);
            }
            write_pos_ = (write_pos_ + 1u) % max_frames_;
        }
        current_time_ms_ = time_ms;
    }

private:
    f32 sample_rate_ = 48000.0f;
    f32 time_ms_ = 250.0f;
    f32 feedback_ = 0.3f;
    f32 wet_ = 0.35f;
    f32 dry_ = 0.65f;
    f32 current_time_ms_ = 250.0f;
    u32 max_frames_ = 1;
    u32 write_pos_ = 0;
    std::vector<f32> buffer_;
};

class ReverbSendNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        room_ = info.params[0];
        damping_ = info.params[1];
        width_ = info.params[2];
        send_ = info.params[3];
        wet_ = info.params[4];
        reverb_.set_type(AudioDspType::Reverb);
        reverb_.prepare(info.sample_rate);
        AudioDspParams params;
        params.room_size = room_;
        params.damping = damping_;
        params.width = width_;
        params.wet = send_ * wet_;
        params.dry = 0.0f;
        reverb_.set_params(params);
    }

    void reset(u64 seed) override {
        (void)seed;
        reverb_.reset();
    }

    void process(const GraphNodeContext& context) noexcept override {
        const u32 sample_count = context.frames * kGraphChannels;
        std::memcpy(context.audio_out[0], context.audio_in[0],
                    static_cast<usize>(sample_count) * sizeof(f32));
        AudioDspParams params;
        params.room_size = room_;
        params.damping = damping_;
        params.width = width_;
        params.wet = graph_clamp_finite(send_ * wet_, 0.0f, 1.0f);
        params.dry = 0.0f;
        reverb_.set_params(params);
        reverb_.process(context.audio_out[0], context.frames);
    }

private:
    f32 room_ = 0.5f;
    f32 damping_ = 0.5f;
    f32 width_ = 1.0f;
    f32 send_ = 1.0f;
    f32 wet_ = 1.0f;
    AudioDspNode reverb_{AudioDspType::Reverb};
};

class ConvolutionReverbNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        mix_ = graph_clamp_finite(info.params[0], 0.0f, 1.0f);
        pre_delay_ms_ =
            graph_clamp_finite(info.params[1], 0.0f, kAudioDspMaxPreDelaySeconds * 1000.0f);
        gain_db_ = graph_clamp_finite(info.params[2], -96.0f, 24.0f);
        bypass_ = info.params[3] >= 0.5f;
        bypass_state_ = bypass_;
        node_.prepare(info.sample_rate);
        load_impulse(info.sample, info.sample_rate);
        apply_params();
    }

    void reset(u64 seed) override {
        (void)seed;
        bypass_state_ = bypass_;
        node_.reset();
        apply_params();
    }

    void process(const GraphNodeContext& context) noexcept override {
        const u32 sample_count = context.frames * kGraphChannels;
        std::memcpy(context.audio_out[0], context.audio_in[0],
                    static_cast<usize>(sample_count) * sizeof(f32));
        if (bypass_) {
            // Exact dry and no convolution work. Reset once on the transition so re-enabling
            // starts from an empty tail rather than a frozen one.
            if (!bypass_state_) {
                node_.reset();
                bypass_state_ = true;
            }
            return;
        }
        if (bypass_state_) {
            node_.reset();
            bypass_state_ = false;
        }
        apply_params();
        node_.process(context.audio_out[0], context.frames);
    }

private:
    void load_impulse(const AudioClip* clip, u32 sample_rate) {
        if (clip == nullptr || !clip->valid() || clip->pcm().empty() || clip->channels() == 0 ||
            clip->frames() > 0xFFFFFFFFull) {
            (void)node_.set_impulse_response(nullptr, 0, 1);
            return;
        }
        const u32 channels = clip->channels();
        if (clip->sample_rate() == sample_rate) {
            if (clip->frames() <= kAudioConvolutionMaxIrFrames) {
                (void)node_.set_impulse_response(clip->pcm().data(),
                                                 static_cast<u32>(clip->frames()), channels);
            } else {
                (void)node_.set_impulse_response(nullptr, 0, 1);
            }
            return;
        }

        const u32 source_frames = static_cast<u32>(clip->frames());
        const u64 target_frames64 =
            (static_cast<u64>(source_frames) * sample_rate + clip->sample_rate() / 2u) /
            clip->sample_rate();
        if (target_frames64 == 0u || target_frames64 > kAudioConvolutionMaxIrFrames) {
            (void)node_.set_impulse_response(nullptr, 0, 1);
            return;
        }
        const u32 target_frames = static_cast<u32>(target_frames64);
        std::vector<f32> resampled(static_cast<usize>(target_frames) * channels, 0.0f);
        const f64 ratio = static_cast<f64>(clip->sample_rate()) /
                          static_cast<f64>(sample_rate);
        const std::vector<f32>& pcm = clip->pcm();
        for (u32 frame = 0; frame < target_frames; ++frame) {
            const f64 source_position = static_cast<f64>(frame) * ratio;
            const u32 index0 = static_cast<u32>(source_position);
            const u32 index1 = std::min(index0 + 1u, source_frames - 1u);
            const f32 fraction = static_cast<f32>(source_position - static_cast<f64>(index0));
            for (u32 channel = 0; channel < channels; ++channel) {
                const f32 a = pcm[static_cast<usize>(index0) * channels + channel];
                const f32 b = pcm[static_cast<usize>(index1) * channels + channel];
                resampled[static_cast<usize>(frame) * channels + channel] =
                    graph_sanitize(a + (b - a) * fraction);
            }
        }
        (void)node_.set_impulse_response(resampled.data(), target_frames, channels);
    }

    void apply_params() noexcept {
        AudioDspParams params;
        const bool bypassed = bypass_;
        params.wet = bypassed ? 0.0f : mix_;
        params.dry = bypassed ? 1.0f : 1.0f - mix_;
        params.gain_db = gain_db_;
        params.pre_delay_ms = pre_delay_ms_;
        node_.set_params(params);
    }

    f32 mix_ = 1.0f;
    f32 pre_delay_ms_ = 0.0f;
    f32 gain_db_ = 0.0f;
    bool bypass_ = false;
    bool bypass_state_ = false;
    AudioDspNode node_{AudioDspType::Convolution};
};

// --- sample playback -------------------------------------------------------

class SamplePlayerNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        clip_ = info.sample;
        gain_db_ = info.params[0];
        pitch_ = info.params[1];
        loop_ = info.params[2] >= 0.5f;
        start_seconds_ = info.params[3];
        position_ = 0.0;
        playing_ = false;
        finished_ = false;
    }

    void reset(u64 seed) override {
        (void)seed;
        position_ = 0.0;
        playing_ = false;
        finished_ = false;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const GraphTriggerEvent play = context.trigger(0);
        const GraphTriggerEvent stop = context.trigger(1);
        const bool auto_start = !context.connected(0) && clip_ != nullptr && context.first_block;
        const f64 start_frame = static_cast<f64>(start_seconds_) * context.sample_rate;
        GraphTriggerEvent done{};
        const f32 gain = db_to_linear(gain_db_);
        const f32 pitch = graph_clamp_finite(pitch_, 0.25f, 4.0f);
        for (u32 frame = 0; frame < context.frames; ++frame) {
            if ((play.active != 0 && play.frame == frame) || (auto_start && frame == 0)) {
                position_ = start_frame;
                playing_ = true;
                finished_ = false;
            }
            if (stop.active != 0 && stop.frame == frame) {
                playing_ = false;
            }
            f32 left = 0.0f;
            f32 right = 0.0f;
            if (playing_ && clip_ != nullptr && clip_->valid()) {
                const u64 frame_count = clip_->frames();
                if (position_ >= static_cast<f64>(frame_count)) {
                    if (loop_) {
                        position_ = std::fmod(position_, static_cast<f64>(frame_count));
                    } else {
                        playing_ = false;
                        finished_ = true;
                        done.active = 1;
                        done.frame = frame;
                    }
                }
                if (playing_) {
                    const u64 index0 = static_cast<u64>(position_);
                    const u64 index1 = (index0 + 1u) % frame_count;
                    const f32 fraction = static_cast<f32>(position_ - static_cast<f64>(index0));
                    const std::vector<f32>& pcm = clip_->pcm();
                    const u32 channels = clip_->channels();
                    const f32 sample0_l = pcm[static_cast<usize>(index0) * channels];
                    const f32 sample1_l = pcm[static_cast<usize>(index1) * channels];
                    left = (sample0_l * (1.0f - fraction) + sample1_l * fraction) * gain;
                    if (channels > 1) {
                        const f32 sample0_r = pcm[static_cast<usize>(index0) * channels + 1];
                        const f32 sample1_r = pcm[static_cast<usize>(index1) * channels + 1];
                        right = (sample0_r * (1.0f - fraction) + sample1_r * fraction) * gain;
                    } else {
                        right = left;
                    }
                    position_ += static_cast<f64>(pitch);
                }
            }
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels] = left;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + 1] = right;
        }
        context.trigger_out[1] = done;
        (void)finished_;
    }

private:
    const AudioClip* clip_ = nullptr;
    f32 gain_db_ = 0.0f;
    f32 pitch_ = 1.0f;
    f32 start_seconds_ = 0.0f;
    bool loop_ = false;
    f64 position_ = 0.0;
    bool playing_ = false;
    bool finished_ = false;
};

class PitchShiftNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        sample_rate_ = static_cast<f32>(info.sample_rate);
        semitones_ = info.params[0];
        mix_ = info.params[1];
        window_seconds_ = info.params[2] * 0.001f;
        ring_size_ = 8192;
        buffer_.assign(static_cast<usize>(ring_size_) * kGraphChannels, 0.0f);
        update_window();
        write_pos_ = 0;
        phase_ = 0.5f;
    }

    void reset(u64 seed) override {
        (void)seed;
        std::fill(buffer_.begin(), buffer_.end(), 0.0f);
        write_pos_ = 0;
        phase_ = 0.5f;
    }

    void process(const GraphNodeContext& context) noexcept override {
        update_window();
        const f32 ratio = graph_clamp_finite(std::pow(2.0f, semitones_ / 12.0f), 0.25f, 4.0f);
        const f32 mix = graph_clamp_finite(mix_, 0.0f, 1.0f);
        const f32 phase_step = (1.0f - ratio) / static_cast<f32>(window_frames_);
        f32 phase = phase_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            for (u32 channel = 0; channel < kGraphChannels; ++channel) {
                buffer_[static_cast<usize>(write_pos_) * kGraphChannels + channel] =
                    read_stereo(context.audio_in[0], frame, channel);
            }
            phase += phase_step;
            if (phase >= 1.0f) {
                phase -= std::floor(phase);
            } else if (phase < 0.0f) {
                phase += std::ceil(-phase);
            }
            const f32 delay1 = phase * static_cast<f32>(window_frames_);
            f32 phase2 = phase + 0.5f;
            if (phase2 >= 1.0f) {
                phase2 -= 1.0f;
            }
            const f32 delay2 = phase2 * static_cast<f32>(window_frames_);
            const f32 gain1 = 1.0f - std::fabs(2.0f * phase - 1.0f);
            const f32 gain2 = 1.0f - gain1;
            for (u32 channel = 0; channel < kGraphChannels; ++channel) {
                const f32 tap1 = read_delay(delay1, channel);
                const f32 tap2 = read_delay(delay2, channel);
                const f32 wet = tap1 * gain1 + tap2 * gain2;
                const f32 dry = read_stereo(context.audio_in[0], frame, channel);
                context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + channel] =
                    graph_sanitize(dry * (1.0f - mix) + wet * mix);
            }
            write_pos_ = (write_pos_ + 1u) % ring_size_;
        }
        phase_ = phase;
    }

private:
    void update_window() noexcept {
        const f32 samples = graph_clamp_finite(window_seconds_ * sample_rate_, 16.0f,
                                               static_cast<f32>(ring_size_ - 4u));
        window_frames_ = static_cast<u32>(samples);
        if (window_frames_ < 16u) {
            window_frames_ = 16u;
        }
    }

    [[nodiscard]] f32 read_delay(f32 delay, u32 channel) const noexcept {
        f64 wrapped = std::fmod(static_cast<f64>(write_pos_) - static_cast<f64>(delay),
                                static_cast<f64>(ring_size_));
        if (wrapped < 0.0) {
            wrapped += static_cast<f64>(ring_size_);
        }
        if (!(wrapped >= 0.0) || wrapped >= static_cast<f64>(ring_size_)) {
            wrapped = 0.0;
        }
        const u32 index0 = static_cast<u32>(wrapped);
        const u32 index1 = (index0 + 1u) % ring_size_;
        const f32 fraction = static_cast<f32>(wrapped - static_cast<f64>(index0));
        return buffer_[static_cast<usize>(index0) * kGraphChannels + channel] * (1.0f - fraction) +
               buffer_[static_cast<usize>(index1) * kGraphChannels + channel] * fraction;
    }

    f32 sample_rate_ = 48000.0f;
    f32 semitones_ = 0.0f;
    f32 mix_ = 1.0f;
    f32 window_seconds_ = 0.05f;
    u32 ring_size_ = 8192;
    u32 window_frames_ = 2400;
    u32 write_pos_ = 0;
    f32 phase_ = 0.5f;
    std::vector<f32> buffer_;
};

// --- control nodes ---------------------------------------------------------

class RandomNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        min_ = info.params[0];
        max_ = info.params[1];
        rate_hz_ = info.params[2];
        seed_param_ = static_cast<u64>(std::max(0.0f, info.params[3]));
        base_seed_ = info.seed ^ (seed_param_ * 0xD1B54A32D192ED03ull);
        rng_.reset(base_seed_);
        value_ = next_value();
        accumulator_ = 0.0f;
    }

    void reset(u64 seed) override {
        base_seed_ = seed ^ (seed_param_ * 0xD1B54A32D192ED03ull);
        rng_.reset(base_seed_);
        value_ = next_value();
        accumulator_ = 0.0f;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const GraphTriggerEvent trigger = context.trigger(0);
        GraphTriggerEvent pulse{};
        for (u32 frame = 0; frame < context.frames; ++frame) {
            if (trigger.active != 0 && trigger.frame == frame) {
                value_ = next_value();
                pulse.active = 1;
                pulse.frame = frame;
            }
            if (rate_hz_ > 0.0f) {
                accumulator_ += rate_hz_ / context.sample_rate;
                if (accumulator_ >= 1.0f) {
                    accumulator_ -= std::floor(accumulator_);
                    value_ = next_value();
                    if (pulse.active == 0) {
                        pulse.active = 1;
                        pulse.frame = frame;
                    }
                }
            }
        }
        context.control_out[0] = value_;
        context.trigger_out[1] = pulse;
    }

private:
    [[nodiscard]] f32 next_value() noexcept {
        const f32 unit = (rng_.next_unit() + 1.0f) * 0.5f;
        return min_ + (max_ - min_) * unit;
    }

    f32 min_ = 0.0f;
    f32 max_ = 1.0f;
    f32 rate_hz_ = 10.0f;
    u64 seed_param_ = 1;
    u64 base_seed_ = 1;
    GraphRng rng_;
    f32 value_ = 0.0f;
    f32 accumulator_ = 0.0f;
};

class ParameterGetNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        scale_ = info.params[0];
        offset_ = info.params[1];
    }

    void reset(u64 seed) override { (void)seed; }

    void process(const GraphNodeContext& context) noexcept override {
        if (context.target_parameter == kGraphInvalidIndex) {
            context.control_out[0] = offset_;
            return;
        }
        const f32 value = context.graph_param(context.target_parameter, context.frames - 1u);
        context.control_out[0] = value * scale_ + offset_;
    }

private:
    f32 scale_ = 1.0f;
    f32 offset_ = 0.0f;
};

class ParameterSetNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        scale_ = info.params[0];
        offset_ = info.params[1];
    }

    void reset(u64 seed) override { (void)seed; }

    void process(const GraphNodeContext& context) noexcept override {
        f32 value = context.connected(0) ? context.control_in[0] : 0.0f;
        value = value * scale_ + offset_;
        if (context.target_parameter != kGraphInvalidIndex &&
            context.target_parameter < context.param_count) {
            const GraphParameterInfo& info = context.param_info[context.target_parameter];
            context.param_targets[context.target_parameter].store(
                graph_clamp_finite(value, info.min_value, info.max_value),
                std::memory_order_relaxed);
        }
        context.control_out[0] = value;
    }

private:
    f32 scale_ = 1.0f;
    f32 offset_ = 0.0f;
};

class TriggerGateNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        interval_samples_ = seconds_to_samples(info.params[0], info.sample_rate);
        length_samples_ = seconds_to_samples(info.params[1], info.sample_rate);
        auto_start_ = info.params[2] >= 0.5f;
        reset_state();
    }

    void reset(u64 seed) override {
        (void)seed;
        reset_state();
    }

    void process(const GraphNodeContext& context) noexcept override {
        const GraphTriggerEvent input = context.trigger(0);
        GraphTriggerEvent open_trigger{};
        GraphTriggerEvent close_trigger{};
        bool any_open = false;
        if (auto_start_ && !started_) {
            gate_open_ = true;
            started_ = true;
            gate_start_ = clock_;
            open_trigger.active = 1;
            open_trigger.frame = 0;
        }
        if (input.active != 0) {
            gate_open_ = true;
            started_ = true;
            gate_start_ = clock_ + std::min(input.frame, context.frames - 1u);
            open_trigger.active = 1;
            open_trigger.frame = std::min(input.frame, context.frames - 1u);
        }
        const u64 interval = std::max<u64>(interval_samples_, length_samples_ + 1u);
        for (u32 frame = 0; frame < context.frames; ++frame) {
            const u64 absolute = clock_ + frame;
            if (gate_open_ && absolute >= gate_start_ + length_samples_) {
                gate_open_ = false;
                close_trigger.active = 1;
                close_trigger.frame = frame;
                if (auto_start_) {
                    next_start_ = gate_start_ + interval;
                }
            }
            if (!gate_open_ && auto_start_ && started_ && absolute >= next_start_ &&
                open_trigger.active == 0) {
                gate_open_ = true;
                gate_start_ = absolute;
                open_trigger.active = 1;
                open_trigger.frame = frame;
            }
            if (gate_open_) {
                any_open = true;
            }
        }
        clock_ += context.frames;
        context.trigger_out[0] = open_trigger;
        context.trigger_out[1] = close_trigger;
        context.control_out[2] = any_open ? 1.0f : 0.0f;
    }

private:
    void reset_state() noexcept {
        clock_ = 0;
        gate_start_ = 0;
        next_start_ = auto_start_ ? 0u : static_cast<u64>(-1);
        gate_open_ = false;
        started_ = false;
    }

    [[nodiscard]] static u64 seconds_to_samples(f32 seconds, u32 sample_rate) noexcept {
        if (!(seconds > 0.0f)) {
            return 1;
        }
        return std::max<u64>(1u, static_cast<u64>(seconds * static_cast<f32>(sample_rate)));
    }

    u64 interval_samples_ = 24000;
    u64 length_samples_ = 4800;
    bool auto_start_ = true;
    u64 clock_ = 0;
    u64 gate_start_ = 0;
    u64 next_start_ = 0;
    bool gate_open_ = false;
    bool started_ = false;
};

class ControlValueNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override { value_ = info.params[0]; }
    void reset(u64 seed) override { (void)seed; }
    void process(const GraphNodeContext& context) noexcept override {
        context.control_out[0] = value_;
    }

private:
    f32 value_ = 0.0f;
};

class DcNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override { value_ = info.params[0]; }
    void reset(u64 seed) override { (void)seed; }
    void process(const GraphNodeContext& context) noexcept override {
        for (u32 frame = 0; frame < context.frames; ++frame) {
            write_stereo(context.audio_out[0], frame, value_);
        }
    }

private:
    f32 value_ = 0.0f;
};

// --- limiter / spatial -----------------------------------------------------

class LimiterNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        ceiling_db_ = info.params[0];
        release_ms_ = info.params[1];
        input_gain_db_ = info.params[2];
        reduction_ = 1.0f;
    }

    void reset(u64 seed) override {
        (void)seed;
        reduction_ = 1.0f;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const f32 input_gain = db_to_linear(input_gain_db_);
        const f32 ceiling = std::max(1.0e-6f, db_to_linear(ceiling_db_));
        const f32 release_seconds = std::max(0.001f, release_ms_ * 0.001f);
        const f32 coefficient = one_pole_coefficient(release_seconds, context.sample_rate);
        f32 reduction = reduction_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            const f32 left = read_stereo(context.audio_in[0], frame, 0) * input_gain;
            const f32 right = read_stereo(context.audio_in[0], frame, 1) * input_gain;
            const f32 peak = std::max(std::fabs(left), std::fabs(right));
            if (peak > ceiling) {
                reduction = ceiling / peak;
            } else {
                reduction += (1.0f - reduction) * coefficient;
            }
            reduction = graph_clamp_finite(reduction, 0.0f, 1.0f);
            const f32 limited_left = graph_clamp_finite(left * reduction, -ceiling, ceiling);
            const f32 limited_right = graph_clamp_finite(right * reduction, -ceiling, ceiling);
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels] = limited_left;
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + 1] = limited_right;
        }
        reduction_ = reduction;
    }

private:
    f32 ceiling_db_ = -0.3f;
    f32 release_ms_ = 50.0f;
    f32 input_gain_db_ = 0.0f;
    f32 reduction_ = 1.0f;
};

class SpatializerNode final : public GraphNodeState {
public:
    void prepare(const GraphNodePrepareInfo& info) override {
        ref_distance_ = info.params[0];
        max_distance_ = info.params[1];
        rolloff_ = info.params[2];
        gain_db_ = info.params[3];
        azimuth_ = 0.0f;
        distance_ = 0.0f;
        occlusion_ = 0.0f;
        lowpass_state_ = 0.0f;
    }

    void reset(u64 seed) override {
        (void)seed;
        azimuth_ = 0.0f;
        distance_ = 0.0f;
        occlusion_ = 0.0f;
        lowpass_state_ = 0.0f;
    }

    void process(const GraphNodeContext& context) noexcept override {
        const f32 azimuth_target = context.connected(1) ? context.control_in[1] : 0.0f;
        const f32 distance_target = context.connected(2) ? context.control_in[2] : 0.0f;
        const f32 occlusion_target =
            context.connected(3) ? graph_clamp_finite(context.control_in[3], 0.0f, 1.0f) : 0.0f;
        const f32 coefficient = one_pole_coefficient(0.01f, context.sample_rate);
        const f32 gain = db_to_linear(gain_db_);
        f32 azimuth = azimuth_;
        f32 distance = distance_;
        f32 occlusion = occlusion_;
        for (u32 frame = 0; frame < context.frames; ++frame) {
            azimuth += (azimuth_target - azimuth) * coefficient;
            distance += (distance_target - distance) * coefficient;
            occlusion += (occlusion_target - occlusion) * coefficient;
            const f32 attenuation = attenuation_gain_curve(
                distance, ref_distance_, max_distance_, rolloff_, AudioAttenuationCurve::Inverse);
            const f32 left = read_stereo(context.audio_in[0], frame, 0);
            const f32 right = read_stereo(context.audio_in[0], frame, 1);
            f32 mono = 0.5f * (left + right) * attenuation * gain;
            const f32 cutoff = occlusion_cutoff_hz(graph_clamp_finite(occlusion, 0.0f, 1.0f));
            const f32 lowpass_coefficient = graph_clamp_finite(
                static_cast<f32>(1.0 - std::exp(-static_cast<f64>(kTwoPi) *
                                                static_cast<f64>(cutoff) /
                                                static_cast<f64>(context.sample_rate))),
                0.0f, 1.0f);
            lowpass_state_ += (mono - lowpass_state_) * lowpass_coefficient;
            mono = lowpass_state_;
            f32 pan_left = 0.0f;
            f32 pan_right = 0.0f;
            equal_power_pan(azimuth * (kPi / 180.0f), pan_left, pan_right);
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels] =
                graph_sanitize(mono * pan_left);
            context.audio_out[0][static_cast<usize>(frame) * kGraphChannels + 1] =
                graph_sanitize(mono * pan_right);
        }
        azimuth_ = azimuth;
        distance_ = distance;
        occlusion_ = occlusion;
    }

private:
    f32 ref_distance_ = 1.0f;
    f32 max_distance_ = 30.0f;
    f32 rolloff_ = 1.0f;
    f32 gain_db_ = 0.0f;
    f32 azimuth_ = 0.0f;
    f32 distance_ = 0.0f;
    f32 occlusion_ = 0.0f;
    f32 lowpass_state_ = 0.0f;
};

// --- node descriptors ------------------------------------------------------

const GraphPortDesc kOutAudio[] = {{"out", GraphPortType::Audio}};
const GraphPortDesc kInOut[] = {{"in", GraphPortType::Audio}, {"out", GraphPortType::Audio}};
const GraphPortDesc kGainInOut[] = {{"in", GraphPortType::Audio},
                                    {"gain", GraphPortType::Control},
                                    {"out", GraphPortType::Audio}};
const GraphPortDesc kMixIn[] = {{"in1", GraphPortType::Audio},
                                {"in2", GraphPortType::Audio},
                                {"in3", GraphPortType::Audio},
                                {"in4", GraphPortType::Audio}};
const GraphPortDesc kSineIn[] = {{"freq", GraphPortType::Control},
                                 {"sync", GraphPortType::Trigger}};
const GraphPortDesc kEnvelopeIn[] = {{"trigger", GraphPortType::Trigger},
                                     {"release", GraphPortType::Trigger},
                                     {"gate", GraphPortType::Control}};
const GraphPortDesc kEnvelopeOut[] = {{"out", GraphPortType::Audio},
                                      {"level", GraphPortType::Control},
                                      {"done", GraphPortType::Trigger}};
const GraphPortDesc kSynthIn[] = {{"gate", GraphPortType::Control},
                                  {"note", GraphPortType::Control},
                                  {"trigger", GraphPortType::Trigger}};
const GraphPortDesc kFilterIn[] = {{"in", GraphPortType::Audio},
                                   {"cutoff", GraphPortType::Control},
                                   {"resonance", GraphPortType::Control}};
const GraphPortDesc kSampleIn[] = {{"play", GraphPortType::Trigger},
                                   {"stop", GraphPortType::Trigger}};
const GraphPortDesc kSampleOut[] = {{"out", GraphPortType::Audio},
                                    {"done", GraphPortType::Trigger}};
const GraphPortDesc kParamGetOut[] = {{"value", GraphPortType::Control}};
const GraphPortDesc kRandomOut[] = {{"value", GraphPortType::Control},
                                    {"pulse", GraphPortType::Trigger}};
const GraphPortDesc kInOnly[] = {{"in", GraphPortType::Audio}};
const GraphPortDesc kParamSetIn[] = {{"value", GraphPortType::Control}};
const GraphPortDesc kTriggerGateIn[] = {{"trigger", GraphPortType::Trigger}};
const GraphPortDesc kTriggerGateOut[] = {{"trigger", GraphPortType::Trigger},
                                         {"end", GraphPortType::Trigger},
                                         {"open", GraphPortType::Control}};
const GraphPortDesc kSpatialIn[] = {{"in", GraphPortType::Audio},
                                    {"azimuth", GraphPortType::Control},
                                    {"distance", GraphPortType::Control},
                                    {"occlusion", GraphPortType::Control}};
const GraphPortDesc kControlValueOut[] = {{"value", GraphPortType::Control}};

const GraphNodeParamDesc kSineParams[] = {{"frequency", 440.0f, 20.0f, 20000.0f},
                                          {"amplitude", 0.2f, 0.0f, 1.0f},
                                          {"phase", 0.0f, 0.0f, 1.0f}};
const GraphNodeParamDesc kNoiseParams[] = {{"amplitude", 0.5f, 0.0f, 1.0f},
                                           {"pink", 0.0f, 0.0f, 1.0f},
                                           {"seed", 1.0f, 0.0f, 16777216.0f}};
const GraphNodeParamDesc kGainParams[] = {{"gain_db", 0.0f, -96.0f, 24.0f},
                                          {"smoothing_ms", 5.0f, 0.0f, 100.0f}};
const GraphNodeParamDesc kVcaParams[] = {{"gain", 1.0f, 0.0f, 8.0f},
                                         {"smoothing_ms", 5.0f, 0.0f, 100.0f}};
const GraphNodeParamDesc kMixParams[] = {{"gain1_db", 0.0f, -96.0f, 24.0f},
                                         {"gain2_db", 0.0f, -96.0f, 24.0f},
                                         {"gain3_db", 0.0f, -96.0f, 24.0f},
                                         {"gain4_db", 0.0f, -96.0f, 24.0f}};
const GraphNodeParamDesc kSubmixParams[] = {{"gain1_db", 0.0f, -96.0f, 24.0f},
                                            {"gain2_db", 0.0f, -96.0f, 24.0f},
                                            {"gain3_db", 0.0f, -96.0f, 24.0f},
                                            {"gain4_db", 0.0f, -96.0f, 24.0f},
                                            {"master_db", 0.0f, -96.0f, 24.0f}};
const GraphNodeParamDesc kEnvelopeParams[] = {{"attack", 0.01f, 0.0f, 10.0f},
                                              {"decay", 0.1f, 0.0f, 10.0f},
                                              {"sustain", 0.7f, 0.0f, 1.0f},
                                              {"release", 0.2f, 0.0f, 10.0f},
                                              {"curve", 1.0f, 0.1f, 4.0f}};
const GraphNodeParamDesc kSynthParams[] = {{"waveform", 0.0f, 0.0f, 2.0f},
                                           {"gain_db", -12.0f, -96.0f, 24.0f},
                                           {"attack", 0.01f, 0.0f, 10.0f},
                                           {"decay", 0.1f, 0.0f, 10.0f},
                                           {"sustain", 0.7f, 0.0f, 1.0f},
                                           {"release", 0.2f, 0.0f, 10.0f},
                                           {"max_voices", 8.0f, 1.0f, 16.0f},
                                           {"smoothing_ms", 5.0f, 0.0f, 100.0f},
                                           {"filter_cutoff_hz", 0.0f, 0.0f, 21600.0f},
                                           {"pitch_bend_semitones", 0.0f, -24.0f, 24.0f}};
const GraphNodeParamDesc kFilterParams[] = {{"cutoff_hz", 1000.0f, 10.0f, 24000.0f},
                                            {"resonance", 0.707f, 0.1f, 20.0f},
                                            {"mode", 0.0f, 0.0f, 2.0f}};
const GraphNodeParamDesc kDelayParams[] = {{"time_ms", 250.0f, 1.0f, 2000.0f},
                                           {"feedback", 0.3f, 0.0f, 0.95f},
                                           {"wet", 0.35f, 0.0f, 1.0f},
                                           {"dry", 0.65f, 0.0f, 1.0f}};
const GraphNodeParamDesc kReverbParams[] = {{"room", 0.5f, 0.0f, 1.0f},
                                            {"damping", 0.5f, 0.0f, 1.0f},
                                            {"width", 1.0f, 0.0f, 1.0f},
                                            {"send", 1.0f, 0.0f, 1.0f},
                                            {"wet", 1.0f, 0.0f, 1.0f}};
const GraphNodeParamDesc kConvolutionParams[] = {{"mix", 1.0f, 0.0f, 1.0f},
                                                 {"pre_delay_ms", 0.0f, 0.0f, 250.0f},
                                                 {"gain_db", 0.0f, -96.0f, 24.0f},
                                                 {"bypass", 0.0f, 0.0f, 1.0f}};
const GraphNodeParamDesc kSampleParams[] = {{"gain_db", 0.0f, -96.0f, 24.0f},
                                            {"pitch", 1.0f, 0.25f, 4.0f},
                                            {"loop", 0.0f, 0.0f, 1.0f},
                                            {"start_seconds", 0.0f, 0.0f, 60.0f}};
const GraphNodeParamDesc kPitchShiftParams[] = {{"semitones", 0.0f, -24.0f, 24.0f},
                                                {"mix", 1.0f, 0.0f, 1.0f},
                                                {"window_ms", 50.0f, 5.0f, 100.0f}};
const GraphNodeParamDesc kRandomParams[] = {{"min", 0.0f, -1000.0f, 1000.0f},
                                            {"max", 1.0f, -1000.0f, 1000.0f},
                                            {"rate_hz", 10.0f, 0.0f, 1000.0f},
                                            {"seed", 1.0f, 0.0f, 16777216.0f}};
const GraphNodeParamDesc kParamGetParams[] = {{"scale", 1.0f, -1000.0f, 1000.0f},
                                              {"offset", 0.0f, -1000.0f, 1000.0f}};
const GraphNodeParamDesc kTriggerGateParams[] = {{"interval", 0.5f, 0.001f, 60.0f},
                                                 {"length", 0.1f, 0.0001f, 60.0f},
                                                 {"auto_start", 1.0f, 0.0f, 1.0f}};
const GraphNodeParamDesc kLimiterParams[] = {{"ceiling_db", -0.3f, -60.0f, 0.0f},
                                             {"release_ms", 50.0f, 1.0f, 1000.0f},
                                             {"input_gain_db", 0.0f, -24.0f, 24.0f}};
const GraphNodeParamDesc kSpatialParams[] = {{"ref_distance", 1.0f, 0.0f, 100.0f},
                                             {"max_distance", 30.0f, 0.0f, 1000.0f},
                                             {"rolloff", 1.0f, 0.0f, 10.0f},
                                             {"gain_db", 0.0f, -96.0f, 24.0f}};
const GraphNodeParamDesc kControlValueParams[] = {{"value", 0.0f, -1000.0f, 1000.0f}};
const GraphNodeParamDesc kDcParams[] = {{"value", 0.0f, -4.0f, 4.0f}};

std::unique_ptr<GraphNodeState> make_sine() { return std::make_unique<SineOscillator>(); }
std::unique_ptr<GraphNodeState> make_noise() { return std::make_unique<NoiseOscillator>(); }
std::unique_ptr<GraphNodeState> make_gain() { return std::make_unique<GainNode>(); }
std::unique_ptr<GraphNodeState> make_vca() { return std::make_unique<VcaNode>(); }
std::unique_ptr<GraphNodeState> make_mix() { return std::make_unique<MixNode>(); }
std::unique_ptr<GraphNodeState> make_submix() { return std::make_unique<SubmixNode>(); }
std::unique_ptr<GraphNodeState> make_env() { return std::make_unique<AdsrEnvelope>(); }
std::unique_ptr<GraphNodeState> make_synth() { return std::make_unique<SynthNode>(); }
std::unique_ptr<GraphNodeState> make_filter() { return std::make_unique<StateVariableFilter>(); }
std::unique_ptr<GraphNodeState> make_delay() { return std::make_unique<DelayNode>(); }
std::unique_ptr<GraphNodeState> make_reverb() { return std::make_unique<ReverbSendNode>(); }
std::unique_ptr<GraphNodeState> make_convolution_reverb() {
    return std::make_unique<ConvolutionReverbNode>();
}
std::unique_ptr<GraphNodeState> make_sample() { return std::make_unique<SamplePlayerNode>(); }
std::unique_ptr<GraphNodeState> make_pitch() { return std::make_unique<PitchShiftNode>(); }
std::unique_ptr<GraphNodeState> make_random() { return std::make_unique<RandomNode>(); }
std::unique_ptr<GraphNodeState> make_param_get() { return std::make_unique<ParameterGetNode>(); }
std::unique_ptr<GraphNodeState> make_param_set() { return std::make_unique<ParameterSetNode>(); }
std::unique_ptr<GraphNodeState> make_gate() { return std::make_unique<TriggerGateNode>(); }
std::unique_ptr<GraphNodeState> make_limiter() { return std::make_unique<LimiterNode>(); }
std::unique_ptr<GraphNodeState> make_spatial() { return std::make_unique<SpatializerNode>(); }
std::unique_ptr<GraphNodeState> make_control_value() { return std::make_unique<ControlValueNode>(); }
std::unique_ptr<GraphNodeState> make_dc() { return std::make_unique<DcNode>(); }

class GraphOutputNode final : public GraphNodeState {
public:
    void process(const GraphNodeContext& context) noexcept override { (void)context; }
};

std::unique_ptr<GraphNodeState> make_output() { return std::make_unique<GraphOutputNode>(); }

const GraphNodeDesc kBuiltins[] = {
    {"osc_sine", kSineIn, 2, kOutAudio, 1, kSineParams, 3, &make_sine, false, false},
    {"osc_noise", nullptr, 0, kOutAudio, 1, kNoiseParams, 3, &make_noise, false, false},
    {"gain", kGainInOut, 2, kOutAudio, 1, kGainParams, 2, &make_gain, false, false},
    {"vca", kGainInOut, 2, kOutAudio, 1, kVcaParams, 2, &make_vca, false, false},
    {"mix", kMixIn, 4, kOutAudio, 1, kMixParams, 4, &make_mix, false, false},
    {"submix", kMixIn, 4, kOutAudio, 1, kSubmixParams, 5, &make_submix, false, false},
    {"env_adsr", kEnvelopeIn, 3, kEnvelopeOut, 3, kEnvelopeParams, 5, &make_env, false, false},
    {"synth", kSynthIn, 3, kOutAudio, 1, kSynthParams, 10, &make_synth, false, false},
    {"filter_svf", kFilterIn, 3, kOutAudio, 1, kFilterParams, 3, &make_filter, false, false},
    {"delay", kInOut, 1, kOutAudio, 1, kDelayParams, 4, &make_delay, false, false},
    {"reverb_send", kInOut, 1, kOutAudio, 1, kReverbParams, 5, &make_reverb, false, false},
    {"convolution_reverb", kInOut, 1, kOutAudio, 1, kConvolutionParams, 4,
     &make_convolution_reverb, true, false},
    {"sample_player", kSampleIn, 2, kSampleOut, 2, kSampleParams, 4, &make_sample, true, false},
    {"pitch_shift", kInOut, 1, kOutAudio, 1, kPitchShiftParams, 3, &make_pitch, false, false},
    {"random", kTriggerGateIn, 1, kRandomOut, 2, kRandomParams, 4, &make_random, false, false},
    {"param_get", nullptr, 0, kParamGetOut, 1, kParamGetParams, 2, &make_param_get, false, true},
    {"param_set", kParamSetIn, 1, kParamGetOut, 1, kParamGetParams, 2, &make_param_set, false, true},
    {"trigger_gate", kTriggerGateIn, 1, kTriggerGateOut, 3, kTriggerGateParams, 3, &make_gate, false,
     false},
    {"limiter", kInOut, 1, kOutAudio, 1, kLimiterParams, 3, &make_limiter, false, false},
    {"spatializer", kSpatialIn, 4, kOutAudio, 1, kSpatialParams, 4, &make_spatial, false, false},
    {"control_value", nullptr, 0, kControlValueOut, 1, kControlValueParams, 1, &make_control_value,
     false, false},
    {"dc", nullptr, 0, kOutAudio, 1, kDcParams, 1, &make_dc, false, false},
    {"graph_out", kInOnly, 1, nullptr, 0, nullptr, 0, &make_output, false, false},
};

} // namespace

const GraphNodeRegistry& builtin_graph_registry() {
    static const GraphNodeRegistry registry = [] {
        GraphNodeRegistry result;
        for (const GraphNodeDesc& desc : kBuiltins) {
            result.add(desc);
        }
        return result;
    }();
    return registry;
}

} // namespace whale::sgraph

#include "whale/audio/AudioDsp.h"

#include "whale/audio/AudioTypes.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kTwoPi = 2.0f * kPi;
constexpr f32 kReverbInputGain = 0.015f;
constexpr f32 kReverbAllpassFeedback = 0.5f;
constexpr u32 kCombTuning[kAudioDspReverbCombs] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
constexpr u32 kAllpassTuning[kAudioDspReverbAllpasses] = {556, 441, 341, 225};
constexpr u32 kStereoSpread = 23;

[[nodiscard]] f32 clamp_finite(f32 value, f32 low, f32 high) noexcept {
    if (!std::isfinite(value)) {
        return low > 0.0f ? low : 0.0f;
    }
    return std::clamp(value, low, high);
}

[[nodiscard]] f32 sanitize(f32 sample) noexcept {
    if (!std::isfinite(sample)) {
        return 0.0f;
    }
    return std::fabs(sample) < 1.0e-20f ? 0.0f : sample;
}

[[nodiscard]] u32 scaled_delay(u32 tuning, f32 scale, u32 extra) noexcept {
    const f32 scaled = static_cast<f32>(tuning) * scale;
    const u32 base = scaled < 1.0f ? 1u : static_cast<u32>(scaled);
    const u32 total = base + extra;
    return total < 1u ? 1u : total;
}

void set_peaking(AudioBiquad& filter, f32 frequency, f32 gain_db, f32 q,
                 f32 sample_rate) noexcept {
    const f32 nyquist_limit = sample_rate * 0.49f;
    frequency = clamp_finite(frequency, kAudioDspMinCutoffHz, nyquist_limit);
    gain_db = clamp_finite(gain_db, -24.0f, 24.0f);
    q = clamp_finite(q, 0.1f, 10.0f);

    const f32 a = std::pow(10.0f, gain_db / 40.0f);
    const f32 omega = kTwoPi * frequency / sample_rate;
    const f32 sin_v = std::sin(omega);
    const f32 cos_v = std::cos(omega);
    const f32 alpha = sin_v / (2.0f * q);
    const f32 a0 = 1.0f + alpha / a;

    filter.b0 = (1.0f + alpha * a) / a0;
    filter.b1 = (-2.0f * cos_v) / a0;
    filter.b2 = (1.0f - alpha * a) / a0;
    filter.a1 = (-2.0f * cos_v) / a0;
    filter.a2 = (1.0f - alpha / a) / a0;
}

void set_low_shelf(AudioBiquad& filter, f32 frequency, f32 gain_db,
                   f32 sample_rate) noexcept {
    const f32 nyquist_limit = sample_rate * 0.49f;
    frequency = clamp_finite(frequency, kAudioDspMinCutoffHz, nyquist_limit);
    gain_db = clamp_finite(gain_db, -24.0f, 24.0f);

    const f32 a = std::pow(10.0f, gain_db / 40.0f);
    const f32 omega = kTwoPi * frequency / sample_rate;
    const f32 sin_v = std::sin(omega);
    const f32 cos_v = std::cos(omega);
    const f32 beta = 2.0f * std::sqrt(a) * (sin_v * 0.70710678f);

    const f32 a0 = (a + 1.0f) + (a - 1.0f) * cos_v + beta;
    filter.b0 = (a * ((a + 1.0f) - (a - 1.0f) * cos_v + beta)) / a0;
    filter.b1 = (2.0f * a * ((a - 1.0f) - (a + 1.0f) * cos_v)) / a0;
    filter.b2 = (a * ((a + 1.0f) - (a - 1.0f) * cos_v - beta)) / a0;
    filter.a1 = (-2.0f * ((a - 1.0f) + (a + 1.0f) * cos_v)) / a0;
    filter.a2 = ((a + 1.0f) + (a - 1.0f) * cos_v - beta) / a0;
}

void set_high_shelf(AudioBiquad& filter, f32 frequency, f32 gain_db,
                    f32 sample_rate) noexcept {
    const f32 nyquist_limit = sample_rate * 0.49f;
    frequency = clamp_finite(frequency, kAudioDspMinCutoffHz, nyquist_limit);
    gain_db = clamp_finite(gain_db, -24.0f, 24.0f);

    const f32 a = std::pow(10.0f, gain_db / 40.0f);
    const f32 omega = kTwoPi * frequency / sample_rate;
    const f32 sin_v = std::sin(omega);
    const f32 cos_v = std::cos(omega);
    const f32 beta = 2.0f * std::sqrt(a) * (sin_v * 0.70710678f);

    const f32 a0 = (a + 1.0f) - (a - 1.0f) * cos_v + beta;
    filter.b0 = (a * ((a + 1.0f) + (a - 1.0f) * cos_v + beta)) / a0;
    filter.b1 = (-2.0f * a * ((a - 1.0f) + (a + 1.0f) * cos_v)) / a0;
    filter.b2 = (a * ((a + 1.0f) + (a - 1.0f) * cos_v - beta)) / a0;
    filter.a1 = (2.0f * ((a - 1.0f) - (a + 1.0f) * cos_v)) / a0;
    filter.a2 = ((a + 1.0f) - (a - 1.0f) * cos_v - beta) / a0;
}

[[nodiscard]] f32 biquad_process(AudioBiquad& filter, f32 input, u32 channel) noexcept {
    channel &= 1u;
    const f32 output = filter.b0 * input + filter.z1[channel];
    filter.z1[channel] = filter.b1 * input - filter.a1 * output + filter.z2[channel];
    filter.z2[channel] = filter.b2 * input - filter.a2 * output;
    if (!std::isfinite(filter.z1[channel]) || !std::isfinite(filter.z2[channel])) {
        filter.z1[channel] = 0.0f;
        filter.z2[channel] = 0.0f;
        return 0.0f;
    }
    filter.z1[channel] = sanitize(filter.z1[channel]);
    filter.z2[channel] = sanitize(filter.z2[channel]);
    return output;
}

[[nodiscard]] f32 time_coefficient(f32 milliseconds, f32 sample_rate) noexcept {
    const f32 seconds = clamp_finite(milliseconds, 0.01f, 2000.0f) * 0.001f;
    return std::exp(-1.0f / (seconds * sample_rate));
}

} // namespace

const char* audio_dsp_type_name(AudioDspType type) noexcept {
    switch (type) {
    case AudioDspType::Gain:
        return "gain";
    case AudioDspType::Eq3:
        return "eq3";
    case AudioDspType::Compressor:
        return "compressor";
    case AudioDspType::Limiter:
        return "limiter";
    case AudioDspType::Reverb:
        return "reverb";
    case AudioDspType::Delay:
        return "delay";
    case AudioDspType::Convolution:
        return "convolution";
    }
    return "gain";
}

AudioDspNode::AudioDspNode(AudioDspType type, const AudioDspParams& params)
    : type_(type), params_(params) {
    dirty_ = true;
}

void AudioDspNode::prepare(u32 sample_rate) {
    sample_rate_ = sample_rate < 8000u ? 8000u : sample_rate;
    prepared_ = true;
    dirty_ = true;

    if (type_ == AudioDspType::Reverb) {
        const f32 scale = static_cast<f32>(sample_rate_) / 44100.0f;
        for (u32 index = 0; index < kAudioDspReverbCombs; ++index) {
            const u32 left_size = scaled_delay(kCombTuning[index], scale, 0);
            const u32 right_size = scaled_delay(kCombTuning[index], scale, kStereoSpread);
            reverb_.comb[index * 2].assign(left_size, 0.0f);
            reverb_.comb[index * 2 + 1].assign(right_size, 0.0f);
            reverb_.comb_pos[index * 2] = 0;
            reverb_.comb_pos[index * 2 + 1] = 0;
            reverb_.comb_store[index * 2] = 0.0f;
            reverb_.comb_store[index * 2 + 1] = 0.0f;
        }
        for (u32 index = 0; index < kAudioDspReverbAllpasses; ++index) {
            const u32 left_size = scaled_delay(kAllpassTuning[index], scale, 0);
            const u32 right_size = scaled_delay(kAllpassTuning[index], scale, kStereoSpread);
            reverb_.allpass[index * 2].assign(left_size, 0.0f);
            reverb_.allpass[index * 2 + 1].assign(right_size, 0.0f);
            reverb_.allpass_pos[index * 2] = 0;
            reverb_.allpass_pos[index * 2 + 1] = 0;
        }
    } else if (type_ == AudioDspType::Delay) {
        const u32 max_frames =
            static_cast<u32>(kAudioDspMaxDelaySeconds * static_cast<f32>(sample_rate_)) + 1u;
        delay_buffer_.assign(static_cast<usize>(max_frames) * 2u, 0.0f);
        delay_frames_ = max_frames;
        delay_pos_ = 0;
    } else if (type_ == AudioDspType::Convolution) {
        pre_delay_frames_ =
            static_cast<u32>(static_cast<f32>(sample_rate_) * kAudioDspMaxPreDelaySeconds) + 2u;
        pre_delay_buffer_.assign(static_cast<usize>(pre_delay_frames_) * 2u, 0.0f);
        pre_delay_pos_ = 0;
        conv_pre_delay_coeff_ =
            std::exp(-1.0f / (0.02f * static_cast<f32>(sample_rate_))); // 20 ms glide
        conv_control_coeff_ =
            std::exp(-1.0f / (0.005f * static_cast<f32>(sample_rate_))); // 5 ms glide
        // Drop the engine's copy first: prepare() would rebuild it from the stored IR and then
        // set_impulse_response() would rebuild it a second time.
        convolution_.clear_impulse_response();
        (void)convolution_.prepare(sample_rate_, kAudioConvolutionMaxIrFrames);
        if (ir_frames_ > 0 && !ir_interleaved_.empty() && ir_sample_rate_ != sample_rate_) {
            // An IR is time-domain samples at the rate it was authored at. Reinterpreting the
            // taps at a new device rate changes its duration and pitch; resample it instead.
            const u32 source_frames = ir_frames_;
            const u64 target = (static_cast<u64>(source_frames) * sample_rate_ +
                                ir_sample_rate_ / 2u) / ir_sample_rate_;
            if (target == 0u || target > kAudioConvolutionMaxIrFrames) {
                ir_interleaved_.clear();
                ir_frames_ = 0u;
                ir_channels_ = 0u;
            } else {
                std::vector<f32> resampled(static_cast<usize>(target) * ir_channels_, 0.0f);
                const f64 ratio = static_cast<f64>(ir_sample_rate_) /
                                  static_cast<f64>(sample_rate_);
                for (u32 frame = 0; frame < target; ++frame) {
                    const f64 position = static_cast<f64>(frame) * ratio;
                    const u32 index0 = std::min(static_cast<u32>(position), source_frames - 1u);
                    const u32 index1 = std::min(index0 + 1u, source_frames - 1u);
                    const f32 fraction = static_cast<f32>(position - static_cast<f64>(index0));
                    for (u32 channel = 0; channel < ir_channels_; ++channel) {
                        const f32 a =
                            ir_interleaved_[static_cast<usize>(index0) * ir_channels_ + channel];
                        const f32 b =
                            ir_interleaved_[static_cast<usize>(index1) * ir_channels_ + channel];
                        resampled[static_cast<usize>(frame) * ir_channels_ + channel] =
                            a + (b - a) * fraction;
                    }
                }
                ir_interleaved_ = std::move(resampled);
                ir_frames_ = static_cast<u32>(target);
            }
            ir_sample_rate_ = sample_rate_;
        }
        if (ir_frames_ > 0 && !ir_interleaved_.empty()) {
            (void)convolution_.set_impulse_response(ir_interleaved_.data(), ir_frames_,
                                                    ir_channels_);
        }
    }

    reset();
}

void AudioDspNode::reset() noexcept {
    eq_low_.z1[0] = eq_low_.z1[1] = 0.0f;
    eq_low_.z2[0] = eq_low_.z2[1] = 0.0f;
    eq_mid_.z1[0] = eq_mid_.z1[1] = 0.0f;
    eq_mid_.z2[0] = eq_mid_.z2[1] = 0.0f;
    eq_high_.z1[0] = eq_high_.z1[1] = 0.0f;
    eq_high_.z2[0] = eq_high_.z2[1] = 0.0f;

    comp_gr_db_ = 0.0f;
    limiter_gain_ = 1.0f;

    for (std::vector<f32>& buffer : reverb_.comb) {
        std::fill(buffer.begin(), buffer.end(), 0.0f);
    }
    for (std::vector<f32>& buffer : reverb_.allpass) {
        std::fill(buffer.begin(), buffer.end(), 0.0f);
    }
    for (u32 index = 0; index < kAudioDspReverbCombs * 2; ++index) {
        reverb_.comb_pos[index] = 0;
        reverb_.comb_store[index] = 0.0f;
    }
    for (u32 index = 0; index < kAudioDspReverbAllpasses * 2; ++index) {
        reverb_.allpass_pos[index] = 0;
    }

    std::fill(delay_buffer_.begin(), delay_buffer_.end(), 0.0f);
    delay_pos_ = 0;
    convolution_.reset();
    std::fill(pre_delay_buffer_.begin(), pre_delay_buffer_.end(), 0.0f);
    pre_delay_pos_ = 0;
    const f32 pre_delay_samples =
        clamp_finite(params_.pre_delay_ms, 0.0f, kAudioDspMaxPreDelaySeconds * 1000.0f) *
        0.001f * static_cast<f32>(sample_rate_);
    conv_pre_delay_frames_ = std::floor(pre_delay_samples + 0.5f);
    conv_gain_ = db_to_linear(clamp_finite(params_.gain_db, -96.0f, 24.0f));
    conv_wet_ = clamp_finite(params_.wet, 0.0f, 2.0f);
    conv_dry_ = clamp_finite(params_.dry, 0.0f, 2.0f);
    dirty_ = true;
}

void AudioDspNode::set_params(const AudioDspParams& params) noexcept {
    params_ = params;
    dirty_ = true;
}

bool AudioDspNode::set_impulse_response(const f32* interleaved, u32 frames, u32 channels) {
    if (type_ != AudioDspType::Convolution || interleaved == nullptr || frames == 0 ||
        frames > kAudioConvolutionMaxIrFrames || channels == 0 ||
        channels > kAudioConvolutionMaxChannels) {
        ir_interleaved_.clear();
        ir_frames_ = 0;
        ir_channels_ = 0;
        convolution_.clear_impulse_response();
        return false;
    }
    ir_frames_ = frames;
    ir_channels_ = channels;
    ir_sample_rate_ = sample_rate_;
    ir_interleaved_.assign(interleaved, interleaved + static_cast<usize>(frames) * channels);
    if (prepared_) {
        std::fill(pre_delay_buffer_.begin(), pre_delay_buffer_.end(), 0.0f);
        pre_delay_pos_ = 0;
        return convolution_.set_impulse_response(ir_interleaved_.data(), ir_frames_, ir_channels_);
    }
    return true;
}

void AudioDspNode::rebuild_coefficients() noexcept {
    const f32 rate = static_cast<f32>(sample_rate_);
    switch (type_) {
    case AudioDspType::Eq3:
        set_low_shelf(eq_low_, params_.eq_low_hz, params_.eq_low_gain_db, rate);
        set_peaking(eq_mid_, params_.eq_mid_hz, params_.eq_mid_gain_db, params_.eq_q, rate);
        set_high_shelf(eq_high_, params_.eq_high_hz, params_.eq_high_gain_db, rate);
        break;
    case AudioDspType::Compressor:
        comp_attack_coeff_ = time_coefficient(params_.attack_ms, rate);
        comp_release_coeff_ = time_coefficient(params_.release_ms, rate);
        comp_makeup_ = db_to_linear(clamp_finite(params_.makeup_db, -24.0f, 24.0f));
        comp_mix_ = clamp_finite(params_.mix, 0.0f, 1.0f);
        break;
    case AudioDspType::Limiter:
        limiter_ceiling_ = db_to_linear(clamp_finite(params_.ceiling_db, -60.0f, 0.0f));
        limiter_release_coeff_ = time_coefficient(params_.limiter_release_ms, rate);
        break;
    case AudioDspType::Gain:
    case AudioDspType::Reverb:
    case AudioDspType::Delay:
    case AudioDspType::Convolution:
        break;
    }
    dirty_ = false;
}

void AudioDspNode::process(f32* interleaved, u32 frames) noexcept {
    if (!prepared_ || interleaved == nullptr || frames == 0 || !enabled_) {
        return;
    }
    if (dirty_) {
        rebuild_coefficients();
    }

    switch (type_) {
    case AudioDspType::Gain:
        process_gain(interleaved, frames);
        break;
    case AudioDspType::Eq3:
        process_eq(interleaved, frames);
        break;
    case AudioDspType::Compressor:
        process_compressor(interleaved, frames);
        break;
    case AudioDspType::Limiter:
        process_limiter(interleaved, frames);
        break;
    case AudioDspType::Reverb:
        process_reverb(interleaved, frames);
        break;
    case AudioDspType::Delay:
        process_delay(interleaved, frames);
        break;
    case AudioDspType::Convolution:
        process_convolution(interleaved, frames);
        break;
    }
}

f32 AudioDspNode::gain_reduction_db() const noexcept {
    switch (type_) {
    case AudioDspType::Compressor:
        return comp_gr_db_;
    case AudioDspType::Limiter:
        return limiter_gain_ < 1.0f ? -linear_to_db(limiter_gain_) : 0.0f;
    default:
        return 0.0f;
    }
}

void AudioDspNode::process_gain(f32* interleaved, u32 frames) noexcept {
    const f32 gain = db_to_linear(clamp_finite(params_.gain_db, -96.0f, 24.0f));
    const usize count = static_cast<usize>(frames) * 2u;
    for (usize index = 0; index < count; ++index) {
        interleaved[index] = sanitize(interleaved[index] * gain);
    }
}

void AudioDspNode::process_eq(f32* interleaved, u32 frames) noexcept {
    for (u32 frame = 0; frame < frames; ++frame) {
        const usize index = static_cast<usize>(frame) * 2u;
        for (u32 channel = 0; channel < 2; ++channel) {
            f32 sample = sanitize(interleaved[index + channel]);
            sample = biquad_process(eq_low_, sample, channel);
            sample = biquad_process(eq_mid_, sample, channel);
            sample = biquad_process(eq_high_, sample, channel);
            interleaved[index + channel] = sanitize(sample);
        }
    }
}

void AudioDspNode::process_compressor(f32* interleaved, u32 frames) noexcept {
    const f32 threshold = clamp_finite(params_.threshold_db, -96.0f, 24.0f);
    const f32 ratio = clamp_finite(params_.ratio, 1.0f, 40.0f);
    const f32 slope = 1.0f - 1.0f / ratio;

    for (u32 frame = 0; frame < frames; ++frame) {
        const usize index = static_cast<usize>(frame) * 2u;
        const f32 left = sanitize(interleaved[index]);
        const f32 right = sanitize(interleaved[index + 1]);
        const f32 detector = std::max(std::fabs(left), std::fabs(right));
        const f32 level_db = linear_to_db(detector);
        const f32 over_db = level_db > threshold ? level_db - threshold : 0.0f;
        const f32 target_gr = over_db * slope;

        if (target_gr > comp_gr_db_) {
            comp_gr_db_ = comp_attack_coeff_ * comp_gr_db_ + (1.0f - comp_attack_coeff_) * target_gr;
        } else {
            comp_gr_db_ =
                comp_release_coeff_ * comp_gr_db_ + (1.0f - comp_release_coeff_) * target_gr;
        }
        comp_gr_db_ = clamp_finite(comp_gr_db_, 0.0f, 96.0f);

        const f32 gain = db_to_linear(-comp_gr_db_) * comp_makeup_;
        const f32 wet_left = left * gain;
        const f32 wet_right = right * gain;
        interleaved[index] = sanitize(left + (wet_left - left) * comp_mix_);
        interleaved[index + 1] = sanitize(right + (wet_right - right) * comp_mix_);
    }
}

void AudioDspNode::process_limiter(f32* interleaved, u32 frames) noexcept {
    const f32 ceiling = limiter_ceiling_ > 0.0f ? limiter_ceiling_ : 1.0f;
    for (u32 frame = 0; frame < frames; ++frame) {
        const usize index = static_cast<usize>(frame) * 2u;
        f32 left = sanitize(interleaved[index]);
        f32 right = sanitize(interleaved[index + 1]);
        const f32 peak = std::max(std::fabs(left), std::fabs(right));
        const f32 target = peak > ceiling ? ceiling / peak : 1.0f;
        if (target < limiter_gain_) {
            limiter_gain_ = target;
        } else {
            limiter_gain_ += (1.0f - limiter_gain_) * (1.0f - limiter_release_coeff_);
        }
        limiter_gain_ = clamp_finite(limiter_gain_, 0.0f, 1.0f);

        left *= limiter_gain_;
        right *= limiter_gain_;
        interleaved[index] = std::clamp(left, -ceiling, ceiling);
        interleaved[index + 1] = std::clamp(right, -ceiling, ceiling);
    }
}

void AudioDspNode::process_reverb(f32* interleaved, u32 frames) noexcept {
    const f32 room_size = clamp_finite(params_.room_size, 0.0f, 1.0f);
    const f32 damping = clamp_finite(params_.damping, 0.0f, 1.0f);
    const f32 width = clamp_finite(params_.width, 0.0f, 1.0f);
    const f32 wet = clamp_finite(params_.wet, 0.0f, 2.0f);
    const f32 dry = clamp_finite(params_.dry, 0.0f, 2.0f);
    const f32 feedback = 0.7f + room_size * 0.28f;
    const f32 damp1 = damping * 0.4f;
    const f32 damp2 = 1.0f - damp1;
    const f32 wet1 = wet * (width * 0.5f + 0.5f);
    const f32 wet2 = wet * ((1.0f - width) * 0.5f);

    for (u32 frame = 0; frame < frames; ++frame) {
        const usize index = static_cast<usize>(frame) * 2u;
        const f32 input_left = sanitize(interleaved[index]);
        const f32 input_right = sanitize(interleaved[index + 1]);
        const f32 mono_input = (input_left + input_right) * kReverbInputGain;

        f32 reverb_out[2] = {0.0f, 0.0f};
        for (u32 channel = 0; channel < 2; ++channel) {
            f32 sum = 0.0f;
            for (u32 comb = 0; comb < kAudioDspReverbCombs; ++comb) {
                const u32 slot = comb * 2 + channel;
                std::vector<f32>& buffer = reverb_.comb[slot];
                if (buffer.empty()) {
                    continue;
                }
                u32& position = reverb_.comb_pos[slot];
                const f32 delayed = buffer[position];
                f32& store = reverb_.comb_store[slot];
                store = sanitize(delayed * damp2 + store * damp1);
                buffer[position] = sanitize(mono_input + store * feedback);
                if (++position >= static_cast<u32>(buffer.size())) {
                    position = 0;
                }
                sum += delayed;
            }

            for (u32 pass = 0; pass < kAudioDspReverbAllpasses; ++pass) {
                const u32 slot = pass * 2 + channel;
                std::vector<f32>& buffer = reverb_.allpass[slot];
                if (buffer.empty()) {
                    continue;
                }
                u32& position = reverb_.allpass_pos[slot];
                const f32 delayed = buffer[position];
                const f32 output = -sum + delayed;
                buffer[position] = sanitize(sum + delayed * kReverbAllpassFeedback);
                if (++position >= static_cast<u32>(buffer.size())) {
                    position = 0;
                }
                sum = output;
            }
            reverb_out[channel] = sanitize(sum);
        }

        interleaved[index] = sanitize(dry * input_left + wet1 * reverb_out[0] + wet2 * reverb_out[1]);
        interleaved[index + 1] =
            sanitize(dry * input_right + wet1 * reverb_out[1] + wet2 * reverb_out[0]);
    }
}

void AudioDspNode::process_delay(f32* interleaved, u32 frames) noexcept {
    if (delay_buffer_.empty()) {
        return;
    }
    const u32 total_frames = static_cast<u32>(delay_buffer_.size() / 2u);
    const f32 delay_ms = clamp_finite(params_.delay_ms, 1.0f, kAudioDspMaxDelaySeconds * 1000.0f);
    u32 requested = static_cast<u32>(delay_ms * 0.001f * static_cast<f32>(sample_rate_));
    requested = std::clamp(requested, 1u, total_frames > 1u ? total_frames - 1u : 1u);
    const f32 wet = clamp_finite(params_.wet, 0.0f, 2.0f);
    const f32 dry = clamp_finite(params_.dry, 0.0f, 2.0f);
    const f32 feedback = clamp_finite(params_.feedback, 0.0f, 0.95f);

    for (u32 frame = 0; frame < frames; ++frame) {
        const usize index = static_cast<usize>(frame) * 2u;
        const f32 input_left = sanitize(interleaved[index]);
        const f32 input_right = sanitize(interleaved[index + 1]);

        const u32 write = delay_pos_;
        const u32 read = (delay_pos_ + total_frames - requested) % total_frames;
        const usize write_index = static_cast<usize>(write) * 2u;
        const usize read_index = static_cast<usize>(read) * 2u;
        const f32 delayed_left = delay_buffer_[read_index];
        const f32 delayed_right = delay_buffer_[read_index + 1];

        delay_buffer_[write_index] = sanitize(input_left + delayed_left * feedback);
        delay_buffer_[write_index + 1] = sanitize(input_right + delayed_right * feedback);

        interleaved[index] = sanitize(dry * input_left + wet * delayed_left);
        interleaved[index + 1] = sanitize(dry * input_right + wet * delayed_right);

        delay_pos_ = (delay_pos_ + 1u) % total_frames;
    }
}

void AudioDspNode::process_convolution(f32* interleaved, u32 frames) noexcept {
    if (!convolution_.ready() || pre_delay_buffer_.empty()) {
        return;
    }
    const f32 wet_target = clamp_finite(params_.wet, 0.0f, 2.0f);
    const f32 dry_target = clamp_finite(params_.dry, 0.0f, 2.0f);
    const f32 gain_target = db_to_linear(clamp_finite(params_.gain_db, -96.0f, 24.0f));
    const f32 pre_delay_samples =
        clamp_finite(params_.pre_delay_ms, 0.0f, kAudioDspMaxPreDelaySeconds * 1000.0f) *
        0.001f * static_cast<f32>(sample_rate_);
    // Pre-delay is quantized to whole frames. The glide still interpolates
    // between old and new targets when the parameter changes.
    const f32 pre_delay_target = std::floor(pre_delay_samples + 0.5f);

    f32 wet = conv_wet_;
    f32 dry = conv_dry_;
    f32 gain = conv_gain_;
    f32 pre_delay_frames = conv_pre_delay_frames_;

    constexpr u32 kChunkFrames = 512;
    std::array<std::array<f32, kChunkFrames>, kAudioChannels> input_chunk{};
    std::array<f32, kChunkFrames> output_chunk{};
    std::array<f32, kChunkFrames> wet_chunk{};
    std::array<f32, kChunkFrames> dry_chunk{};
    std::array<f32, kChunkFrames> gain_chunk{};

    for (u32 offset = 0; offset < frames;) {
        const u32 count = std::min(kChunkFrames, frames - offset);
        for (u32 frame = 0; frame < count; ++frame) {
            const usize index = static_cast<usize>(offset + frame) * kAudioChannels;
            wet += (wet_target - wet) * conv_control_coeff_;
            dry += (dry_target - dry) * conv_control_coeff_;
            gain += (gain_target - gain) * conv_control_coeff_;
            wet_chunk[frame] = wet;
            dry_chunk[frame] = dry;
            gain_chunk[frame] = gain;
            pre_delay_frames += (pre_delay_target - pre_delay_frames) * conv_pre_delay_coeff_;
            if (!(pre_delay_frames >= 0.0f)) {
                pre_delay_frames = 0.0f;
            }
            const f32 maximum_delay = static_cast<f32>(pre_delay_frames_ - 2u);
            pre_delay_frames = std::min(pre_delay_frames, maximum_delay);

            const f32 left = sanitize(interleaved[index]);
            const f32 right = sanitize(interleaved[index + 1]);
            const usize write_index = static_cast<usize>(pre_delay_pos_) * 2u;
            pre_delay_buffer_[write_index] = left;
            pre_delay_buffer_[write_index + 1] = right;

            const f64 read_position =
                static_cast<f64>(pre_delay_pos_) - static_cast<f64>(pre_delay_frames);
            f64 wrapped = std::fmod(read_position, static_cast<f64>(pre_delay_frames_));
            if (wrapped < 0.0) {
                wrapped += static_cast<f64>(pre_delay_frames_);
            }
            if (!(wrapped >= 0.0) || wrapped >= static_cast<f64>(pre_delay_frames_)) {
                wrapped = 0.0;
            }
            const u32 read0 = static_cast<u32>(wrapped);
            const u32 read1 = (read0 + 1u) % pre_delay_frames_;
            const f32 fraction = static_cast<f32>(wrapped - static_cast<f64>(read0));
            const usize read_index0 = static_cast<usize>(read0) * 2u;
            const usize read_index1 = static_cast<usize>(read1) * 2u;
            input_chunk[0][frame] = sanitize(
                pre_delay_buffer_[read_index0] * (1.0f - fraction) +
                pre_delay_buffer_[read_index1] * fraction);
            input_chunk[1][frame] = sanitize(
                pre_delay_buffer_[read_index0 + 1u] * (1.0f - fraction) +
                pre_delay_buffer_[read_index1 + 1u] * fraction);
            pre_delay_pos_ = (pre_delay_pos_ + 1u) % pre_delay_frames_;
        }

        for (u32 channel = 0; channel < kAudioChannels; ++channel) {
            convolution_.process(input_chunk[channel].data(), output_chunk.data(), count, channel);
            for (u32 frame = 0; frame < count; ++frame) {
                const usize index = static_cast<usize>(offset + frame) * kAudioChannels + channel;
                const f32 input = sanitize(interleaved[index]);
                interleaved[index] = sanitize(dry_chunk[frame] * input +
                                             wet_chunk[frame] * gain_chunk[frame] *
                                                 output_chunk[frame]);
            }
        }
        offset += count;
    }

    conv_wet_ = wet;
    conv_dry_ = dry;
    conv_gain_ = gain;
    conv_pre_delay_frames_ = pre_delay_frames;
}

} // namespace whale

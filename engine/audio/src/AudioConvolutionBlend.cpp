#include "whale/audio/AudioConvolutionBlend.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

constexpr f32 kHalfPi = 1.5707963267948966f;

// Same guard the single-response engine applies per sample: non-finite input is
// silent input, never a NaN tail.
[[nodiscard]] f32 sanitize(f32 value) noexcept {
    return std::isfinite(value) ? value : 0.0f;
}

} // namespace

AudioConvolutionBlend::AudioConvolutionBlend() : settings_{} {}
AudioConvolutionBlend::~AudioConvolutionBlend() = default;

bool AudioConvolutionBlend::prepare(u32 sample_rate) {
    return prepare(sample_rate, Settings{});
}

bool AudioConvolutionBlend::prepare(u32 sample_rate, const Settings& settings) {
    if (sample_rate < 8000u) {
        return false;
    }
    settings_ = settings;
    if (!(settings_.crossfade_seconds > 0.0f) || !std::isfinite(settings_.crossfade_seconds)) {
        settings_.crossfade_seconds = 0.08f;
    }
    settings_.crossfade_seconds = std::min(settings_.crossfade_seconds, 1.0f);
    settings_.max_block_frames = std::clamp(settings_.max_block_frames, 16u, 8192u);
    if (!(settings_.energy_target > 0.0f) || !std::isfinite(settings_.energy_target)) {
        settings_.energy_target = 1.0f;
    }

    for (AudioConvolution& engine : engines_) {
        if (!engine.prepare(sample_rate, settings_.max_ir_frames)) {
            prepared_ = false;
            return false;
        }
    }

    for (u32 slot = 0; slot < 2u; ++slot) {
        scratch_[slot].assign(settings_.max_block_frames, 0.0f);
        aligned_[slot].assign(settings_.max_block_frames, 0.0f);
        for (u32 channel = 0; channel < kMaxChannels; ++channel) {
            delay_line_[slot][channel].assign(kMaxAlignFrames, 0.0f);
            delay_pos_[slot][channel] = 0;
            delay_primed_[slot][channel] = false;
            history_[slot][channel].assign(kMaxAlignFrames, 0.0f);
            history_pos_[slot][channel] = 0;
            history_count_[slot][channel] = 0;
        }
    }

    fade_active_.store(false, std::memory_order_release);
    active_slot_.store(0, std::memory_order_release);
    fade_total_.store(0, std::memory_order_relaxed);
    fade_remaining_.store(0, std::memory_order_relaxed);
    normalization_gain_.store(1.0f, std::memory_order_relaxed);
    crossfade_count_.store(0, std::memory_order_relaxed);
    fade_slot_ = 1;
    fade_started_local_ = false;
    fade_remaining_local_ = 0;
    fade_total_local_ = 0;

    prepared_ = true;
    return true;
}

bool AudioConvolutionBlend::publish_impulse_response(const f32* interleaved, u32 frames, u32 channels) {
    if (!prepared_ || interleaved == nullptr || frames == 0 || frames > settings_.max_ir_frames ||
        channels == 0 || channels > kMaxChannels) {
        return false;
    }
    // A fade is in flight: the engine it would write is the one currently fading
    // in, so the write would race with the audio thread.
    if (busy()) {
        return false;
    }

    const u32 slot = 1u - active_slot();
    std::vector<f32> ir(static_cast<usize>(frames) * channels);
    f32 energy = 0.0f;
    for (usize index = 0; index < ir.size(); ++index) {
        const f32 value = sanitize(interleaved[index]);
        ir[index] = value;
        energy += value * value;
    }

    f32 gain = 1.0f;
    if (settings_.normalize_energy) {
        if (!(energy > 0.0f) || !std::isfinite(energy)) {
            // A silent response has no energy to normalize and no reason to be a
            // room; report it instead of loading a division by zero.
            return false;
        }
        gain = std::sqrt(settings_.energy_target / energy);
        if (!std::isfinite(gain)) {
            return false;
        }
        for (f32& sample : ir) {
            sample *= gain;
        }
    }

    if (!engines_[slot].set_impulse_response(ir.data(), frames, channels)) {
        return false;
    }
    normalization_gain_.store(gain, std::memory_order_relaxed);
    arm_fade(slot, engines_[slot].latency_frames());
    return true;
}

bool AudioConvolutionBlend::publish_dry() {
    if (!prepared_) {
        return false;
    }
    if (busy()) {
        return false;
    }
    const u32 slot = 1u - active_slot();
    engines_[slot].clear_impulse_response();
    if (!engines_[active_slot()].ready()) {
        // Nothing is on air, so there is nothing to fade out of.
        normalization_gain_.store(1.0f, std::memory_order_relaxed);
        return true;
    }
    arm_fade(slot, kAudioConvolutionBlockFrames);
    normalization_gain_.store(1.0f, std::memory_order_relaxed);
    return true;
}

void AudioConvolutionBlend::arm_fade(u32 incoming_slot, u32 frames) noexcept {
    const u32 sample_rate = engines_[incoming_slot].sample_rate();
    const f32 seconds = settings_.crossfade_seconds;
    u32 fade = static_cast<u32>(std::lround(static_cast<f64>(sample_rate) * static_cast<f64>(seconds)));
    fade = std::max<u32>(fade, 1u);
    // The fade length is independent of the response length; `frames` is only a
    // lower bound so a one-block response still gets a full fade.
    fade = std::max(fade, std::min<u32>(frames, kMaxAlignFrames));

    fade_slot_ = incoming_slot;
    fade_total_.store(fade, std::memory_order_relaxed);
    fade_remaining_.store(fade, std::memory_order_relaxed);
    // Release: every write above and every write into the engine happens before
    // the audio thread can observe fade_active_ == true.
    fade_active_.store(true, std::memory_order_release);
}

f32 AudioConvolutionBlend::fade_progress() const noexcept {
    if (!busy()) {
        return 1.0f;
    }
    const u32 total = fade_total_.load(std::memory_order_relaxed);
    const u32 remaining = fade_remaining_.load(std::memory_order_relaxed);
    if (total == 0) {
        return 1.0f;
    }
    return std::clamp(1.0f - static_cast<f32>(remaining) / static_cast<f32>(total), 0.0f, 1.0f);
}

u32 AudioConvolutionBlend::latency_frames() const noexcept {
    if (!prepared_) {
        return 0;
    }
    // While two responses are on air the output is aligned to the slower one, so
    // that is what the caller has to compensate.
    const u32 self = engines_[active_slot()].latency_frames();
    const u32 other = engines_[1u - active_slot()].latency_frames();
    const bool both = engines_[0].ready() && engines_[1].ready();
    return both ? std::min(std::max(self, other), kMaxAlignFrames) : self;
}

u32 AudioConvolutionBlend::impulse_frames() const noexcept {
    return prepared_ ? engines_[active_slot()].impulse_frames() : 0u;
}

u32 AudioConvolutionBlend::impulse_channels() const noexcept {
    return prepared_ ? engines_[active_slot()].impulse_channels() : 0u;
}

usize AudioConvolutionBlend::allocated_bytes() const noexcept {
    usize total = engines_[0].allocated_bytes() + engines_[1].allocated_bytes();
    for (const std::vector<f32>& buffer : scratch_) {
        total += buffer.capacity() * sizeof(f32);
    }
    for (const auto& per_slot : delay_line_) {
        for (const std::vector<f32>& line : per_slot) {
            total += line.capacity() * sizeof(f32);
        }
    }
    return total;
}

void AudioConvolutionBlend::apply_delay(u32 slot, u32 channel, const f32* in, f32* out, u32 frames) noexcept {
    const u32 latency_self = engines_[slot].latency_frames();
    const u32 latency_other = engines_[1u - slot].latency_frames();
    // Only align two engines that both carry a response. A silent side has a
    // nominal latency but no signal, and delaying the live side to match it would
    // step the wet signal the moment the fade starts - the click the fade exists
    // to prevent.
    if (!engines_[slot].ready() || !engines_[1u - slot].ready() || latency_self >= latency_other) {
        std::copy_n(in, frames, out);
        return;
    }
    const u32 delay = std::min(latency_other - latency_self, kMaxAlignFrames);
    std::vector<f32>& line = delay_line_[slot][channel];
    u32& pos = delay_pos_[slot][channel];

    if (!delay_primed_[slot][channel]) {
        // The first `delay` output samples must be what this slot produced `delay`
        // frames ago, so the delayed signal starts where the engine actually was -
        // not with a block of silence. History is the engine's raw output.
        const std::vector<f32>& hist = history_[slot][channel];
        const u32 count = history_count_[slot][channel];
        const u32 from = count >= delay ? 0u : delay - count;
        for (u32 offset = 0; offset < delay; ++offset) {
            f32 value = 0.0f;
            if (offset >= from) {
                // history_offset 1 is the most recent sample, so the sample
                // `delay` frames ago (the first one this delay must emit) is
                // history_offset == delay.
                const u32 history_offset = delay - offset;
                const u32 history_index =
                    (history_pos_[slot][channel] + kMaxAlignFrames - history_offset) % kMaxAlignFrames;
                value = hist[history_index];
            }
            line[(pos + kMaxAlignFrames - delay + offset) % kMaxAlignFrames] = value;
        }
        delay_primed_[slot][channel] = true;
    }

    for (u32 index = 0; index < frames; ++index) {
        out[index] = line[(pos + kMaxAlignFrames - delay) % kMaxAlignFrames];
        line[pos] = in[index];
        pos = (pos + 1u) % kMaxAlignFrames;
    }
}

void AudioConvolutionBlend::record_history(u32 slot, u32 channel, const f32* samples,
                                           u32 frames) noexcept {
    std::vector<f32>& hist = history_[slot][channel];
    u32& pos = history_pos_[slot][channel];
    u32& count = history_count_[slot][channel];
    for (u32 index = 0; index < frames; ++index) {
        hist[pos] = samples[index];
        pos = (pos + 1u) % kMaxAlignFrames;
        if (count < kMaxAlignFrames) {
            ++count;
        }
    }
}

void AudioConvolutionBlend::clear_history(u32 slot) noexcept {
    for (u32 channel = 0; channel < kMaxChannels; ++channel) {
        history_pos_[slot][channel] = 0;
        history_count_[slot][channel] = 0;
        delay_primed_[slot][channel] = false;
    }
}

void AudioConvolutionBlend::process(const f32* input, f32* output, u32 frames, u32 channel) noexcept {
    if (output == nullptr) {
        return;
    }
    if (input == nullptr || !prepared_ || channel >= kMaxChannels || frames == 0) {
        std::fill_n(output, frames, 0.0f);
        return;
    }

    const u32 chunk_limit = settings_.max_block_frames;
    u32 offset = 0;
    while (offset < frames) {
        const u32 count = std::min(chunk_limit, frames - offset);
        const f32* in = input + offset;
        f32* out = output + offset;

        if (!fade_active_.load(std::memory_order_acquire)) {
            const u32 active = active_slot();
            std::vector<f32>& raw = scratch_[0];
            engines_[active].process(in, raw.data(), count, channel);
            record_history(active, channel, raw.data(), count);
            // Keep the alignment delay running while idle: it has to be in place
            // before a fade starts, or the wet signal steps when it does.
            apply_delay(active, channel, raw.data(), out, count);
            offset += count;
            continue;
        }

        const u32 active = active_slot();
        const u32 incoming = 1u - active;

        if (!fade_started_local_) {
            // First block of the fade: the incoming engine starts from a clean
            // history so its response begins now instead of replaying whatever
            // the previous response left in its delay line.
            engines_[incoming].reset();
            for (u32 side = 0; side < 2u; ++side) {
                for (u32 side_channel = 0; side_channel < kMaxChannels; ++side_channel) {
                    std::fill(delay_line_[side][side_channel].begin(), delay_line_[side][side_channel].end(),
                              0.0f);
                    delay_pos_[side][side_channel] = 0;
                    delay_primed_[side][side_channel] = false;
                }
            }
            clear_history(incoming);
            fade_total_local_ = fade_total_.load(std::memory_order_relaxed);
            fade_remaining_local_ = fade_total_local_;
            fade_slot_ = incoming;
            fade_started_local_ = true;
        }

        std::vector<f32>& old_buffer = scratch_[0];
        std::vector<f32>& new_buffer = scratch_[1];
        // Both engines see the same input, so the two wet signals differ only by
        // their response. The earlier one is delayed to the later one's latency so
        // a short (direct) and a long (partitioned) response do not comb.
        engines_[active].process(in, old_buffer.data(), count, channel);
        engines_[incoming].process(in, new_buffer.data(), count, channel);
        apply_delay(active, channel, old_buffer.data(), aligned_[0].data(), count);
        apply_delay(incoming, channel, new_buffer.data(), aligned_[1].data(), count);

        const f32 total = static_cast<f32>(fade_total_local_);
        f32 remaining = static_cast<f32>(fade_remaining_local_);
        for (u32 index = 0; index < count; ++index) {
            const f32 progress = total > 0.0f ? std::clamp(1.0f - remaining / total, 0.0f, 1.0f) : 1.0f;
            // Equal-power: a reverb tail from one response is uncorrelated with the
            // tail from another, so constant power avoids the dip a linear fade
            // would put in the middle of the transition.
            const f32 angle = progress * kHalfPi;
            out[index] = aligned_[0][index] * std::cos(angle) + aligned_[1][index] * std::sin(angle);
            if (remaining > 0.0f) {
                remaining -= 1.0f;
            }
        }

        record_history(active, channel, old_buffer.data(), count);
        record_history(incoming, channel, new_buffer.data(), count);

        if (fade_remaining_local_ > count) {
            fade_remaining_local_ -= count;
        } else {
            fade_remaining_local_ = 0;
        }
        fade_remaining_.store(fade_remaining_local_, std::memory_order_relaxed);

        if (fade_remaining_local_ == 0) {
            // Done: the incoming engine takes over and the old one is parked.
            const u32 previous = active;
            active_slot_.store(incoming, std::memory_order_release);
            fade_active_.store(false, std::memory_order_release);
            engines_[previous].reset();
            clear_history(previous);
            fade_started_local_ = false;
            crossfade_count_.fetch_add(1u, std::memory_order_relaxed);
        }

        offset += count;
    }
}

} // namespace whale
#include "whale/audio/LoudnessMonitor.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

// Canonical ITU-R BS.1770 K-weighting biquads at 48 kHz, re-derived here from
// the published standard (NOT from the reference code). Stage 1 is the RLB high shelf,
// stage 2 the RLB high pass.
struct CanonicalBiquad {
    f64 b0, b1, b2, a1, a2;
};

constexpr CanonicalBiquad kKWeightShelf48k{
    1.53512485958697, -2.69169618940638, 1.19839281085285,
    -1.69065929318241, 0.73248077421585,
};
constexpr CanonicalBiquad kKWeightHighPass48k{
    1.0, -2.0, 1.0,
    -1.99004745483398, 0.99007225036621,
};

// Exact bilinear frequency scaling of a digital biquad designed at fs0 to a
// new device rate fs1. No IIR redesign heuristics; preserves the canonical
// response at 48 kHz and keeps it correct when the device rate changes.
void rescale_biquad(const CanonicalBiquad& src, f64 fs0, f64 fs1, LoudnessBiquad& out) noexcept {
    const f64 k0 = 2.0 * fs0;
    const f64 k1 = 2.0 * fs1;
    const f64 an2 = 1.0 - src.a1 + src.a2;
    const f64 an1 = 2.0 * k0 * (1.0 - src.a2);
    const f64 an0 = k0 * k0 * (1.0 + src.a1 + src.a2);
    const f64 ab2 = src.b0 - src.b1 + src.b2;
    const f64 ab1 = 2.0 * k0 * (src.b0 - src.b2);
    const f64 ab0 = k0 * k0 * (src.b0 + src.b1 + src.b2);

    const f64 k1sq = k1 * k1;
    const f64 den = k1sq * an2 + k1 * an1 + an0;
    const f64 d = den == 0.0 ? 1.0 : den;
    out.b0 = static_cast<f32>((k1sq * ab2 + k1 * ab1 + ab0) / d);
    out.b1 = static_cast<f32>((-2.0 * k1sq * ab2 + 2.0 * ab0) / d);
    out.b2 = static_cast<f32>((k1sq * ab2 - k1 * ab1 + ab0) / d);
    out.a1 = static_cast<f32>((-2.0 * k1sq * an2 + 2.0 * an0) / d);
    out.a2 = static_cast<f32>((k1sq * an2 - k1 * an1 + an0) / d);
    out.reset();
}

[[nodiscard]] f32 loudness_lufs_to_power(f32 lufs) noexcept {
    return std::pow(10.0f, (lufs + 0.691f) * 0.1f);
}

[[nodiscard]] f32 loudness_power_to_lufs(f32 power) noexcept {
    return power > 0.0f ? -0.691f + 10.0f * std::log10(power) : -120.0f;
}

[[nodiscard]] f32 mean_power(const f32* values, u32 count) noexcept {
    f64 sum = 0.0;
    for (u32 i = 0; i < count; ++i) {
        sum += static_cast<f64>(loudness_lufs_to_power(values[i]));
    }
    return count == 0 ? 0.0f : static_cast<f32>(sum / static_cast<f64>(count));
}

struct GatedResult {
    f32 integrated_lufs = -120.0f;
    f32 loudness_range_lu = 0.0f;
    bool integrated_valid = false;
    bool lra_valid = false;
};

// -10 LU relative gate for integrated loudness, then a 0.1 LU histogram above
// a -20 LU relative gate for LRA (95th - 10th percentile), per BS.1770-style
// gating. Simplified: single-pass stored blocks, no absolute-loudness Annex 2
// refinements.
[[nodiscard]] GatedResult gated_loudness(const f32* blocks, u32 count) noexcept {
    GatedResult result;
    if (count == 0) {
        return result;
    }
    f64 total = 0.0;
    for (u32 i = 0; i < count; ++i) {
        total += static_cast<f64>(loudness_lufs_to_power(blocks[i]));
    }
    const f32 total_lufs = loudness_power_to_lufs(static_cast<f32>(total / count));

    u32 gated_count = 0;
    f64 gated_power = 0.0;
    for (u32 i = 0; i < count; ++i) {
        const f32 lufs = blocks[i];
        if (lufs <= -70.0f || lufs <= total_lufs - 10.0f) {
            continue;
        }
        ++gated_count;
        gated_power += static_cast<f64>(loudness_lufs_to_power(lufs));
    }
    if (gated_count == 0) {
        return result;
    }
    result.integrated_lufs = loudness_power_to_lufs(static_cast<f32>(gated_power / gated_count));
    result.integrated_valid = true;

 // LRA uses a -20 LU relative gate over the *gated integrated* value.
    std::array<u32, kLoudnessHistogramBins> histogram{};
    for (u32 i = 0; i < count; ++i) {
        const f32 lufs = blocks[i];
        if (lufs <= -70.0f || lufs <= result.integrated_lufs - 20.0f) {
            continue;
        }
        const f32 scaled = (lufs + 70.0f) * 10.0f;
        const u32 bin = static_cast<u32>(std::clamp(scaled, 0.0f,
                                                    static_cast<f32>(kLoudnessHistogramBins - 1)));
        ++histogram[bin];
    }

    u32 lra_total = 0;
    for (u32 bin : histogram) {
        lra_total += bin;
    }
    if (lra_total < 20) {
        return result;
    }
    const u32 low_target = std::max<u32>(1u, (lra_total + 9u) / 10u);  // 10th pct
    const u32 high_target = std::max<u32>(1u, (lra_total * 95u + 99u) / 100u); // 95th pct
    auto percentile = [&histogram](u32 target) -> f32 {
        u32 seen = 0;
        for (u32 bin = 0; bin < kLoudnessHistogramBins; ++bin) {
            seen += histogram[bin];
            if (seen >= target) {
                return static_cast<f32>(bin) * 0.1f - 70.0f + 0.05f;
            }
        }
        return -70.0f;
    };
    result.loudness_range_lu = std::max(0.0f, percentile(high_target) - percentile(low_target));
    result.lra_valid = true;
    return result;
}

} // namespace

// ---------------------------------------------------------------------------
// LoudnessBlockMeter (render thread)
// ---------------------------------------------------------------------------

void LoudnessBlockMeter::configure(const LoudnessConfig& config, u32 sample_rate,
                                   u64 instance_id) noexcept {
    config_ = config;
    config_.channels = std::clamp(config_.channels, 1u, kLoudnessMaxChannels);
    sample_rate_ = sample_rate == 0 ? kAudioSampleRate : sample_rate;
    block_frames_ = std::max<u32>(16u, sample_rate_ / 10u); // 100 ms
    channels_ = config_.channels;
    instance_id_ = instance_id;
    sequence_ = 0;
    reset_block_accumulators();
    for (u32 ch = 0; ch < channels_; ++ch) {
        rescale_biquad(kKWeightShelf48k, kAudioSampleRate, sample_rate_, shelf_[ch]);
        rescale_biquad(kKWeightHighPass48k, kAudioSampleRate, sample_rate_, highpass_[ch]);
        tp_history_[ch] = {0.0f, 0.0f};
    }
    enabled_ = true;
}

void LoudnessBlockMeter::reset(u32 sample_rate, u64 instance_id) noexcept {
    if (!enabled_) {
        return;
    }
    const u32 rate = sample_rate == 0 ? kAudioSampleRate : sample_rate;
    if (rate != sample_rate_) {
        sample_rate_ = rate;
        block_frames_ = std::max<u32>(16u, rate / 10u);
        for (u32 ch = 0; ch < channels_; ++ch) {
            rescale_biquad(kKWeightShelf48k, kAudioSampleRate, rate, shelf_[ch]);
            rescale_biquad(kKWeightHighPass48k, kAudioSampleRate, rate, highpass_[ch]);
        }
    }
    instance_id_ = instance_id;
    reset_block_accumulators();
}

void LoudnessBlockMeter::disable() noexcept {
    enabled_ = false;
 // Invalidate anything still queued without touching the consumer-owned
 // ring indices (the game thread may be draining right now).
    ++instance_id_;
}

void LoudnessBlockMeter::reset_block_accumulators() noexcept {
    weighted_sq_.fill(0.0f);
    block_sample_peak_ = 0.0f;
    block_true_peak_ = 0.0f;
    frames_in_block_ = 0;
}

void LoudnessBlockMeter::finalize_block(bool block_clipped, bool block_non_finite,
                                        bool any_non_silent) noexcept {
    f64 block_power = 0.0;
    for (u32 ch = 0; ch < channels_; ++ch) {
        const f32 weight = kLoudnessChannelWeights[ch];
        const f32 mean_sq = block_frames_ == 0 ? 0.0f : weighted_sq_[ch] / static_cast<f32>(block_frames_);
        block_power += static_cast<f64>(weight * weight * mean_sq);
    }
    const f32 lufs = block_power > 0.0 ? loudness_power_to_lufs(static_cast<f32>(block_power)) : -120.0f;

    LoudnessBlockEvent event;
    event.instance_id = instance_id_;
    event.sequence = sequence_++;
    event.block_lufs = lufs;
    event.true_peak = config_.true_peak_enabled ? block_true_peak_ : block_sample_peak_;
    event.sample_peak = block_sample_peak_;
    event.clipped = block_clipped;
    event.non_finite = block_non_finite;
    event.audible = any_non_silent && !block_clipped && !block_non_finite;
    (void)blocks_.push(event); // drop silently if the game thread is behind

    reset_block_accumulators();
}

void LoudnessBlockMeter::tap(const f32* raw, const f32* output, u32 frames) noexcept {
    if (!enabled_ || raw == nullptr || output == nullptr || frames == 0) {
        return;
    }
    const u32 channels = channels_;
    const f32 silence = config_.silence_threshold;
    const bool do_true_peak = config_.true_peak_enabled;
    bool block_clipped = false;
    bool block_non_finite = false;
    bool any_non_silent = false;

    for (u32 frame = 0; frame < frames; ++frame) {
        const usize base = static_cast<usize>(frame) * channels;
        for (u32 ch = 0; ch < channels; ++ch) {
            const f32 raw_sample = raw[base + ch];
            if (!std::isfinite(raw_sample)) {
                block_non_finite = true;
            } else if (std::fabs(raw_sample) > 1.0f) {
                block_clipped = true;
            }

            f32 sample = output[base + ch];
            if (!std::isfinite(sample)) {
                sample = 0.0f;
            }
            if (std::fabs(sample) > silence) {
                any_non_silent = true;
            }
            const f32 weighted = highpass_[ch].process(shelf_[ch].process(sample));
            weighted_sq_[ch] += weighted * weighted;

            const f32 sample_abs = std::fabs(sample);
            block_sample_peak_ = std::max(block_sample_peak_, sample_abs);
            if (do_true_peak) {
                const f32 x1 = tp_history_[ch][1]; // n-1
                const f32 x0 = tp_history_[ch][0]; // n-2
                const f32 m0 = (x1 - x0) * 0.5f;
                const f32 m1 = (sample - x1) * 0.5f;
                for (u32 phase = 1; phase <= kLoudnessOversample; ++phase) {
                    const f32 t = static_cast<f32>(phase) / static_cast<f32>(kLoudnessOversample);
                    const f32 t2 = t * t;
                    const f32 t3 = t2 * t;
                    const f32 value = (2.0f * t3 - 3.0f * t2 + 1.0f) * x1 +
                                      (t3 - 2.0f * t2 + t) * m0 +
                                      (-2.0f * t3 + 3.0f * t2) * sample + (t3 - t2) * m1;
                    block_true_peak_ = std::max(block_true_peak_, std::fabs(value));
                }
                tp_history_[ch][0] = x1;
                tp_history_[ch][1] = sample;
            }
        }
        ++frames_in_block_;
        if (frames_in_block_ >= block_frames_) {
            finalize_block(block_clipped, block_non_finite, any_non_silent);
            block_clipped = false;
            block_non_finite = false;
            any_non_silent = false;
        }
    }
}

// ---------------------------------------------------------------------------
// LoudnessAccumulator (game thread)
// ---------------------------------------------------------------------------

void LoudnessAccumulator::configure(const LoudnessConfig& config) noexcept {
    config_ = config;
    reset();
}

void LoudnessAccumulator::reset() noexcept {
    stats_ = LoudnessStats{};
    momentary_.fill(0.0f);
    short_term_.fill(0.0f);
    integrated_.fill(0.0f);
    momentary_count_ = 0;
    short_term_count_ = 0;
    integrated_count_ = 0;
    audible_run_ = 0;
    debounce_ = 0;
    true_peak_linear_ = 0.0f;
    sample_peak_linear_ = 0.0f;
}

f32 LoudnessAccumulator::momentary_lufs() const noexcept {
    if (momentary_count_ == 0) {
        return -120.0f;
    }
    f64 sum = 0.0;
    for (u32 i = 0; i < momentary_count_; ++i) {
        sum += static_cast<f64>(momentary_[i]);
    }
    return loudness_power_to_lufs(static_cast<f32>(sum / momentary_count_));
}

f32 LoudnessAccumulator::short_term_lufs() const noexcept {
    if (short_term_count_ == 0) {
        return -120.0f;
    }
    f64 sum = 0.0;
    for (u32 i = 0; i < short_term_count_; ++i) {
        sum += static_cast<f64>(short_term_[i]);
    }
    return loudness_power_to_lufs(static_cast<f32>(sum / short_term_count_));
}

void LoudnessAccumulator::push(const LoudnessBlockEvent& event) noexcept {
    if (event.instance_id != stats_.last_instance_id) {
        reset();
        stats_.last_instance_id = event.instance_id;
    }
    if (event.clipped) {
        stats_.saw_clipped = true;
    }
    if (event.non_finite) {
        stats_.saw_non_finite = true;
    }
    if (!event.audible) {
 // Silent / muted / no-audio / clipped / non-finite time is EXCLUDED:
 // it does not advance loudness accumulators, does not break jump
 // continuity, and cannot itself produce a (negative) jump.
        ++stats_.excluded_blocks;
        return;
    }
    ++stats_.blocks;
    true_peak_linear_ = std::max(true_peak_linear_, event.true_peak);
    sample_peak_linear_ = std::max(sample_peak_linear_, event.sample_peak);

    const f32 power = loudness_lufs_to_power(event.block_lufs);
    const u32 hist_total = kLoudnessMomentaryBlocks + kLoudnessHistoryBlocks; // 30

 // Preceding 2.6 s reference = the 26 audible blocks before the current
 // 4-block momentary window. Computed before the new block is appended.
    bool have_reference = false;
    f32 reference_lufs = -120.0f;
    if (audible_run_ >= kLoudnessAudibleRunBlocks && debounce_ == 0 &&
        integrated_count_ >= hist_total) {
        const f32* ref = integrated_.data() + (integrated_count_ - hist_total);
        reference_lufs = loudness_power_to_lufs(mean_power(ref, kLoudnessHistoryBlocks));
        have_reference = true;
    }

    momentary_[momentary_write_] = power;
    momentary_write_ = (momentary_write_ + 1u) % kLoudnessMomentaryBlocks;
    if (momentary_count_ < kLoudnessMomentaryBlocks) {
        ++momentary_count_;
    }
    short_term_[short_term_write_] = power;
    short_term_write_ = (short_term_write_ + 1u) % kLoudnessShortTermBlocks;
    if (short_term_count_ < kLoudnessShortTermBlocks) {
        ++short_term_count_;
    }
    if (integrated_count_ < kLoudnessMaxStoredBlocks) {
        integrated_[integrated_count_++] = event.block_lufs;
    } else {
        std::copy(integrated_.begin() + 1, integrated_.end(), integrated_.begin());
        integrated_[kLoudnessMaxStoredBlocks - 1] = event.block_lufs;
    }

    if (have_reference && debounce_ == 0) {
        const f32 current = momentary_lufs();
        if (current - reference_lufs >= config_.jump_threshold_lu) {
            ++stats_.jumps;
            debounce_ = kLoudnessDebounceBlocks + 1;
        }
    }
    if (debounce_ > 0) {
        --debounce_;
    }
    if (audible_run_ < kLoudnessAudibleRunBlocks) {
        ++audible_run_;
    }
}

LoudnessStats LoudnessAccumulator::stats() const noexcept {
    LoudnessStats result = stats_;
    result.momentary_valid = momentary_count_ == kLoudnessMomentaryBlocks;
    result.short_term_valid = short_term_count_ == kLoudnessShortTermBlocks;
    result.momentary_lufs = momentary_lufs();
    result.short_term_lufs = short_term_lufs();
    result.true_peak_dbfs = linear_to_db(true_peak_linear_);
    result.sample_peak_dbfs = linear_to_db(sample_peak_linear_);

    const GatedResult gated = gated_loudness(integrated_.data(), integrated_count_);
    result.integrated_lufs = gated.integrated_lufs;
    result.integrated_valid = gated.integrated_valid;
    result.loudness_range_lu = gated.loudness_range_lu;
    result.lra_valid = gated.lra_valid;
    return result;
}

} // namespace whale

#include "whale/audio/AudioConvolution.h"

#include "whale/audio/AudioClip.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kTwoPi = 2.0f * kPi;

[[nodiscard]] f32 sanitize(f32 sample) noexcept {
    if (!std::isfinite(sample)) {
        return 0.0f;
    }
    return std::fabs(sample) < 1.0e-20f ? 0.0f : sample;
}

} // namespace

bool AudioConvolution::prepare(u32 sample_rate, u32 max_ir_frames) {
    sample_rate_ = sample_rate < 8000u ? 8000u : sample_rate;
    max_ir_frames_ = std::clamp(max_ir_frames, kBlock, kAudioConvolutionMaxIrFrames);
    build_tables();
    prepared_ = true;
    if (!ir_.empty() && ir_frames_ > 0 && ir_channels_ > 0) {
        rebuild_impulse();
    } else {
        ready_ = false;
    }
    reset();
    return prepared_;
}

bool AudioConvolution::set_impulse_response(const f32* interleaved, u32 frames, u32 channels) {
    if (!prepared_ || interleaved == nullptr || frames == 0 || frames > max_ir_frames_ || channels == 0 ||
        channels > kAudioConvolutionMaxChannels) {
        clear_impulse_response();
        return false;
    }

    ir_frames_ = frames;
    ir_channels_ = channels;
    ir_.resize(static_cast<usize>(frames) * channels);
    for (usize index = 0; index < ir_.size(); ++index) {
        ir_[index] = sanitize(interleaved[index]);
    }
    rebuild_impulse();
    return ready_;
}

bool AudioConvolution::set_impulse_response_file(const std::string& path) {
    if (!prepared_) {
        clear_impulse_response();
        return false;
    }
    auto clip_result = AudioClip::load_resident(path);
    if (!clip_result.has_value() || !clip_result.value()->valid()) {
        clear_impulse_response();
        return false;
    }
    const AudioClip& clip = *clip_result.value();
    const u32 channels = clip.channels();
    if (channels == 0u || channels > kAudioConvolutionMaxChannels || clip.frames() == 0u) {
        clear_impulse_response();
        return false;
    }

    const u64 capped_frames = std::min<u64>(clip.frames(), max_ir_frames_);
    if (clip.sample_rate() == sample_rate_) {
        return set_impulse_response(clip.pcm().data(), static_cast<u32>(capped_frames), channels);
    }

    // Linear resample into an interleaved buffer. The ratio is frames_out/frames_in,
    // so a 44.1 kHz file at a 48 kHz engine rate yields the same duration.
    const f64 ratio = static_cast<f64>(sample_rate_) / static_cast<f64>(clip.sample_rate());
    const u64 source_frames =
        std::min<u64>(clip.frames(), static_cast<u64>(static_cast<f64>(capped_frames) / ratio) + 2u);
    std::vector<f32> resampled(static_cast<usize>(capped_frames) * channels);
    for (u64 frame = 0; frame < capped_frames; ++frame) {
        const f64 source = static_cast<f64>(frame) / ratio;
        const u64 index = std::min<u64>(static_cast<u64>(source), source_frames - 1u);
        const u64 next = std::min<u64>(index + 1u, source_frames - 1u);
        const f32 weight = static_cast<f32>(source - static_cast<f64>(index));
        for (u32 channel = 0; channel < channels; ++channel) {
            const usize a = static_cast<usize>(index * channels + channel);
            const usize b = static_cast<usize>(next * channels + channel);
            resampled[static_cast<usize>(frame * channels + channel)] =
                clip.pcm()[a] * (1.0f - weight) + clip.pcm()[b] * weight;
        }
    }
    return set_impulse_response(resampled.data(), static_cast<u32>(capped_frames), channels);
}

void AudioConvolution::clear_impulse_response() noexcept {
    ir_.clear();
    ir_frames_ = 0;
    ir_channels_ = 0;
    partitions_ = 0;
    direct_ = false;
    latency_frames_ = kBlock;
    ready_ = false;
    h_re_.clear();
    h_im_.clear();
    fdl_re_.clear();
    fdl_im_.clear();
    for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
        previous_block_[channel].clear();
        pending_[channel].clear();
        output_queue_[channel].clear();
        direct_history_[channel].clear();
        fdl_pos_[channel] = 0;
        pending_count_[channel] = 0;
        output_pos_[channel] = 0;
        output_count_[channel] = 0;
        direct_pos_[channel] = 0;
    }
}

usize AudioConvolution::allocated_bytes() const noexcept {
    usize total = ir_.capacity() * sizeof(f32);
    total += h_re_.capacity() * sizeof(f32);
    total += h_im_.capacity() * sizeof(f32);
    total += fdl_re_.capacity() * sizeof(f32);
    total += fdl_im_.capacity() * sizeof(f32);
    total += fft_re_.capacity() * sizeof(f32);
    total += fft_im_.capacity() * sizeof(f32);
    total += acc_re_.capacity() * sizeof(f32);
    total += acc_im_.capacity() * sizeof(f32);
    total += bit_reverse_.capacity() * sizeof(u32);
    total += twiddle_cos_.capacity() * sizeof(f32);
    total += twiddle_sin_.capacity() * sizeof(f32);
    for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
        total += previous_block_[channel].capacity() * sizeof(f32);
        total += pending_[channel].capacity() * sizeof(f32);
        total += output_queue_[channel].capacity() * sizeof(f32);
        total += direct_history_[channel].capacity() * sizeof(f32);
    }
    return total;
}

void AudioConvolution::release_impulse_response_memory() noexcept {
    clear_impulse_response();
    ir_.shrink_to_fit();
    h_re_.shrink_to_fit();
    h_im_.shrink_to_fit();
    fdl_re_.shrink_to_fit();
    fdl_im_.shrink_to_fit();
    for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
        previous_block_[channel].shrink_to_fit();
        pending_[channel].shrink_to_fit();
        output_queue_[channel].shrink_to_fit();
        direct_history_[channel].shrink_to_fit();
    }
}

void AudioConvolution::reset() noexcept {
    if (partitions_ > 0) {
        for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
            const usize offset = static_cast<usize>(channel) * partitions_ * kBinCount;
            std::fill_n(fdl_re_.begin() + static_cast<isize>(offset), partitions_ * kBinCount, 0.0f);
            std::fill_n(fdl_im_.begin() + static_cast<isize>(offset), partitions_ * kBinCount, 0.0f);
        }
    }
    for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
        std::fill(previous_block_[channel].begin(), previous_block_[channel].end(), 0.0f);
        std::fill(pending_[channel].begin(), pending_[channel].end(), 0.0f);
        std::fill(output_queue_[channel].begin(), output_queue_[channel].end(), 0.0f);
        std::fill(direct_history_[channel].begin(), direct_history_[channel].end(), 0.0f);
        fdl_pos_[channel] = 0;
        pending_count_[channel] = 0;
        output_pos_[channel] = 0;
        output_count_[channel] = 0;
        direct_pos_[channel] = 0;
    }
}

void AudioConvolution::process(const f32* input, f32* output, u32 frames, u32 channel) noexcept {
    if (output == nullptr) {
        return;
    }
    if (input == nullptr || !ready_ || channel >= kAudioConvolutionMaxChannels || frames == 0) {
        std::fill_n(output, frames, 0.0f);
        return;
    }

    if (direct_) {
        process_direct(input, output, frames, channel);
        return;
    }

    SampleVector& pending = pending_[channel];
    SampleVector& queue = output_queue_[channel];
    u32& pending_count = pending_count_[channel];
    u32& output_pos = output_pos_[channel];
    u32& output_count = output_count_[channel];

    for (u32 frame = 0; frame < frames; ++frame) {
        f32 value = 0.0f;
        if (output_count > 0) {
            value = queue[output_pos];
            ++output_pos;
            if (output_pos >= kBlock) {
                output_pos = 0;
                output_count = 0;
            } else {
                --output_count;
            }
        }
        // Read the input before writing the output so an in-place caller (input == output) is
        // safe on the partitioned path too; the direct path already reads first.
        const f32 in = sanitize(input[frame]);
        output[frame] = sanitize(value);

        pending[pending_count++] = in;
        if (pending_count >= kBlock) {
            process_block(channel);
            pending_count = 0;
            output_pos = 0;
            output_count = kBlock;
        }
    }
}

void AudioConvolution::build_tables() noexcept {
    bit_reverse_.resize(kFftSize);
    u32 reversed = 0;
    for (u32 index = 0; index < kFftSize; ++index) {
        bit_reverse_[index] = reversed;
        u32 bit = kFftSize >> 1u;
        while ((reversed & bit) != 0u && bit > 0u) {
            reversed ^= bit;
            bit >>= 1u;
        }
        reversed ^= bit;
    }

    twiddle_cos_.resize(kFftSize / 2u);
    twiddle_sin_.resize(kFftSize / 2u);
    for (u32 index = 0; index < kFftSize / 2u; ++index) {
        const f32 angle = kTwoPi * static_cast<f32>(index) / static_cast<f32>(kFftSize);
        twiddle_cos_[index] = std::cos(angle);
        twiddle_sin_[index] = std::sin(angle);
    }

    fft_re_.assign(kFftSize, 0.0f);
    fft_im_.assign(kFftSize, 0.0f);
    acc_re_.assign(kFftSize, 0.0f);
    acc_im_.assign(kFftSize, 0.0f);
}

void AudioConvolution::rebuild_impulse() noexcept {
    ready_ = false;
    direct_ = ir_frames_ > 0 && ir_frames_ <= kAudioConvolutionDirectMaxFrames;
    partitions_ = direct_ ? 0u : (ir_frames_ + kBlock - 1u) / kBlock;
    latency_frames_ = direct_ ? 0u : kBlock;
    if (ir_frames_ == 0 || ir_channels_ == 0) {
        return;
    }

    if (direct_) {
        h_re_.clear();
        h_im_.clear();
        fdl_re_.clear();
        fdl_im_.clear();
        for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
            direct_history_[channel].assign(ir_frames_, 0.0f);
            previous_block_[channel].clear();
            pending_[channel].clear();
            output_queue_[channel].clear();
        }
        reset();
        ready_ = true;
        return;
    }

    for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
        direct_history_[channel].clear();
    }

    const usize impulse_size = static_cast<usize>(kAudioConvolutionMaxChannels) * partitions_ * kBinCount;
    h_re_.assign(impulse_size, 0.0f);
    h_im_.assign(impulse_size, 0.0f);
    fdl_re_.assign(impulse_size, 0.0f);
    fdl_im_.assign(impulse_size, 0.0f);

    std::vector<f32> block_re(kFftSize, 0.0f);
    std::vector<f32> block_im(kFftSize, 0.0f);

    for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
        const u32 impulse_channel = ir_channels_ == 1 ? 0u : channel;
        for (u32 partition = 0; partition < partitions_; ++partition) {
            std::fill(block_re.begin(), block_re.end(), 0.0f);
            std::fill(block_im.begin(), block_im.end(), 0.0f);
            for (u32 frame = 0; frame < kBlock; ++frame) {
                const u32 source = partition * kBlock + frame;
                if (source >= ir_frames_) {
                    break;
                }
                block_re[frame] = sanitize(ir_[static_cast<usize>(source) * ir_channels_ + impulse_channel]);
            }
            fft(block_re.data(), block_im.data(), false);
            const usize offset = (static_cast<usize>(channel) * partitions_ + partition) * kBinCount;
            for (u32 bin = 0; bin < kBinCount; ++bin) {
                h_re_[offset + bin] = sanitize(block_re[bin]);
                h_im_[offset + bin] = sanitize(block_im[bin]);
            }
        }
    }

    for (u32 channel = 0; channel < kAudioConvolutionMaxChannels; ++channel) {
        previous_block_[channel].assign(kBlock, 0.0f);
        pending_[channel].assign(kBlock, 0.0f);
        output_queue_[channel].assign(kBlock, 0.0f);
    }
    reset();
    ready_ = true;
}

void AudioConvolution::process_direct(const f32* input, f32* output, u32 frames, u32 channel) noexcept {
    SampleVector& history = direct_history_[channel];
    u32& position = direct_pos_[channel];
    const u32 impulse_channel = ir_channels_ == 1 ? 0u : channel;
    const u32 taps = ir_frames_;
    for (u32 frame = 0; frame < frames; ++frame) {
        history[position] = sanitize(input[frame]);
        f32 sum = 0.0f;
        u32 tap_position = position;
        for (u32 tap = 0; tap < taps; ++tap) {
            sum += history[tap_position] * ir_[static_cast<usize>(tap) * ir_channels_ + impulse_channel];
            tap_position = tap_position == 0 ? taps - 1u : tap_position - 1u;
        }
        output[frame] = sanitize(sum);
        position = position + 1u == taps ? 0u : position + 1u;
    }
}

void AudioConvolution::process_block(u32 channel) noexcept {
    SampleVector& previous = previous_block_[channel];
    SampleVector& pending = pending_[channel];
    for (u32 frame = 0; frame < kBlock; ++frame) {
        fft_re_[frame] = previous[frame];
        fft_re_[kBlock + frame] = pending[frame];
        fft_im_[frame] = 0.0f;
        fft_im_[kBlock + frame] = 0.0f;
    }
    fft(fft_re_.data(), fft_im_.data(), false);

    const u32 position = fdl_pos_[channel];
    const usize current_offset = (static_cast<usize>(channel) * partitions_ + position) * kBinCount;
    for (u32 bin = 0; bin < kBinCount; ++bin) {
        fdl_re_[current_offset + bin] = sanitize(fft_re_[bin]);
        fdl_im_[current_offset + bin] = sanitize(fft_im_[bin]);
    }

    std::fill(acc_re_.begin(), acc_re_.begin() + static_cast<isize>(kFftSize), 0.0f);
    std::fill(acc_im_.begin(), acc_im_.begin() + static_cast<isize>(kFftSize), 0.0f);
    for (u32 partition = 0; partition < partitions_; ++partition) {
        const u32 history = (position + partitions_ - partition) % partitions_;
        const usize h_offset = (static_cast<usize>(channel) * partitions_ + partition) * kBinCount;
        const usize f_offset = (static_cast<usize>(channel) * partitions_ + history) * kBinCount;
        for (u32 bin = 0; bin < kBinCount; ++bin) {
            const f32 xr = fdl_re_[f_offset + bin];
            const f32 xi = fdl_im_[f_offset + bin];
            const f32 hr = h_re_[h_offset + bin];
            const f32 hi = h_im_[h_offset + bin];
            acc_re_[bin] += xr * hr - xi * hi;
            acc_im_[bin] += xr * hi + xi * hr;
        }
    }

    // Reconstruct the full Hermitian spectrum before the inverse transform.
    for (u32 bin = 0; bin < kBinCount; ++bin) {
        fft_re_[bin] = sanitize(acc_re_[bin]);
        fft_im_[bin] = sanitize(acc_im_[bin]);
    }
    fft_im_[0] = 0.0f;
    fft_im_[kBlock] = 0.0f;
    for (u32 bin = 1; bin < kBlock; ++bin) {
        fft_re_[kFftSize - bin] = fft_re_[bin];
        fft_im_[kFftSize - bin] = -fft_im_[bin];
    }
    fft(fft_re_.data(), fft_im_.data(), true);

    SampleVector& queue = output_queue_[channel];
    for (u32 frame = 0; frame < kBlock; ++frame) {
        queue[frame] = sanitize(fft_re_[kBlock + frame]);
    }
    previous = pending;
    fdl_pos_[channel] = (position + 1u) % partitions_;
}

void AudioConvolution::fft(f32* re, f32* im, bool inverse) const noexcept {
    for (u32 index = 0; index < kFftSize; ++index) {
        const u32 target = bit_reverse_[index];
        if (target > index) {
            std::swap(re[index], re[target]);
            std::swap(im[index], im[target]);
        }
    }

    for (u32 length = 2; length <= kFftSize; length <<= 1u) {
        const u32 half = length >> 1u;
        const u32 table_step = kFftSize / length;
        for (u32 start = 0; start < kFftSize; start += length) {
            for (u32 offset = 0; offset < half; ++offset) {
                const u32 table_index = offset * table_step;
                const f32 wr = twiddle_cos_[table_index];
                const f32 wi = inverse ? twiddle_sin_[table_index] : -twiddle_sin_[table_index];
                const u32 even = start + offset;
                const u32 odd = even + half;
                const f32 odd_re = re[odd] * wr - im[odd] * wi;
                const f32 odd_im = re[odd] * wi + im[odd] * wr;
                re[odd] = re[even] - odd_re;
                im[odd] = im[even] - odd_im;
                re[even] += odd_re;
                im[even] += odd_im;
            }
        }
    }

    if (inverse) {
        const f32 scale = 1.0f / static_cast<f32>(kFftSize);
        for (u32 index = 0; index < kFftSize; ++index) {
            re[index] = sanitize(re[index] * scale);
            im[index] = sanitize(im[index] * scale);
        }
    }
}

} // namespace whale

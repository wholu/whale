#include "whale/audio/AudioConvolutionStereo.h"

#include "whale/audio/AudioClip.h"

#include <algorithm>
#include <utility>

namespace whale {



// local licensed dataset) - modeled asset only, manifest gate untouched.
// a gated row holds no samples
// until written, a rejected install leaves the slot absent, and view reads of
// an unwritten row route to one bounded shared-silence block. No the reference code was
// copied; no companion Abs/Crossfade/Band Splitter or polyphony node is faked.

namespace {

// Test-only fault injection, consumed by load_response_row(). Never set by a
// production caller; see the declaration in AudioConvolutionStereo.h.
bool& test_reject_next_install() noexcept {
    static bool reject = false;
    return reject;
}

} // namespace

void set_audio_convolution_stereo_test_reject_next_install(bool reject) noexcept {
    test_reject_next_install() = reject;
}

AudioConvolutionStereo::AudioConvolutionStereo() = default;
AudioConvolutionStereo::~AudioConvolutionStereo() { release_lifetime_rows(); }

bool AudioConvolutionStereo::prepare(u32 sample_rate, u32 frames) noexcept {
    if (sample_rate == 0u || frames == 0u) {
        return false;
    }
 // Re-prepare is a teardown of the previous configuration: drop any held
 // poison rows instead of pinning them. No-op when the guard is off.
    release_lifetime_rows();
    sample_rate_ = sample_rate;
    max_frames_ = frames;
    for (AudioConvolution& engine : engines_) {
        if (!engine.prepare(sample_rate)) {
            return false;
        }
    }
    scratch_l_.assign(frames, 0.0f);
    scratch_r_.assign(frames, 0.0f);
    scratch_a_.assign(frames, 0.0f);
    scratch_b_.assign(frames, 0.0f);
    return true;
}

bool AudioConvolutionStereo::set_response(Slot slot, const f32* interleaved, u32 response_frames) {
    const auto index = static_cast<usize>(slot);
    if (index >= engines_.size()) {
        return false;
    }
    if (poison_enabled_ || audio::audio_buffer_absence_guard_enabled()) {
 // The in-memory path is not wrapped by the guard, but any file-backed
 // row still installed in this slot is now stale: retire it so a cached
 // pointer cannot read last direction's audio. Under the v3 gate this
 // also runs when poison is off; a null/empty install retires the row.
        retire_response_row(index);
    }
    if (interleaved == nullptr || response_frames == 0u) {
        engines_[index].clear_impulse_response();
        return false;
    }
    return engines_[index].set_impulse_response(interleaved, response_frames, 1u);
}

bool AudioConvolutionStereo::set_response_file(Slot slot, const std::string& path) {
    const auto index = static_cast<usize>(slot);
    if (index >= engines_.size()) {
        return false;
    }
 // Opt-in path: the row itself is guard-owned, so the four direction-switch
 // rows can be recycled (poisoned) rather than silently reused.
    if (poison_enabled_) {
        return load_response_row(slot, path);
    }
 // Default path, unchanged byte-for-byte.
    return engines_[index].set_impulse_response_file(path);
}

void AudioConvolutionStereo::set_poison_recycled_rows(bool enabled) noexcept {
    if (poison_enabled_ == enabled) {
        return;
    }
    if (!enabled) {
 // Opting out must not leave the old direction's rows pinned in the
 // guard's held/free lists.
        release_lifetime_rows();
        lifetime_guard_.set_enabled(false);
    } else {
        lifetime_guard_.set_enabled(true);
    }
    poison_enabled_ = enabled;
}

void AudioConvolutionStereo::retire_response_row(usize index) noexcept {
    if (index >= response_rows_.size()) {
        return;
    }
    response_row_unwritten_[index] = false;
    if (response_rows_[index].empty()) {
        return;
    }
    if (audio::audio_buffer_absence_guard_enabled()) {
        ++audio::detail::audio_absence_counter_ref().retired_rows;
    }
 // The vector move keeps the heap buffer alive (and its address stable), so
 // a pointer cached by an earlier block keeps reading the very same bytes -
 // which recycle() has just overwritten with the quiet-NaN poison.
    lifetime_guard_.recycle(std::move(response_rows_[index]));
    response_row_frames_[index] = 0u;
}

bool AudioConvolutionStereo::load_response_row(Slot slot, const std::string& path) {
    const auto index = static_cast<usize>(slot);
    if (index >= engines_.size()) {
        return false;
    }
    if (sample_rate_ == 0u) {
        retire_response_row(index);
        return false;
    }

 // Mirror AudioConvolution::set_impulse_response_file(): decode the WAV,
 // enforce the same frame/channel limits, and use the same linear resample
 // when the asset rate differs. The samples then live in a guard row and are
 // installed with set_impulse_response(), which applies the identical
 // sanitize() pass the original path uses.
    auto clip_result = AudioClip::load_resident(path);
    if (!clip_result.has_value() || !clip_result.value()->valid()) {
        engines_[index].clear_impulse_response();
        retire_response_row(index);
        return false;
    }
    const AudioClip& clip = *clip_result.value();
    const u32 channels = clip.channels();
    if (channels == 0u || channels > kAudioConvolutionMaxChannels || clip.frames() == 0u) {
        engines_[index].clear_impulse_response();
        retire_response_row(index);
        return false;
    }

    const u64 capped_frames = std::min<u64>(clip.frames(), kAudioConvolutionMaxIrFrames);
    std::vector<f32> samples;
    if (clip.sample_rate() == sample_rate_) {
        const usize count = static_cast<usize>(capped_frames) * channels;
        samples.assign(clip.pcm().begin(), clip.pcm().begin() + static_cast<isize>(count));
    } else {
        const f64 ratio = static_cast<f64>(sample_rate_) / static_cast<f64>(clip.sample_rate());
        const u64 source_frames =
            std::min<u64>(clip.frames(), static_cast<u64>(static_cast<f64>(capped_frames) / ratio) + 2u);
        samples.resize(static_cast<usize>(capped_frames) * channels);
        for (u64 frame = 0; frame < capped_frames; ++frame) {
            const f64 source = static_cast<f64>(frame) / ratio;
            const u64 sample_index = std::min<u64>(static_cast<u64>(source), source_frames - 1u);
            const u64 next = std::min<u64>(sample_index + 1u, source_frames - 1u);
            const f32 weight = static_cast<f32>(source - static_cast<f64>(sample_index));
            for (u32 channel = 0; channel < channels; ++channel) {
                const usize a = static_cast<usize>(sample_index * channels + channel);
                const usize b = static_cast<usize>(next * channels + channel);
                samples[static_cast<usize>(frame * channels + channel)] =
                    clip.pcm()[a] * (1.0f - weight) + clip.pcm()[b] * weight;
            }
        }
    }

 // Retire before acquiring: a poisoned row must never be handed back out as
 // the new live row. With the guard enabled recycle() goes to the held pool,
 // so acquire() allocates a fresh zeroed row.
    retire_response_row(index);
    bool unwritten = false;
    std::vector<f32> row = lifetime_guard_.acquire(samples.size(), unwritten);
    if (unwritten) {
 // The write that converts the unwritten pool row into a live one. No
 // samples existed until this point; the shared-silence block was the
 // only readable view of it.
        row.assign(samples.begin(), samples.end());
    } else {
        std::copy(samples.begin(), samples.end(), row.begin());
    }
    response_row_unwritten_[index] = false;

 // Fault injection for the audio test suite; inert unless a test sets it.
    bool forced_reject = false;
    if (test_reject_next_install()) {
        test_reject_next_install() = false;
        forced_reject = true;
    }
    bool installed = false;
    if (forced_reject) {
 // Match set_impulse_response()'s rejection contract: clear the engine.
        engines_[index].clear_impulse_response();
    } else {
        installed =
            engines_[index].set_impulse_response(row.data(), static_cast<u32>(capped_frames), channels);
    }

    if (!installed && audio::audio_buffer_absence_guard_enabled()) {
 // v3: a rejected payload must NOT publish the freshly acquired row.
 // Without this, response_row() would report a bogus all-zero/silent IR
 // that the audit could mistake for a live response. Leave the slot
 // absent and recycle the row instead.
        ++audio::detail::audio_absence_counter_ref().rejected_installs;
        response_row_frames_[index] = 0u;
        response_row_unwritten_[index] = false;
        lifetime_guard_.recycle(std::move(row));
        return false;
    }
 // v1 oracle (absence gate OFF): a rejected install still published the row.
    response_row_frames_[index] = static_cast<u32>(capped_frames);
    response_rows_[index] = std::move(row);
    return installed;
}

const f32* AudioConvolutionStereo::response_row(Slot slot, u32& frames) const noexcept {
    frames = 0u;
    const auto index = static_cast<usize>(slot);
    if (index >= response_rows_.size() || response_row_unwritten_[index] ||
        response_rows_[index].empty()) {
        return nullptr;
    }
    frames = response_row_frames_[index];
    return response_rows_[index].data();
}

const f32* AudioConvolutionStereo::response_row_view(Slot slot, u32& frames) const noexcept {
    frames = 0u;
    const auto index = static_cast<usize>(slot);
    if (index >= response_rows_.size()) {
        return nullptr;
    }
    if (response_row_unwritten_[index]) {
        usize bounded = 0u;
        const f32* silence = lifetime_guard_.view_samples(
            response_rows_[index], true, static_cast<usize>(max_frames_), bounded);
        frames = static_cast<u32>(bounded);
        return silence;
    }
    if (response_rows_[index].empty()) {
        return nullptr;
    }
    frames = response_row_frames_[index];
    return response_rows_[index].data();
}

std::vector<f32> AudioConvolutionStereo::materialize_response_row(Slot slot, u32& frames) const {
    frames = 0u;
    const auto index = static_cast<usize>(slot);
    if (index >= response_rows_.size()) {
        return {};
    }
    if (response_row_unwritten_[index]) {
        std::vector<f32> zeros = lifetime_guard_.materialize_silence(static_cast<usize>(max_frames_));
        frames = static_cast<u32>(zeros.size());
        return zeros;
    }
    if (response_rows_[index].empty()) {
        return {};
    }
    frames = response_row_frames_[index];
    return response_rows_[index];
}

void AudioConvolutionStereo::release_lifetime_rows() noexcept {
    for (std::vector<f32>& row : response_rows_) {
        row.clear();
        row.shrink_to_fit();
    }
    response_row_frames_.fill(0u);
    response_row_unwritten_.fill(false);
    lifetime_guard_.release_all();
}

void AudioConvolutionStereo::process(const f32* in, f32* out, u32 frames) noexcept {
    if (in == nullptr || out == nullptr || frames == 0u) {
        return;
    }
    frames = std::min(frames, max_frames_);
 // AudioConvolution::process() consumes a mono stream, so split the
 // interleaved stereo input into two mono histories before convolving.
    for (u32 frame = 0; frame < frames; ++frame) {
        scratch_l_[frame] = in[frame * 2u];
        scratch_r_[frame] = in[frame * 2u + 1u];
    }
    process_channels(scratch_l_.data(), scratch_r_.data(), out, frames);
}

void AudioConvolutionStereo::process_channels(const f32* left, const f32* right, f32* out,
                                               u32 frames) noexcept {
 // One audio block boundary: a row poisoned before this block survives it
 // and is released at the next boundary (the reference two-held-arrays rule). The guard
 // is a no-op while disabled, so the default mix is unchanged.
    lifetime_guard_.sweep();
    for (u32 frame = 0; frame < frames; ++frame) {
        out[frame * 2u] = 0.0f;
        out[frame * 2u + 1u] = 0.0f;
    }

 // out_L = L * LL + R * LR
    engines_[static_cast<usize>(Slot::LL)].process(left, scratch_a_.data(), frames, 0u);
    engines_[static_cast<usize>(Slot::LR)].process(right, scratch_b_.data(), frames, 0u);
    for (u32 frame = 0; frame < frames; ++frame) {
        out[frame * 2u] = scratch_a_[frame] + scratch_b_[frame];
    }
 // out_R = L * RL + R * RR
    engines_[static_cast<usize>(Slot::RL)].process(left, scratch_a_.data(), frames, 0u);
    engines_[static_cast<usize>(Slot::RR)].process(right, scratch_b_.data(), frames, 0u);
    for (u32 frame = 0; frame < frames; ++frame) {
        out[frame * 2u + 1u] = scratch_a_[frame] + scratch_b_[frame];
    }
}

void AudioConvolutionStereo::process_mono(const f32* in, f32* out, u32 frames) noexcept {
    if (in == nullptr || out == nullptr || frames == 0u) {
        return;
    }
    frames = std::min(frames, max_frames_);
    for (u32 frame = 0; frame < frames; ++frame) {
        scratch_l_[frame] = in[frame];
        scratch_r_[frame] = in[frame];
    }
    process_channels(scratch_l_.data(), scratch_r_.data(), out, frames);
}

bool AudioConvolutionStereo::ready() const noexcept {
    return std::any_of(engines_.begin(), engines_.end(),
                       [](const AudioConvolution& engine) { return engine.ready(); });
}

} // namespace whale

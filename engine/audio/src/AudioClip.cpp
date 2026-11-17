#include "whale/audio/AudioClip.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <miniaudio.h>

namespace whale {

namespace {

constexpr u32 kDecodeChunkFrames = 4096;

[[nodiscard]] ma_decoder_config decoder_config() {
    // f32 at the device rate; channels=0 keeps the file's channel count so
    // mono assets remain mappable to a 3D point source.
    return ma_decoder_config_init(ma_format_f32, 0, kAudioSampleRate);
}

} // namespace

const char* audio_error_name(AudioError error) noexcept {
    switch (error) {
    case AudioError::None:
        return "none";
    case AudioError::FileNotFound:
        return "file not found";
    case AudioError::UnsupportedFormat:
        return "unsupported format";
    case AudioError::TooManyChannels:
        return "more than two channels";
    case AudioError::Empty:
        return "empty clip";
    case AudioError::DecodeFailed:
        return "decode failed";
    case AudioError::BudgetExceeded:
        return "resident budget exceeded";
    case AudioError::NoStreamSlot:
        return "no stream slot";
    }
    return "unknown";
}

void AudioClip::set_loop_frames(u32 begin, u32 end) noexcept {
    if (frames_ == 0) {
        loop_begin_frame_ = 0;
        loop_end_frame_ = 0;
        return;
    }
    const u64 frame_count = frames_;
    u64 clamped_begin = std::min<u64>(begin, frame_count - 1u);
    u64 clamped_end = end == 0 ? frame_count : std::min<u64>(end, frame_count);
    if (clamped_end <= clamped_begin + 1u) {
        clamped_begin = 0;
        clamped_end = frame_count;
    }
    loop_begin_frame_ = static_cast<u32>(clamped_begin);
    loop_end_frame_ = static_cast<u32>(clamped_end);
}

bool AudioClip::read_frame(u64 frame, f32& left, f32& right) const noexcept {
    if (frame >= frames_ || pcm_.empty()) {
        left = 0.0f;
        right = 0.0f;
        return false;
    }
    const usize index = static_cast<usize>(frame) * channels_;
    left = pcm_[index];
    right = channels_ == 1 ? left : pcm_[index + 1];
    return true;
}

std::expected<AudioClipInfo, AudioError> AudioClip::probe(const std::string& path) {
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        return std::unexpected(AudioError::FileNotFound);
    }

    ma_decoder decoder{};
    const ma_decoder_config config = decoder_config();
    if (ma_decoder_init_file(path.c_str(), &config, &decoder) != MA_SUCCESS) {
        return std::unexpected(AudioError::UnsupportedFormat);
    }

    AudioClipInfo info;
    info.channels = decoder.outputChannels;
    info.sample_rate = decoder.outputSampleRate == 0 ? kAudioSampleRate : decoder.outputSampleRate;
    ma_uint64 length = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &length) == MA_SUCCESS) {
        info.frames = length;
    }
    ma_decoder_uninit(&decoder);

    if (info.channels == 0 || info.channels > kMaxChannels) {
        return std::unexpected(AudioError::TooManyChannels);
    }
    return info;
}

std::expected<std::unique_ptr<AudioClip>, AudioError> AudioClip::load_resident(const std::string& path) {
    ma_decoder decoder{};
    const ma_decoder_config config = decoder_config();
    if (ma_decoder_init_file(path.c_str(), &config, &decoder) != MA_SUCCESS) {
        std::error_code error;
        const bool exists = std::filesystem::exists(path, error);
        return std::unexpected(exists ? AudioError::UnsupportedFormat : AudioError::FileNotFound);
    }

    const u32 channels = decoder.outputChannels;
    if (channels == 0 || channels > kMaxChannels) {
        ma_decoder_uninit(&decoder);
        return std::unexpected(AudioError::TooManyChannels);
    }

    ma_uint64 reported_frames = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &reported_frames) != MA_SUCCESS) {
        reported_frames = 0;
    }
    if (reported_frames > kMaxResidentFrames) {
        ma_decoder_uninit(&decoder);
        return std::unexpected(AudioError::BudgetExceeded);
    }

    std::vector<f32> pcm;
    if (reported_frames > 0) {
        const u64 sample_count = reported_frames * channels;
        if (sample_count > kAudioMaxResidentClipBytes / sizeof(f32)) {
            ma_decoder_uninit(&decoder);
            return std::unexpected(AudioError::BudgetExceeded);
        }
        pcm.reserve(static_cast<usize>(sample_count));
    }

    std::vector<f32> scratch(static_cast<usize>(kDecodeChunkFrames) * channels);
    for (;;) {
        ma_uint64 read = 0;
        const ma_result result =
            ma_decoder_read_pcm_frames(&decoder, scratch.data(), kDecodeChunkFrames, &read);
        if (read > 0) {
            const usize samples = static_cast<usize>(read) * channels;
            if (pcm.size() + samples > kAudioMaxResidentClipBytes / sizeof(f32)) {
                ma_decoder_uninit(&decoder);
                return std::unexpected(AudioError::BudgetExceeded);
            }
            pcm.insert(pcm.end(), scratch.begin(), scratch.begin() + static_cast<isize>(samples));
        }
        if (result != MA_SUCCESS || read < kDecodeChunkFrames) {
            break;
        }
    }
    ma_decoder_uninit(&decoder);

    if (pcm.empty()) {
        return std::unexpected(AudioError::Empty);
    }

    auto clip = std::make_unique<AudioClip>();
    clip->storage_ = AudioStorage::Resident;
    clip->path_ = path;
    clip->channels_ = channels;
    clip->sample_rate_ = kAudioSampleRate;
    clip->pcm_ = std::move(pcm);
    clip->frames_ = clip->pcm_.size() / channels;
    clip->loop_end_frame_ = clip->frames_ > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<u32>(clip->frames_);
    return clip;
}

std::expected<std::unique_ptr<AudioClip>, AudioError> AudioClip::load_stream(const std::string& path) {
    const std::expected<AudioClipInfo, AudioError> info = probe(path);
    if (!info) {
        return std::unexpected(info.error());
    }
    if (info->frames == 0) {
        // Some compressed streams report no length; the decoder thread still
        // plays them to EOF, but looping is unavailable.
    }

    auto clip = std::make_unique<AudioClip>();
    clip->storage_ = AudioStorage::Stream;
    clip->path_ = path;
    clip->channels_ = info->channels;
    clip->sample_rate_ = kAudioSampleRate;
    clip->frames_ = info->frames;
    clip->loop_end_frame_ = info->frames > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<u32>(info->frames);
    return clip;
}

std::unique_ptr<AudioClip> AudioClip::from_pcm(std::vector<f32> pcm, u32 channels, u32 sample_rate) {
    if (pcm.empty() || channels == 0 || channels > kMaxChannels) {
        return nullptr;
    }
    auto clip = std::make_unique<AudioClip>();
    clip->storage_ = AudioStorage::Resident;
    clip->channels_ = channels;
    clip->sample_rate_ = sample_rate == 0 ? kAudioSampleRate : sample_rate;
    clip->frames_ = pcm.size() / channels;
    clip->pcm_ = std::move(pcm);
    clip->loop_end_frame_ = clip->frames_ > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<u32>(clip->frames_);
    return clip;
}

bool AudioClipStore::can_admit(usize bytes) const noexcept {
    if (bytes > kAudioMaxResidentClipBytes) {
        return false;
    }
    return resident_bytes_ + bytes <= kAudioResidentBudgetBytes;
}

std::expected<AudioClip*, AudioError> AudioClipStore::load(const std::string& uri, AudioStorage storage) {
    if (AudioClip* existing = find(uri)) {
        return existing;
    }

    AudioStorage resolved = storage;
    if (resolved == AudioStorage::Auto) {
        std::error_code error;
        const auto size = std::filesystem::file_size(uri, error);
        if (error) {
            return std::unexpected(AudioError::FileNotFound);
        }
        const std::expected<AudioClipInfo, AudioError> info = AudioClip::probe(uri);
        if (!info) {
            return std::unexpected(info.error());
        }
        const bool short_clip = info->frames > 0 && info->frames <= 5ull * kAudioSampleRate;
        const bool small_file = size <= 8ull * 1024ull * 1024ull;
        resolved = short_clip && small_file ? AudioStorage::Resident : AudioStorage::Stream;
    }

    std::expected<std::unique_ptr<AudioClip>, AudioError> clip =
        resolved == AudioStorage::Stream ? AudioClip::load_stream(uri) : AudioClip::load_resident(uri);
    if (!clip) {
        return std::unexpected(clip.error());
    }

    if (resolved == AudioStorage::Resident) {
        if (!can_admit((*clip)->resident_bytes())) {
            WHALE_LOG_ERROR("audio.clips", "resident budget exhausted while loading '{}' ({} bytes)", uri,
                          (*clip)->resident_bytes());
            return std::unexpected(AudioError::BudgetExceeded);
        }
        resident_bytes_ += (*clip)->resident_bytes();
    }

    AudioClip* raw = clip->get();
    entries_.push_back(Entry{uri, std::move(*clip)});
    return raw;
}

AudioClip* AudioClipStore::find(const std::string& uri) noexcept {
    for (Entry& entry : entries_) {
        if (entry.uri == uri) {
            return entry.clip.get();
        }
    }
    return nullptr;
}

const AudioClip* AudioClipStore::find(const std::string& uri) const noexcept {
    for (const Entry& entry : entries_) {
        if (entry.uri == uri) {
            return entry.clip.get();
        }
    }
    return nullptr;
}

AudioClip* AudioClipStore::adopt(std::string uri, std::unique_ptr<AudioClip> clip) {
    if (clip == nullptr) {
        return nullptr;
    }
    if (AudioClip* existing = find(uri)) {
        return existing;
    }
    if (clip->storage() == AudioStorage::Resident && !can_admit(clip->resident_bytes())) {
        WHALE_LOG_ERROR("audio.clips", "resident budget exhausted while adopting '{}'", uri);
        return nullptr;
    }
    if (clip->storage() == AudioStorage::Resident) {
        resident_bytes_ += clip->resident_bytes();
    }
    AudioClip* raw = clip.get();
    entries_.push_back(Entry{std::move(uri), std::move(clip)});
    return raw;
}

void AudioClipStore::clear() noexcept {
    entries_.clear();
    resident_bytes_ = 0;
}

usize AudioClipStore::stream_bytes() const noexcept {
    usize streams = 0;
    for (const Entry& entry : entries_) {
        if (entry.clip->is_stream()) {
            ++streams;
        }
    }
    return streams * kAudioStreamChunkCount * kAudioStreamChunkFrames * kAudioChannels * sizeof(f32);
}

} // namespace whale

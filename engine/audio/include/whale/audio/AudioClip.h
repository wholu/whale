#pragma once

#include "whale/audio/AudioTypes.h"

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <vector>

namespace whale {

enum class AudioStorage : u8 {
    Resident = 0,
    Stream = 1,
    Auto = 2,
};

enum class AudioError : u8 {
    None = 0,
    FileNotFound,
    UnsupportedFormat,
    TooManyChannels,
    Empty,
    DecodeFailed,
    BudgetExceeded,
    NoStreamSlot,
};

[[nodiscard]] const char* audio_error_name(AudioError error) noexcept;

struct AudioClipInfo {
    u32 channels = 0;
    u32 sample_rate = kAudioSampleRate;
    u64 frames = 0;
};

// Decoded PCM at the canonical 48 kHz float format. Resident clips keep the
// whole buffer; stream clips keep only metadata and reopen the file from the
// decoder worker. The audio callback only ever reads `pcm()`.
class AudioClip {
public:
    static constexpr u32 kMaxChannels = 2;
    static constexpr u64 kMaxResidentFrames = 0xFFFFFFFFull;

    AudioClip() = default;
    ~AudioClip() = default;
    AudioClip(const AudioClip&) = delete;
    AudioClip& operator=(const AudioClip&) = delete;

    // Decodes the whole file into RAM. Rejects more than two channels.
    [[nodiscard]] static std::expected<std::unique_ptr<AudioClip>, AudioError>
    load_resident(const std::string& path);
    // Reads only metadata; playback data is decoded by StreamSource.
    [[nodiscard]] static std::expected<std::unique_ptr<AudioClip>, AudioError>
    load_stream(const std::string& path);
    [[nodiscard]] static std::expected<AudioClipInfo, AudioError> probe(const std::string& path);

    // Test and importer hook. `pcm` is interleaved at `sample_rate`; it is
    // resampled only when sample_rate differs from 48 kHz by the caller.
    [[nodiscard]] static std::unique_ptr<AudioClip> from_pcm(std::vector<f32> pcm, u32 channels,
                                                             u32 sample_rate = kAudioSampleRate);

    [[nodiscard]] u32 channels() const noexcept { return channels_; }
    [[nodiscard]] u32 sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] u64 frames() const noexcept { return frames_; }
    [[nodiscard]] AudioStorage storage() const noexcept { return storage_; }
    [[nodiscard]] bool valid() const noexcept { return frames_ > 0 && channels_ > 0; }
    [[nodiscard]] bool is_stream() const noexcept { return storage_ == AudioStorage::Stream; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    [[nodiscard]] const std::vector<f32>& pcm() const noexcept { return pcm_; }
    [[nodiscard]] usize resident_bytes() const noexcept { return pcm_.size() * sizeof(f32); }

    [[nodiscard]] u32 loop_begin_frame() const noexcept { return loop_begin_frame_; }
    [[nodiscard]] u32 loop_end_frame() const noexcept { return loop_end_frame_; }
    void set_loop_frames(u32 begin, u32 end) noexcept;

    // Reads one interleaved frame; returns false at the end.
    [[nodiscard]] bool read_frame(u64 frame, f32& left, f32& right) const noexcept;

private:
    u32 channels_ = 0;
    u32 sample_rate_ = kAudioSampleRate;
    u64 frames_ = 0;
    AudioStorage storage_ = AudioStorage::Resident;
    std::string path_;
    std::vector<f32> pcm_;
    u32 loop_begin_frame_ = 0;
    u32 loop_end_frame_ = 0;
};

// Main-thread clip cache. Loading is never done by the audio callback. The
// resident budget is enforced here; clips stay alive until the store is
// destroyed so a callback can hold a raw AudioClip pointer safely.
class AudioClipStore {
public:
    AudioClipStore() = default;
    ~AudioClipStore() = default;
    AudioClipStore(const AudioClipStore&) = delete;
    AudioClipStore& operator=(const AudioClipStore&) = delete;

    // `Auto` chooses resident for clips up to five seconds and 8 MiB, stream
    // otherwise.
    [[nodiscard]] std::expected<AudioClip*, AudioError> load(const std::string& uri,
                                                             AudioStorage storage = AudioStorage::Auto);
    [[nodiscard]] AudioClip* find(const std::string& uri) noexcept;
    [[nodiscard]] const AudioClip* find(const std::string& uri) const noexcept;

    // Imports an in-memory clip (tests, procedural SFX).
    AudioClip* adopt(std::string uri, std::unique_ptr<AudioClip> clip);

    void clear() noexcept;

    [[nodiscard]] usize size() const noexcept { return entries_.size(); }
    [[nodiscard]] usize resident_bytes() const noexcept { return resident_bytes_; }
    [[nodiscard]] usize stream_bytes() const noexcept;

private:
    struct Entry {
        std::string uri;
        std::unique_ptr<AudioClip> clip;
    };

    [[nodiscard]] bool can_admit(usize bytes) const noexcept;

    std::vector<Entry> entries_;
    usize resident_bytes_ = 0;
};

} // namespace whale

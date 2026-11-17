#pragma once

#include "whale/core/Config.h"

#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// Decoded 16-bit PCM WAV, interleaved.
//
// Scope is deliberately narrow: RIFF/WAVE with format tag 1 (PCM) and 16 bits per
// sample, which is what a cutscene track is authored as and what every DAW
// exports by default. Compressed or float formats are rejected with a message
// naming the format so the author knows to re-export, instead of being silently
// reinterpreted as garbage samples.
struct WavPcm {
    u32 channels = 0;
    u32 sample_rate = 0;
    // Interleaved samples in [-1, 1].
    std::vector<f32> samples;

    [[nodiscard]] bool valid() const {
        return channels > 0 && sample_rate > 0 && !samples.empty() && samples.size() % channels == 0;
    }
    [[nodiscard]] u64 frames() const {
        return channels == 0 ? 0 : samples.size() / channels;
    }
    [[nodiscard]] f64 seconds() const {
        return sample_rate == 0 ? 0.0 : static_cast<f64>(frames()) / static_cast<f64>(sample_rate);
    }

    // Additive opt-in metadata results, appended at the END so the v1 field
    // layout is unchanged. These stay empty/default while the switch is off.
    std::string ixml;                     // bounded iXML payload text (no NUL required)
    u32 smpl_loop_count = 0;              // clamped to the loop records that actually fit
    std::vector<std::string> labl_labels; // text of labl subchunks, bounded by their LIST


    // WAVE_FORMAT_EXTENSIBLE channel mask. Empty while the switch is off.
    std::vector<std::string> channel_ids_recorded;

    // Speaker of each channel in the order the file names them. Falls back to
    // the default layout for the channel count when nothing was recorded; a
    // count with no default layout yields an empty list.
    [[nodiscard]] std::vector<std::string> channel_ids() const;
};

// Speaker of each WAV channel-mask bit, in ascending bit order. Names match the
// device order documented in whale/audio/LoudnessMonitor.h. Returns nullptr for
// a bit that names no known speaker.
[[nodiscard]] const char* wav_channel_speaker_name(u32 mask_bit) noexcept;

// The default WAV layout for a channel count (1 = FL, 2 = FL/FR, 5.1, 7.1 ...).
// Returns an empty list for counts with no default layout.
[[nodiscard]] std::vector<std::string> wav_default_channel_ids(u32 channels);

// Cap on frames decoded from one file: 30 minutes at 48 kHz stereo. A cutscene
// track longer than that is an authoring mistake, and the cap keeps a crafted
// header from forcing a multi-gigabyte allocation.
inline constexpr u64 kWavMaxFrames = 48000ull * 60ull * 30ull;

[[nodiscard]] bool decode_wav(std::span<const u8> bytes, WavPcm& out, std::string* error = nullptr);

// Opt-in process-wide switch for bounded WAV metadata reads (default OFF).
// With the switch off, decode_wav keeps its v1 behavior: no metadata parsing,
// no metadata allocations and no diagnostics from the metadata path.
void set_wav_metadata_enabled(bool enabled) noexcept;
[[nodiscard]] bool wav_metadata_enabled() noexcept;

// One warning per hostile smpl loop-count declaration (declared count larger
// than the loop records that fit). Reset keeps the enabled flag unchanged.
void reset_wav_metadata_warnings() noexcept;
[[nodiscard]] u64 wav_metadata_warnings() noexcept;

// Opt-in process-wide switch for recording per-channel speakers from the WAV
// channel mask (default OFF). With the switch off the mask is not read, nothing
// is recorded, and no diagnostic is emitted; channel_ids() still reports the
// default layout for the channel count.
void set_wav_channel_ids_enabled(bool enabled) noexcept;
[[nodiscard]] bool wav_channel_ids_enabled() noexcept;

// One warning per ignored channel mask (a mask that does not name one known
// speaker for each channel). Reset keeps the enabled flag unchanged.
void reset_wav_channel_mask_warnings() noexcept;
[[nodiscard]] u64 wav_channel_mask_warnings() noexcept;

} // namespace whale::asset

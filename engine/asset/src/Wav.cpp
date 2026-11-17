#include "whale/asset/Wav.h"

#include <atomic>
#include <cstring>
#include <optional>
#include <vector>

// (Sound Waves know each channel
// speaker: ChannelIds recorded from the WAV channel mask on import behind an
// opt-in switch),
// copied. Whale has no sound-wave asset or mixer channel enum, so the analogue
// records speakers by name on the decoded WAV and keeps the default layout as
// the fallback. Default off; when it is off the byte-identical v1 path reads no
// mask and emits no diagnostic, and no serialized/wire format changes.

// (bounded reads for iXML/smpl/
// labl metadata in),
// the behavior — no the reference code copied. Whale's decoder currently ignores these
// metadata chunks entirely, so this is a defensive opt-in extension rather
// than a live out-of-bounds crash fix in the v1 decode path. The switch is
// default off; when it is off the byte-identical v1 path does no metadata work
// at all, and no serialized/wire format changes.
namespace whale::asset {
namespace {

// Process-wide opt-in state. With the flag off none of the metadata helpers
// below is called and the warning counter is untouched.
std::atomic<bool> g_wav_metadata_enabled{false};
std::atomic<u64> g_wav_metadata_warnings{0};

// Process-wide opt-in state for channel ids. Independent of the metadata gate
// so a host can record speakers without touching the metadata path.
std::atomic<bool> g_wav_channel_ids_enabled{false};
std::atomic<u64> g_wav_channel_mask_warnings{0};

// WAVE_FORMAT_EXTENSIBLE speaker bits, in ascending order. Bits that name no
// known speaker return nullptr so a mask with junk bits is rejected.
struct WavSpeakerBit {
    u32 bit;
    const char* name;
};

constexpr WavSpeakerBit kWavSpeakerBits[] = {
    {1u << 0, "FL"},   // SPEAKER_FRONT_LEFT
    {1u << 1, "FR"},   // SPEAKER_FRONT_RIGHT
    {1u << 2, "FC"},   // SPEAKER_FRONT_CENTER
    {1u << 3, "LFE"},  // SPEAKER_LOW_FREQUENCY
    {1u << 4, "BL"},   // SPEAKER_BACK_LEFT
    {1u << 5, "BR"},   // SPEAKER_BACK_RIGHT
    {1u << 6, "FLC"},  // SPEAKER_FRONT_LEFT_OF_CENTER
    {1u << 7, "FRC"},  // SPEAKER_FRONT_RIGHT_OF_CENTER
    {1u << 8, "BC"},   // SPEAKER_BACK_CENTER
    {1u << 9, "SL"},   // SPEAKER_SIDE_LEFT
    {1u << 10, "SR"},  // SPEAKER_SIDE_RIGHT
};

// Default WAV layouts, in the device order whale/audio/LoudnessMonitor.h
// documents: Front-L, Front-R, Center, LFE, Surround-L, Surround-R,
// Rear-Surround-L, Rear-Surround-R.
const std::vector<std::string>& default_channel_ids(u32 channels) {
    static const std::vector<std::string> empty;
    static const std::vector<std::string> mono{"FL"};
    static const std::vector<std::string> stereo{"FL", "FR"};
    static const std::vector<std::string> quad{"FL", "FR", "BL", "BR"};
    static const std::vector<std::string> surround_five{"FL", "FR", "FC", "BL", "BR"};
    static const std::vector<std::string> surround_five_one{"FL", "FR", "FC", "LFE", "BL", "BR"};
    static const std::vector<std::string> surround_six_one{"FL", "FR", "FC", "LFE", "BC",
                                                          "SL", "SR"};
    static const std::vector<std::string> surround_seven_one{"FL", "FR", "FC", "LFE",
                                                            "BL", "BR", "SL", "SR"};
    switch (channels) {
    case 1: return mono;
    case 2: return stereo;
    case 4: return quad;
    case 5: return surround_five;
    case 6: return surround_five_one;
    case 7: return surround_six_one;
    case 8: return surround_seven_one;
    default: return empty;
    }
}

// Records the speakers a mask names, one per channel, in ascending bit order.
// A mask that names an unknown speaker, or a count that does not match the
// clip's channel count, is ignored: the default layout stays in effect and one
// warning is counted, so a mis-authored file cannot invent a layout.
void apply_channel_mask(u32 channels, u32 mask, WavPcm& out) {
    out.channel_ids_recorded.clear();
    std::vector<std::string> ids;
 // Bits past the last known speaker make the mask unusable.
    constexpr u32 kKnownMask = (1u << (sizeof(kWavSpeakerBits) / sizeof(kWavSpeakerBits[0]))) - 1u;
    bool unknown = (mask & ~kKnownMask) != 0u;
    for (const WavSpeakerBit& speaker : kWavSpeakerBits) {
        if ((mask & speaker.bit) == 0u) {
            continue;
        }
        ids.push_back(speaker.name);
    }
    if (unknown || ids.size() != channels) {
        g_wav_channel_mask_warnings.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    out.channel_ids_recorded = std::move(ids);
}

// Offsets in the RIFF `smpl` chunk: the fixed part is 36 bytes and each loop
// record is 24 bytes. NumSampleLoops lives at offset 28.
constexpr usize kSmplFixedBytes = 36u;
constexpr usize kSmplLoopOffset = 28u;
constexpr usize kSmplLoopBytes = 24u;

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
 *error = std::move(message);
    }
}

[[nodiscard]] u32 read_u32(const u8* data) {
    return static_cast<u32>(data[0]) | (static_cast<u32>(data[1]) << 8u) |
           (static_cast<u32>(data[2]) << 16u) | (static_cast<u32>(data[3]) << 24u);
}

[[nodiscard]] u16 read_u16(const u8* data) {
    return static_cast<u16>(data[0] | (static_cast<u16>(data[1]) << 8u));
}

[[nodiscard]] bool tag_is(const u8* data, const char (&tag)[5]) {
    return std::memcmp(data, tag, 4) == 0;
}

[[nodiscard]] bool is_metadata_tag(const u8* header) noexcept {
    return tag_is(header, "iXML") || tag_is(header, "smpl") || tag_is(header, "LIST");
}

// iXML: copy at most the declared chunk size, bounded by the supplied buffer.
// No strlen: an unterminated payload is legal and must not be read past.
void parse_ixml(std::span<const u8> bytes, usize payload, usize chunk_size, WavPcm& out) {
    const usize available = bytes.size() - payload; // validated by the caller
    const usize text_bytes = chunk_size < available ? chunk_size : available;
    out.ixml.assign(reinterpret_cast<const char*>(bytes.data() + payload), text_bytes);
}

// smpl: NumSampleLoops may declare far more records than the chunk holds. Clamp
// to the records that fit inside BOTH the chunk and the input buffer, and warn
// exactly once for the hostile declaration.
void parse_smpl(std::span<const u8> bytes, usize payload, usize chunk_size, WavPcm& out) {
    const usize available = bytes.size() - payload;
    const usize bounded = chunk_size < available ? chunk_size : available;
    u32 declared = 0u;
    if (bounded >= kSmplLoopOffset + sizeof(u32)) {
        declared = read_u32(bytes.data() + payload + kSmplLoopOffset);
    }
    u32 fitting = 0u;
    if (bounded > kSmplFixedBytes) {
        fitting = static_cast<u32>((bounded - kSmplFixedBytes) / kSmplLoopBytes);
    }
    if (declared > fitting) {
        g_wav_metadata_warnings.fetch_add(1u, std::memory_order_relaxed);
        out.smpl_loop_count = fitting;
    } else {
        out.smpl_loop_count = declared;
    }
}

// labl: subchunks live inside a LIST chunk. Bound the walk by the LIST end,
// not the file end, so a label with no NUL cannot swallow the chunks after it.
void parse_list(std::span<const u8> bytes, usize payload, usize chunk_size, WavPcm& out) {
    const usize available = bytes.size() - payload;
    const usize bounded = chunk_size < available ? chunk_size : available;
    if (bounded < 4u) {
        return; // no LIST type field
    }
    const usize limit = payload + bounded; // exclusive, <= bytes.size()
    usize sub = payload + 4u;
    while (sub < limit && limit - sub >= 8u) {
        const u8* header = bytes.data() + sub;
        const u32 sub_size = read_u32(header + 4u);
        const usize sub_payload = sub + 8u;
        if (sub_payload > limit || sub_size > limit - sub_payload) {
            break; // malformed subchunk: stop without leaving the LIST
        }
        if (tag_is(header, "labl")) {
            const usize text_begin = sub_payload + 4u; // skip dwCuePointID
            const usize text_limit = sub_payload + sub_size;
            if (text_begin <= text_limit) {
                usize text_end = text_begin;
                while (text_end < text_limit && bytes[text_end] != 0u) {
                    ++text_end;
                }
                out.labl_labels.emplace_back(
                    reinterpret_cast<const char*>(bytes.data() + text_begin),
                    text_end - text_begin);
            }
        }
        sub = sub_payload + sub_size + (sub_size & 1u);
    }
}

} // namespace

bool decode_wav(std::span<const u8> bytes, WavPcm& out, std::string* error) {
    const bool metadata_enabled = wav_metadata_enabled();
    const bool channel_ids_enabled = wav_channel_ids_enabled();
    if (metadata_enabled) {
 // A reused output object must not accumulate metadata across decodes,
 // including when this decode is rejected.
        out.ixml.clear();
        out.smpl_loop_count = 0u;
        out.labl_labels.clear();
    }
    if (channel_ids_enabled) {
 // Same rule for speakers: a rejected decode leaves nothing recorded, so
 // a clipped clip can never inherit a previous clip's layout.
        out.channel_ids_recorded.clear();
    }

 // RIFF header (12 bytes) + at least one chunk header (8 bytes).
    if (bytes.size() < 20) {
        set_error(error, "wav file is too short to contain a header");
        return false;
    }
    if (!tag_is(bytes.data(), "RIFF") || !tag_is(bytes.data() + 8, "WAVE")) {
        set_error(error, "not a RIFF/WAVE file");
        return false;
    }

 // Walk the chunks instead of assuming the canonical 44-byte layout: DAWs
 // emit LIST/INFO and fact chunks between fmt and data.
    usize cursor = 12;
    u16 format_tag = 0;
    u16 channels = 0;
    u32 sample_rate = 0;
    u16 bits = 0;
    usize data_offset = 0;
    usize data_bytes = 0;
    bool have_fmt = false;
    std::optional<u32> channel_mask;

    while (cursor + 8 <= bytes.size()) {
        const u8* header = bytes.data() + cursor;
        u32 chunk_size = read_u32(header + 4);
        const usize payload = cursor + 8;
 // Existing outer size validation, unchanged for the v1 path.
        if (payload > bytes.size() || chunk_size > bytes.size() - payload) {
            if (!(metadata_enabled && is_metadata_tag(header) && payload <= bytes.size())) {
                set_error(error, "wav chunk extends past the end of the file");
                return false;
            }
 // Opt-in only: clamp a hostile metadata chunk to the file end
 // instead of failing an otherwise valid file. The remaining size
 // is smaller than the declared u32 here, so the cast is exact.
            chunk_size = static_cast<u32>(bytes.size() - payload);
        }
        if (metadata_enabled) {
            if (tag_is(header, "iXML")) {
                parse_ixml(bytes, payload, chunk_size, out);
            } else if (tag_is(header, "smpl")) {
                parse_smpl(bytes, payload, chunk_size, out);
            } else if (tag_is(header, "LIST")) {
                parse_list(bytes, payload, chunk_size, out);
            }
        }
        if (tag_is(header, "fmt ")) {
            if (chunk_size < 16) {
                set_error(error, "wav fmt chunk is truncated");
                return false;
            }
            format_tag = read_u16(bytes.data() + payload);
            channels = read_u16(bytes.data() + payload + 2);
            sample_rate = read_u32(bytes.data() + payload + 4);
            bits = read_u16(bytes.data() + payload + 14);
            have_fmt = true;
 // WAVE_FORMAT_EXTENSIBLE carries the real format in the sub-format
 // GUID; for PCM the first two GUID bytes are 1 and the engine reads
 // that as plain PCM, which is what every DAW writes for 16-bit.
            const bool extensible = format_tag == 0xFFFEu;
            if (extensible && chunk_size >= 26) {
                format_tag = read_u16(bytes.data() + payload + 24);
            }
 // Opt-in only: read dwChannelMask (offset 20) from an extensible
 // fmt chunk. A plain fmt chunk records nothing, so the default
 // layout for the channel count stays in effect.
            if (channel_ids_enabled && extensible && chunk_size >= 24) {
                channel_mask = read_u32(bytes.data() + payload + 20);
            }
        } else if (tag_is(header, "data")) {
            data_offset = payload;
            data_bytes = chunk_size;
        }
 // Chunks are word aligned: an odd size is followed by a pad byte.
        cursor = payload + chunk_size + (chunk_size & 1u);
    }

    if (!have_fmt) {
        set_error(error, "wav file has no fmt chunk");
        return false;
    }
    if (data_bytes == 0) {
        set_error(error, "wav file has no data chunk");
        return false;
    }
    if (format_tag != 1u) {
        set_error(error, "wav format " + std::to_string(format_tag) + " is not PCM; re-export as 16-bit PCM");
        return false;
    }
    if (bits != 16u) {
        set_error(error, "wav is " + std::to_string(bits) + "-bit; only 16-bit PCM is supported");
        return false;
    }
    if (channels == 0 || channels > 8) {
        set_error(error, "wav channel count is out of range");
        return false;
    }
    if (sample_rate == 0 || sample_rate > 384000) {
        set_error(error, "wav sample rate is out of range");
        return false;
    }

    const u64 total_frames =
        static_cast<u64>(data_bytes) / (static_cast<u64>(channels) * sizeof(i16));
    if (total_frames == 0) {
        set_error(error, "wav data chunk holds no complete frame");
        return false;
    }
    if (total_frames > kWavMaxFrames) {
        set_error(error, "wav is longer than the supported 30 minutes");
        return false;
    }

 // A malformed container can be off by one sample; decode the whole frames
 // the block actually holds and ignore the trailing partial sample.
    const usize sample_count = static_cast<usize>(total_frames) * channels;
    out.samples.resize(sample_count);
    for (usize index = 0; index < sample_count; ++index) {
        i16 sample = 0;
        std::memcpy(&sample, bytes.data() + data_offset + index * sizeof(i16), sizeof(sample));
 // 32768 maps to -1.0 exactly and 32767 to just under 1.0, which is the
 // standard asymmetric fixed-point decode.
        out.samples[index] = static_cast<f32>(static_cast<f64>(sample) / 32768.0);
    }
    out.channels = channels;
    out.sample_rate = sample_rate;
    if (!out.valid()) {
        set_error(error, "decoded wav is not a usable clip");
        return false;
    }
    if (channel_ids_enabled && channel_mask.has_value()) {
 // Speakers are named only for a usable clip: a rejected decode leaves
 // nothing recorded, exactly like the reference's cleared ChannelIds.
        apply_channel_mask(channels, *channel_mask, out);
    }
    return true;
}

void set_wav_metadata_enabled(bool enabled) noexcept {
    g_wav_metadata_enabled.store(enabled, std::memory_order_relaxed);
}

bool wav_metadata_enabled() noexcept {
    return g_wav_metadata_enabled.load(std::memory_order_relaxed);
}

void reset_wav_metadata_warnings() noexcept {
    g_wav_metadata_warnings.store(0u, std::memory_order_relaxed);
}

u64 wav_metadata_warnings() noexcept {
    return g_wav_metadata_warnings.load(std::memory_order_relaxed);
}

std::vector<std::string> WavPcm::channel_ids() const {
    if (!channel_ids_recorded.empty()) {
        return channel_ids_recorded;
    }
    return wav_default_channel_ids(channels);
}

const char* wav_channel_speaker_name(u32 mask_bit) noexcept {
    for (const WavSpeakerBit& speaker : kWavSpeakerBits) {
        if (speaker.bit == mask_bit) {
            return speaker.name;
        }
    }
    return nullptr;
}

std::vector<std::string> wav_default_channel_ids(u32 channels) {
    return default_channel_ids(channels);
}

void set_wav_channel_ids_enabled(bool enabled) noexcept {
    g_wav_channel_ids_enabled.store(enabled, std::memory_order_relaxed);
}

bool wav_channel_ids_enabled() noexcept {
    return g_wav_channel_ids_enabled.load(std::memory_order_relaxed);
}

void reset_wav_channel_mask_warnings() noexcept {
    g_wav_channel_mask_warnings.store(0u, std::memory_order_relaxed);
}

u64 wav_channel_mask_warnings() noexcept {
    return g_wav_channel_mask_warnings.load(std::memory_order_relaxed);
}

} // namespace whale::asset

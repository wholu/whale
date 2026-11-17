#include "whale/asset/Cutscene.h"

#include "whale/core/AtomicFile.h"
#include "whale/core/FormatMagic.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace whale::asset {
namespace {

namespace fs = std::filesystem;

using format::kCutscene;

inline constexpr u16 kCutsceneMajor = 1;
inline constexpr u16 kCutsceneMinor = 0;
inline constexpr usize kCutsceneFrameRecordSize = 8;
// The on-disk index stores 32-bit offsets, so the whole container has to fit in
// 4 GiB. A cutscene that large is an authoring mistake, not a requirement.
inline constexpr u64 kCutsceneMaxContainerBytes = std::numeric_limits<u32>::max();

struct CutsceneHeaderRecord {
    u8 magic[8];
    u16 major;
    u16 minor;
    u32 frame_count;
    u32 fps_num;
    u32 fps_den;
    u32 width;
    u32 height;
    u32 flags;
    u32 reserved0;
    u64 index_offset;
    u64 audio_offset;
    u64 audio_size;
};

static_assert(sizeof(CutsceneHeaderRecord) == kCutsceneHeaderSize,
              "CutsceneHeaderRecord must match the 64-byte header");
static_assert(offsetof(CutsceneHeaderRecord, frame_count) == 12);
static_assert(offsetof(CutsceneHeaderRecord, index_offset) == 40);
static_assert(offsetof(CutsceneHeaderRecord, audio_size) == 56);

struct CutsceneFrameRecord {
    u32 offset;
    u32 size;
};

static_assert(sizeof(CutsceneFrameRecord) == kCutsceneFrameRecordSize,
              "CutsceneFrameRecord must match the 8-byte index entry");

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

template <typename T>
[[nodiscard]] T load_record(const u8* base, u64 offset) {
    T record{};
    std::memcpy(&record, base + offset, sizeof(T));
    return record;
}

// True when [offset, offset + size) lies inside a `limit`-byte buffer. Every
// read in this file goes through it so a crafted header cannot walk past the
// end of the container.
[[nodiscard]] bool in_bounds(u64 offset, u64 size, u64 limit) {
    return offset <= limit && size <= limit - offset;
}

} // namespace

f32 Cutscene::fps() const {
    if (fps_den_ == 0) {
        return 0.0f;
    }
    return static_cast<f32>(static_cast<f64>(fps_num_) / static_cast<f64>(fps_den_));
}

f64 Cutscene::duration() const {
    if (fps_num_ == 0 || fps_den_ == 0 || frame_count_ == 0) {
        return 0.0;
    }
    return static_cast<f64>(frame_count_) * static_cast<f64>(fps_den_) / static_cast<f64>(fps_num_);
}

f64 Cutscene::frame_start(u32 index) const {
    if (fps_num_ == 0 || fps_den_ == 0) {
        return 0.0;
    }
    const u32 clamped = std::min(index, frame_count_ > 0 ? frame_count_ - 1 : 0u);
    return static_cast<f64>(clamped) * static_cast<f64>(fps_den_) / static_cast<f64>(fps_num_);
}

u32 Cutscene::frame_at(f64 seconds) const {
    if (frame_count_ == 0 || fps_num_ == 0 || fps_den_ == 0) {
        return 0;
    }
    if (!(seconds > 0.0)) { // also catches NaN: a bad clock shows the first frame
        return 0;
    }
    const f64 frame = std::floor(seconds * static_cast<f64>(fps_num_) / static_cast<f64>(fps_den_));
    if (frame >= static_cast<f64>(frame_count_)) {
        return frame_count_ - 1;
    }
    return static_cast<u32>(frame);
}

std::span<const u8> Cutscene::encoded_frame(u32 index) const {
    if (index >= frames_.size() || storage_.empty()) {
        return {};
    }
    const CutsceneFrameRef& ref = frames_[index];
    if (!in_bounds(ref.offset, ref.size, storage_.size())) {
        return {};
    }
    return std::span<const u8>(storage_.data() + ref.offset, ref.size);
}

std::span<const u8> Cutscene::audio_track() const {
    if (audio_size_ == 0 || !in_bounds(audio_offset_, audio_size_, storage_.size())) {
        return {};
    }
    return std::span<const u8>(storage_.data() + audio_offset_, static_cast<usize>(audio_size_));
}

bool Cutscene::decode_frame(u32 index, Image& out, std::string* error) const {
    const std::span<const u8> encoded = encoded_frame(index);
    if (encoded.empty()) {
        set_error(error, "cutscene frame " + std::to_string(index) + " is out of range or empty");
        return false;
    }
    ImageLimits limits;
    // A frame is one still, so cap the decoder at the frame's own size instead
    // of the global 64 MiB asset budget: a 4 MB JPEG cannot ask for 60 MB.
    limits.max_encoded_bytes = encoded.size();
    limits.max_decoded_bytes = static_cast<u64>(kCutsceneMaxDimension) * kCutsceneMaxDimension * 4ull;
    if (!load_image_memory(encoded, out, error, limits)) {
        return false;
    }
    return out.valid();
}

bool Cutscene::build(std::span<const std::span<const u8>> frames, const CutsceneSettings& settings,
                     Cutscene& out, std::string* error) {
    if (frames.empty()) {
        set_error(error, "cutscene needs at least one frame");
        return false;
    }
    if (frames.size() > kCutsceneMaxFrames) {
        set_error(error, "cutscene frame count exceeds the format limit");
        return false;
    }
    if (settings.fps_num == 0 || settings.fps_den == 0) {
        set_error(error, "cutscene needs a non-zero frame rate");
        return false;
    }
    if (settings.fps_num > kCutsceneMaxFpsNum) {
        set_error(error, "cutscene frame rate is higher than the format allows");
        return false;
    }
    if (settings.width > kCutsceneMaxDimension || settings.height > kCutsceneMaxDimension) {
        set_error(error, "cutscene dimensions exceed the format limit");
        return false;
    }

    u64 payload_bytes = 0;
    for (const std::span<const u8>& frame : frames) {
        if (frame.empty()) {
            set_error(error, "cutscene frame is empty");
            return false;
        }
        if (frame.size() > kCutsceneMaxFrameBytes) {
            set_error(error, "cutscene frame exceeds the per-frame size limit");
            return false;
        }
        payload_bytes += frame.size();
        if (payload_bytes > kCutsceneMaxContainerBytes) {
            set_error(error, "cutscene payload exceeds the container size limit");
            return false;
        }
    }

    const u64 frame_payload_start = kCutsceneHeaderSize;
    const u64 index_offset = frame_payload_start + payload_bytes;
    const u64 index_bytes = static_cast<u64>(frames.size()) * kCutsceneFrameRecordSize;
    const u64 audio_offset = index_offset + index_bytes;
    const u64 total_bytes = audio_offset + settings.audio.size();
    if (total_bytes > kCutsceneMaxContainerBytes) {
        set_error(error, "cutscene container exceeds the container size limit");
        return false;
    }

    CutsceneHeaderRecord header{};
    std::memcpy(header.magic, format::magic_bytes<8>(kCutscene).data(), sizeof(header.magic));
    header.major = kCutsceneMajor;
    header.minor = kCutsceneMinor;
    header.frame_count = static_cast<u32>(frames.size());
    header.fps_num = settings.fps_num;
    header.fps_den = settings.fps_den;
    header.width = settings.width;
    header.height = settings.height;
    header.flags = settings.audio.empty() ? 0u : kCutsceneFlagAudio;
    header.index_offset = index_offset;
    header.audio_offset = settings.audio.empty() ? 0u : audio_offset;
    header.audio_size = settings.audio.size();

    Cutscene result;
    result.storage_.resize(static_cast<usize>(total_bytes));
    std::memcpy(result.storage_.data(), &header, sizeof(header));

    std::vector<CutsceneFrameRecord> index(frames.size());
    u64 cursor = frame_payload_start;
    for (usize i = 0; i < frames.size(); ++i) {
        std::memcpy(result.storage_.data() + cursor, frames[i].data(), frames[i].size());
        index[i].offset = static_cast<u32>(cursor);
        index[i].size = static_cast<u32>(frames[i].size());
        cursor += frames[i].size();
    }
    std::memcpy(result.storage_.data() + index_offset, index.data(), index_bytes);
    if (!settings.audio.empty()) {
        std::memcpy(result.storage_.data() + audio_offset, settings.audio.data(), settings.audio.size());
    }

    // Re-read what we just wrote so `build` and `load` share one validator: a
    // writer can never emit a container its own reader rejects.
    return load(result.storage_, out, error);
}

bool Cutscene::load(std::span<const u8> bytes, Cutscene& out, std::string* error) {
    if (bytes.size() < kCutsceneHeaderSize) {
        set_error(error, "cutscene file is shorter than its header");
        return false;
    }
    const CutsceneHeaderRecord header = load_record<CutsceneHeaderRecord>(bytes.data(), 0);
    if (std::memcmp(header.magic, format::magic_bytes<8>(kCutscene).data(), sizeof(header.magic)) != 0) {
        set_error(error, "not a cutscene container (bad magic)");
        return false;
    }
    if (header.major != kCutsceneMajor) {
        set_error(error, "unsupported cutscene version " + std::to_string(header.major));
        return false;
    }
    if (header.frame_count == 0 || header.frame_count > kCutsceneMaxFrames) {
        set_error(error, "cutscene frame count is out of range");
        return false;
    }
    if (header.fps_num == 0 || header.fps_den == 0 || header.fps_num > kCutsceneMaxFpsNum) {
        set_error(error, "cutscene frame rate is invalid");
        return false;
    }
    if (header.width > kCutsceneMaxDimension || header.height > kCutsceneMaxDimension) {
        set_error(error, "cutscene dimensions are out of range");
        return false;
    }

    const u64 file_size = bytes.size();
    const u64 index_bytes = static_cast<u64>(header.frame_count) * kCutsceneFrameRecordSize;
    if (!in_bounds(header.index_offset, index_bytes, file_size)) {
        set_error(error, "cutscene frame index is outside the file");
        return false;
    }
    if (header.index_offset < kCutsceneHeaderSize) {
        set_error(error, "cutscene frame index overlaps the header");
        return false;
    }

    const bool has_audio = (header.flags & kCutsceneFlagAudio) != 0;
    if (has_audio) {
        if (header.audio_size == 0 || !in_bounds(header.audio_offset, header.audio_size, file_size)) {
            set_error(error, "cutscene audio track is outside the file");
            return false;
        }
    } else if (header.audio_size != 0 || header.audio_offset != 0) {
        set_error(error, "cutscene declares audio data without the audio flag");
        return false;
    }

    Cutscene result;
    result.storage_.assign(bytes.begin(), bytes.end());
    result.frames_.resize(header.frame_count);
    for (u32 i = 0; i < header.frame_count; ++i) {
        const CutsceneFrameRecord record =
            load_record<CutsceneFrameRecord>(result.storage_.data(),
                                             header.index_offset + static_cast<u64>(i) * kCutsceneFrameRecordSize);
        if (record.size == 0 || record.size > kCutsceneMaxFrameBytes) {
            set_error(error, "cutscene frame " + std::to_string(i) + " has an invalid size");
            return false;
        }
        // Frames must live in the payload region, never inside the header, the
        // index, or the audio track: a frame pointer into the index would make
        // the decoder read its own bookkeeping.
        if (record.offset < kCutsceneHeaderSize ||
            !in_bounds(record.offset, record.size, header.index_offset)) {
            set_error(error, "cutscene frame " + std::to_string(i) + " is outside the payload region");
            return false;
        }
        result.frames_[i].offset = record.offset;
        result.frames_[i].size = record.size;
    }

    result.frame_count_ = header.frame_count;
    result.width_ = header.width;
    result.height_ = header.height;
    result.fps_num_ = header.fps_num;
    result.fps_den_ = header.fps_den;
    result.audio_offset_ = header.audio_offset;
    result.audio_size_ = header.audio_size;
    out = std::move(result);
    return true;
}

bool Cutscene::load_file(const std::filesystem::path& path, Cutscene& out, std::string* error) {
    std::error_code code;
    const u64 size = fs::file_size(path, code);
    if (code) {
        set_error(error, "cannot stat cutscene '" + path.string() + "': " + code.message());
        return false;
    }
    if (size < kCutsceneHeaderSize || size > kCutsceneMaxContainerBytes) {
        set_error(error, "cutscene '" + path.string() + "' has an implausible size");
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        set_error(error, "cannot open cutscene '" + path.string() + "'");
        return false;
    }
    std::vector<u8> bytes(static_cast<usize>(size));
    stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!stream) {
        set_error(error, "cannot read cutscene '" + path.string() + "'");
        return false;
    }
    return load(bytes, out, error);
}

bool Cutscene::write_file(const std::filesystem::path& path, std::string* error) const {
    if (!valid()) {
        set_error(error, "cannot write an empty cutscene");
        return false;
    }
    return core::write_file_atomic(path, storage_, error);
}

} // namespace whale::asset

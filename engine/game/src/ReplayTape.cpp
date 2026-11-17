#include "whale/game/ReplayTape.h"

#include "whale/core/FormatMagic.h"
#include "whale/game/SaveIo.h"

#include <algorithm>
#include <cstring>

namespace whale::game {

namespace {

constexpr u64 kFnvOffset = 0xCBF29CE484222325ull;
constexpr u64 kFnvPrime = 0x100000001B3ull;
// One frame on disk is 13 bytes: two f32 for Move, one f32 for camera yaw, one
// byte of action bits. Fixed width so a tape is diffable and so a reader can
// reject a truncated file by arithmetic instead of by guessing.
constexpr usize kFrameBytes = 13;
constexpr u8 kSprintBit = 1u << 0;
constexpr u8 kJumpBit = 1u << 1;
constexpr u8 kPauseBit = 1u << 2;
// Optional trailing sections (v2+). Each is a u32 magic followed by its payload.
// kReplayRngMagic lives in the header; frame hashes add "FRH1" here.
constexpr u32 kReplayFrameHashMagic = 0x46524831u; // "FRH1"
constexpr u32 kReplayInputMapMagic = 0x494E5031u;    // "INP1"

u64 fnv_bytes(u64 state, const void* data, usize size) {
    const u8* cursor = static_cast<const u8*>(data);
    for (usize index = 0; index < size; ++index) {
        state ^= static_cast<u64>(cursor[index]);
        state *= kFnvPrime;
    }
    return state;
}

struct Writer {
    std::vector<u8> bytes;

    void raw(const void* data, usize size) {
        const u8* cursor = static_cast<const u8*>(data);
        bytes.insert(bytes.end(), cursor, cursor + size);
    }

    void u8_value(u8 value) { bytes.push_back(value); }

    void u32_value(u32 value) {
        for (u32 shift = 0; shift < 32; shift += 8) {
            bytes.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }

    void u64_value(u64 value) {
        for (u32 shift = 0; shift < 64; shift += 8) {
            bytes.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }

    void f32_value(f32 value) {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u32_value(bits);
    }
};

struct Reader {
    std::span<const u8> bytes;
    usize cursor = 0;
    bool ok = true;

    [[nodiscard]] bool remaining(usize size) const noexcept { return ok && cursor + size <= bytes.size(); }

    u8 u8_value() {
        if (!remaining(1)) {
            ok = false;
            return 0;
        }
        return bytes[cursor++];
    }

    u32 u32_value() {
        if (!remaining(4)) {
            ok = false;
            return 0;
        }
        u32 value = 0;
        for (u32 index = 0; index < 4; ++index) {
            value |= static_cast<u32>(bytes[cursor + index]) << (index * 8);
        }
        cursor += 4;
        return value;
    }

    u64 u64_value() {
        if (!remaining(8)) {
            ok = false;
            return 0;
        }
        u64 value = 0;
        for (u32 index = 0; index < 8; ++index) {
            value |= static_cast<u64>(bytes[cursor + index]) << (index * 8);
        }
        cursor += 8;
        return value;
    }

    f32 f32_value() {
        const u32 bits = u32_value();
        f32 value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    std::span<const u8> span(usize size) {
        if (!remaining(size)) {
            ok = false;
            return {};
        }
        const std::span<const u8> result = bytes.subspan(cursor, size);
        cursor += size;
        return result;
    }
};

} // namespace

ReplayFrame replay_frame_from(const input::PlayerIntent& intent, f32 camera_yaw) {
    ReplayFrame frame;
    frame.move = intent.move;
    frame.camera_yaw = camera_yaw;
    frame.sprint = intent.sprint;
    frame.jump = intent.jump;
    frame.pause = intent.pause;
    return frame;
}

input::PlayerIntent intent_from_replay_frame(const ReplayFrame& frame) {
    input::PlayerIntent intent;
    intent.move = frame.move;
    intent.sprint = frame.sprint;
    intent.jump = frame.jump;
    intent.pause = frame.pause;
    return intent;
}

std::string_view replay_load_error_name(ReplayLoadError error) {
    switch (error) {
    case ReplayLoadError::None:
        return "none";
    case ReplayLoadError::Empty:
        return "empty";
    case ReplayLoadError::BadMagic:
        return "bad-magic";
    case ReplayLoadError::UnsupportedVersion:
        return "unsupported-version";
    case ReplayLoadError::Truncated:
        return "truncated";
    case ReplayLoadError::ChecksumMismatch:
        return "checksum-mismatch";
    case ReplayLoadError::TrailingBytes:
        return "trailing-bytes";
    }
    return "unknown";
}

void ReplayTape::reset(const ReplayHeader& header) {
    header_ = header;
    header_.version = kReplayFormatVersion;
    header_.frame_count = 0;
    frames_.clear();
    checkpoints_.clear();
    frame_hashes_.clear();
    has_frame_hashes_ = false;
    has_input_map_revision_ = false;
    input_map_revision_ = 0;
}

void ReplayTape::reserve(u64 frames, u64 checkpoints) {
    frames_.reserve(static_cast<usize>(frames));
    checkpoints_.reserve(static_cast<usize>(checkpoints));
}

void ReplayTape::record(const ReplayFrame& frame) {
    frames_.push_back(frame);
    header_.frame_count = frames_.size();
}

void ReplayTape::checkpoint(u64 tick, u64 state_hash) {
    ReplayCheckpoint entry{tick, state_hash};
    const auto existing =
        std::find_if(checkpoints_.begin(), checkpoints_.end(),
                     [tick](const ReplayCheckpoint& candidate) { return candidate.tick == tick; });
    if (existing != checkpoints_.end()) {
        *existing = entry;
        return;
    }
    checkpoints_.push_back(entry);
    std::sort(
        checkpoints_.begin(), checkpoints_.end(),
        [](const ReplayCheckpoint& left, const ReplayCheckpoint& right) { return left.tick < right.tick; });
}

bool ReplayTape::consistent() const noexcept {
    u64 previous = 0;
    for (const ReplayCheckpoint& entry : checkpoints_) {
        if (entry.tick > frames_.size()) {
            return false; // a checkpoint for a tick the tape does not contain
        }
        if (entry.tick <= previous) {
            return false;
        }
        previous = entry.tick;
    }
    return true;
}

std::vector<u8> ReplayTape::serialize() const {
    Writer writer;
    writer.raw(format::kReplayTape.bytes.data(), format::kReplayTape.size);
    writer.u32_value(kReplayFormatVersion);
    writer.u64_value(header_.seed);
    writer.u32_value(header_.tick_rate);
    writer.u32_value(header_.checkpoint_interval);
    writer.u64_value(static_cast<u64>(frames_.size()));
    writer.u64_value(static_cast<u64>(checkpoints_.size()));
    writer.u32_value(static_cast<u32>(header_.content_id.size()));
    writer.raw(header_.content_id.data(), header_.content_id.size());
    for (const ReplayFrame& frame : frames_) {
        writer.f32_value(frame.move.x);
        writer.f32_value(frame.move.y);
        writer.f32_value(frame.camera_yaw);
        u8 actions = 0;
        actions |= frame.sprint ? kSprintBit : 0u;
        actions |= frame.jump ? kJumpBit : 0u;
        actions |= frame.pause ? kPauseBit : 0u;
        writer.u8_value(actions);
    }
    for (const ReplayCheckpoint& entry : checkpoints_) {
        writer.u64_value(entry.tick);
        writer.u64_value(entry.state_hash);
    }
    if (has_frame_hashes()) {
        writer.u32_value(kReplayFrameHashMagic);
        writer.u64_value(static_cast<u64>(frame_hashes_.size()));
        for (u64 hash : frame_hashes_) {
            writer.u64_value(hash);
        }
    }
    if (has_input_map_revision_) {
        writer.u32_value(kReplayInputMapMagic);
        writer.u64_value(input_map_revision_);
    }
    if (has_rng_state_) {
        writer.u32_value(kReplayRngMagic);
        writer.u64_value(rng_state_);
    }
    const u64 checksum = fnv_bytes(kFnvOffset, writer.bytes.data(), writer.bytes.size());
    writer.u64_value(checksum);
    return std::move(writer.bytes);
}

std::optional<ReplayTape> ReplayTape::deserialize(std::span<const u8> bytes, ReplayLoadError* error,
                                                  std::string* message) {
    const auto fail = [error, message](ReplayLoadError code, const std::string& text) {
        if (error != nullptr) {
            *error = code;
        }
        if (message != nullptr) {
            *message = text;
        }
        return std::nullopt;
    };

    constexpr usize kMinimum = 4u + 4u + 8u + 4u + 4u + 8u + 8u + 4u + 8u;
    if (bytes.empty()) {
        return fail(ReplayLoadError::Empty, "replay tape is empty");
    }
    if (bytes.size() < kMinimum) {
        return fail(ReplayLoadError::Truncated, "replay tape is shorter than its header");
    }
    if (!std::equal(format::kReplayTape.bytes.begin(),
                    format::kReplayTape.bytes.begin() + format::kReplayTape.size, bytes.begin())) {
        return fail(ReplayLoadError::BadMagic, "replay tape magic mismatch");
    }

    const u64 stored_checksum = [&bytes] {
        u64 value = 0;
        for (u32 index = 0; index < 8; ++index) {
            value |= static_cast<u64>(bytes[bytes.size() - 8 + index]) << (index * 8);
        }
        return value;
    }();
    const u64 actual = fnv_bytes(kFnvOffset, bytes.data(), bytes.size() - 8);
    if (stored_checksum != actual) {
        // Checked before any field is trusted: a flipped byte in the frame count
        // would otherwise ask the reader to allocate an arbitrary amount.
        return fail(ReplayLoadError::ChecksumMismatch, "replay tape checksum mismatch");
    }

    Reader reader{bytes.first(bytes.size() - 8)};
    (void)reader.span(format::kReplayTape.size);
    const u32 version = reader.u32_value();
    if (version < 1u || version > kReplayFormatVersion) {
        return fail(ReplayLoadError::UnsupportedVersion,
                    "unsupported replay version " + std::to_string(version));
    }

    ReplayTape tape;
    tape.header_.version = version;
    tape.header_.seed = reader.u64_value();
    tape.header_.tick_rate = reader.u32_value();
    tape.header_.checkpoint_interval = reader.u32_value();
    const u64 frame_count = reader.u64_value();
    const u64 checkpoint_count = reader.u64_value();
    const u32 content_length = reader.u32_value();
    const std::span<const u8> content = reader.span(content_length);
    if (!reader.ok) {
        return fail(ReplayLoadError::Truncated, "replay tape is truncated inside its header");
    }
    tape.header_.content_id.assign(reinterpret_cast<const char*>(content.data()), content.size());

    // Bounds before allocation: the counts must fit what is actually left.
    const u64 available = reader.bytes.size() - reader.cursor;
    if (frame_count > available / kFrameBytes ||
        checkpoint_count > (available - frame_count * kFrameBytes) / 16u) {
        return fail(ReplayLoadError::Truncated, "replay tape frame or checkpoint count exceeds the image");
    }

    tape.frames_.resize(static_cast<usize>(frame_count));
    for (ReplayFrame& frame : tape.frames_) {
        frame.move.x = reader.f32_value();
        frame.move.y = reader.f32_value();
        frame.camera_yaw = reader.f32_value();
        const u8 actions = reader.u8_value();
        frame.sprint = (actions & kSprintBit) != 0;
        frame.jump = (actions & kJumpBit) != 0;
        frame.pause = (actions & kPauseBit) != 0;
    }
    tape.checkpoints_.resize(static_cast<usize>(checkpoint_count));
    for (ReplayCheckpoint& entry : tape.checkpoints_) {
        entry.tick = reader.u64_value();
        entry.state_hash = reader.u64_value();
    }
    if (!reader.ok) {
        return fail(ReplayLoadError::Truncated, "replay tape is truncated");
    }
    // v2 appends optional trailing sections after the checkpoints, each tagged
    // with a u32 magic. Missing sections keep the v1 behavior. Loop so a tape can
    // carry frame hashes AND an RNG word in either order.
    while (reader.cursor != reader.bytes.size()) {
        if (version < 2u) {
            return fail(ReplayLoadError::TrailingBytes, "replay tape has trailing bytes");
        }
        const u32 magic = reader.u32_value();
        if (!reader.ok) {
            return fail(ReplayLoadError::Truncated, "replay tape trailing section is truncated");
        }
        if (magic == kReplayRngMagic) {
            const u64 state = reader.u64_value();
            if (!reader.ok) {
                return fail(ReplayLoadError::Truncated, "replay RNG section is truncated");
            }
            tape.set_rng_state(state);
        } else if (magic == kReplayInputMapMagic) {
            const u64 revision = reader.u64_value();
            if (!reader.ok) {
                return fail(ReplayLoadError::Truncated, "replay input map section is truncated");
            }
            tape.set_input_map_revision(revision);
        } else if (magic == kReplayFrameHashMagic) {
            const u64 count = reader.u64_value();
            if (!reader.ok || count > tape.frames_.size() ||
                count > (reader.bytes.size() - reader.cursor) / 8u) {
                return fail(ReplayLoadError::Truncated, "replay frame hash section exceeds the image");
            }
            tape.frame_hashes_.resize(static_cast<usize>(count));
            for (u64& hash : tape.frame_hashes_) {
                hash = reader.u64_value();
            }
            if (!reader.ok) {
                return fail(ReplayLoadError::Truncated, "replay frame hash section is truncated");
            }
            tape.has_frame_hashes_ = true;
        } else {
            return fail(ReplayLoadError::BadMagic, "replay trailing section has an unknown magic");
        }
    }
    if (!tape.consistent()) {
        return fail(ReplayLoadError::Truncated, "replay tape checkpoints do not match its frames");
    }
    tape.header_.frame_count = tape.frames_.size();
    if (error != nullptr) {
        *error = ReplayLoadError::None;
    }
    return tape;
}
u64 ReplayTape::checksum() const {
    const std::vector<u8> bytes = serialize();
    return fnv_bytes(kFnvOffset, bytes.data(), bytes.size());
}

bool ReplayTape::save(const std::filesystem::path& path, std::string* error) const {
    const std::vector<u8> bytes = serialize();
    // The tape is a binary image, but save_io already owns atomic writes with a
    // backup, and it is byte-safe: it only ever moves bytes through a string_view.
    const std::string_view view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return save_io::write_atomic(path, view, error);
}

bool ReplayTape::load(const std::filesystem::path& path, ReplayLoadError* error, std::string* message) {
    std::string text;
    if (!save_io::read_text(path, text, message)) {
        if (error != nullptr) {
            *error = ReplayLoadError::Empty;
        }
        return false;
    }
    const std::span<const u8> bytes(reinterpret_cast<const u8*>(text.data()), text.size());
    const auto loaded = deserialize(bytes, error, message);
    if (!loaded.has_value()) {
        return false;
    }
    *this = *loaded;
    return true;
}

std::optional<ReplayDivergence> verify_replay(const ReplayTape& tape, const ReplayAdvance& advance,
                                              const ReplayStateHash& state_hash,
                                              u64 buffered_frames) {
    const std::span<const ReplayFrame> frames = tape.frames();
    const std::span<const ReplayCheckpoint> checkpoints = tape.checkpoints();
    if (!tape.consistent()) {
        return std::nullopt;
    }
    if (!advance || !state_hash) {
        // No world to step and no state to hash yet. A short, finished replay is
        // usually fully buffered before its first packet is due (a local file
        // streams in one pass), so the wait for data is skipped once every frame
        // is queued. Otherwise the caller is told to wait,
        // exactly as before.
        if (buffered_frames == 0u || !tape.fully_buffered(buffered_frames)) {
            return std::nullopt;
        }
        // Everything the tape holds is already queued: nothing can be added, so
        // walking it is safe even without a live world.
    }

    const bool per_frame = tape.has_frame_hashes();
    const std::span<const u64> frame_hashes = tape.frame_hashes();
    usize next = 0;
    for (usize index = 0; index < frames.size(); ++index) {
        if (advance) {
            advance(frames[index]);
        }
        const u64 tick = index + 1u;
        // Per-frame hashes narrow divergence detection to one tick. The
        // checkpoint comparison below still runs for tapes that also carry one.
        if (per_frame && state_hash) {
            const u64 reproduced = state_hash();
            if (reproduced != frame_hashes[index]) {
                return ReplayDivergence{tick, frame_hashes[index], reproduced};
            }
        }
        // Checkpoints are sorted, so only a run ending at this tick can match.
        while (next < checkpoints.size() && checkpoints[next].tick < tick) {
            ++next;
        }
        if (next < checkpoints.size() && checkpoints[next].tick == tick && state_hash) {
            const u64 reproduced = state_hash();
            if (reproduced != checkpoints[next].state_hash) {
                return ReplayDivergence{checkpoints[next].tick, checkpoints[next].state_hash, reproduced};
            }
            ++next;
        }
    }
    return std::nullopt;
}

} // namespace whale::game

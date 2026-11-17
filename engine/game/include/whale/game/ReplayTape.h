#pragma once

// Deterministic replay: a tape of the intents a session consumed plus a state
// hash at every checkpoint.
//
// The contract is stronger than "the same inputs give a similar result". A tape
// records the *exact* intent values that the fixed tick saw - after gameplay
// scripts had their turn, not before - and the hash at each checkpoint is taken
// over the raw bits of the simulated floats (see WorldStateHash.h). Replaying the
// tape must reproduce every checkpoint bit for bit; the first checkpoint that
// differs is reported with its tick, so a divergence is a number to bisect
// rather than a feeling that something drifted.
//
// This is deliberately not a network prediction rollback buffer and not a save
// file: a tape carries inputs only. Reconstructing the world is the caller's job,
// which is what makes the tape usable for a bug report - the seed, the scene id
// and the inputs are exactly the state a reproducer needs.

#include "whale/core/Config.h"
#include "whale/input/PlayerIntent.h"

#include <array>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whale::game {

// v1: magic, header, fixed 13-byte input frames, (tick, hash) checkpoints, FNV-1a
// trailer over the whole image.
inline constexpr u32 kReplayFormatVersion = 2;
inline constexpr u32 kReplayRngMagic = 0x524E4731u; // "RNG1"

// Recorded intent, identically shaped to what GameWorld::tick consumes. The
// camera yaw is part of the input because headless input uses the player's facing
// and the sample uses the camera's, and that difference changes the simulation.
struct ReplayFrame {
    Vec2 move{};
    f32 camera_yaw = 0.0f;
    bool sprint = false;
    bool jump = false;
    bool pause = false;

    // Vec2 has no operator==, so compare the fields rather than defaulting.
    [[nodiscard]] bool operator==(const ReplayFrame& other) const noexcept {
        return move.x == other.move.x && move.y == other.move.y && camera_yaw == other.camera_yaw &&
               sprint == other.sprint && jump == other.jump && pause == other.pause;
    }
};

[[nodiscard]] ReplayFrame replay_frame_from(const input::PlayerIntent& intent, f32 camera_yaw);
[[nodiscard]] input::PlayerIntent intent_from_replay_frame(const ReplayFrame& frame);

// `tick` is replay-relative: the number of tape frames applied so far (1-based),
// not the world's own tick counter. A tape recorded after restoring a save at tick
// 4000 therefore still starts at checkpoint tick 60, and the same tape replays
// against a fresh world.
struct ReplayCheckpoint {
    u64 tick = 0;
    u64 state_hash = 0;

    [[nodiscard]] bool operator==(const ReplayCheckpoint&) const = default;
};

struct ReplayHeader {
    u32 version = kReplayFormatVersion;
    // World seed the session started from. A tape with a zero seed still replays,
    // it just cannot recreate the world for you.
    u64 seed = 0;
    u32 tick_rate = 60;
    // Scene/content identity, so a tape replayed against different content fails
    // loudly instead of diverging at tick 900.
    std::string content_id;
    // Ticks between checkpoints. 0 means "checkpoints are explicit".
    u32 checkpoint_interval = 60;
    u64 frame_count = 0;
};

// The first checkpoint a replay did not reproduce.
struct ReplayDivergence {
    u64 tick = 0;
    u64 recorded = 0;
    u64 reproduced = 0;
};

enum class ReplayLoadError {
    None,
    Empty,
    BadMagic,
    UnsupportedVersion,
    Truncated,
    ChecksumMismatch,
    TrailingBytes,
};

[[nodiscard]] std::string_view replay_load_error_name(ReplayLoadError error);

class ReplayTape {
public:
    ReplayTape() = default;

    void reset(const ReplayHeader& header);

    // Recording. `record` appends one tick; `checkpoint` pins the hash for the
    // tick *after* the frame that was just recorded. Recording the same tick twice
    // replaces the earlier checkpoint, so a re-recorded session does not produce a
    // tape the verifier cannot walk.
    void reserve(u64 frames, u64 checkpoints);
    void record(const ReplayFrame& frame);
    void checkpoint(u64 tick, u64 state_hash);

    [[nodiscard]] const ReplayHeader& header() const noexcept { return header_; }
    [[nodiscard]] ReplayHeader& header() noexcept { return header_; }
    [[nodiscard]] std::span<const ReplayFrame> frames() const noexcept { return frames_; }
    [[nodiscard]] std::span<const ReplayCheckpoint> checkpoints() const noexcept { return checkpoints_; }
    [[nodiscard]] u64 frame_count() const noexcept { return frames_.size(); }
    [[nodiscard]] bool empty() const noexcept { return frames_.empty(); }

    // v2: optional RNG resume state, appended after checkpoints so a replay can
    // restore the exact stream at the start of the tape.
    void set_rng_state(u64 state) noexcept {
        rng_state_ = state;
        has_rng_state_ = true;
    }
    [[nodiscard]] u64 rng_state() const noexcept { return rng_state_; }
    [[nodiscard]] bool has_rng_state() const noexcept { return has_rng_state_; }

    // v2: optional per-tick state hashes. When present, `verify_replay` compares
    // the state hash at EVERY tick instead of only at checkpoints, narrowing the
    // divergence resolution from the checkpoint interval to one tick. Off by
    // default (checkpoint-only verification) so v1 tapes keep their behavior.
    // `tick` is 1-based; setting a tick out of range or twice is ignored.
    void record_frame_hash(u64 tick, u64 hash) {
        if (tick == 0u || tick > frames_.size()) {
            return;
        }
        const usize index = static_cast<usize>(tick - 1u);
        if (frame_hashes_.size() < frames_.size()) {
            frame_hashes_.resize(frames_.size(), 0u);
        }
        // Only one hash per tick; re-recording the same tick replaces it.
        frame_hashes_[index] = hash;
        has_frame_hashes_ = true;
    }
    [[nodiscard]] bool has_frame_hashes() const noexcept {
        return has_frame_hashes_ && frame_hashes_.size() == frames_.size();
    }
    [[nodiscard]] std::span<const u64> frame_hashes() const noexcept { return frame_hashes_; }

    // v2: optional fingerprint of the input map revision used while recording.
    // A changed binding/sensitivity revision changes the meaning of the same
    // PlayerIntent, so a verifier can reject a tape replayed against different
    // input settings instead of reporting a false divergence.
    void set_input_map_revision(u64 revision) noexcept {
        input_map_revision_ = revision;
        has_input_map_revision_ = true;
    }
    [[nodiscard]] u64 input_map_revision() const noexcept { return input_map_revision_; }
    [[nodiscard]] bool has_input_map_revision() const noexcept { return has_input_map_revision_; }

    // Opt-in fully-buffered replay skip.
    //
    // (a short, finished replay
    // fully buffered before its first packet is due must not stall on frame 0)
    // Whale has no streamer, no data
    // chunks and no archive, so the analogue is: the tape's recorded frame count
    // is the replay's total length, the caller reports how many frames it has
    // already buffered, and a host that supplies that count is allowed to step
    // past a frame it has no data for once everything is queued and the tape has
    // reached its end.
    //
    // Default off, so `verify_replay` keeps its v1 behavior of refusing to run
    // without advance/state_hash.
    [[nodiscard]] bool fully_buffered(u64 buffered_frames) const noexcept {
        return buffered_frames != 0u && buffered_frames >= static_cast<u64>(frames_.size()) &&
               !frames_.empty();
    }
    [[nodiscard]] bool at_end(usize frames_applied) const noexcept {
        return frames_applied >= frames_.size();
    }
    // Test/tooling seam: replaces one captured hash (used to inject a
    // divergence at an exact tick). Returns false for an invalid tick.
    bool set_frame_hash_at(u64 tick, u64 hash) {
        if (!has_frame_hashes() || tick == 0u || tick > frame_hashes_.size()) {
            return false;
        }
        frame_hashes_[static_cast<usize>(tick - 1u)] = hash;
        return true;
    }
    // True when every checkpoint tick is inside the tape and they are strictly
    // increasing, which is what the verifier walks.
    [[nodiscard]] bool consistent() const noexcept;

    // Whole-image checksum, so a tape can be compared without comparing bytes.
    [[nodiscard]] u64 checksum() const;

    [[nodiscard]] std::vector<u8> serialize() const;
    static std::optional<ReplayTape> deserialize(std::span<const u8> bytes, ReplayLoadError* error = nullptr,
                                                 std::string* message = nullptr);

    [[nodiscard]] bool save(const std::filesystem::path& path, std::string* error = nullptr) const;
    [[nodiscard]] bool load(const std::filesystem::path& path, ReplayLoadError* error = nullptr,
                            std::string* message = nullptr);

private:
    ReplayHeader header_{};
    std::vector<ReplayFrame> frames_;
    std::vector<ReplayCheckpoint> checkpoints_;
    u64 rng_state_ = 0;
    bool has_rng_state_ = false;
    std::vector<u64> frame_hashes_;
    bool has_frame_hashes_ = false;
    u64 input_map_revision_ = 0;
    bool has_input_map_revision_ = false;
};

// Steps a world through `tape` and compares the checkpoints.
//
// `advance` consumes one frame (it is expected to perform exactly one fixed tick),
// `state_hash` returns the current hash. The tape is consumed in order; a
// checkpoint at tick `t` is compared after the frame for tick `t - 1` was
// advanced, because a checkpoint describes the state *after* that tick.
//
// `buffered_frames` is how many tape frames the caller has already read. It is
// only consulted when `advance`/`state_hash` are null (no data yet): the wait is
// then skipped for a short, finished replay that is already fully buffered,
// instead of stalling on frame 0.
using ReplayAdvance = std::function<void(const ReplayFrame&)>;
using ReplayStateHash = std::function<u64()>;

[[nodiscard]] std::optional<ReplayDivergence>
verify_replay(const ReplayTape& tape, const ReplayAdvance& advance, const ReplayStateHash& state_hash,
              u64 buffered_frames = 0);

} // namespace whale::game

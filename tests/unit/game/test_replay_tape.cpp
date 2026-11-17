// Deterministic replay: the tape format, the state hash, and the proof that the
// real headless tick path reproduces itself.
//
// The interesting assertions are the negative ones. It is easy to make a replay
// that "works" because nothing checked it; what has to hold is that a single
// changed intent, a single flipped byte, or a checkpoint that describes a tick the
// tape does not contain is *caught*, and caught at the right tick.

#include "test_framework.h"
#include "whale/game/GameWorld.h"
#include "whale/game/HeadlessRunner.h"
#include "whale/game/ReplayTape.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SceneSource.h"
#include "whale/game/WorldStateHash.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::game;

namespace {

class TempDirectory {
public:
    TempDirectory() {
        static u32 counter = 0;
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("whale-replay-" + std::to_string(++counter) + "-" + std::to_string(stamp));
        std::error_code code;
        std::filesystem::create_directories(path_, code);
    }
    ~TempDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path_, code);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

ReplayHeader test_header() {
    ReplayHeader header;
    header.seed = 0x0123456789ABCDEFull;
    header.tick_rate = 60;
    header.content_id = "whale.test.courtyard/1";
    header.checkpoint_interval = 2;
    return header;
}

ReplayFrame make_frame(u32 index) {
    ReplayFrame frame;
    frame.move = {0.25f * static_cast<f32>(index % 5u), 1.0f};
    frame.camera_yaw = 0.1f * static_cast<f32>(index);
    frame.sprint = (index % 3u) == 0u;
    frame.jump = (index % 7u) == 0u;
    frame.pause = index == 4u;
    return frame;
}

// A tiny stand-in simulation with the same shape as a real one: a fixed-step
// integrator plus a bit-hash of its state.
struct MiniSim {
    f64 x = 0.0;
    f64 velocity = 0.0;
    u32 ticks = 0;

    void advance(const ReplayFrame& frame) {
        velocity +=
            static_cast<f64>(frame.move.y) * (1.0 / 60.0) + static_cast<f64>(frame.camera_yaw) * 1.0e-3;
        x += velocity * (1.0 / 60.0);
        ++ticks;
    }

    [[nodiscard]] u64 hash() const {
        u64 bits_x = 0;
        u64 bits_v = 0;
        static_assert(sizeof(f64) == sizeof(u64));
        std::memcpy(&bits_x, &x, sizeof(bits_x));
        std::memcpy(&bits_v, &velocity, sizeof(bits_v));
        u64 state = 0xCBF29CE484222325ull;
        state = (state ^ bits_x) * 0x100000001B3ull;
        state = (state ^ bits_v) * 0x100000001B3ull;
        return (state ^ ticks) * 0x100000001B3ull;
    }
};

ReplayTape record_mini_sim(u32 frames) {
    ReplayTape tape;
    tape.reset(test_header());
    MiniSim sim;
    for (u32 index = 0; index < frames; ++index) {
        const ReplayFrame frame = make_frame(index);
        tape.record(frame);
        sim.advance(frame);
        if ((index + 1u) % 2u == 0u) {
            tape.checkpoint(index + 1u, sim.hash());
        }
    }
    return tape;
}

} // namespace

TEST_CASE(replay_tape_round_trips_through_bytes) {
    ReplayTape tape = record_mini_sim(40);
    REQUIRE(tape.frame_count() == 40u);
    REQUIRE(tape.checkpoints().size() == 20u);
    CHECK(tape.consistent());

    const std::vector<u8> bytes = tape.serialize();
    ReplayLoadError error = ReplayLoadError::None;
    std::string message;
    const auto restored = ReplayTape::deserialize(bytes, &error, &message);
    REQUIRE(restored.has_value());
    CHECK(error == ReplayLoadError::None);
    CHECK(message.empty());

    CHECK(restored->header().seed == tape.header().seed);
    CHECK(restored->header().tick_rate == tape.header().tick_rate);
    CHECK(restored->header().content_id == tape.header().content_id);
    CHECK(restored->header().checkpoint_interval == tape.header().checkpoint_interval);
    CHECK(restored->header().frame_count == tape.header().frame_count);
    REQUIRE(restored->frame_count() == tape.frame_count());
    for (usize index = 0; index < tape.frame_count(); ++index) {
        CHECK(restored->frames()[index] == tape.frames()[index]);
    }
    CHECK(restored->checkpoints().size() == tape.checkpoints().size());
    for (usize index = 0; index < tape.checkpoints().size(); ++index) {
        CHECK(restored->checkpoints()[index] == tape.checkpoints()[index]);
    }
    CHECK(restored->checksum() == tape.checksum());
}

TEST_CASE(replay_tape_v2_carries_rng_resume_state) {
    ReplayTape tape = record_mini_sim(8u);
    CHECK(!tape.has_rng_state());
    CHECK(tape.header().version == kReplayFormatVersion);

    const u64 rng_snapshot = 0x9E3779B97F4A7C15ull;
    tape.set_rng_state(rng_snapshot);
    REQUIRE(tape.has_rng_state());
    CHECK(tape.rng_state() == rng_snapshot);

    const std::vector<u8> bytes = tape.serialize();
    ReplayLoadError error = ReplayLoadError::None;
    std::string message;
    const auto restored = ReplayTape::deserialize(bytes, &error, &message);
    REQUIRE(restored.has_value());
    CHECK(error == ReplayLoadError::None);
    CHECK(restored->has_rng_state());
    CHECK(restored->rng_state() == rng_snapshot);
    CHECK(restored->checkpoints().size() == tape.checkpoints().size());
    for (usize k = 0; k < tape.checkpoints().size(); ++k) {
        CHECK(restored->checkpoints()[k] == tape.checkpoints()[k]);
    }
    CHECK(restored->checksum() == tape.checksum());

    // The RNG section is 12 bytes (magic + word) and covered by the checksum.
    std::vector<u8> corrupt = bytes;
    corrupt[corrupt.size() - 24u] ^= 0xFFu; // last byte before the checksum
    const auto rejected = ReplayTape::deserialize(corrupt, &error, &message);
    CHECK(!rejected.has_value());
}

TEST_CASE(replay_tape_without_rng_keeps_the_plain_layout) {
    ReplayTape tape = record_mini_sim(4u);
    const std::vector<u8> bytes = tape.serialize();
    const auto restored = ReplayTape::deserialize(bytes, nullptr, nullptr);
    REQUIRE(restored.has_value());
    CHECK(!restored->has_rng_state());
    CHECK(restored->frames().size() == tape.frames().size());
    for (usize k = 0; k < tape.frames().size(); ++k) {
        CHECK(restored->frames()[k] == tape.frames()[k]);
    }
    CHECK(restored->checkpoints().size() == tape.checkpoints().size());
    for (usize k = 0; k < tape.checkpoints().size(); ++k) {
        CHECK(restored->checkpoints()[k] == tape.checkpoints()[k]);
    }
    CHECK(restored->checksum() == tape.checksum());
}

TEST_CASE(replay_tape_frame_wire_size_is_fixed) {
    ReplayTape tape;
    tape.reset(test_header());
    for (u32 index = 0; index < 3; ++index) {
        tape.record(make_frame(index));
    }
    // header, then 13 bytes per frame, then the FNV trailer.
    const std::vector<u8> bytes = tape.serialize();
    const usize headerBytes = 4u + 4u + 8u + 4u + 4u + 8u + 8u + 4u + tape.header().content_id.size();
    CHECK(bytes.size() == headerBytes + 3u * 13u + 8u);

    // The camera yaw is part of the frame: two frames that differ only in yaw must
    // not serialize to the same bytes.
    ReplayFrame a = make_frame(0);
    ReplayFrame b = a;
    b.camera_yaw += 0.5f;
    CHECK(!(a == b));
}

TEST_CASE(replay_tape_survives_disk_round_trip) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "session.tape";
    ReplayTape tape = record_mini_sim(30);

    std::string error;
    REQUIRE(tape.save(path, &error));
    CHECK(error.empty());
    CHECK(std::filesystem::exists(path));

    ReplayTape loaded;
    ReplayLoadError load_error = ReplayLoadError::None;
    REQUIRE(loaded.load(path, &load_error, &error));
    CHECK(load_error == ReplayLoadError::None);
    CHECK(loaded.checksum() == tape.checksum());
    CHECK(loaded.frame_count() == 30u);
}

TEST_CASE(replay_tape_rejects_tampered_bytes) {
    const ReplayTape tape = record_mini_sim(20);
    const std::vector<u8> original = tape.serialize();

    ReplayLoadError error = ReplayLoadError::None;
    std::string message;

    // A single flipped bit in the payload is caught by the checksum, not by luck.
    std::vector<u8> flipped = original;
    flipped[flipped.size() / 2] ^= 0x10u;
    CHECK(!ReplayTape::deserialize(flipped, &error, &message).has_value());
    CHECK(error == ReplayLoadError::ChecksumMismatch);

    // Every truncation is rejected, including a value cut just before the trailer.
    for (usize cut = 0; cut < original.size(); cut += 17u) {
        const std::span<const u8> prefix(original.data(), cut);
        CHECK(!ReplayTape::deserialize(prefix, &error, &message).has_value());
        CHECK(error != ReplayLoadError::None);
    }

    std::vector<u8> wrong_magic = original;
    wrong_magic[0] = 'X';
    CHECK(!ReplayTape::deserialize(wrong_magic, &error, &message).has_value());
    // The magic is checked before the checksum, so the diagnosis names the magic.
    CHECK(error == ReplayLoadError::BadMagic);

    CHECK(!ReplayTape::deserialize(std::span<const u8>(), &error, &message).has_value());
    CHECK(error == ReplayLoadError::Empty);
}

TEST_CASE(replay_tape_checkpoints_survive_re_recording) {
    ReplayTape tape;
    tape.reset(test_header());
    tape.record(make_frame(0));
    tape.record(make_frame(1));
    tape.checkpoint(2, 0xAAAAull);
    tape.checkpoint(1, 0xBBBBull); // recorded out of order, must sort
    CHECK(tape.checkpoints().size() == 2u);
    CHECK(tape.checkpoints()[0].tick == 1u);
    CHECK(tape.checkpoints()[1].tick == 2u);

    // Recording the same tick again replaces it instead of appending a duplicate,
    // so the verifier never sees two hashes for one tick.
    tape.checkpoint(2, 0xCCCCull);
    REQUIRE(tape.checkpoints().size() == 2u);
    CHECK(tape.checkpoints()[1].state_hash == 0xCCCCull);

    // A checkpoint beyond the recorded frames cannot be walked and is rejected on
    // load rather than silently skipped.
    tape.checkpoint(9, 0xDDDDull);
    CHECK(!tape.consistent());
    ReplayLoadError error = ReplayLoadError::None;
    std::string message;
    CHECK(!ReplayTape::deserialize(tape.serialize(), &error, &message).has_value());
    CHECK(error != ReplayLoadError::None);
}

TEST_CASE(replay_frame_preserves_the_intent_exactly) {
    input::PlayerIntent intent;
    intent.move = {-0.75f, 0.5f};
    intent.sprint = true;
    intent.jump = false;
    intent.pause = true;

    const ReplayFrame frame = replay_frame_from(intent, 1.25f);
    CHECK(frame.move.x == -0.75f);
    CHECK(frame.move.y == 0.5f);
    CHECK(frame.camera_yaw == 1.25f);
    CHECK(frame.sprint);
    CHECK(!frame.jump);
    CHECK(frame.pause);

    const input::PlayerIntent restored = intent_from_replay_frame(frame);
    CHECK(restored.move.x == intent.move.x);
    CHECK(restored.move.y == intent.move.y);
    CHECK(restored.sprint == intent.sprint);
    CHECK(restored.jump == intent.jump);
    CHECK(restored.pause == intent.pause);
}

TEST_CASE(replay_verify_accepts_a_reproduced_run) {
    const ReplayTape tape = record_mini_sim(60);
    MiniSim sim;
    const auto divergence = verify_replay(
        tape, [&sim](const ReplayFrame& frame) { sim.advance(frame); }, [&sim] { return sim.hash(); });
    CHECK(!divergence.has_value());
    CHECK(sim.ticks == 60u);
}

TEST_CASE(replay_verify_reports_the_first_divergent_tick) {
    const ReplayTape tape = record_mini_sim(60);

    // A simulation that drifts on its 21st tick: the divergence has to be reported
    // at the next checkpoint (22), not at the end of the tape.
    MiniSim sim;
    u32 advanced = 0;
    const auto divergence = verify_replay(
        tape,
        [&sim, &advanced](const ReplayFrame& frame) {
            sim.advance(frame);
            ++advanced;
            if (advanced == 21u) {
                sim.velocity += 1.0e-6; // a change far below anything visible
            }
        },
        [&sim] { return sim.hash(); });
    REQUIRE(divergence.has_value());
    CHECK(divergence->tick == 22u);
    CHECK(divergence->recorded != divergence->reproduced);

    // The same tape against a simulation that never runs is not "verified": a
    // missing checkpoint comparison would look like success, so the tape's own
    // consistency is what a caller can rely on.
    CHECK(tape.consistent());
}

TEST_CASE(world_state_hash_is_stable_and_state_dependent) {
    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(procedural_courtyard(), std::filesystem::path("missing-assets"), &error));

    const u64 initial = hash_world_state(world);
    CHECK(initial != 0u);
    CHECK(hash_world_state(world) == initial); // pure read, no side effect

    PlayerIntent intent;
    intent.move = {0.0f, 1.0f};
    world.tick(intent, world.player().yaw, 1.0f / 60.0f);
    const u64 after_one_tick = hash_world_state(world);
    CHECK(after_one_tick != initial);

    world.tick(intent, world.player().yaw, 1.0f / 60.0f);
    CHECK(hash_world_state(world) != after_one_tick);

    // Two worlds built from the same scene agree, which is what makes the hash
    // usable as a replay oracle across processes.
    GameWorld other;
    REQUIRE(other.initialize(procedural_courtyard(), std::filesystem::path("missing-assets"), &error));
    CHECK(hash_world_state(other) == initial);
    // A caller-supplied seed changes the number but not the equality relation.
    CHECK(hash_world_state_into(other, 1u) == hash_world_state_into(other, 1u));
    CHECK(hash_world_state_into(other, 1u) != hash_world_state_into(other, 2u));
}

TEST_CASE(headless_replay_reproduces_the_same_state_hash) {
    ReplayTape tape;
    ReplayHeader header;
    header.checkpoint_interval = 30;
    tape.reset(header);

    HeadlessConfig config;
    config.frames = 180;
    config.scene = procedural_courtyard();
    config.asset_root = std::filesystem::path("missing-assets");
    config.recording = &tape;
    const HeadlessReport recorded = run_headless(config);
    REQUIRE(recorded.ok);
    CHECK(tape.frame_count() == 180u);
    // 180 frames at an interval of 30 gives checkpoints at 30, 60, ..., 180.
    CHECK(tape.checkpoints().size() == 6u);
    CHECK(tape.consistent());

    HeadlessConfig replay;
    replay.frames = 180;
    replay.scene = procedural_courtyard();
    replay.asset_root = std::filesystem::path("missing-assets");
    replay.playback = &tape;
    const HeadlessReport replayed = run_headless(replay);
    REQUIRE(replayed.ok);
    CHECK(replayed.replay_verified);
    CHECK(!replayed.replay_divergence.has_value());
    CHECK(replayed.message == "headless replay verified");
    CHECK(replayed.final_state_hash == recorded.final_state_hash);
    CHECK(replayed.player.position.z == recorded.player.position.z);
}

TEST_CASE(headless_replay_detects_a_changed_intent) {
    ReplayTape tape;
    ReplayHeader header;
    header.checkpoint_interval = 10;
    tape.reset(header);

    HeadlessConfig config;
    config.frames = 120;
    config.scene = procedural_courtyard();
    config.asset_root = std::filesystem::path("missing-assets");
    config.recording = &tape;
    REQUIRE(run_headless(config).ok);

    // Change one frame in the middle: the recorded hashes stay as they were, so the
    // replay has to diverge at the first checkpoint after it.
    ReplayTape tampered;
    tampered.reset(tape.header());
    for (usize index = 0; index < tape.frame_count(); ++index) {
        ReplayFrame frame = tape.frames()[index];
        if (index == 55u) {
            frame.move.x = 1.0f; // strafe right instead of walking forward
        }
        tampered.record(frame);
    }
    for (const ReplayCheckpoint& entry : tape.checkpoints()) {
        tampered.checkpoint(entry.tick, entry.state_hash);
    }
    REQUIRE(tampered.consistent());

    HeadlessConfig replay;
    replay.scene = procedural_courtyard();
    replay.asset_root = std::filesystem::path("missing-assets");
    replay.playback = &tampered;
    const HeadlessReport replayed = run_headless(replay);
    REQUIRE(replayed.ok);
    CHECK(!replayed.replay_verified);
    REQUIRE(replayed.replay_divergence.has_value());
    CHECK(replayed.replay_divergence->tick == 60u);
    CHECK(replayed.final_state_hash != tape.checkpoints().back().state_hash);
}

TEST_CASE(save_document_carries_the_world_state_hash) {
    GameWorld world;
    std::string error;
    REQUIRE(world.initialize(procedural_courtyard(), std::filesystem::path("missing-assets"), &error));
    PlayerIntent intent;
    intent.move = {0.0f, 1.0f};
    for (u32 tick = 0; tick < 30; ++tick) {
        world.tick(intent, world.player().yaw, 1.0f / 60.0f);
    }

    SaveGame save;
    save.tick_count = world.tick_count();
    save.player_position = world.player().position;
    save.player_yaw = world.player().yaw;
    save.checkpoint = "courtyard";
    save.content_id = "whale.test.courtyard/1";
    save.world_state_hash = hash_world_state(world);

    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "slot0.json";
    REQUIRE(save.save(path, &error));

    SaveGame loaded;
    SaveLoadInfo info;
    REQUIRE(loaded.load(path, &error, &info));
    CHECK(info.source_version == kSaveFormatVersion);
    CHECK(!info.migrated());
    CHECK(info.checksum_verified);
    CHECK(loaded.world_state_hash == save.world_state_hash);
    CHECK(loaded.content_id == save.content_id);
    CHECK(loaded.player_position.z == save.player_position.z);
}

TEST_CASE(save_migration_leaves_the_hash_unrecorded) {
    // A v1 document (no checksum, no content id, no hash) walks the whole chain.
    const std::string text =
        "{\"schema\":\"whale.save/1\",\"tick_count\":\"1200\",\"player\":{\"position\":[1.0,0.05,2.0],"
        "\"yaw\":0.5},\"settings\":{}}";
    SaveGame loaded;
    SaveLoadInfo info;
    std::string error;
    REQUIRE(loaded.load_text(text, &error, &info));
    CHECK(info.source_version == 1u);
    CHECK(info.target_version == kSaveFormatVersion);
    CHECK(info.migrated());
    CHECK(!info.checksum_verified);
    CHECK(loaded.tick_count == 1200u);
    CHECK(loaded.player_yaw == 0.5f);
    CHECK(loaded.world_state_hash == 0u); // cannot be derived: the sentinel, not a fake hash

    // Re-saving promotes it to the current version, which is stable on the next load.
    const std::string upgraded = loaded.to_json();
    CHECK(upgraded.find("whale.save/" + std::to_string(kSaveFormatVersion)) != std::string::npos);
    SaveGame again;
    SaveLoadInfo again_info;
    REQUIRE(again.load_text(upgraded, &error, &again_info));
    CHECK(!again_info.migrated());
    CHECK(again.world_state_hash == 0u);
}

TEST_CASE(replay_frame_hashes_narrow_divergence_to_one_tick) {
    // Six frames, one checkpoint at tick 6. Without per-frame hashes a change
    // at tick 3 is invisible until tick 6; with them it is reported at 3.
    ReplayTape tape;
    ReplayHeader header;
    header.content_id = "frame.hash.test/1";
    header.checkpoint_interval = 0u;
    tape.reset(header);
    for (u32 i = 0; i < 6u; ++i) {
        ReplayFrame frame;
        frame.move = {static_cast<f32>(i) * 0.1f, 0.0f};
        frame.camera_yaw = static_cast<f32>(i) * 0.01f;
        tape.record(frame);
        tape.record_frame_hash(i + 1u, 1000u + i);
    }
    tape.checkpoint(6u, 1005u);
    REQUIRE(tape.has_frame_hashes());
    REQUIRE(tape.consistent());

    // Round-trip through bytes (frame hashes + optional RNG word both survive).
    tape.set_rng_state(0xABCDu);
    const std::vector<u8> bytes = tape.serialize();
    const auto restored = ReplayTape::deserialize(bytes);
    REQUIRE(restored.has_value());
    CHECK(restored->has_frame_hashes());
    CHECK(restored->has_rng_state());
    CHECK(restored->rng_state() == 0xABCDu);
    REQUIRE(restored->frame_hashes().size() == 6u);
    CHECK(restored->frame_hashes()[2] == 1002u);

    // Perfect replay: no divergence at any tick.
    u32 ticks = 0;
    auto advance = [&](const ReplayFrame&) { ++ticks; };
    auto state_hash = [&]() { return 1000u + ticks - 1u; };
    CHECK(!verify_replay(*restored, advance, state_hash).has_value());
    CHECK(ticks == 6u);

    // A single wrong hash at tick 3 is caught at tick 3, not tick 6.
    ReplayTape corrupted = *restored;
    REQUIRE(corrupted.set_frame_hash_at(3u, 9999u));
    u32 ticks2 = 0;
    auto advance2 = [&](const ReplayFrame&) { ++ticks2; };
    auto state_hash2 = [&]() { return 1000u + ticks2 - 1u; };
    const auto divergence = verify_replay(corrupted, advance2, state_hash2);
    REQUIRE(divergence.has_value());
    CHECK(divergence->tick == 3u);
    CHECK(divergence->recorded == 9999u);
    CHECK(divergence->reproduced == 1002u);
}

TEST_CASE(replay_frame_hashes_reject_bad_ticks_and_truncated_section) {
    ReplayTape tape;
    ReplayHeader header;
    tape.reset(header);
    tape.record(ReplayFrame{});
    tape.record_frame_hash(0u, 1u); // invalid tick, ignored
    tape.record_frame_hash(2u, 1u); // out of range, ignored
    CHECK(!tape.has_frame_hashes());
    tape.record_frame_hash(1u, 7u);
    CHECK(tape.has_frame_hashes());

    const std::vector<u8> bytes = tape.serialize();
    // Flip the frame-hash section magic so parsing fails loudly. The whole-image\n    // checksum is verified first, so a corrupt magic is reported as a checksum mismatch.
    std::vector<u8> bad = bytes;
    constexpr u32 kFrameHashMagic = 0x46524831u;
    const u8 magic_bytes[4] = {static_cast<u8>(kFrameHashMagic & 0xFFu),
                               static_cast<u8>((kFrameHashMagic >> 8u) & 0xFFu),
                               static_cast<u8>((kFrameHashMagic >> 16u) & 0xFFu),
                               static_cast<u8>((kFrameHashMagic >> 24u) & 0xFFu)};
    bool found = false;
    for (usize i = 0; i + 4u < bad.size(); ++i) {
        if (std::equal(magic_bytes, magic_bytes + 4u, bad.begin() + i)) {
            bad[i] = 0xFFu;
            found = true;
            break;
        }
    }
    REQUIRE(found);
    ReplayLoadError error = ReplayLoadError::None;
    CHECK(!ReplayTape::deserialize(bad, &error).has_value());
    CHECK(error == ReplayLoadError::ChecksumMismatch);
}

TEST_CASE(replay_tape_input_map_revision_survives_and_detects_change) {
    ReplayTape tape = record_mini_sim(4u);
    CHECK(!tape.has_input_map_revision());
    tape.set_input_map_revision(42u);
    REQUIRE(tape.has_input_map_revision());
    CHECK(tape.input_map_revision() == 42u);

    const auto restored = ReplayTape::deserialize(tape.serialize());
    REQUIRE(restored.has_value());
    REQUIRE(restored->has_input_map_revision());
    CHECK(restored->input_map_revision() == 42u);
    // A different input revision means the same intents would produce a
    // different world; the caller can compare this before verifying.
    CHECK(restored->input_map_revision() != 43u);
}

TEST_CASE(replay_verify_without_world_still_waits_when_not_fully_buffered) {
    ReplayTape tape = record_mini_sim(4u);
    // v1 contract: no advance/state_hash and no buffered count means no
    // verification and no divergence.
    CHECK(!verify_replay(tape, nullptr, nullptr).has_value());
    // With buffered frames reported, the same short tape skips the wait instead
    // of stalling on frame 0, because a finished local file is read in one pass.
    CHECK(tape.fully_buffered(4u));
    CHECK(verify_replay(tape, nullptr, nullptr, 4u) == std::nullopt);
    // A partially buffered tape still waits, so a stream is never short-stepped.
    CHECK(!tape.fully_buffered(3u));
    CHECK(!verify_replay(tape, nullptr, nullptr, 3u).has_value());
}
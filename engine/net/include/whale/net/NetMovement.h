#pragma once

#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/net/NetBitStream.h"
#include "whale/net/NetConfig.h"
#include "whale/physics/PhysicsTypes.h"

#include <optional>
#include <span>
#include <vector>

namespace whale::net {

// Prediction wire format. Inputs are quantized before they are simulated so a
// client and the server run identical values; the server never accepts raw
// floats. A command is one fixed simulation step (dt_ticks steps when a client
// deliberately combines moves).
//
// Layout is fixed-width so an old binary rejects a new layout instead of
// silently reinterpreting it:
//   seq u32 | move_x i8 | move_z i8 | yaw u16 | pitch i16 | buttons u16 |
//   dt_ticks u8
inline constexpr usize kMoveCommandBytes = 13;
inline constexpr u32 kMaxBundledMoves = 16;
inline constexpr usize kMaxMoveBundleBytes = 1 + kMaxBundledMoves * kMoveCommandBytes;

// Quantization resolutions. Position resolves to 1 mm, velocities to 1/64
// m/s, normals to 1/16384, and rotation to a signed 16-bit quaternion.
inline constexpr f32 kMovePositionQuantum = 1.0f / 1024.0f;
inline constexpr f32 kMoveVelocityQuantum = 1.0f / 64.0f;
inline constexpr f32 kMoveNormalQuantum = 1.0f / 16384.0f;
inline constexpr f32 kMoveRotationQuantum = 1.0f / 32767.0f;

// Movement direction is transmitted in 127ths of a world-space throttle. The
// magnitude never exceeds one, so |vector| <= 1.0 on both peers.
inline constexpr f32 kMoveDirectionScale = 127.0f;
inline constexpr f32 kYawUnitsPerTurn = 65536.0f;

enum MoveButtons : u16 {
    kMoveButtonNone = 0,
    kMoveButtonJump = 1u << 0,
    kMoveButtonSprint = 1u << 1,
    kMoveButtonFire = 1u << 2,
    kMoveButtonCrouch = 1u << 3,
};

enum class MoveRejectReason : u8 {
    None = 0,
    NonFiniteInput,
    BadSequence,
    BadDtTicks,
    MagnitudeTooLarge,
    UnknownPlayer,
    QueueFull,
    RateLimited,
    JumpNotGrounded,
    MalformedBundle,
};

[[nodiscard]] const char* move_reject_reason_name(MoveRejectReason reason) noexcept;

// Game-facing input for one fixed step. `move` is a world-space XZ throttle in
// [-1, 1] per axis; yaw/pitch are degrees.
struct MoveInput {
    Vec3 move{};
    f32 yaw_deg = 0.0f;
    f32 pitch_deg = 0.0f;
    u16 buttons = kMoveButtonNone;
    u8 dt_ticks = 1;
};

struct MoveCommand {
    u32 seq = 0;
    i8 move_x = 0;
    i8 move_z = 0;
    u16 yaw = 0;      // 65536ths of a turn, wraps
    i16 pitch = 0;    // hundredths of a degree, [-9000, 9000]
    u16 buttons = 0;
    u8 dt_ticks = 1;

    // Opt-in prediction metadata,
    // ). These are NOT part of the legacy wire format:
    // 0/false means legacy and the extended codecs emit byte-identical output.
    // action_id lets a late server confirmation retire one specific prediction
    // even when its frame is outside the client's pending window.
    u64 action_id = 0;
    bool replay_unconfirmed = false;
};

struct MoveConfig {
    // Server-enforced ceiling. A direction magnitude above one is rejected
    // rather than clamped when it arrives off the wire.
    f32 max_speed = 6.0f;
    f32 fixed_dt = 1.0f / 60.0f;
    u8 max_dt_ticks = 4;
};

// Returns nullopt for NaN/Inf input, dt_ticks outside [1, max_dt_ticks], or a
// sequence number of zero. Finite values are clamped to the representable
// quantized range; the magnitude is clamped to one before quantization.
[[nodiscard]] std::optional<MoveCommand> make_move_command(u32 seq,
                                                           const MoveInput& input,
                                                           const MoveConfig& config = {});

// Wire-range and per-command checks that do not depend on world state.
// `on_ground` gates the jump bit.
[[nodiscard]] MoveRejectReason validate_move_command(const MoveCommand& command,
                                                     const MoveConfig& config,
                                                     bool on_ground) noexcept;

[[nodiscard]] Vec3 move_direction(const MoveCommand& command) noexcept;
[[nodiscard]] f32 command_yaw_deg(const MoveCommand& command) noexcept;
[[nodiscard]] f32 command_pitch_deg(const MoveCommand& command) noexcept;
[[nodiscard]] Quat command_rotation(const MoveCommand& command) noexcept;

// Shortest signed difference a - b in degrees, in [-180, 180].
[[nodiscard]] f32 shortest_angle_deg(f32 a, f32 b) noexcept;

// Single-command and batched encoders. decode_* reject truncated payloads,
// counts above kMaxBundledMoves, non-increasing sequence numbers, and trailing
// bytes.
[[nodiscard]] std::vector<u8> encode_move_command(const MoveCommand& command);
[[nodiscard]] bool decode_move_command(std::span<const u8> payload, MoveCommand& command);

[[nodiscard]] std::vector<u8> encode_move_bundle(std::span<const MoveCommand> commands);
[[nodiscard]] bool decode_move_bundle(std::span<const u8> payload,
                                      std::vector<MoveCommand>& commands);

// Server acknowledgement: the newest command the authority simulated plus the
// complete CharacterState after it. `server_time_us` feeds the client clock
// estimator.
struct MoveAck {
    u32 seq = 0;
    u64 server_time_us = 0;
    // A forced authority reset (teleport, respawn, admin correction) means
    // "restore this state even when seq has not advanced"; clients apply it
    // once per sequence and then treat repeats as duplicates.
    bool reset = false;
    physics::CharacterState state{};

    // Opt-in late-confirmation id (0 = legacy). When non-zero, this ack proves
    // that a specific predicted action was applied by the authority, even if
    // `seq` no longer points into the client's pending window.
    u64 action_id = 0;
};

[[nodiscard]] std::vector<u8> encode_move_ack(const MoveAck& ack);
[[nodiscard]] bool decode_move_ack(std::span<const u8> payload, MoveAck& ack);

// ---------------------------------------------------------------------------
// Opt-in prediction wire extensions
//
// in Whale
// style). The legacy codecs above are deliberately left byte-for-byte intact.
// Each *_extended encoder returns EXACTLY the legacy bytes when every extension
// field is zero/false, and appends a fixed trailing extension only when an
// action opts in. The matching decoder accepts both forms; legacy decoders
// reject the extended form because it has trailing bytes (count byte out of
// range for bundles, at_end mismatch for commands/acks). Callers opt in by
// using an extended pair at BOTH ends.
// ---------------------------------------------------------------------------
[[nodiscard]] std::vector<u8> encode_move_command_extended(const MoveCommand& command);
[[nodiscard]] bool decode_move_command_extended(std::span<const u8> payload, MoveCommand& command);

[[nodiscard]] std::vector<u8> encode_move_bundle_extended(std::span<const MoveCommand> commands);
[[nodiscard]] bool decode_move_bundle_extended(std::span<const u8> payload,
                                               std::vector<MoveCommand>& commands);

[[nodiscard]] std::vector<u8> encode_move_ack_extended(const MoveAck& ack);
[[nodiscard]] bool decode_move_ack_extended(std::span<const u8> payload, MoveAck& ack);

// Quantized CharacterState payload used inside MoveAck. Exposed so tests can
// assert round-trip error bounds directly.
void write_character_state(BitWriter& writer, const physics::CharacterState& state);
[[nodiscard]] bool read_character_state(BitReader& reader, physics::CharacterState& state);

} // namespace whale::net

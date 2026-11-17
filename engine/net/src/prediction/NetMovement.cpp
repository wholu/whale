#include "whale/net/NetMovement.h"

#include <algorithm>
#include <cmath>

namespace whale::net {

namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kRadiansPerDegree = kPi / 180.0f;

[[nodiscard]] bool finite(f32 value) { return std::isfinite(value); }

[[nodiscard]] i32 quantize_scaled(f32 value, f32 inverse_quantum, i32 low, i32 high) {
    const f32 scaled = value * inverse_quantum;
    if (!finite(scaled)) {
        return 0;
    }
    const f32 rounded = std::round(scaled);
    if (rounded <= static_cast<f32>(low)) {
        return low;
    }
    if (rounded >= static_cast<f32>(high)) {
        return high;
    }
    return static_cast<i32>(rounded);
}

[[nodiscard]] i16 quantize_i16(f32 value, f32 inverse_quantum) {
    return static_cast<i16>(quantize_scaled(value, inverse_quantum, -32767, 32767));
}

[[nodiscard]] Vec3 dequantize_vec3(const i16 (&values)[3], f32 quantum) {
    return Vec3{static_cast<f32>(values[0]) * quantum,
                static_cast<f32>(values[1]) * quantum,
                static_cast<f32>(values[2]) * quantum};
}

[[nodiscard]] u16 wrap_yaw(f32 yaw_deg) {
    if (!finite(yaw_deg)) {
        return 0;
    }
    f32 turns = std::fmod(yaw_deg / 360.0f, 1.0f);
    if (turns < 0.0f) {
        turns += 1.0f;
    }
    const f32 units = std::round(turns * kYawUnitsPerTurn);
    return static_cast<u16>(static_cast<u32>(units) & 0xFFFFu);
}

[[nodiscard]] i16 quantize_pitch(f32 pitch_deg) {
    if (!finite(pitch_deg)) {
        return 0;
    }
    const f32 clamped = std::clamp(pitch_deg, -90.0f, 90.0f);
    return static_cast<i16>(std::lround(clamped * 100.0f));
}

[[nodiscard]] u8 pack_ground(const physics::CharacterState& state) {
    u8 flags = state.ground == physics::GroundState::OnGround ? 1u : 0u;
    if (state.ground == physics::GroundState::OnSteepGround) {
        flags |= 2u;
    }
    if (state.ground == physics::GroundState::InAir) {
        flags |= 4u;
    }
    if (state.supported) {
        flags |= 8u;
    }
    if (state.on_ground) {
        flags |= 16u;
    }
    if (state.on_steep_ground) {
        flags |= 32u;
    }
    return flags;
}

[[nodiscard]] physics::GroundState unpack_ground(u8 flags) {
    if ((flags & 2u) != 0u) {
        return physics::GroundState::OnSteepGround;
    }
    if ((flags & 4u) != 0u) {
        return physics::GroundState::InAir;
    }
    if ((flags & 1u) != 0u) {
        return physics::GroundState::OnGround;
    }
    return physics::GroundState::NotSupported;
}

} // namespace

const char* move_reject_reason_name(MoveRejectReason reason) noexcept {
    switch (reason) {
        case MoveRejectReason::None: return "none";
        case MoveRejectReason::NonFiniteInput: return "non_finite_input";
        case MoveRejectReason::BadSequence: return "bad_sequence";
        case MoveRejectReason::BadDtTicks: return "bad_dt_ticks";
        case MoveRejectReason::MagnitudeTooLarge: return "magnitude_too_large";
        case MoveRejectReason::UnknownPlayer: return "unknown_player";
        case MoveRejectReason::QueueFull: return "queue_full";
        case MoveRejectReason::RateLimited: return "rate_limited";
        case MoveRejectReason::JumpNotGrounded: return "jump_not_grounded";
        case MoveRejectReason::MalformedBundle: return "malformed_bundle";
    }
    return "unknown";
}

std::optional<MoveCommand> make_move_command(u32 seq, const MoveInput& input,
                                             const MoveConfig& config) {
    if (seq == 0u || !finite(input.move.x) || !finite(input.move.y) || !finite(input.move.z) ||
        !finite(input.yaw_deg) || !finite(input.pitch_deg)) {
        return std::nullopt;
    }
    if (input.dt_ticks == 0u || input.dt_ticks > config.max_dt_ticks) {
        return std::nullopt;
    }

    // Only the XZ plane is an input direction; the client never asks for a
    // vertical move, and the magnitude is clamped to the unit throttle.
    f32 x = input.move.x;
    f32 z = input.move.z;
    const f32 magnitude_squared = x * x + z * z;
    if (magnitude_squared > 1.0f) {
        const f32 inverse = 1.0f / std::sqrt(magnitude_squared);
        x *= inverse;
        z *= inverse;
    }

    MoveCommand command;
    command.seq = seq;
    command.move_x = static_cast<i8>(quantize_scaled(x, kMoveDirectionScale, -127, 127));
    command.move_z = static_cast<i8>(quantize_scaled(z, kMoveDirectionScale, -127, 127));
    command.yaw = wrap_yaw(input.yaw_deg);
    command.pitch = quantize_pitch(input.pitch_deg);
    command.buttons = input.buttons;
    command.dt_ticks = input.dt_ticks;
    return command;
}

MoveRejectReason validate_move_command(const MoveCommand& command, const MoveConfig& config,
                                       bool on_ground) noexcept {
    if (command.seq == 0u) {
        return MoveRejectReason::BadSequence;
    }
    if (command.dt_ticks == 0u || command.dt_ticks > config.max_dt_ticks) {
        return MoveRejectReason::BadDtTicks;
    }
    // The wire range is i8, so a hand-built command can never exceed 127; the
    // magnitude check below still rejects a raw (127, 127) diagonal.
    const f32 x = static_cast<f32>(command.move_x) / kMoveDirectionScale;
    const f32 z = static_cast<f32>(command.move_z) / kMoveDirectionScale;
    // A unit diagonal quantizes to 90/127 on each axis (length 1.0044), so the
    // allowance must cover rounding at 1/127 rather than exactly one.
    if (x * x + z * z > 1.05f) {
        return MoveRejectReason::MagnitudeTooLarge;
    }
    if ((command.buttons & kMoveButtonJump) != 0u && !on_ground) {
        return MoveRejectReason::JumpNotGrounded;
    }
    return MoveRejectReason::None;
}

Vec3 move_direction(const MoveCommand& command) noexcept {
    return Vec3{static_cast<f32>(command.move_x) / kMoveDirectionScale, 0.0f,
                static_cast<f32>(command.move_z) / kMoveDirectionScale};
}

f32 command_yaw_deg(const MoveCommand& command) noexcept {
    return static_cast<f32>(command.yaw) * (360.0f / kYawUnitsPerTurn);
}

f32 command_pitch_deg(const MoveCommand& command) noexcept {
    return static_cast<f32>(command.pitch) * 0.01f;
}

Quat command_rotation(const MoveCommand& command) noexcept {
    return Quat::from_axis_angle(Vec3::unit_y(), command_yaw_deg(command) * kRadiansPerDegree);
}

f32 shortest_angle_deg(f32 a, f32 b) noexcept {
    f32 delta = std::fmod(a - b, 360.0f);
    if (delta > 180.0f) {
        delta -= 360.0f;
    } else if (delta < -180.0f) {
        delta += 360.0f;
    }
    return delta;
}

std::vector<u8> encode_move_command(const MoveCommand& command) {
    BitWriter writer;
    writer.write_u32(command.seq);
    writer.write_u8(static_cast<u8>(command.move_x));
    writer.write_u8(static_cast<u8>(command.move_z));
    writer.write_u16(command.yaw);
    writer.write_i16(command.pitch);
    writer.write_u16(command.buttons);
    writer.write_u8(command.dt_ticks);
    return writer.take();
}

bool decode_move_command(std::span<const u8> payload, MoveCommand& command) {
    BitReader reader(payload);
    u32 seq = 0;
    u8 move_x = 0;
    u8 move_z = 0;
    u16 yaw = 0;
    i16 pitch = 0;
    u16 buttons = 0;
    u8 dt_ticks = 0;
    if (!reader.read_u32(seq) || !reader.read_u8(move_x) || !reader.read_u8(move_z) ||
        !reader.read_u16(yaw) || !reader.read_i16(pitch) || !reader.read_u16(buttons) ||
        !reader.read_u8(dt_ticks)) {
        return false;
    }
    if (!reader.at_end()) {
        reader.fail();
        return false;
    }
    command.seq = seq;
    command.move_x = static_cast<i8>(move_x);
    command.move_z = static_cast<i8>(move_z);
    command.yaw = yaw;
    command.pitch = pitch;
    command.buttons = buttons;
    command.dt_ticks = dt_ticks;
    return true;
}

std::vector<u8> encode_move_bundle(std::span<const MoveCommand> commands) {
    BitWriter writer;
    const usize count = std::min<usize>(commands.size(), kMaxBundledMoves);
    writer.write_u8(static_cast<u8>(count));
    for (usize index = 0; index < count; ++index) {
        writer.write_u32(commands[index].seq);
        writer.write_u8(static_cast<u8>(commands[index].move_x));
        writer.write_u8(static_cast<u8>(commands[index].move_z));
        writer.write_u16(commands[index].yaw);
        writer.write_i16(commands[index].pitch);
        writer.write_u16(commands[index].buttons);
        writer.write_u8(commands[index].dt_ticks);
    }
    return writer.take();
}

bool decode_move_bundle(std::span<const u8> payload, std::vector<MoveCommand>& commands) {
    commands.clear();
    BitReader reader(payload);
    u8 count = 0;
    if (!reader.read_u8(count)) {
        return false;
    }
    if (count == 0u || count > kMaxBundledMoves) {
        return false;
    }
    commands.reserve(count);
    u32 previous_seq = 0;
    for (u8 index = 0; index < count; ++index) {
        MoveCommand command;
        u32 seq = 0;
        u8 move_x = 0;
        u8 move_z = 0;
        u16 yaw = 0;
        i16 pitch = 0;
        u16 buttons = 0;
        u8 dt_ticks = 0;
        if (!reader.read_u32(seq) || !reader.read_u8(move_x) || !reader.read_u8(move_z) ||
            !reader.read_u16(yaw) || !reader.read_i16(pitch) || !reader.read_u16(buttons) ||
            !reader.read_u8(dt_ticks)) {
            commands.clear();
            return false;
        }
        if (seq == 0u) {
            commands.clear();
            return false;
        }
        // Bundles are sent newest-last. Equal or decreasing sequence numbers
        // are a duplicate-flood attempt, not a legitimate retransmission.
        if (index > 0u && seq <= previous_seq) {
            commands.clear();
            return false;
        }
        previous_seq = seq;
        command.seq = seq;
        command.move_x = static_cast<i8>(move_x);
        command.move_z = static_cast<i8>(move_z);
        command.yaw = yaw;
        command.pitch = pitch;
        command.buttons = buttons;
        command.dt_ticks = dt_ticks;
        commands.push_back(command);
    }
    if (!reader.at_end()) {
        commands.clear();
        reader.fail();
        return false;
    }
    return true;
}

void write_character_state(BitWriter& writer, const physics::CharacterState& state) {
    writer.write_i32(quantize_scaled(state.position.x, 1.0f / kMovePositionQuantum,
                                     -2147483647, 2147483647));
    writer.write_i32(quantize_scaled(state.position.y, 1.0f / kMovePositionQuantum,
                                     -2147483647, 2147483647));
    writer.write_i32(quantize_scaled(state.position.z, 1.0f / kMovePositionQuantum,
                                     -2147483647, 2147483647));

    writer.write_i16(quantize_i16(state.rotation.x, 1.0f / kMoveRotationQuantum));
    writer.write_i16(quantize_i16(state.rotation.y, 1.0f / kMoveRotationQuantum));
    writer.write_i16(quantize_i16(state.rotation.z, 1.0f / kMoveRotationQuantum));
    writer.write_i16(quantize_i16(state.rotation.w, 1.0f / kMoveRotationQuantum));

    writer.write_i16(quantize_i16(state.linear_velocity.x, 1.0f / kMoveVelocityQuantum));
    writer.write_i16(quantize_i16(state.linear_velocity.y, 1.0f / kMoveVelocityQuantum));
    writer.write_i16(quantize_i16(state.linear_velocity.z, 1.0f / kMoveVelocityQuantum));

    writer.write_i16(quantize_i16(state.ground_normal.x, 1.0f / kMoveNormalQuantum));
    writer.write_i16(quantize_i16(state.ground_normal.y, 1.0f / kMoveNormalQuantum));
    writer.write_i16(quantize_i16(state.ground_normal.z, 1.0f / kMoveNormalQuantum));

    writer.write_i16(quantize_i16(state.ground_velocity.x, 1.0f / kMoveVelocityQuantum));
    writer.write_i16(quantize_i16(state.ground_velocity.y, 1.0f / kMoveVelocityQuantum));
    writer.write_i16(quantize_i16(state.ground_velocity.z, 1.0f / kMoveVelocityQuantum));

    writer.write_u8(pack_ground(state));
}

bool read_character_state(BitReader& reader, physics::CharacterState& state) {
    i32 position[3] = {0, 0, 0};
    i16 rotation[4] = {0, 0, 0, 32767};
    i16 velocity[3] = {0, 0, 0};
    i16 normal[3] = {0, 16384, 0};
    i16 ground_velocity[3] = {0, 0, 0};
    u8 flags = 0;
    for (i32& value : position) {
        if (!reader.read_i32(value)) {
            return false;
        }
    }
    for (i16& value : rotation) {
        if (!reader.read_i16(value)) {
            return false;
        }
    }
    for (i16& value : velocity) {
        if (!reader.read_i16(value)) {
            return false;
        }
    }
    for (i16& value : normal) {
        if (!reader.read_i16(value)) {
            return false;
        }
    }
    for (i16& value : ground_velocity) {
        if (!reader.read_i16(value)) {
            return false;
        }
    }
    if (!reader.read_u8(flags)) {
        return false;
    }

    state.position = Vec3{static_cast<f32>(position[0]) * kMovePositionQuantum,
                          static_cast<f32>(position[1]) * kMovePositionQuantum,
                          static_cast<f32>(position[2]) * kMovePositionQuantum};

    Quat rotation_value{static_cast<f32>(rotation[0]) * kMoveRotationQuantum,
                        static_cast<f32>(rotation[1]) * kMoveRotationQuantum,
                        static_cast<f32>(rotation[2]) * kMoveRotationQuantum,
                        static_cast<f32>(rotation[3]) * kMoveRotationQuantum};
    if (rotation_value.length_squared() < 0.5f) {
        return false;
    }
    state.rotation = rotation_value.normalized();

    state.linear_velocity = dequantize_vec3(velocity, kMoveVelocityQuantum);
    state.ground_normal = dequantize_vec3(normal, kMoveNormalQuantum);
    state.ground_velocity = dequantize_vec3(ground_velocity, kMoveVelocityQuantum);

    if ((flags & 1u) != 0u) {
        state.ground = physics::GroundState::OnGround;
    } else {
        state.ground = unpack_ground(static_cast<u8>(flags & 7u));
    }
    state.supported = (flags & 8u) != 0u;
    state.on_ground = (flags & 16u) != 0u;
    state.on_steep_ground = (flags & 32u) != 0u;
    return true;
}

std::vector<u8> encode_move_ack(const MoveAck& ack) {
    BitWriter writer;
    writer.write_u32(ack.seq);
    writer.write_u64(ack.server_time_us);
    writer.write_u8(ack.reset ? 1u : 0u);
    write_character_state(writer, ack.state);
    return writer.take();
}

bool decode_move_ack(std::span<const u8> payload, MoveAck& ack) {
    BitReader reader(payload);
    u32 seq = 0;
    u64 server_time_us = 0;
    u8 flags = 0;
    if (!reader.read_u32(seq) || !reader.read_u64(server_time_us) || !reader.read_u8(flags)) {
        return false;
    }
    if ((flags & 0xFEu) != 0u) {
        return false;
    }
    physics::CharacterState state;
    if (!read_character_state(reader, state)) {
        return false;
    }
    if (!reader.at_end()) {
        return false;
    }
    ack.seq = seq;
    ack.server_time_us = server_time_us;
    ack.reset = (flags & 1u) != 0u;
    ack.state = state;
    return true;
}

// ---------------------------------------------------------------------------
// Opt-in prediction wire extensions
//
// in Whale
// style). Appending the tail only when a field is non-default keeps the legacy
// encoders' output untouched; an all-zero struct round-trips to identical bytes.
// ---------------------------------------------------------------------------
namespace {

constexpr usize kExtCommandTailBytes = 9u; // u64 action_id + u8 replay flag
constexpr usize kExtAckTailBytes = 8u;     // u64 action_id

} // namespace

std::vector<u8> encode_move_command_extended(const MoveCommand& command) {
    std::vector<u8> bytes = encode_move_command(command);
    if (command.action_id == 0u && !command.replay_unconfirmed) {
        return bytes;
    }
    BitWriter writer;
    writer.write_bytes(bytes.data(), bytes.size());
    writer.write_u64(command.action_id);
    writer.write_u8(command.replay_unconfirmed ? 1u : 0u);
    return writer.take();
}

bool decode_move_command_extended(std::span<const u8> payload, MoveCommand& command) {
    BitReader reader(payload);
    u32 seq = 0;
    u8 move_x = 0;
    u8 move_z = 0;
    u16 yaw = 0;
    i16 pitch = 0;
    u16 buttons = 0;
    u8 dt_ticks = 0;
    if (!reader.read_u32(seq) || !reader.read_u8(move_x) || !reader.read_u8(move_z) ||
        !reader.read_u16(yaw) || !reader.read_i16(pitch) || !reader.read_u16(buttons) ||
        !reader.read_u8(dt_ticks)) {
        return false;
    }

    u64 action_id = 0;
    bool replay_unconfirmed = false;
    const usize trailing = reader.remaining();
    if (trailing != 0u) {
        if (trailing != kExtCommandTailBytes) {
            reader.fail();
            return false;
        }
        u8 flag = 0;
        if (!reader.read_u64(action_id) || !reader.read_u8(flag) || flag > 1u) {
            reader.fail();
            return false;
        }
        replay_unconfirmed = flag != 0u;
    }
    if (!reader.at_end()) {
        reader.fail();
        return false;
    }

    command.seq = seq;
    command.move_x = static_cast<i8>(move_x);
    command.move_z = static_cast<i8>(move_z);
    command.yaw = yaw;
    command.pitch = pitch;
    command.buttons = buttons;
    command.dt_ticks = dt_ticks;
    command.action_id = action_id;
    command.replay_unconfirmed = replay_unconfirmed;
    return true;
}

std::vector<u8> encode_move_bundle_extended(std::span<const MoveCommand> commands) {
    std::vector<u8> bytes = encode_move_bundle(commands);
    const usize count = std::min<usize>(commands.size(), kMaxBundledMoves);
    bool any_extension = false;
    for (usize index = 0; index < count; ++index) {
        if (commands[index].action_id != 0u || commands[index].replay_unconfirmed) {
            any_extension = true;
            break;
        }
    }
    if (!any_extension) {
        return bytes;
    }
    BitWriter writer;
    writer.write_bytes(bytes.data(), bytes.size());
    for (usize index = 0; index < count; ++index) {
        writer.write_u64(commands[index].action_id);
        writer.write_u8(commands[index].replay_unconfirmed ? 1u : 0u);
    }
    return writer.take();
}

bool decode_move_bundle_extended(std::span<const u8> payload,
                                 std::vector<MoveCommand>& commands) {
    commands.clear();
    BitReader reader(payload);
    u8 count = 0;
    if (!reader.read_u8(count)) {
        return false;
    }
    if (count == 0u || count > kMaxBundledMoves) {
        return false;
    }
    commands.reserve(count);
    u32 previous_seq = 0;
    for (u8 index = 0; index < count; ++index) {
        MoveCommand command;
        u32 seq = 0;
        u8 move_x = 0;
        u8 move_z = 0;
        u16 yaw = 0;
        i16 pitch = 0;
        u16 buttons = 0;
        u8 dt_ticks = 0;
        if (!reader.read_u32(seq) || !reader.read_u8(move_x) || !reader.read_u8(move_z) ||
            !reader.read_u16(yaw) || !reader.read_i16(pitch) || !reader.read_u16(buttons) ||
            !reader.read_u8(dt_ticks)) {
            commands.clear();
            return false;
        }
        if (seq == 0u || (index > 0u && seq <= previous_seq)) {
            commands.clear();
            return false;
        }
        previous_seq = seq;
        command.seq = seq;
        command.move_x = static_cast<i8>(move_x);
        command.move_z = static_cast<i8>(move_z);
        command.yaw = yaw;
        command.pitch = pitch;
        command.buttons = buttons;
        command.dt_ticks = dt_ticks;
        commands.push_back(command);
    }

    const usize trailing = reader.remaining();
    if (trailing != 0u) {
        if (trailing != static_cast<usize>(count) * kExtCommandTailBytes) {
            commands.clear();
            reader.fail();
            return false;
        }
        for (u8 index = 0; index < count; ++index) {
            u64 action_id = 0;
            u8 flag = 0;
            if (!reader.read_u64(action_id) || !reader.read_u8(flag) || flag > 1u) {
                commands.clear();
                reader.fail();
                return false;
            }
            commands[index].action_id = action_id;
            commands[index].replay_unconfirmed = flag != 0u;
        }
    }
    if (!reader.at_end()) {
        commands.clear();
        reader.fail();
        return false;
    }
    return true;
}

std::vector<u8> encode_move_ack_extended(const MoveAck& ack) {
    std::vector<u8> bytes = encode_move_ack(ack);
    if (ack.action_id == 0u) {
        return bytes;
    }
    BitWriter writer;
    writer.write_bytes(bytes.data(), bytes.size());
    writer.write_u64(ack.action_id);
    return writer.take();
}

bool decode_move_ack_extended(std::span<const u8> payload, MoveAck& ack) {
    BitReader reader(payload);
    u32 seq = 0;
    u64 server_time_us = 0;
    u8 flags = 0;
    if (!reader.read_u32(seq) || !reader.read_u64(server_time_us) || !reader.read_u8(flags)) {
        return false;
    }
    if ((flags & 0xFEu) != 0u) {
        return false;
    }
    physics::CharacterState state;
    if (!read_character_state(reader, state)) {
        return false;
    }

    u64 action_id = 0;
    const usize trailing = reader.remaining();
    if (trailing != 0u) {
        if (trailing != kExtAckTailBytes || !reader.read_u64(action_id)) {
            reader.fail();
            return false;
        }
    }
    if (!reader.at_end()) {
        reader.fail();
        return false;
    }

    ack.seq = seq;
    ack.server_time_us = server_time_us;
    ack.reset = (flags & 1u) != 0u;
    ack.state = state;
    ack.action_id = action_id;
    return true;
}

} // namespace whale::net

#include "whale/net/NetSoak.h"

#include "whale/math/Math.h"
#include "whale/net/NetMetrics.h"
#include "whale/net/NetTime.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace whale::net {
namespace {

constexpr f32 kCapsuleRadius = 0.35f;
constexpr f32 kCapsuleHalfHeight = 0.60f;
constexpr f32 kEyeHeight = 1.50f;
constexpr f32 kMoveSpeed = 1.20f;
constexpr f32 kGravity = 9.81f;
constexpr f32 kJumpSpeed = 5.0f;
constexpr usize kMaxCommandsPerPacket = 64;
constexpr usize kSnapshotRing = 8;
constexpr usize kEventResend = 8;
constexpr usize kMaxPacket = 1200;
constexpr f64 kEventResendSeconds = 0.050;
constexpr f64 kBaselineResendSeconds = 0.250;

enum class Msg : u8 {
    Command = 1,
    Snapshot = 2,
    Ack = 3,
    PropState = 4,
    Hitscan = 5,
};

enum class EventKind : u8 { Spawn = 0, Despawn = 1 };

struct SimState {
    Vec3 position{};
    Vec3 velocity{};
    f32 yaw = 0.0f;
    bool on_ground = true;
};

struct SimCommand {
    u32 seq = 0;
    i8 mx = 0;
    i8 my = 0;
    u16 yaw = 0;
    i16 pitch = 0;
    u16 buttons = 0;
    u8 dt_ticks = 1;
};

struct PlayerSnapshot {
    PlayerId id = kInvalidPlayer;
    SimState state{};
    bool alive = true;
};

struct ClientSnapshot {
    u32 tick = 0;
    f64 server_time = 0.0;
    Array<PlayerSnapshot> players;
};

struct PendingCommand {
    SimCommand command{};
    SimState after{};
};

struct Prop {
    u32 id = 0;
    Vec3 position{};
};

struct PropEvent {
    u32 seq = 0;
    EventKind kind = EventKind::Spawn;
    u32 prop_id = 0;
    Vec3 position{};
};

struct PendingHit {
    HitscanRequest request{};
    HitClaim claim{};
};

struct RttSample {
    f64 time = 0.0;
    f64 rtt = 0.0;
};

struct ServerPeer {
    PlayerId player = kInvalidPlayer;
    SimState state{};
    u32 last_seq = 0;
    Array<SimCommand> queue;
    u32 acked_event_seq = 0;
    u32 event_baseline_next = 0;
    f64 last_event_send = -1.0;
    f64 last_echo_time = 0.0;
    bool needs_snapshot_baseline = true;
    bool needs_event_baseline = true;
    u64 commands_applied = 0;
    f64 down_bytes = 0.0;
};

struct ClientState {
    PlayerId player = kInvalidPlayer;
    NetSimChannel up;
    NetSimChannel down;
    bool online = true;
    bool awaiting_baseline = true;
    bool baseline_received = false;
    bool event_baseline_received = false;
    bool has_ack = false;

    SimState predicted{};
    u32 next_seq = 1;
    Array<PendingCommand> pending;

    Array<ClientSnapshot> snapshots;
    Array<Prop> props;
    Array<PropEvent> out_of_order_events;
    u32 next_event_seq = 1;
    u32 acked_event_seq = 0;

    f64 up_bytes = 0.0;
    f64 down_bytes = 0.0;
    f64 last_sample_up = 0.0;
    f64 last_sample_down = 0.0;
    f64 peak_bandwidth = 0.0;

    Array<RttSample> rtt_window;
    f64 smoothed_rtt = 0.0;
    f64 best_rtt = std::numeric_limits<f64>::max();
    f64 clock_offset = 0.0;
    f64 estimated_server_time = 0.0;
    NetSoakClockGuard clock_guard; // opt-in guarded estimator; inert by default

    f64 shot_timer = 0.0;
    u32 shot_index = 0;
    u64 shots_fired = 0;
    u64 claims_accepted = 0;
    u64 claims_rejected = 0;

    SimState last_ack_state{};
    u32 last_ack_seq = 0;
    u64 corrections = 0;
    f64 max_divergence = 0.0;
    f64 final_divergence = 0.0;
    u64 commands_created = 0;
    u64 snapshots_received = 0;
    u64 events_received = 0;
    bool reconnected = false;
};

struct ByteWriter {
    explicit ByteWriter(Array<u8>& out) : out_(out) {}

    void u8v(u8 value) { out_.push_back(value); }
    void i8v(i8 value) { u8v(static_cast<u8>(value)); }
    void u16v(u16 value) {
        u8v(static_cast<u8>(value & 0xFFu));
        u8v(static_cast<u8>((value >> 8) & 0xFFu));
    }
    void i16v(i16 value) { u16v(static_cast<u16>(value)); }
    void u32v(u32 value) {
        for (u32 shift = 0; shift < 32; shift += 8) {
            u8v(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }
    void u64v(u64 value) {
        for (u32 shift = 0; shift < 64; shift += 8) {
            u8v(static_cast<u8>((value >> shift) & 0xFFu));
        }
    }
    void f32v(f32 value) {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u32v(bits);
    }
    void f64v(f64 value) {
        u64 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u64v(bits);
    }
    void vec3(const Vec3& value) {
        f32v(value.x);
        f32v(value.y);
        f32v(value.z);
    }

    Array<u8>& out_;
};

struct ByteReader {
    ByteReader(const u8* data, usize size) : data_(data), size_(size) {}

    [[nodiscard]] bool u8v(u8& value) {
        if (offset_ >= size_) {
            return false;
        }
        value = data_[offset_++];
        return true;
    }
    [[nodiscard]] bool i8v(i8& value) {
        u8 raw = 0;
        if (!u8v(raw)) {
            return false;
        }
        value = static_cast<i8>(raw);
        return true;
    }
    [[nodiscard]] bool u16v(u16& value) {
        u8 low = 0;
        u8 high = 0;
        if (!u8v(low) || !u8v(high)) {
            return false;
        }
        value = static_cast<u16>(low) | static_cast<u16>(static_cast<u16>(high) << 8);
        return true;
    }
    [[nodiscard]] bool i16v(i16& value) {
        u16 raw = 0;
        if (!u16v(raw)) {
            return false;
        }
        value = static_cast<i16>(raw);
        return true;
    }
    [[nodiscard]] bool u32v(u32& value) {
        value = 0;
        for (u32 index = 0; index < 4; ++index) {
            u8 byte = 0;
            if (!u8v(byte)) {
                return false;
            }
            value |= static_cast<u32>(byte) << (index * 8u);
        }
        return true;
    }
    [[nodiscard]] bool u64v(u64& value) {
        value = 0;
        for (u32 index = 0; index < 8; ++index) {
            u8 byte = 0;
            if (!u8v(byte)) {
                return false;
            }
            value |= static_cast<u64>(byte) << (index * 8u);
        }
        return true;
    }
    [[nodiscard]] bool f32v(f32& value) {
        u32 bits = 0;
        if (!u32v(bits)) {
            return false;
        }
        std::memcpy(&value, &bits, sizeof(value));
        return true;
    }
    [[nodiscard]] bool f64v(f64& value) {
        u64 bits = 0;
        if (!u64v(bits)) {
            return false;
        }
        std::memcpy(&value, &bits, sizeof(value));
        return true;
    }
    [[nodiscard]] bool vec3(Vec3& value) { return f32v(value.x) && f32v(value.y) && f32v(value.z); }
    [[nodiscard]] bool at_end() const noexcept { return offset_ == size_; }

    const u8* data_ = nullptr;
    usize size_ = 0;
    usize offset_ = 0;
};

template<typename T> void erase_prefix(Array<T>& values, usize count) {
    if (count == 0) {
        return;
    }
    if (count >= values.size()) {
        values.clear();
        return;
    }
    for (usize index = count; index < values.size(); ++index) {
        values[index - count] = std::move(values[index]);
    }
    values.resize(values.size() - count);
}

template<typename T> void erase_at(Array<T>& values, usize index) {
    if (index >= values.size()) {
        return;
    }
    for (usize move = index + 1; move < values.size(); ++move) {
        values[move - 1] = std::move(values[move]);
    }
    values.pop_back();
}

[[nodiscard]] i8 quantize_axis(f32 value) {
    const f64 scaled = static_cast<f64>(value) * 127.0;
    const f64 rounded = std::round(scaled);
    const f64 clamped = clamp(rounded, -127.0, 127.0);
    return static_cast<i8>(clamped);
}

[[nodiscard]] u16 quantize_yaw(f64 radians) {
    f64 turns = radians / (2.0 * 3.14159265358979323846);
    turns -= std::floor(turns);
    const f64 scaled = turns * 65536.0;
    const u32 wrapped = static_cast<u32>(scaled) & 0xFFFFu;
    return static_cast<u16>(wrapped);
}

[[nodiscard]] f32 dequantize_yaw(u16 value) {
    return static_cast<f32>(static_cast<f64>(value) * (2.0 * 3.14159265358979323846 / 65536.0));
}

[[nodiscard]] SimState step_state(const SimState& state, const SimCommand& command, f32 dt) {
    SimState next = state;
    const f32 move_x = static_cast<f32>(command.mx) / 127.0f;
    const f32 move_z = static_cast<f32>(command.my) / 127.0f;
    next.velocity.x = move_x * kMoveSpeed;
    next.velocity.z = move_z * kMoveSpeed;
    next.yaw = dequantize_yaw(command.yaw);

    if ((command.buttons & 1u) != 0 && state.on_ground) {
        next.velocity.y = kJumpSpeed;
        next.on_ground = false;
    } else {
        next.velocity.y = state.velocity.y - kGravity * dt;
    }

    next.position = state.position + next.velocity * dt;
    if (next.position.y <= 0.0f) {
        next.position.y = 0.0f;
        next.velocity.y = 0.0f;
        next.on_ground = true;
    } else {
        next.on_ground = false;
    }
    return next;
}

[[nodiscard]] Vec3 spawn_position(u32 player, u32 count) {
    const f64 angle = 2.0 * 3.14159265358979323846 * static_cast<f64>(player) / static_cast<f64>(count);
    return Vec3{static_cast<f32>(std::cos(angle) * 10.0), 0.0f, static_cast<f32>(std::sin(angle) * 10.0)};
}

[[nodiscard]] CapsuleTransform capsule_for(const SimState& state) {
    CapsuleTransform capsule;
    capsule.feet = state.position;
    capsule.rotation = Quat::from_axis_angle(Vec3::unit_y(), state.yaw);
    capsule.radius = kCapsuleRadius;
    capsule.half_height = kCapsuleHalfHeight;
    capsule.alive = true;
    return capsule;
}

[[nodiscard]] Vec3 capsule_center(const Vec3& feet) {
    return feet + Vec3{0.0f, kCapsuleRadius + kCapsuleHalfHeight, 0.0f};
}

void write_command(ByteWriter& writer, const SimCommand& command) {
    writer.u32v(command.seq);
    writer.i8v(command.mx);
    writer.i8v(command.my);
    writer.u16v(command.yaw);
    writer.i16v(command.pitch);
    writer.u16v(command.buttons);
    writer.u8v(command.dt_ticks);
}

[[nodiscard]] bool read_command(ByteReader& reader, SimCommand& command) {
    return reader.u32v(command.seq) && reader.i8v(command.mx) && reader.i8v(command.my) &&
           reader.u16v(command.yaw) && reader.i16v(command.pitch) && reader.u16v(command.buttons) &&
           reader.u8v(command.dt_ticks);
}

void write_state(ByteWriter& writer, const SimState& state, bool alive = true) {
    writer.vec3(state.position);
    writer.vec3(state.velocity);
    writer.f32v(state.yaw);
    writer.u8v(static_cast<u8>((alive ? 1u : 0u) | (state.on_ground ? 2u : 0u)));
}

[[nodiscard]] bool read_state(ByteReader& reader, SimState& state, bool& alive) {
    u8 flags = 0;
    if (!reader.vec3(state.position) || !reader.vec3(state.velocity) || !reader.f32v(state.yaw) ||
        !reader.u8v(flags)) {
        return false;
    }
    alive = (flags & 1u) != 0;
    state.on_ground = (flags & 2u) != 0;
    return true;
}

void insert_command(ServerPeer& peer, const SimCommand& command) {
    if (command.seq <= peer.last_seq) {
        return;
    }
    for (const SimCommand& existing : peer.queue) {
        if (existing.seq == command.seq) {
            return;
        }
    }
    peer.queue.push_back(command);
    for (usize index = peer.queue.size(); index > 1; --index) {
        if (peer.queue[index - 2].seq <= peer.queue[index - 1].seq) {
            break;
        }
        std::swap(peer.queue[index - 2], peer.queue[index - 1]);
    }
}

[[nodiscard]] bool sample_client_player(const ClientState& client, PlayerId player, f64 target_time,
                                        SimState& state, bool& alive) {
    if (client.snapshots.empty()) {
        return false;
    }

    const ClientSnapshot* lower = nullptr;
    const ClientSnapshot* upper = nullptr;
    for (const ClientSnapshot& snapshot : client.snapshots) {
        if (snapshot.server_time <= target_time) {
            lower = &snapshot;
        }
        if (snapshot.server_time >= target_time) {
            upper = &snapshot;
            break;
        }
    }
    if (lower == nullptr) {
        lower = &client.snapshots.front();
    }
    if (upper == nullptr) {
        upper = &client.snapshots.back();
    }

    const auto find = [player](const ClientSnapshot& snapshot, const PlayerSnapshot*& out) {
        for (const PlayerSnapshot& candidate : snapshot.players) {
            if (candidate.id == player) {
                out = &candidate;
                return true;
            }
        }
        out = nullptr;
        return false;
    };

    const PlayerSnapshot* first = nullptr;
    const PlayerSnapshot* second = nullptr;
    const bool has_first = find(*lower, first);
    const bool has_second = find(*upper, second);
    if (!has_first && !has_second) {
        return false;
    }
    if (!has_first) {
        state = second->state;
        alive = second->alive;
        return true;
    }
    if (!has_second) {
        state = first->state;
        alive = first->alive;
        return true;
    }

    const f64 span = upper->server_time - lower->server_time;
    const f32 alpha =
        span > 0.0 ? clamp(static_cast<f32>((target_time - lower->server_time) / span), 0.0f, 1.0f) : 0.0f;
    state.position = first->state.position + (second->state.position - first->state.position) * alpha;
    state.velocity = first->state.velocity + (second->state.velocity - first->state.velocity) * alpha;
    state.yaw = first->state.yaw + (second->state.yaw - first->state.yaw) * alpha;
    state.on_ground = first->state.on_ground;
    alive = first->alive && second->alive;
    return true;
}

void add_snapshot(ClientState& client, u32 tick, f64 server_time, Array<PlayerSnapshot> players,
                  bool baseline) {
    if (baseline) {
        client.snapshots.clear();
        client.pending.clear();
        client.next_seq = 1;
        client.awaiting_baseline = false;
    }

    for (ClientSnapshot& existing : client.snapshots) {
        if (existing.tick == tick) {
            existing.server_time = server_time;
            existing.players = std::move(players);
            return;
        }
    }

    ClientSnapshot snapshot;
    snapshot.tick = tick;
    snapshot.server_time = server_time;
    snapshot.players = std::move(players);
    client.snapshots.push_back(std::move(snapshot));
    std::sort(client.snapshots.begin(), client.snapshots.end(),
              [](const ClientSnapshot& a, const ClientSnapshot& b) {
                  if (a.server_time != b.server_time) {
                      return a.server_time < b.server_time;
                  }
                  return a.tick < b.tick;
              });
    if (client.snapshots.size() > kSnapshotRing) {
        erase_prefix(client.snapshots, client.snapshots.size() - kSnapshotRing);
    }

    if (baseline) {
        for (const PlayerSnapshot& player : client.snapshots.back().players) {
            if (player.id == client.player) {
                client.predicted = player.state;
                break;
            }
        }
    }
}

void apply_prop_event(ClientState& client, const PropEvent& event) {
    if (event.kind == EventKind::Spawn) {
        bool known = false;
        for (const Prop& prop : client.props) {
            if (prop.id == event.prop_id) {
                known = true;
                break;
            }
        }
        if (!known) {
            client.props.push_back(Prop{event.prop_id, event.position});
        }
    } else {
        Array<Prop> kept;
        kept.reserve(client.props.capacity());
        for (const Prop& prop : client.props) {
            if (prop.id != event.prop_id) {
                kept.push_back(prop);
            }
        }
        client.props = std::move(kept);
    }
}

void apply_prop_events(ClientState& client, const Array<PropEvent>& events) {
    for (const PropEvent& event : events) {
        if (event.seq < client.next_event_seq) {
            continue;
        }
        if (event.seq > client.next_event_seq) {
            bool buffered = false;
            for (const PropEvent& pending : client.out_of_order_events) {
                if (pending.seq == event.seq) {
                    buffered = true;
                    break;
                }
            }
            if (!buffered && client.out_of_order_events.size() < 64) {
                client.out_of_order_events.push_back(event);
            }
            continue;
        }

        apply_prop_event(client, event);
        ++client.next_event_seq;
        ++client.events_received;

        bool progressed = true;
        while (progressed) {
            progressed = false;
            for (usize index = 0; index < client.out_of_order_events.size(); ++index) {
                if (client.out_of_order_events[index].seq == client.next_event_seq) {
                    apply_prop_event(client, client.out_of_order_events[index]);
                    erase_at(client.out_of_order_events, index);
                    ++client.next_event_seq;
                    ++client.events_received;
                    progressed = true;
                    break;
                }
            }
        }
    }
    client.acked_event_seq = client.next_event_seq > 0 ? client.next_event_seq - 1 : 0;
}

[[nodiscard]] bool same_prop_set(const Array<Prop>& a, const Array<Prop>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (const Prop& prop : a) {
        bool found = false;
        for (const Prop& other : b) {
            if (other.id == prop.id) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] u32 latest_known_players(const ClientState& client) {
    if (client.snapshots.empty()) {
        return 0;
    }
    return static_cast<u32>(client.snapshots.back().players.size());
}

void update_clock(ClientState& client, f64 now, f64 server_time, f64 echo_time) {
    // with the process-wide
    // guard enabled, re-base from a process-relative unsigned elapsed instead
    // of pinning on the historical minimum RTT. Whale has no unresolved-handle
    // cache or platform-time base, so the Iris hot/cold cache is NOT faked.
    // The gate is default OFF and the legacy path below is byte-identical.
    if (net_soak_clock_guard_enabled()) {
        const u64 now_ms = static_cast<u64>(now * 1'000.0);
        const u64 epoch = net_soak_clock_guard_epoch();
        if (client.clock_guard.update(now_ms, server_time * 1'000.0, echo_time * 1'000.0, epoch)) {
            client.clock_offset = client.clock_guard.offset_ms() * 0.001;
            client.smoothed_rtt = client.clock_guard.best_rtt_ms() * 0.001;
            client.best_rtt = client.clock_guard.best_rtt_ms() * 0.001;
        }
        client.estimated_server_time = client.clock_guard.estimated_server_ms() * 0.001;
        return;
    }

    if (echo_time > 0.0 && echo_time <= now) {
        const f64 rtt = now - echo_time;
        if (rtt >= 0.0 && rtt <= 1.0) {
            client.rtt_window.push_back(RttSample{now, rtt});
            while (!client.rtt_window.empty() && now - client.rtt_window.front().time > 5.0) {
                erase_prefix(client.rtt_window, 1);
            }

            f64 minimum = std::numeric_limits<f64>::max();
            f64 minimum_offset = client.clock_offset;
            for (const RttSample& sample : client.rtt_window) {
                if (sample.rtt < minimum) {
                    minimum = sample.rtt;
                    minimum_offset = server_time + sample.rtt * 0.5 - now;
                }
            }
            if (minimum < std::numeric_limits<f64>::max()) {
                if (client.smoothed_rtt <= 0.0) {
                    client.smoothed_rtt = minimum;
                    client.clock_offset = minimum_offset;
                } else {
                    client.smoothed_rtt = client.smoothed_rtt * 0.9 + minimum * 0.1;
                    if (minimum < client.best_rtt) {
                        client.best_rtt = minimum;
                        client.clock_offset = minimum_offset;
                    }
                }
            }
        }
    }
    client.estimated_server_time = now + client.clock_offset;
}

void predict_and_send(ClientState& client, u32 tick, f64 now, const SoakConfig& config, bool input_active) {
    if (!client.online || client.awaiting_baseline) {
        return;
    }

    if (net_soak_clock_guard_enabled()) {
        // Advance the wrap-safe clock and prune every tick, even when no echo
        // arrives. Gate OFF leaves this path untouched.
        client.clock_guard.advance(static_cast<u64>(now * 1'000.0));
        client.estimated_server_time = client.clock_guard.estimated_server_ms() * 0.001;
    }

    if (input_active) {
        const f64 phase = now * 0.7 + static_cast<f64>(client.player) * 1.1;
        SimCommand command;
        command.seq = client.next_seq++;
        command.mx = quantize_axis(static_cast<f32>(std::cos(phase)));
        command.my = quantize_axis(static_cast<f32>(std::sin(phase)));
        command.yaw = quantize_yaw(phase + 1.5707963267948966);
        command.buttons = ((tick + client.player * 31u) % 240u) < 2u ? 1u : 0u;
        command.dt_ticks = 1;

        const SimState after = step_state(client.predicted, command, static_cast<f32>(config.tick_seconds));
        client.pending.push_back(PendingCommand{command, after});
        client.predicted = after;
        ++client.commands_created;
    }

    Array<u8> packet;
    packet.reserve(160);
    ByteWriter writer(packet);
    writer.u8v(static_cast<u8>(Msg::Command));
    writer.u16v(static_cast<u16>(client.player));
    writer.u32v(client.acked_event_seq);
    writer.f64v(now);

    // The resend window is a tick count; raise it until it covers the profile RTT so a high
    // tick rate does not starve the server between snapshots.
    const f64 window_seconds =
        (std::max(config.profile.latency_ms, 0.0) * 2.0 + 30.0) * 0.001 +
        (config.tick_seconds > 0.0 ? config.tick_seconds : (1.0 / 60.0));
    const usize configured = std::max<usize>(config.command_resend_window, 1);
    const usize resend_window = std::max<usize>(
        configured, static_cast<usize>(std::ceil(
                        window_seconds /
                        (config.tick_seconds > 0.0 ? config.tick_seconds : (1.0 / 60.0)))));
    const usize resend_clamped =
        std::max<usize>(1, std::min<usize>(resend_window, kMaxCommandsPerPacket));
    usize count = std::min(client.pending.size(), resend_clamped);
    writer.u8v(static_cast<u8>(count));
    for (usize index = 0; index < count; ++index) {
        write_command(writer, client.pending[index].command);
    }
    if (packet.size() > kMaxPacket) {
        packet.resize(kMaxPacket);
    }

    client.up_bytes += static_cast<f64>(packet.size());
    (void)client.up.send(now, packet.data(), packet.size(), NetLane::UnreliableSequenced);
}

void receive_commands(ServerPeer& peer, const NetSimPacket& packet) {
    ByteReader reader(packet.data.data(), packet.data.size());
    u8 type = 0;
    u16 player = 0;
    u32 acked_events = 0;
    f64 client_time = 0.0;
    u8 count = 0;
    if (!reader.u8v(type) || type != static_cast<u8>(Msg::Command) || !reader.u16v(player) ||
        player != static_cast<u16>(peer.player) || !reader.u32v(acked_events) || !reader.f64v(client_time) ||
        !reader.u8v(count) || count > kMaxCommandsPerPacket) {
        return;
    }

    peer.last_echo_time = client_time;
    peer.acked_event_seq = std::max(peer.acked_event_seq, acked_events);
    peer.needs_snapshot_baseline = false;

    for (u8 index = 0; index < count; ++index) {
        SimCommand command;
        if (!read_command(reader, command)) {
            return;
        }
        insert_command(peer, command);
    }
    if (!reader.at_end()) {
        return;
    }
}

void receive_hitscan(ServerPeer& peer, const NetSimPacket& packet, Array<PendingHit>& hits) {
    ByteReader reader(packet.data.data(), packet.data.size());
    u8 type = 0;
    u16 shooter = 0;
    f32 rtt = 0.0f;
    u16 claimed_target = 0;
    PendingHit hit;
    if (!reader.u8v(type) || type != static_cast<u8>(Msg::Hitscan) || !reader.u16v(shooter) ||
        shooter != static_cast<u16>(peer.player) || !reader.vec3(hit.request.origin) ||
        !reader.vec3(hit.request.direction) || !reader.f32v(hit.request.max_distance) || !reader.f32v(rtt) ||
        !reader.u16v(claimed_target) || !reader.vec3(hit.claim.point)) {
        return;
    }
    if (!reader.at_end()) {
        return;
    }
    hit.request.shooter = peer.player;
    hit.request.rtt_seconds = static_cast<f64>(rtt);
    hit.claim.target = static_cast<PlayerId>(claimed_target);
    hits.push_back(hit);
}

void send_ack(ServerPeer& peer, ClientState& client, u32 tick, f64 now, bool baseline) {
    Array<u8> packet;
    packet.reserve(96);
    ByteWriter writer(packet);
    writer.u8v(static_cast<u8>(Msg::Ack));
    writer.u16v(static_cast<u16>(peer.player));
    writer.u32v(peer.last_seq);
    writer.u32v(peer.acked_event_seq);
    writer.u32v(tick);
    writer.f64v(now);
    writer.f64v(peer.last_echo_time);
    writer.u8v(baseline ? 1u : 0u);
    write_state(writer, peer.state, true);

    client.down_bytes += static_cast<f64>(packet.size());
    (void)client.down.send(now, packet.data(), packet.size(), NetLane::UnreliableSequenced);
}

void send_snapshot(ServerPeer& peer, ClientState& client, u32 tick, f64 now, const Array<ServerPeer>& peers,
                   bool baseline) {
    Array<u8> packet;
    packet.reserve(16 + peers.size() * 32);
    ByteWriter writer(packet);
    writer.u8v(static_cast<u8>(Msg::Snapshot));
    writer.u32v(tick);
    writer.f64v(now);
    writer.u8v(baseline ? 1u : 0u);
    writer.u16v(static_cast<u16>(peers.size()));
    for (const ServerPeer& player : peers) {
        writer.u16v(static_cast<u16>(player.player));
        write_state(writer, player.state, true);
    }

    client.down_bytes += static_cast<f64>(packet.size());
    (void)client.down.send(now, packet.data(), packet.size(), NetLane::UnreliableSequenced);
    (void)peer;
}

void send_prop_events(ServerPeer& peer, ClientState& client, f64 now, const Array<Prop>& props,
                      const Array<PropEvent>& events, u32 next_event_seq) {
    if (peer.needs_event_baseline) {
        if (peer.last_event_send >= 0.0 && now - peer.last_event_send < kBaselineResendSeconds) {
            return;
        }
        Array<u8> packet;
        packet.reserve(16 + props.size() * 24);
        ByteWriter writer(packet);
        writer.u8v(static_cast<u8>(Msg::PropState));
        writer.u8v(1u); // baseline
        writer.u32v(next_event_seq);
        writer.u16v(static_cast<u16>(props.size()));
        for (const Prop& prop : props) {
            writer.u32v(prop.id);
            writer.vec3(prop.position);
        }
        peer.event_baseline_next = next_event_seq;
        peer.last_event_send = now;
        client.down_bytes += static_cast<f64>(packet.size());
        (void)client.down.send(now, packet.data(), packet.size(), NetLane::UnreliableSequenced);
        return;
    }

    if (peer.acked_event_seq + 1 >= next_event_seq) {
        return;
    }
    if (peer.last_event_send >= 0.0 && now - peer.last_event_send < kEventResendSeconds) {
        return;
    }

    const u32 first_seq = peer.acked_event_seq + 1;
    if (first_seq > static_cast<u32>(events.size())) {
        return;
    }

    Array<u8> packet;
    packet.reserve(16 + kEventResend * 24);
    ByteWriter writer(packet);
    writer.u8v(static_cast<u8>(Msg::PropState));
    writer.u8v(0u);
    writer.u32v(next_event_seq);
    const usize start = static_cast<usize>(first_seq - 1);
    const usize count = std::min(static_cast<usize>(kEventResend), events.size() - start);
    writer.u16v(static_cast<u16>(count));
    for (usize index = start; index < start + count; ++index) {
        const PropEvent& event = events[index];
        writer.u32v(event.seq);
        writer.u8v(static_cast<u8>(event.kind));
        writer.u32v(event.prop_id);
        writer.vec3(event.position);
    }
    peer.last_event_send = now;
    client.down_bytes += static_cast<f64>(packet.size());
    (void)client.down.send(now, packet.data(), packet.size(), NetLane::UnreliableSequenced);
}

void receive_ack(ClientState& client, const NetSimPacket& packet, f64 now, const SoakConfig& config) {
    ByteReader reader(packet.data.data(), packet.data.size());
    u8 type = 0;
    u16 player = 0;
    u32 ack_seq = 0;
    u32 acked_events = 0;
    u32 server_tick = 0;
    f64 server_time = 0.0;
    f64 echo_time = 0.0;
    u8 baseline = 0;
    SimState ack_state;
    bool alive = true;
    if (!reader.u8v(type) || type != static_cast<u8>(Msg::Ack) || !reader.u16v(player) ||
        player != static_cast<u16>(client.player) || !reader.u32v(ack_seq) || !reader.u32v(acked_events) ||
        !reader.u32v(server_tick) || !reader.f64v(server_time) || !reader.f64v(echo_time) ||
        !reader.u8v(baseline) || !read_state(reader, ack_state, alive)) {
        return;
    }
    if (!reader.at_end()) {
        return;
    }
    (void)server_tick;
    (void)baseline;
    (void)acked_events;
    (void)alive;

    update_clock(client, now, server_time, echo_time);

    if (client.awaiting_baseline) {
        return;
    }
    if (client.has_ack && ack_seq <= client.last_ack_seq) {
        return;
    }

    client.has_ack = true;
    client.last_ack_seq = ack_seq;
    client.last_ack_state = ack_state;

    while (!client.pending.empty() && client.pending.front().command.seq <= ack_seq) {
        erase_prefix(client.pending, 1);
    }

    SimState replay = ack_state;
    for (const PendingCommand& pending : client.pending) {
        replay = step_state(replay, pending.command, static_cast<f32>(config.tick_seconds));
    }

    const f64 error = static_cast<f64>(distance(replay.position, client.predicted.position));
    client.max_divergence = std::max(client.max_divergence, error);
    if (error > config.divergence_snap_meters) {
        client.predicted = replay;
        ++client.corrections;
    }
}

void receive_snapshot(ClientState& client, const NetSimPacket& packet, u32 player_count) {
    ByteReader reader(packet.data.data(), packet.data.size());
    u8 type = 0;
    u32 tick = 0;
    f64 server_time = 0.0;
    u8 baseline = 0;
    u16 count = 0;
    if (!reader.u8v(type) || type != static_cast<u8>(Msg::Snapshot) || !reader.u32v(tick) ||
        !reader.f64v(server_time) || !reader.u8v(baseline) || !reader.u16v(count) || count > 16 ||
        count != static_cast<u16>(player_count)) {
        return;
    }

    Array<PlayerSnapshot> players;
    players.reserve(count);
    for (u16 index = 0; index < count; ++index) {
        u16 id = 0;
        SimState state;
        bool alive = true;
        if (!reader.u16v(id) || !read_state(reader, state, alive)) {
            return;
        }
        players.push_back(PlayerSnapshot{static_cast<PlayerId>(id), state, alive});
    }
    if (!reader.at_end()) {
        return;
    }

    const bool apply_baseline = baseline != 0 && !client.baseline_received && client.awaiting_baseline;
    add_snapshot(client, tick, server_time, std::move(players), apply_baseline);
    if (apply_baseline) {
        client.baseline_received = true;
    }
    ++client.snapshots_received;
}

void receive_props(ClientState& client, const NetSimPacket& packet) {
    ByteReader reader(packet.data.data(), packet.data.size());
    u8 type = 0;
    u8 baseline = 0;
    u32 next_seq = 0;
    u16 count = 0;
    if (!reader.u8v(type) || type != static_cast<u8>(Msg::PropState) || !reader.u8v(baseline) ||
        !reader.u32v(next_seq) || !reader.u16v(count) || count > 128) {
        return;
    }

    Array<PropEvent> events;
    Array<Prop> props;
    events.reserve(count);
    props.reserve(count);

    if (baseline != 0) {
        if (client.event_baseline_received && next_seq < client.next_event_seq) {
            return; // stale baseline; never rewind the event stream
        }
        for (u16 index = 0; index < count; ++index) {
            u32 id = 0;
            Vec3 position;
            if (!reader.u32v(id) || !reader.vec3(position)) {
                return;
            }
            props.push_back(Prop{id, position});
        }
        if (!reader.at_end()) {
            return;
        }
        client.props = std::move(props);
        client.next_event_seq = next_seq;
        client.acked_event_seq = next_seq > 0 ? next_seq - 1 : 0;
        client.out_of_order_events.clear();
        client.event_baseline_received = true;
        return;
    }

    for (u16 index = 0; index < count; ++index) {
        PropEvent event;
        u8 kind = 0;
        if (!reader.u32v(event.seq) || !reader.u8v(kind) || !reader.u32v(event.prop_id) ||
            !reader.vec3(event.position)) {
            return;
        }
        event.kind = kind == static_cast<u8>(EventKind::Despawn) ? EventKind::Despawn : EventKind::Spawn;
        events.push_back(event);
    }
    if (!reader.at_end()) {
        return;
    }
    apply_prop_events(client, events);
}

void fire_hitscan(ClientState& client, f64 now, u32 player_count, f64 interpolation_delay) {
    if (player_count < 2 || client.snapshots.empty()) {
        return;
    }

    const PlayerId target = static_cast<PlayerId>((client.player + 1u + client.shot_index) % player_count);
    ++client.shot_index;
    if (target == client.player) {
        return;
    }

    const f64 render_time = client.estimated_server_time - interpolation_delay;
    SimState target_state;
    bool alive = false;
    if (!sample_client_player(client, target, render_time, target_state, alive) || !alive) {
        return;
    }

    const Vec3 target_center = capsule_center(target_state.position);
    const Vec3 origin = client.predicted.position + Vec3{0.0f, kEyeHeight, 0.0f};
    const Vec3 delta = target_center - origin;
    const f32 length_delta = length(delta);
    if (!(length_delta > 0.001f)) {
        return;
    }

    Array<u8> packet;
    packet.reserve(64);
    ByteWriter writer(packet);
    writer.u8v(static_cast<u8>(Msg::Hitscan));
    writer.u16v(static_cast<u16>(client.player));
    writer.vec3(origin);
    writer.vec3(delta / length_delta);
    writer.f32v(200.0f);
    writer.f32v(static_cast<f32>(client.smoothed_rtt));
    writer.u16v(static_cast<u16>(target));
    writer.vec3(target_center);

    client.up_bytes += static_cast<f64>(packet.size());
    (void)client.up.send(now, packet.data(), packet.size(), NetLane::UnreliableSequenced);
    ++client.shots_fired;
}

[[nodiscard]] bool read_props_baseline_ok(const ClientState& client, const Array<Prop>& server_props) {
    return same_prop_set(client.props, server_props);
}

} // namespace

SoakReport run_soak(const SoakConfig& config) {
    SoakReport report;
    const u32 player_count = std::max(1u, std::min(config.player_count, 16u));
    const u32 max_props = std::max(config.max_props, 1u);
    const f64 dt64 = config.tick_seconds > 0.0 ? config.tick_seconds : (1.0 / 60.0);
    const f32 dt = static_cast<f32>(dt64);
    // The configured history depth and resend window are tick counts. At high tick rates the
    // fixed defaults span less than the documented rewind/RTT windows, so a worst-case soak
    // would reject every hit or starve the command stream. Treat the configured counts as
    // minimums and raise them until they cover the time windows.
    const f64 required_history_seconds = std::max(config.max_rewind_seconds, 0.0) +
                                         std::max(config.interpolation_delay_seconds, 0.0) + dt64;
    const u32 history_ticks = static_cast<u32>(std::min<f64>(
        65535.0, std::max<f64>(static_cast<f64>(config.history_ticks),
                              std::ceil(required_history_seconds / dt64))));
    const u64 total_ticks = static_cast<u64>(std::max(1.0, std::round(config.duration_seconds / dt64)));
    const u32 snapshot_interval = std::max(1u, config.snapshot_interval_ticks);
    const u64 drain_ticks = static_cast<u64>(std::max(0.0, config.drain_seconds / dt64));
    const u64 input_end_tick = total_ticks > drain_ticks ? total_ticks - drain_ticks : 0;
    const u64 reconnect_tick = static_cast<u64>(std::max(0.0, config.reconnect_at_seconds / dt64));
    const u64 reconnect_back_tick =
        reconnect_tick + static_cast<u64>(std::max(0.0, config.reconnect_downtime_seconds / dt64));

    report.player_count = player_count;
    report.profile = config.profile.name != nullptr ? config.profile.name : "custom";
    report.seed = config.seed;
    report.simulated_seconds = config.duration_seconds;
    report.rss_start = process_resident_bytes();
    report.rss_peak = report.rss_start;

    Array<ServerPeer> peers;
    peers.reserve(player_count);
    Array<ClientState> clients;
    clients.reserve(player_count);
    for (u32 player = 0; player < player_count; ++player) {
        ServerPeer peer;
        peer.player = player;
        peer.state.position = spawn_position(player, player_count);
        peer.state.on_ground = true;
        peers.push_back(std::move(peer));

        ClientState client;
        client.player = player;
        client.predicted = peers.back().state;
        client.up.reset(config.profile, config.seed ^ (0x9E3779B97F4A7C15ull * (player + 1u)));
        client.down.reset(config.profile, config.seed ^ (0xD1B54A32D192ED03ull * (player + 3u)));
        client.rtt_window.reserve(320);
        client.pending.reserve(64);
        client.snapshots.reserve(kSnapshotRing);
        client.props.reserve(max_props + 4);
        client.out_of_order_events.reserve(64);
        client.estimated_server_time = 0.0;
        clients.push_back(std::move(client));
    }

    CapsuleHistory history(history_ticks, player_count, config.tick_seconds);
    RewindPolicy policy;
    policy.max_rewind_seconds = config.max_rewind_seconds;
    policy.interpolation_delay_seconds = config.interpolation_delay_seconds;
    HitValidator validator(policy);

    Array<Prop> props;
    props.reserve(max_props + 4);
    Array<PropEvent> events;
    events.reserve(4096);
    u32 next_event_seq = 1;
    u32 next_prop_id = 1;
    u64 spawns = 0;
    u64 despawns = 0;

    const auto emit_event = [&](EventKind kind, u32 prop_id, const Vec3& position) {
        PropEvent event;
        event.seq = next_event_seq++;
        event.kind = kind;
        event.prop_id = prop_id;
        event.position = position;
        events.push_back(event);
    };

    const u32 initial_props = std::min(max_props, 8u);
    for (u32 index = 0; index < initial_props; ++index) {
        const Vec3 position{static_cast<f32>(-18.0 + 6.0 * static_cast<f64>(index)), 0.5f,
                            static_cast<f32>(4.0 + 3.0 * static_cast<f64>(index % 3))};
        const u32 id = next_prop_id++;
        props.push_back(Prop{id, position});
        emit_event(EventKind::Spawn, id, position);
        ++spawns;
    }

    Array<u32> accepted_by_player;
    Array<u32> rejected_by_player;
    accepted_by_player.resize(player_count);
    rejected_by_player.resize(player_count);
    for (u32& value : accepted_by_player) {
        value = 0;
    }
    for (u32& value : rejected_by_player) {
        value = 0;
    }

    if (config.record_samples) {
        report.samples.reserve(static_cast<usize>(config.duration_seconds) * player_count + player_count);
    }

    Array<PendingHit> pending_hits;
    pending_hits.reserve(player_count);
    f64 next_spawn_time = static_cast<f64>(config.spawn_interval_seconds);
    bool reconnect_done = !config.reconnect || reconnect_tick >= total_ticks;
    u64 last_sample_second = 0;
    f64 total_bytes = 0.0;

    for (u64 tick = 0; tick < total_ticks; ++tick) {
        const f64 now = static_cast<f64>(tick) * dt64;
        const bool input_active = tick < input_end_tick;

        if (config.reconnect && !reconnect_done && tick == reconnect_tick && player_count > 1) {
            ClientState& client = clients[1];
            ServerPeer& peer = peers[1];
            client.online = false;
            client.awaiting_baseline = true;
            client.baseline_received = false;
            client.event_baseline_received = false;
            client.has_ack = false;
            client.pending.clear();
            client.snapshots.clear();
            client.props.clear();
            client.out_of_order_events.clear();
            client.next_seq = 1;
            client.next_event_seq = 1;
            client.acked_event_seq = 0;
            client.rtt_window.clear();
            client.smoothed_rtt = 0.0;
            client.best_rtt = std::numeric_limits<f64>::max();
            client.clock_offset = 0.0;
            if (net_soak_clock_guard_enabled()) {
                client.clock_guard.reset(); // re-base the guarded clock on reconnect
            }
            client.up.clear();
            client.down.clear();
            peer.queue.clear();
            peer.last_seq = 0;
            peer.acked_event_seq = 0;
            peer.needs_snapshot_baseline = true;
            peer.needs_event_baseline = true;
            peer.last_event_send = -1.0;
            peer.last_echo_time = 0.0;
            peer.event_baseline_next = 0;
            ++report.reconnect_attempts;
        }
        if (config.reconnect && !reconnect_done && tick == reconnect_back_tick && player_count > 1) {
            clients[1].online = true;
            clients[1].reconnected = true;
            reconnect_done = true;
        }

        // Client input, prediction, and uplink.
        for (u32 player = 0; player < player_count; ++player) {
            ClientState& client = clients[player];
            ServerPeer& peer = peers[player];
            if (!client.online) {
                continue;
            }
            predict_and_send(client, static_cast<u32>(tick), now, config, input_active);

            if (input_active && !client.awaiting_baseline && client.online) {
                client.shot_timer += dt64;
                if (client.shot_timer >= config.hitscan_interval_seconds) {
                    client.shot_timer -= config.hitscan_interval_seconds;
                    fire_hitscan(client, now, player_count, config.interpolation_delay_seconds);
                }
            }

            while (true) {
                NetSimPacket packet;
                if (!client.up.receive(now, packet)) {
                    break;
                }
                if (packet.data.empty()) {
                    continue;
                }
                const u8 type = packet.data[0];
                if (type == static_cast<u8>(Msg::Command)) {
                    receive_commands(peer, packet);
                } else if (type == static_cast<u8>(Msg::Hitscan)) {
                    receive_hitscan(peer, packet, pending_hits);
                }
            }
        }

        // Server applies contiguous commands within a small per-tick budget.
        for (u32 player = 0; player < player_count; ++player) {
            ServerPeer& peer = peers[player];
            u32 budget = std::max(1u, config.command_budget_per_tick);
            while (budget > 0 && !peer.queue.empty()) {
                if (peer.queue.front().seq <= peer.last_seq) {
                    erase_prefix(peer.queue, 1);
                    continue;
                }
                if (peer.queue.front().seq != peer.last_seq + 1) {
                    break;
                }
                const SimCommand command = peer.queue.front();
                erase_prefix(peer.queue, 1);
                peer.state = step_state(peer.state, command, dt);
                peer.last_seq = command.seq;
                ++peer.commands_applied;
                --budget;
            }
        }

        // History is recorded after the authoritative step and before hits are
        // validated against it.
        for (u32 player = 0; player < player_count; ++player) {
            (void)history.record(peers[player].player, static_cast<NetTick>(tick), now,
                                 capsule_for(peers[player].state));
        }

        for (const PendingHit& pending : pending_hits) {
            HitscanRequest request = pending.request;
            request.server_time = now;
            const HitValidation result = validator.validate(history, request, &pending.claim);
            ++report.hit_requests;
            if (result.clamped_by_policy || result.clamped_by_history) {
                ++report.hit_clamps;
            }
            report.max_rewind_ms = std::max(report.max_rewind_ms, result.rewind_seconds * 1000.0);
            if (result.target == request.shooter) {
                ++report.shooter_hits;
            }
            if (result.hit && result.claim_accepted) {
                ++report.hit_accepted;
                ++accepted_by_player[static_cast<usize>(request.shooter)];
            } else {
                ++report.hit_rejected;
                ++rejected_by_player[static_cast<usize>(request.shooter)];
            }
        }
        pending_hits.clear();

        // Server props: periodic spawn/despawn, then replication.
        if (now + 1.0e-9 >= next_spawn_time) {
            next_spawn_time += std::max(config.spawn_interval_seconds, 0.1);
            if (props.size() >= max_props) {
                const Prop oldest = props.front();
                erase_prefix(props, 1);
                emit_event(EventKind::Despawn, oldest.id, oldest.position);
                ++despawns;
            }
            const f32 x = static_cast<f32>(-20.0 + 4.0 * static_cast<f64>(next_prop_id % 11u));
            const f32 z = static_cast<f32>(10.0 + 3.0 * static_cast<f64>(next_prop_id % 7u));
            const u32 id = next_prop_id++;
            props.push_back(Prop{id, Vec3{x, 0.5f, z}});
            emit_event(EventKind::Spawn, id, Vec3{x, 0.5f, z});
            ++spawns;
        }

        const bool send_tick = tick % snapshot_interval == 0;
        for (u32 player = 0; player < player_count; ++player) {
            ClientState& client = clients[player];
            if (!client.online) {
                continue;
            }
            ServerPeer& peer = peers[player];
            send_prop_events(peer, client, now, props, events, next_event_seq);
            if (peer.needs_event_baseline && peer.event_baseline_next > 0 &&
                peer.acked_event_seq + 1u >= peer.event_baseline_next) {
                peer.needs_event_baseline = false;
            }
            if (send_tick) {
                send_snapshot(peer, client, static_cast<u32>(tick), now, peers, peer.needs_snapshot_baseline);
                send_ack(peer, client, static_cast<u32>(tick), now, peer.needs_snapshot_baseline);
            }
        }

        // Client downlink.
        for (u32 player = 0; player < player_count; ++player) {
            ClientState& client = clients[player];
            while (client.online) {
                NetSimPacket packet;
                if (!client.down.receive(now, packet)) {
                    break;
                }
                if (packet.data.empty()) {
                    continue;
                }
                const u8 type = packet.data[0];
                if (type == static_cast<u8>(Msg::Snapshot)) {
                    receive_snapshot(client, packet, player_count);
                } else if (type == static_cast<u8>(Msg::Ack)) {
                    receive_ack(client, packet, now, config);
                } else if (type == static_cast<u8>(Msg::PropState)) {
                    receive_props(client, packet);
                }
            }
        }

        // Per-second metrics.
        const u64 second = static_cast<u64>(std::floor(now));
        if (tick % 60u == 0u && second != last_sample_second) {
            last_sample_second = second;
            const u64 rss = process_resident_bytes();
            report.rss_peak = std::max(report.rss_peak, rss);
            report.rss_end = rss;
            for (u32 player = 0; player < player_count; ++player) {
                ClientState& client = clients[player];
                const f64 up_delta = client.up_bytes - client.last_sample_up;
                const f64 down_delta = client.down_bytes - client.last_sample_down;
                client.last_sample_up = client.up_bytes;
                client.last_sample_down = client.down_bytes;
                const f64 bandwidth = up_delta + down_delta;
                client.peak_bandwidth = std::max(client.peak_bandwidth, bandwidth);
                total_bytes += bandwidth;
                if (config.record_samples) {
                    SoakSample sample;
                    sample.time = now;
                    sample.player = client.player;
                    sample.bytes_sent = up_delta;
                    sample.bytes_received = down_delta;
                    sample.rtt_ms = client.smoothed_rtt * 1000.0;
                    sample.loss = client.down.stats().loss_rate();
                    sample.corrections = client.corrections;
                    sample.known_entities =
                        latest_known_players(client) + static_cast<u32>(client.props.size());
                    sample.rss_bytes = rss;
                    report.samples.push_back(sample);
                }
            }
        }
    }

    report.ticks = total_ticks;
    report.spawns = spawns;
    report.despawns = despawns;
    report.history_bytes = history.memory_bytes();

    report.corrections = 0;
    report.max_divergence = 0.0;
    report.final_divergence = 0.0;
    for (u32 player = 0; player < player_count; ++player) {
        ClientState& client = clients[player];
        report.corrections += client.corrections;
        report.max_divergence = std::max(report.max_divergence, client.max_divergence);
        if (client.has_ack) {
            client.final_divergence =
                static_cast<f64>(distance(client.predicted.position, client.last_ack_state.position));
        }
        report.final_divergence = std::max(report.final_divergence, client.final_divergence);
    }

    report.orphan_entities = 0;
    for (u32 player = 0; player < player_count; ++player) {
        const ClientState& client = clients[player];
        if (!read_props_baseline_ok(client, props)) {
            for (const Prop& prop : client.props) {
                bool found = false;
                for (const Prop& server_prop : props) {
                    if (server_prop.id == prop.id) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    ++report.orphan_entities;
                }
            }
            for (const Prop& server_prop : props) {
                bool found = false;
                for (const Prop& prop : client.props) {
                    if (prop.id == server_prop.id) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    ++report.orphan_entities;
                }
            }
        }
        const u32 known_players = latest_known_players(client);
        if (known_players != player_count) {
            report.orphan_entities += static_cast<u64>(
                known_players > player_count ? known_players - player_count : player_count - known_players);
        }
    }

    report.hit_accept_ratio = report.hit_requests > 0 ? static_cast<f64>(report.hit_accepted) /
                                                            static_cast<f64>(report.hit_requests)
                                                      : 0.0;

    // Bandwidth, RTT, and loss summaries.
    Array<f64> rtt_values;
    rtt_values.reserve(report.samples.size());
    f64 offered = 0.0;
    f64 dropped = 0.0;
    for (const SoakSample& sample : report.samples) {
        rtt_values.push_back(sample.rtt_ms);
    }
    for (u32 player = 0; player < player_count; ++player) {
        const ClientState& client = clients[player];
        for (const NetSimChannel* channel : {&client.up, &client.down}) {
            offered += static_cast<f64>(channel->stats().offered_packets);
            dropped +=
                static_cast<f64>(channel->stats().dropped_loss + channel->stats().dropped_bandwidth +
                                 channel->stats().dropped_oversize + channel->stats().dropped_queue_full);
        }
    }
    report.measured_loss = offered > 0.0 ? dropped / offered : 0.0;
    const PercentileSummary rtt = summarize_percentiles(std::move(rtt_values));
    report.p50_rtt_ms = rtt.p50;
    report.p95_rtt_ms = rtt.p95;
    report.p99_rtt_ms = rtt.p99;

    for (const SoakSample& sample : report.samples) {
        report.peak_bandwidth_bytes_per_second =
            std::max(report.peak_bandwidth_bytes_per_second, sample.bytes_sent + sample.bytes_received);
    }
    for (u32 player = 0; player < player_count; ++player) {
        report.peak_bandwidth_bytes_per_second =
            std::max(report.peak_bandwidth_bytes_per_second, clients[player].peak_bandwidth);
    }
    if (report.simulated_seconds > 0.0 && player_count > 0) {
        report.mean_bandwidth_bytes_per_second =
            total_bytes / report.simulated_seconds / static_cast<f64>(player_count);
    }

    for (u32 player = 0; player < player_count; ++player) {
        const ClientState& client = clients[player];
        SoakClientReport out;
        out.player = client.player;
        out.bytes_sent = client.up_bytes;
        out.bytes_received = client.down_bytes;
        out.peak_bytes_per_second = client.peak_bandwidth;
        out.commands_sent = client.commands_created;
        out.commands_applied = peers[player].commands_applied;
        out.snapshots_received = client.snapshots_received;
        out.corrections = client.corrections;
        out.shots_fired = client.shots_fired;
        out.claims_accepted = accepted_by_player[player];
        out.claims_rejected = rejected_by_player[player];
        out.events_received = client.events_received;
        out.known_entities = latest_known_players(client) + static_cast<u32>(client.props.size());
        out.max_divergence = client.max_divergence;
        out.reconnected = client.reconnected;

        Array<f64> client_rtt;
        for (const SoakSample& sample : report.samples) {
            if (sample.player == client.player) {
                client_rtt.push_back(sample.rtt_ms);
            }
        }
        const PercentileSummary summary = summarize_percentiles(std::move(client_rtt));
        out.p50_rtt_ms = summary.p50;
        out.p99_rtt_ms = summary.p99;
        report.clients.push_back(out);
    }

    report.rss_end = report.rss_end != 0 ? report.rss_end : process_resident_bytes();
    report.rss_flat = report.rss_start == 0 ||
                      static_cast<f64>(report.rss_peak - std::min(report.rss_peak, report.rss_start)) <=
                          config.max_rss_growth_bytes;

    report.bandwidth_ok = report.peak_bandwidth_bytes_per_second <= config.bandwidth_budget_bytes_per_second;
    report.divergence_ok = report.max_divergence <= config.divergence_snap_meters &&
                           report.final_divergence <= config.convergence_tolerance_meters;
    report.entities_ok = report.orphan_entities == 0;
    report.hitscan_ok = report.shooter_hits == 0 && report.hit_accept_ratio >= 0.90 &&
                        report.max_rewind_ms <= (config.max_rewind_seconds * 1000.0 + 0.5);
    report.reconnect_successes = 0;
    for (const SoakClientReport& client : report.clients) {
        if (client.reconnected) {
            ++report.reconnect_successes;
        }
    }
    report.reconnect_clean =
        report.reconnect_attempts == 0 ||
        (report.reconnect_successes >= report.reconnect_attempts && report.orphan_entities == 0);

    report.ok = report.player_count == player_count && report.ticks > 0 && report.bandwidth_ok &&
                report.divergence_ok && report.entities_ok && report.hitscan_ok && report.reconnect_clean &&
                report.rss_flat;
    return report;
}

std::string soak_report_csv(const SoakReport& report) {
    std::ostringstream out;
    out << "time,player,bytes_sent,bytes_received,rtt_ms,loss,corrections,known_entities,rss_bytes\n";
    out << std::fixed << std::setprecision(6);
    for (const SoakSample& sample : report.samples) {
        out << sample.time << ',' << sample.player << ',' << sample.bytes_sent << ',' << sample.bytes_received
            << ',' << sample.rtt_ms << ',' << sample.loss << ',' << sample.corrections << ','
            << sample.known_entities << ',' << sample.rss_bytes << '\n';
    }
    return out.str();
}

} // namespace whale::net

#pragma once

// Binary codec for game::SimulatorSnapshot. SaveGame is a JSON progress
// document; the aggregate simulator snapshot is a fixed-layout binary blob that
// can be carried as a string field and restored into a freshly built world.
//
// Layout (little-endian, no padding, all floats are IEEE-754 binary32):
//   magic u32 = 0x534E4150 ("SNAP"), version u32 = 1, flags u32
//   [flags bit 0] physics: u32 body_count, bodies; u32 joint_count, joints
//   [flags bit 1] animation: clips/times/bools
//   [flags bit 2] navigation: u32 point_count, points, velocity, waypoint, statuses
//   [flags bit 3] rng: u64 state
//   checksum u32 = FNV-1a of every preceding byte
//
// Counts are bounded by the image size on read, so a corrupt blob is rejected
// before any allocation. Strings are not present: every field is arithmetic.

#include "whale/game/SimulatorSnapshot.h"

#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whale::game {

namespace simulator_snapshot_codec_detail {

inline constexpr u32 kMagic = 0x534E4150u; // "SNAP"
inline constexpr u32 kVersion = 1u;
inline constexpr u32 kChecksumOffset = static_cast<u32>(0xCBF29CE484222325ull);
inline constexpr u32 kChecksumPrime = 0x01000193u;

struct Writer {
    std::vector<u8> bytes;

    void raw(const void* data, usize size) {
        const u8* cursor = static_cast<const u8*>(data);
        bytes.insert(bytes.end(), cursor, cursor + size);
    }
    template <typename T> void pod(const T& value) { raw(&value, sizeof(T)); }
    void u8_value(u8 value) { pod(value); }
    void u16_value(u16 value) { pod(value); }
    void u32_value(u32 value) { pod(value); }
    void u64_value(u64 value) { pod(value); }
    void f32_value(f32 value) { pod(value); }
    void vec3(const Vec3& v) {
        f32_value(v.x);
        f32_value(v.y);
        f32_value(v.z);
    }
    void quat(const Quat& q) {
        f32_value(q.x);
        f32_value(q.y);
        f32_value(q.z);
        f32_value(q.w);
    }
};

struct Reader {
    std::span<const u8> bytes;
    usize cursor = 0;
    bool ok = true;

    bool remaining(usize size) noexcept { return size <= bytes.size() - cursor; }

    template <typename T> T pod() {
        T value{};
        if (!remaining(sizeof(T))) {
            ok = false;
            return value;
        }
        std::memcpy(&value, bytes.data() + cursor, sizeof(T));
        cursor += sizeof(T);
        return value;
    }
    u8 u8_value() { return pod<u8>(); }
    u16 u16_value() { return pod<u16>(); }
    u32 u32_value() { return pod<u32>(); }
    u64 u64_value() { return pod<u64>(); }
    f32 f32_value() { return pod<f32>(); }
    Vec3 vec3() { return {f32_value(), f32_value(), f32_value()}; }
    Quat quat() {
        const f32 x = f32_value();
        const f32 y = f32_value();
        const f32 z = f32_value();
        const f32 w = f32_value();
        return {x, y, z, w};
    }
};

inline u32 checksum(std::span<const u8> bytes) noexcept {
    u32 hash = kChecksumOffset;
    for (u8 byte : bytes) {
        hash ^= byte;
        hash *= kChecksumPrime;
    }
    return hash;
}

inline bool finite_vec3(const Vec3& v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
inline bool finite_quat(const Quat& q) noexcept {
    return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
}

} // namespace simulator_snapshot_codec_detail

// Serializes an aggregate. Returns an empty vector when a required float is
// non-finite (the snapshot would not be restorable).
[[nodiscard]] inline std::vector<u8> encode_simulator_snapshot(const SimulatorSnapshot& snapshot) {
    using namespace simulator_snapshot_codec_detail;
    Writer w;
    w.u32_value(kMagic);
    w.u32_value(kVersion);

    u32 flags = 0;
    if (snapshot.has_physics) {
        flags |= 1u;
    }
    if (snapshot.has_animation) {
        flags |= 2u;
    }
    if (snapshot.has_navigation) {
        flags |= 4u;
    }
    if (snapshot.has_rng) {
        flags |= 8u;
    }
    w.u32_value(flags);

    if (snapshot.has_physics) {
        w.u32_value(static_cast<u32>(snapshot.physics.bodies.size()));
        for (const auto& record : snapshot.physics.bodies) {
            const auto& s = record.state;
            if (!finite_vec3(s.position) || !finite_quat(s.rotation) ||
                !finite_vec3(s.linear_velocity) || !finite_vec3(s.angular_velocity) ||
                !std::isfinite(s.mass)) {
                return {};
            }
            w.u64_value(record.user_data);
            w.vec3(s.position);
            w.quat(s.rotation);
            w.vec3(s.linear_velocity);
            w.vec3(s.angular_velocity);
            w.u8_value(static_cast<u8>(s.motion));
            w.u8_value(s.active ? 1u : 0u);
            w.f32_value(s.mass);
        }
        w.u32_value(static_cast<u32>(snapshot.physics.joints.size()));
        for (const auto& record : snapshot.physics.joints) {
            const auto& s = record.state;
            if (!std::isfinite(s.value) || !std::isfinite(s.linear_impulse) ||
                !std::isfinite(s.angular_impulse) || !std::isfinite(s.force) ||
                !std::isfinite(s.torque)) {
                return {};
            }
            w.u64_value(record.user_data);
            w.u8_value(static_cast<u8>(s.type));
            w.u8_value(s.alive ? 1u : 0u);
            w.u8_value(s.enabled ? 1u : 0u);
            w.u8_value(s.broken ? 1u : 0u);
            w.f32_value(s.value);
            w.f32_value(s.linear_impulse);
            w.f32_value(s.angular_impulse);
            w.f32_value(s.force);
            w.f32_value(s.torque);
        }
    }

    if (snapshot.has_animation) {
        const auto& a = snapshot.animation;
        if (!std::isfinite(a.clip_time) || !std::isfinite(a.speed) ||
            !std::isfinite(a.time_scale) || !std::isfinite(a.state_elapsed)) {
            return {};
        }
        w.u16_value(a.clip);
        w.u16_value(a.state);
        w.f32_value(a.clip_time);
        w.f32_value(a.speed);
        w.f32_value(a.time_scale);
        w.f32_value(a.state_elapsed);
        w.u8_value(a.paused ? 1u : 0u);
        w.u8_value(a.has_state_machine ? 1u : 0u);
        w.u8_value(a.state_initialized ? 1u : 0u);
    }

    if (snapshot.has_navigation) {
        const auto& n = snapshot.navigation;
        if (!finite_vec3(n.velocity)) {
            return {};
        }
        w.u32_value(static_cast<u32>(n.path.points.size()));
        for (const Vec3& point : n.path.points) {
            if (!finite_vec3(point)) {
                return {};
            }
            w.vec3(point);
        }
        w.vec3(n.velocity);
        w.u64_value(static_cast<u64>(n.waypoint));
        w.u8_value(static_cast<u8>(n.path.status));
        w.u8_value(static_cast<u8>(n.status));
    }

    if (snapshot.has_rng) {
        w.u64_value(snapshot.rng_state);
    }

    w.u32_value(checksum(w.bytes));
    return std::move(w.bytes);
}

// Decodes a blob produced by encode_simulator_snapshot(). Returns nullopt on a
// bad magic/version, an out-of-range count, a truncated image or a bad checksum.
[[nodiscard]] inline std::optional<SimulatorSnapshot> decode_simulator_snapshot(
    std::span<const u8> bytes) {
    using namespace simulator_snapshot_codec_detail;

    constexpr usize kHeaderBytes = 12u;
    if (bytes.size() < kHeaderBytes + 4u) {
        return std::nullopt;
    }
    const u32 stored_checksum = *reinterpret_cast<const u32*>(bytes.data() + bytes.size() - 4u);
    if (checksum(bytes.subspan(0, bytes.size() - 4u)) != stored_checksum) {
        return std::nullopt;
    }

    Reader r{bytes.subspan(0, bytes.size() - 4u), 0, true};
    if (r.u32_value() != kMagic || r.u32_value() != kVersion) {
        return std::nullopt;
    }
    const u32 flags = r.u32_value();
    if ((flags & ~0xFu) != 0u) {
        return std::nullopt;
    }
    SimulatorSnapshot out;

    if ((flags & 1u) != 0u) {
        const u32 body_count = r.u32_value();
        if (!r.ok || body_count > (r.bytes.size() - r.cursor) / 66u) {
            return std::nullopt;
        }
        out.has_physics = true;
        out.physics.bodies.reserve(body_count);
        for (u32 i = 0; i < body_count; ++i) {
            physics::BodySnapshot record;
            record.user_data = r.u64_value();
            record.state.position = r.vec3();
            record.state.rotation = r.quat();
            record.state.linear_velocity = r.vec3();
            record.state.angular_velocity = r.vec3();
            record.state.motion = static_cast<physics::MotionType>(r.u8_value());
            record.state.active = r.u8_value() != 0u;
            record.state.mass = r.f32_value();
            if (!r.ok || !finite_vec3(record.state.position) ||
                !finite_quat(record.state.rotation) || !finite_vec3(record.state.linear_velocity) ||
                !finite_vec3(record.state.angular_velocity) || !std::isfinite(record.state.mass)) {
                return std::nullopt;
            }
            out.physics.bodies.push_back(record);
        }
        const u32 joint_count = r.u32_value();
        if (!r.ok || joint_count > (r.bytes.size() - r.cursor) / 32u) {
            return std::nullopt;
        }
        out.physics.joints.reserve(joint_count);
        for (u32 i = 0; i < joint_count; ++i) {
            physics::JointSnapshot record;
            record.user_data = r.u64_value();
            record.state.type = static_cast<physics::JointType>(r.u8_value());
            record.state.alive = r.u8_value() != 0u;
            record.state.enabled = r.u8_value() != 0u;
            record.state.broken = r.u8_value() != 0u;
            record.state.value = r.f32_value();
            record.state.linear_impulse = r.f32_value();
            record.state.angular_impulse = r.f32_value();
            record.state.force = r.f32_value();
            record.state.torque = r.f32_value();
            if (!r.ok || !std::isfinite(record.state.value) ||
                !std::isfinite(record.state.linear_impulse) ||
                !std::isfinite(record.state.angular_impulse) ||
                !std::isfinite(record.state.force) || !std::isfinite(record.state.torque)) {
                return std::nullopt;
            }
            out.physics.joints.push_back(record);
        }
    }

    if ((flags & 2u) != 0u) {
        out.has_animation = true;
        auto& a = out.animation;
        a.clip = r.u16_value();
        a.state = r.u16_value();
        a.clip_time = r.f32_value();
        a.speed = r.f32_value();
        a.time_scale = r.f32_value();
        a.state_elapsed = r.f32_value();
        a.paused = r.u8_value() != 0u;
        a.has_state_machine = r.u8_value() != 0u;
        a.state_initialized = r.u8_value() != 0u;
        if (!r.ok || !std::isfinite(a.clip_time) || !std::isfinite(a.speed) ||
            !std::isfinite(a.time_scale) || !std::isfinite(a.state_elapsed)) {
            return std::nullopt;
        }
    }

    if ((flags & 4u) != 0u) {
        out.has_navigation = true;
        auto& n = out.navigation;
        const u32 point_count = r.u32_value();
        if (!r.ok || point_count > (r.bytes.size() - r.cursor) / 12u) {
            return std::nullopt;
        }
        n.path.points.reserve(point_count);
        for (u32 i = 0; i < point_count; ++i) {
            const Vec3 point = r.vec3();
            if (!r.ok || !finite_vec3(point)) {
                return std::nullopt;
            }
            n.path.points.push_back(point);
        }
        n.velocity = r.vec3();
        n.waypoint = static_cast<usize>(r.u64_value());
        n.path.status = static_cast<navigation::NavPathStatus>(r.u8_value());
        n.status = static_cast<navigation::AgentStatus>(r.u8_value());
        if (!r.ok || !finite_vec3(n.velocity)) {
            return std::nullopt;
        }
    }

    if ((flags & 8u) != 0u) {
        out.has_rng = true;
        out.rng_state = r.u64_value();
        if (!r.ok) {
            return std::nullopt;
        }
    }

    if (r.cursor != r.bytes.size()) {
        return std::nullopt;
    }
    return out;
}

// Hex helpers so a blob can travel inside a JSON string field without a base64
// dependency. Each byte becomes two lowercase hex digits.
[[nodiscard]] inline std::string hex_encode(std::span<const u8> bytes) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2u);
    for (u8 byte : bytes) {
        text.push_back(kDigits[byte >> 4u]);
        text.push_back(kDigits[byte & 0xFu]);
    }
    return text;
}

[[nodiscard]] inline std::optional<std::vector<u8>> hex_decode(std::string_view text) {
    if ((text.size() & 1u) != 0u) {
        return std::nullopt;
    }
    const auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return c - 'a' + 10;
        }
        if (c >= 'A' && c <= 'F') {
            return c - 'A' + 10;
        }
        return -1;
    };
    std::vector<u8> bytes;
    bytes.reserve(text.size() / 2u);
    for (usize i = 0; i < text.size(); i += 2u) {
        const int high = nibble(text[i]);
        const int low = nibble(text[i + 1u]);
        if (high < 0 || low < 0) {
            return std::nullopt;
        }
        bytes.push_back(static_cast<u8>((high << 4) | low));
    }
    return bytes;
}

} // namespace whale::game

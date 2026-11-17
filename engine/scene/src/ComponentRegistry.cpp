#include "whale/scene/ComponentRegistry.h"

#include "whale/physics/DestructibleComponent.h"
#include "whale/scene/AudioComponents.h"
#include "whale/scene/AiComponents.h"
#include "whale/scene/Components.h"
#include "whale/scene/NavigationComponents.h"
#include "whale/scene/PhysicsComponents.h"
#include "whale/scene/Registry.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace whale {

namespace {

[[nodiscard]] bool read_f32_finite(BinaryReader& reader, f32& value) {
    return reader.read_f32(value) && std::isfinite(value);
}

[[nodiscard]] bool read_vec3_finite(BinaryReader& reader, Vec3& value) {
    return read_f32_finite(reader, value.x) && read_f32_finite(reader, value.y) &&
           read_f32_finite(reader, value.z);
}

[[nodiscard]] bool read_string_payload(BinaryReader& reader, u32 payload_size, std::string& value) {
    u32 length = 0;
    if (payload_size < sizeof(u32) || !reader.read_u32(length) || length > payload_size - sizeof(u32)) {
        return false;
    }
    const std::span<const u8> bytes = reader.take(length);
    if (bytes.size() != length || (length != 0 && bytes.data() == nullptr)) {
        return false;
    }
    if (std::find(bytes.begin(), bytes.end(), static_cast<u8>(0)) != bytes.end()) {
        return false;
    }
    if (bytes.empty()) {
        value.clear();
    } else {
        value.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }
    return true;
}

void write_f32_sanitized(BinaryWriter& writer, f32 value) {
    // Component loaders reject non-finite values. Scrubbing once at the write
    // site keeps every payload loadable; otherwise save_scene_json()/save_scene()
    // could publish a document that its own loader refuses to open.
    writer.write_f32(std::isfinite(value) ? value : 0.0f);
}

void save_transform(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& transform = *static_cast<const TransformComponent*>(value);
    write_f32_sanitized(writer, transform.local.position.x);
    write_f32_sanitized(writer, transform.local.position.y);
    write_f32_sanitized(writer, transform.local.position.z);
    write_f32_sanitized(writer, transform.local.rotation.x);
    write_f32_sanitized(writer, transform.local.rotation.y);
    write_f32_sanitized(writer, transform.local.rotation.z);
    write_f32_sanitized(writer, transform.local.rotation.w);
    write_f32_sanitized(writer, transform.local.scale.x);
    write_f32_sanitized(writer, transform.local.scale.y);
    write_f32_sanitized(writer, transform.local.scale.z);
}

bool load_transform(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    if (payload_size != 40) {
        return false;
    }
    auto& transform = *static_cast<TransformComponent*>(value);
    Transform local;
    if (!read_f32_finite(reader, local.position.x) || !read_f32_finite(reader, local.position.y) ||
        !read_f32_finite(reader, local.position.z) || !read_f32_finite(reader, local.rotation.x) ||
        !read_f32_finite(reader, local.rotation.y) || !read_f32_finite(reader, local.rotation.z) ||
        !read_f32_finite(reader, local.rotation.w) || !read_f32_finite(reader, local.scale.x) ||
        !read_f32_finite(reader, local.scale.y) || !read_f32_finite(reader, local.scale.z) ||
        !reader.at_end()) {
        return false;
    }
    transform.local = local;
    transform.local_matrix = local.matrix();
    transform.local_dirty = false;
    transform.world_dirty = true;
    return true;
}

void save_name(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& name = *static_cast<const NameComponent*>(value);
    writer.write_string(name.name);
}

bool load_name(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    auto& name = *static_cast<NameComponent*>(value);
    std::string parsed;
    if (!read_string_payload(reader, payload_size, parsed) || !reader.at_end()) {
        return false;
    }
    name.name = std::move(parsed);
    return true;
}

void save_audio_source(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& source = *static_cast<const AudioSourceComponent*>(value);
    writer.write_string(source.clip_uri);
    writer.write_u8(static_cast<u8>(source.bus));
    write_f32_sanitized(writer, source.gain_db);
    write_f32_sanitized(writer, source.pitch);
    writer.write_u8(source.loop ? 1u : 0u);
    writer.write_u8(source.play_on_awake ? 1u : 0u);
    writer.write_u8(source.spatial ? 1u : 0u);
    write_f32_sanitized(writer, source.ref_distance);
    write_f32_sanitized(writer, source.max_distance);
    write_f32_sanitized(writer, source.rolloff);
    write_f32_sanitized(writer, source.inner_angle);
    write_f32_sanitized(writer, source.outer_angle);
    write_f32_sanitized(writer, source.outer_gain);
    write_f32_sanitized(writer, source.start_offset);
    writer.write_u8(source.hrtf ? 1u : 0u);
}

bool load_audio_source(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    auto& source = *static_cast<AudioSourceComponent*>(value);
    if (payload_size < 4) {
        return false;
    }
    u32 uri_length = 0;
    if (!reader.read_u32(uri_length) || uri_length > payload_size - 4) {
        return false;
    }
    const std::span<const u8> uri = reader.take(uri_length);
    if (uri.size() != uri_length ||
        std::find(uri.begin(), uri.end(), static_cast<u8>(0)) != uri.end()) {
        return false;
    }

    AudioSourceComponent parsed;
    if (!uri.empty()) {
        parsed.clip_uri.assign(reinterpret_cast<const char*>(uri.data()), uri.size());
    }
    u8 bus = 0;
    u8 loop = 0;
    u8 play_on_awake = 0;
    u8 spatial = 1;
    if (!reader.read_u8(bus) || !read_f32_finite(reader, parsed.gain_db) ||
        !read_f32_finite(reader, parsed.pitch) || !reader.read_u8(loop) ||
        !reader.read_u8(play_on_awake) || !reader.read_u8(spatial) ||
        !read_f32_finite(reader, parsed.ref_distance) ||
        !read_f32_finite(reader, parsed.max_distance) ||
        !read_f32_finite(reader, parsed.rolloff) ||
        !read_f32_finite(reader, parsed.inner_angle) ||
        !read_f32_finite(reader, parsed.outer_angle) ||
        !read_f32_finite(reader, parsed.outer_gain) ||
        !read_f32_finite(reader, parsed.start_offset)) {
        return false;
    }
    parsed.bus = bus < kAudioBusCount ? static_cast<AudioBus>(bus) : AudioBus::SFX;
    parsed.loop = loop != 0u;
    parsed.play_on_awake = play_on_awake != 0u;
    parsed.spatial = spatial != 0u;
    // HRTF was appended after the original payload; older scenes simply end here.
    u8 hrtf = 0;
    if (reader.read_u8(hrtf)) {
        parsed.hrtf = hrtf != 0u;
    }
    if (!reader.at_end()) {
        return false;
    }
    // Runtime state is never restored from disk.
    parsed.state = AudioState::Stopped;
    parsed.voice = kInvalidAudioVoice;
    source = std::move(parsed);
    return true;
}

void save_audio_listener(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& listener = *static_cast<const AudioListenerComponent*>(value);
    write_f32_sanitized(writer, listener.gain_db);
    writer.write_u32(static_cast<u32>(listener.priority));
    writer.write_u8(listener.active ? 1u : 0u);
}

bool load_audio_listener(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    if (payload_size != 9) {
        return false;
    }
    auto& listener = *static_cast<AudioListenerComponent*>(value);
    u32 priority = 0;
    u8 active = 1;
    f32 gain = 0.0f;
    if (!read_f32_finite(reader, gain) || !reader.read_u32(priority) || !reader.read_u8(active) ||
        !reader.at_end()) {
        return false;
    }
    listener.gain_db = gain;
    listener.priority = static_cast<i32>(priority);
    listener.active = active != 0u;
    return true;
}

void write_vec3(BinaryWriter& writer, const Vec3& value) {
    write_f32_sanitized(writer, value.x);
    write_f32_sanitized(writer, value.y);
    write_f32_sanitized(writer, value.z);
}

bool read_vec3(BinaryReader& reader, Vec3& value) {
    return read_vec3_finite(reader, value);
}

void save_audio_reverb_zone(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& zone = *static_cast<const AudioReverbZoneComponent*>(value);
    writer.write_u8(static_cast<u8>(zone.shape));
    write_vec3(writer, zone.half_extents);
    write_f32_sanitized(writer, zone.radius);
    write_f32_sanitized(writer, zone.inner_fade);
    write_f32_sanitized(writer, zone.send_level);
    write_f32_sanitized(writer, zone.room_size);
    write_f32_sanitized(writer, zone.damping);
    write_f32_sanitized(writer, zone.width);
    writer.write_u32(static_cast<u32>(zone.priority));
    writer.write_u8(zone.enabled ? 1u : 0u);
}

bool load_audio_reverb_zone(BinaryReader& reader, u32 payload_size, void* value,
                            const ComponentReadContext&) {
    // shape + half extents + radius + inner fade + send + room + damping +
    // width + priority + enabled.
    constexpr u32 kMinimumPayload = 1u + 12u + 4u * 6u + 4u + 1u;
    if (payload_size < kMinimumPayload) {
        return false;
    }
    auto& zone = *static_cast<AudioReverbZoneComponent*>(value);
    zone = AudioReverbZoneComponent{};
    u8 shape = 0;
    u32 priority = 0;
    u8 enabled = 1;
    if (!reader.read_u8(shape) || !read_vec3(reader, zone.half_extents) ||
        !read_f32_finite(reader, zone.radius) || !read_f32_finite(reader, zone.inner_fade) ||
        !read_f32_finite(reader, zone.send_level) || !read_f32_finite(reader, zone.room_size) ||
        !read_f32_finite(reader, zone.damping) || !read_f32_finite(reader, zone.width) ||
        !reader.read_u32(priority) || !reader.read_u8(enabled)) {
        zone = AudioReverbZoneComponent{};
        return false;
    }
    zone.shape = shape == static_cast<u8>(AudioReverbZoneShape::Box) ? AudioReverbZoneShape::Box
                                                                     : AudioReverbZoneShape::Sphere;
    zone.priority = static_cast<i32>(priority);
    zone.enabled = enabled != 0u;
    return true;
}

void write_motor(BinaryWriter& writer, const physics::JointMotorSettings& motor) {
    writer.write_u8(static_cast<u8>(motor.mode));
    write_f32_sanitized(writer, motor.target_velocity);
    write_f32_sanitized(writer, motor.target_position);
    write_f32_sanitized(writer, motor.max_force);
    write_f32_sanitized(writer, motor.max_torque);
    write_f32_sanitized(writer, motor.frequency);
    write_f32_sanitized(writer, motor.damping);
}

bool read_motor(BinaryReader& reader, physics::JointMotorSettings& motor) {
    u8 mode = 0;
    if (!reader.read_u8(mode) || !read_f32_finite(reader, motor.target_velocity) ||
        !read_f32_finite(reader, motor.target_position) ||
        !read_f32_finite(reader, motor.max_force) || !read_f32_finite(reader, motor.max_torque) ||
        !read_f32_finite(reader, motor.frequency) || !read_f32_finite(reader, motor.damping)) {
        return false;
    }
    motor.mode = mode <= static_cast<u8>(physics::JointMotorMode::PositionAndVelocity)
                     ? static_cast<physics::JointMotorMode>(mode)
                     : physics::JointMotorMode::Off;
    return true;
}

void save_joint(const void* value, BinaryWriter& writer, const ComponentWriteContext& context) {
    const auto& joint = *static_cast<const JointComponent*>(value);
    const auto serial_or_invalid = [&context](Entity entity) {
        return entity == kInvalidEntity ? kInvalidSerialEntity : context.to_serial(entity);
    };
    writer.write_u32(serial_or_invalid(joint.body_a));
    writer.write_u32(serial_or_invalid(joint.body_b));
    writer.write_u8(static_cast<u8>(joint.settings.type));

    write_vec3(writer, joint.settings.pivot_a);
    write_vec3(writer, joint.settings.pivot_b);
    write_vec3(writer, joint.settings.axis_a);
    write_vec3(writer, joint.settings.axis_b);
    write_vec3(writer, joint.settings.normal_a);
    write_vec3(writer, joint.settings.normal_b);

    writer.write_u8(joint.settings.limits ? 1u : 0u);
    write_f32_sanitized(writer, joint.settings.limit_min);
    write_f32_sanitized(writer, joint.settings.limit_max);
    write_f32_sanitized(writer, joint.settings.min_distance);
    write_f32_sanitized(writer, joint.settings.max_distance);
    write_f32_sanitized(writer, joint.settings.half_cone_angle);
    write_f32_sanitized(writer, joint.settings.swing_normal_half_angle);
    write_f32_sanitized(writer, joint.settings.swing_plane_half_angle);
    write_f32_sanitized(writer, joint.settings.twist_min);
    write_f32_sanitized(writer, joint.settings.twist_max);

    write_motor(writer, joint.settings.motor);
    write_f32_sanitized(writer, joint.settings.max_friction_force);
    write_f32_sanitized(writer, joint.settings.max_friction_torque);

    for (int axis = 0; axis < 6; ++axis) {
        write_f32_sanitized(writer, joint.settings.dof_limit_min[axis]);
        write_f32_sanitized(writer, joint.settings.dof_limit_max[axis]);
        write_motor(writer, joint.settings.dof_motor[axis]);
        write_f32_sanitized(writer, joint.settings.dof_friction[axis]);
    }

    writer.write_u8(joint.settings.collide_connected ? 1u : 0u);
    write_f32_sanitized(writer, joint.settings.break_force);
    write_f32_sanitized(writer, joint.settings.break_torque);
}

bool load_joint(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext& context) {
    auto& joint = *static_cast<JointComponent*>(value);
    if (payload_size < 10) {
        return false;
    }

    JointComponent parsed;
    u32 serial_a = kInvalidSerialEntity;
    u32 serial_b = kInvalidSerialEntity;
    u8 type = 0;
    if (!reader.read_u32(serial_a) || !reader.read_u32(serial_b) || !reader.read_u8(type)) {
        return false;
    }
    parsed.body_a = serial_a == kInvalidSerialEntity ? kInvalidEntity : context.from_serial(serial_a);
    parsed.body_b = serial_b == kInvalidSerialEntity ? kInvalidEntity : context.from_serial(serial_b);
    parsed.settings.type = type <= static_cast<u8>(physics::JointType::SwingTwist)
                               ? static_cast<physics::JointType>(type)
                               : physics::JointType::Fixed;

    if (!read_vec3(reader, parsed.settings.pivot_a) || !read_vec3(reader, parsed.settings.pivot_b) ||
        !read_vec3(reader, parsed.settings.axis_a) || !read_vec3(reader, parsed.settings.axis_b) ||
        !read_vec3(reader, parsed.settings.normal_a) || !read_vec3(reader, parsed.settings.normal_b)) {
        return false;
    }

    u8 limits = 0;
    if (!reader.read_u8(limits) || !read_f32_finite(reader, parsed.settings.limit_min) ||
        !read_f32_finite(reader, parsed.settings.limit_max) ||
        !read_f32_finite(reader, parsed.settings.min_distance) ||
        !read_f32_finite(reader, parsed.settings.max_distance) ||
        !read_f32_finite(reader, parsed.settings.half_cone_angle) ||
        !read_f32_finite(reader, parsed.settings.swing_normal_half_angle) ||
        !read_f32_finite(reader, parsed.settings.swing_plane_half_angle) ||
        !read_f32_finite(reader, parsed.settings.twist_min) ||
        !read_f32_finite(reader, parsed.settings.twist_max)) {
        return false;
    }
    parsed.settings.limits = limits != 0u;

    if (!read_motor(reader, parsed.settings.motor) ||
        !read_f32_finite(reader, parsed.settings.max_friction_force) ||
        !read_f32_finite(reader, parsed.settings.max_friction_torque)) {
        return false;
    }

    for (int axis = 0; axis < 6; ++axis) {
        if (!read_f32_finite(reader, parsed.settings.dof_limit_min[axis]) ||
            !read_f32_finite(reader, parsed.settings.dof_limit_max[axis]) ||
            !read_motor(reader, parsed.settings.dof_motor[axis]) ||
            !read_f32_finite(reader, parsed.settings.dof_friction[axis])) {
            return false;
        }
    }

    u8 collide_connected = 1;
    if (!reader.read_u8(collide_connected) || !read_f32_finite(reader, parsed.settings.break_force) ||
        !read_f32_finite(reader, parsed.settings.break_torque) || !reader.at_end()) {
        return false;
    }
    parsed.settings.collide_connected = collide_connected != 0u;

    // Runtime state is rebuilt from the authored entity references.
    parsed.joint = physics::kInvalidJoint;
    parsed.settings.body_a = physics::kInvalidBody;
    parsed.settings.body_b = physics::kInvalidBody;
    parsed.settings.user_data = 0;
    joint = std::move(parsed);
    return true;
}

void save_nav_mesh(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& mesh = *static_cast<const NavMeshComponent*>(value);
    writer.write_u64(mesh.asset_id);
    writer.write_u8(mesh.active ? 1u : 0u);
}

bool load_nav_mesh(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    if (payload_size != 9) {
        return false;
    }
    auto& mesh = *static_cast<NavMeshComponent*>(value);
    NavMeshComponent parsed;
    u8 active = 1;
    if (!reader.read_u64(parsed.asset_id) || !reader.read_u8(active) || !reader.at_end()) {
        return false;
    }
    parsed.active = active != 0u;
    mesh = parsed;
    return true;
}

void save_nav_agent(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& agent = *static_cast<const NavAgentComponent*>(value);
    write_f32_sanitized(writer, agent.radius);
    write_f32_sanitized(writer, agent.height);
    write_f32_sanitized(writer, agent.speed);
    write_f32_sanitized(writer, agent.acceleration);
    write_f32_sanitized(writer, agent.target_tolerance);
    writer.write_u32(agent.max_path_nodes);
    write_f32_sanitized(writer, agent.max_path_length);
    writer.write_u16(agent.path_include_flags);
    writer.write_u16(agent.path_exclude_flags);
    write_vec3(writer, agent.target);
    writer.write_u8(agent.has_target ? 1u : 0u);
    writer.write_u8(agent.enabled ? 1u : 0u);
}

bool load_nav_agent(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    if (payload_size != 42 && payload_size != 46) {
        return false;
    }
    auto& agent = *static_cast<NavAgentComponent*>(value);
    NavAgentComponent parsed;
    u8 has_target = 0;
    u8 enabled = 1;
    const bool has_filter = payload_size == 46;
    if (!read_f32_finite(reader, parsed.radius) || !read_f32_finite(reader, parsed.height) ||
        !read_f32_finite(reader, parsed.speed) || !read_f32_finite(reader, parsed.acceleration) ||
        !read_f32_finite(reader, parsed.target_tolerance) || !reader.read_u32(parsed.max_path_nodes) ||
        !read_f32_finite(reader, parsed.max_path_length) ||
        (has_filter && (!reader.read_u16(parsed.path_include_flags) ||
                        !reader.read_u16(parsed.path_exclude_flags))) ||
        !read_vec3(reader, parsed.target) || !reader.read_u8(has_target) ||
        !reader.read_u8(enabled) || !reader.at_end()) {
        return false;
    }
    parsed.has_target = has_target != 0u;
    parsed.enabled = enabled != 0u;
    // Runtime path state is rebuilt by NavigationSystem on the next update.
    parsed.desired_velocity = Vec3{};
    parsed.status = navigation::AgentStatus::Idle;
    parsed.path_target = Vec3{};
    parsed.path_generation = 0;
    agent = std::move(parsed);
    return true;
}

void save_destructible(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& destructible = *static_cast<const DestructibleComponent*>(value);
    writer.write_u64(destructible.asset_hash);
    write_f32_sanitized(writer, destructible.health);
    write_f32_sanitized(writer, destructible.max_health);
    write_f32_sanitized(writer, destructible.impact_threshold);
    write_f32_sanitized(writer, destructible.damage_per_impulse);
    write_f32_sanitized(writer, destructible.break_impulse);
    writer.write_u32(destructible.max_live_debris);
    write_f32_sanitized(writer, destructible.debris_lifetime);
    write_f32_sanitized(writer, destructible.eviction_distance);
    writer.write_u8(static_cast<u8>(destructible.eviction_policy));
    writer.write_u8(destructible.inherit_velocity ? 1u : 0u);
    writer.write_u8(destructible.evict_when_asleep ? 1u : 0u);
    writer.write_u8(destructible.allow_secondary_fracture ? 1u : 0u);
    write_f32_sanitized(writer, destructible.chunk_health_per_kg);
    writer.write_u8(destructible.enabled ? 1u : 0u);
}

bool load_destructible(BinaryReader& reader, u32 payload_size, void* value,
                       const ComponentReadContext&) {
    auto& destructible = *static_cast<DestructibleComponent*>(value);
    // v1 stored 43 bytes (no secondary-fracture, per-kg health or enabled flag);
    // v2 stores 49. Accept both so existing scenes keep their destruction data.
    if (payload_size != 43 && payload_size != 49) {
        return false;
    }

    DestructibleComponent parsed;
    u8 eviction_policy = 0;
    u8 inherit_velocity = 1;
    u8 evict_when_asleep = 1;
    u8 allow_secondary_fracture = 1;
    f32 chunk_health_per_kg = 40.0f;
    u8 enabled = 1;
    if (!reader.read_u64(parsed.asset_hash) || !read_f32_finite(reader, parsed.health) ||
        !read_f32_finite(reader, parsed.max_health) ||
        !read_f32_finite(reader, parsed.impact_threshold) ||
        !read_f32_finite(reader, parsed.damage_per_impulse) ||
        !read_f32_finite(reader, parsed.break_impulse) ||
        !reader.read_u32(parsed.max_live_debris) ||
        !read_f32_finite(reader, parsed.debris_lifetime) ||
        !read_f32_finite(reader, parsed.eviction_distance) || !reader.read_u8(eviction_policy) ||
        !reader.read_u8(inherit_velocity) || !reader.read_u8(evict_when_asleep)) {
        return false;
    }
    if (payload_size == 49) {
        if (!reader.read_u8(allow_secondary_fracture) ||
            !read_f32_finite(reader, chunk_health_per_kg) || !reader.read_u8(enabled)) {
            return false;
        }
    }
    if (!reader.at_end()) {
        return false;
    }
    if (eviction_policy > static_cast<u8>(physics::DebrisEvictionPolicy::SmallestFirst)) {
        return false;
    }
    parsed.eviction_policy = static_cast<physics::DebrisEvictionPolicy>(eviction_policy);
    parsed.inherit_velocity = inherit_velocity != 0u;
    parsed.evict_when_asleep = evict_when_asleep != 0u;
    parsed.allow_secondary_fracture = allow_secondary_fracture != 0u;
    parsed.chunk_health_per_kg = chunk_health_per_kg;
    parsed.enabled = enabled != 0u;

    // Runtime state is rebuilt after the physics body exists.
    parsed.destructible = physics::kInvalidDestructible;
    parsed.pending_damage = 0.0f;
    parsed.pending_impulse = Vec3{};
    parsed.pending_impact_point = Vec3{};
    parsed.request_break = false;
    parsed.broken = false;
    parsed.debris_count = 0;
    parsed.live_debris_mass = 0.0f;
    destructible = std::move(parsed);
    return true;
}

void save_tag(const void*, BinaryWriter&, const ComponentWriteContext&) {}

bool load_tag(BinaryReader&, u32 payload_size, void*, const ComponentReadContext&) {
    return payload_size == 0;
}

void save_behavior_tree(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& behavior = *static_cast<const BehaviorTreeComponent*>(value);
    writer.write_u64(behavior.tree_asset_id);
    writer.write_u8(behavior.enabled ? 1u : 0u);
}

bool load_behavior_tree(BinaryReader& reader, u32 payload_size, void* value,
                        const ComponentReadContext&) {
    if (payload_size < 9) {
        return false;
    }
    auto& behavior = *static_cast<BehaviorTreeComponent*>(value);
    behavior = BehaviorTreeComponent{};
    u8 enabled = 1;
    if (!reader.read_u64(behavior.tree_asset_id) || !reader.read_u8(enabled)) {
        behavior = BehaviorTreeComponent{};
        return false;
    }
    behavior.enabled = enabled != 0u;
    // The tree asset is resolved by the game after load; the runtime and
    // blackboard stay empty until set_tree() is called.
    return true;
}

void save_renderable(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& renderable = *static_cast<const RenderableComponent*>(value);
    writer.write_u32(renderable.mesh);
    writer.write_u32(renderable.material);
    write_f32_sanitized(writer, renderable.bounds.min.x);
    write_f32_sanitized(writer, renderable.bounds.min.y);
    write_f32_sanitized(writer, renderable.bounds.min.z);
    write_f32_sanitized(writer, renderable.bounds.max.x);
    write_f32_sanitized(writer, renderable.bounds.max.y);
    write_f32_sanitized(writer, renderable.bounds.max.z);
    writer.write_u32(renderable.flags);
}

bool load_renderable(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    if (payload_size != 36) {
        return false;
    }
    auto& renderable = *static_cast<RenderableComponent*>(value);
    RenderableComponent parsed;
    if (!reader.read_u32(parsed.mesh) || !reader.read_u32(parsed.material) ||
        !read_f32_finite(reader, parsed.bounds.min.x) ||
        !read_f32_finite(reader, parsed.bounds.min.y) ||
        !read_f32_finite(reader, parsed.bounds.min.z) ||
        !read_f32_finite(reader, parsed.bounds.max.x) ||
        !read_f32_finite(reader, parsed.bounds.max.y) ||
        !read_f32_finite(reader, parsed.bounds.max.z) || !reader.read_u32(parsed.flags) ||
        !reader.at_end()) {
        return false;
    }
    renderable = parsed;
    return true;
}

void save_decal(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& decal = *static_cast<const DecalComponent*>(value);
    write_vec3(writer, decal.size);
    writer.write_u32(decal.volume);
    write_f32_sanitized(writer, decal.tint.x);
    write_f32_sanitized(writer, decal.tint.y);
    write_f32_sanitized(writer, decal.tint.z);
    write_f32_sanitized(writer, decal.tint.w);
    write_f32_sanitized(writer, decal.atlas_offset.x);
    write_f32_sanitized(writer, decal.atlas_offset.y);
    write_f32_sanitized(writer, decal.atlas_scale.x);
    write_f32_sanitized(writer, decal.atlas_scale.y);
    write_f32_sanitized(writer, decal.roughness);
    write_f32_sanitized(writer, decal.metallic);
    write_f32_sanitized(writer, decal.normal_strength);
    write_f32_sanitized(writer, decal.max_distance);
    write_f32_sanitized(writer, decal.fade_distance);
    writer.write_u32(decal.sort_order);
    writer.write_u8(static_cast<u8>(decal.visible ? 1 : 0));
}

bool load_decal(BinaryReader& reader, u32 payload_size, void* value,
                const ComponentReadContext&) {
    // 12 (size) + 4 (volume) + 16 (tint) + 16 (atlas) + 20 (scalars) + 4 (sort) + 1 (visible).
    if (payload_size != 73) {
        return false;
    }
    DecalComponent decal;
    u8 visible = 1;
    if (!read_vec3(reader, decal.size) || !reader.read_u32(decal.volume) ||
        !read_f32_finite(reader, decal.tint.x) || !read_f32_finite(reader, decal.tint.y) ||
        !read_f32_finite(reader, decal.tint.z) || !read_f32_finite(reader, decal.tint.w) ||
        !read_f32_finite(reader, decal.atlas_offset.x) ||
        !read_f32_finite(reader, decal.atlas_offset.y) ||
        !read_f32_finite(reader, decal.atlas_scale.x) ||
        !read_f32_finite(reader, decal.atlas_scale.y) ||
        !read_f32_finite(reader, decal.roughness) || !read_f32_finite(reader, decal.metallic) ||
        !read_f32_finite(reader, decal.normal_strength) ||
        !read_f32_finite(reader, decal.max_distance) ||
        !read_f32_finite(reader, decal.fade_distance) || !reader.read_u32(decal.sort_order) ||
        !reader.read_u8(visible) || !reader.at_end()) {
        return false;
    }
    if (decal.volume > 1u) {
        return false;
    }
    decal.visible = visible != 0u;
    *static_cast<DecalComponent*>(value) = decal;
    return true;
}

} // namespace

const ComponentInfo* ComponentRegistry::find(std::string_view name) const {
    for (const ComponentInfo& info : infos_) {
        if (info.name == name) {
            return &info;
        }
    }
    return nullptr;
}

Array<const ComponentInfo*> ComponentRegistry::all_sorted_by_name() const {
    Array<const ComponentInfo*> result;
    result.reserve(infos_.size());
    for (const ComponentInfo& info : infos_) {
        result.push_back(&info);
    }
    std::sort(result.begin(), result.end(),
              [](const ComponentInfo* a, const ComponentInfo* b) { return a->name < b->name; });
    return result;
}

void register_scene_components(ComponentRegistry& registry) {
    registry.register_component<TransformComponent>("TransformComponent", 1, save_transform, load_transform);
    registry.register_component<NameComponent>("NameComponent", 1, save_name, load_name);
    registry.register_component<RenderableComponent>("RenderableComponent", 1, save_renderable,
                                                     load_renderable);
    registry.register_component<VisibleTag>("VisibleTag", 1, save_tag, load_tag);
    registry.register_component<HiddenTag>("HiddenTag", 1, save_tag, load_tag);
    registry.register_component<AudioSourceComponent>("AudioSourceComponent", 1, save_audio_source,
                                                      load_audio_source);
    registry.register_component<AudioListenerComponent>("AudioListenerComponent", 1, save_audio_listener,
                                                        load_audio_listener);
    registry.register_component<AudioReverbZoneComponent>("AudioReverbZoneComponent", 1,
                                                          save_audio_reverb_zone,
                                                          load_audio_reverb_zone);
    registry.register_component<JointComponent>("JointComponent", 1, save_joint, load_joint);
    registry.register_component<NavMeshComponent>("NavMeshComponent", 1, save_nav_mesh, load_nav_mesh);
    registry.register_component<NavAgentComponent>("NavAgentComponent", 1, save_nav_agent, load_nav_agent);
    registry.register_component<DestructibleComponent>("DestructibleComponent", 2, save_destructible,
                                                       load_destructible);
    registry.register_component<BehaviorTreeComponent>("BehaviorTreeComponent", 1, save_behavior_tree,
                                                       load_behavior_tree);
    registry.register_component<DecalComponent>("DecalComponent", 1, save_decal, load_decal);
}

} // namespace whale

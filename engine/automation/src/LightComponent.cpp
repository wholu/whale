#include "whale/automation/LightComponent.h"

#include <cmath>

namespace whale::automation {
namespace {

void save_light(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& light = *static_cast<const LightComponent*>(value);
    writer.write_u8(light.kind);
    writer.write_f32(light.color.x);
    writer.write_f32(light.color.y);
    writer.write_f32(light.color.z);
    writer.write_f32(light.intensity);
    writer.write_f32(light.range);
    writer.write_f32(light.inner_angle);
    writer.write_f32(light.outer_angle);
    writer.write_u8(static_cast<u8>((light.cast_shadows ? 1u : 0u) | (light.enabled ? 2u : 0u)));
}

bool load_light(BinaryReader& reader, u32 payload_size, void* value, const ComponentReadContext&) {
    constexpr u32 kPayloadSize = 1u + 12u + 4u * 4u + 1u;
    if (payload_size != kPayloadSize) {
        return false;
    }
    LightComponent light;
    u8 flags = 0;
    if (!reader.read_u8(light.kind) || !reader.read_f32(light.color.x) || !reader.read_f32(light.color.y) ||
        !reader.read_f32(light.color.z) || !reader.read_f32(light.intensity) ||
        !reader.read_f32(light.range) || !reader.read_f32(light.inner_angle) ||
        !reader.read_f32(light.outer_angle) || !reader.read_u8(flags) || !reader.at_end()) {
        return false;
    }
    const auto finite = [](f32 number) { return std::isfinite(number); };
    if (light.kind > static_cast<u8>(LightKind::Spot) || !finite(light.color.x) || !finite(light.color.y) ||
        !finite(light.color.z) || !finite(light.intensity) || !finite(light.range) ||
        !finite(light.inner_angle) || !finite(light.outer_angle) || light.intensity < 0.0f ||
        light.range <= 0.0f || light.inner_angle < 0.0f || light.inner_angle > 180.0f ||
        light.outer_angle < 0.0f || light.outer_angle > 180.0f || (flags & ~3u) != 0u) {
        return false;
    }
    light.cast_shadows = (flags & 1u) != 0u;
    light.enabled = (flags & 2u) != 0u;
    *static_cast<LightComponent*>(value) = light;
    return true;
}

} // namespace

void register_light_component(ComponentRegistry& registry) {
    if (registry.find("LightComponent") != nullptr) {
        return;
    }
    registry.register_component<LightComponent>("LightComponent", 1, save_light, load_light);
}

} // namespace whale::automation

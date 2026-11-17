#include "whale/particles/ParticleComponents.h"

#include "whale/scene/BinaryStream.h"

namespace whale {
namespace {

constexpr u32 kParticleEmitterPayloadSize = 29u; // 8 + 8 + 1 + 4 + 4 + 4

void save_particle_emitter(const void* value, BinaryWriter& writer, const ComponentWriteContext&) {
    const auto& emitter = *static_cast<const ParticleEmitterComponent*>(value);
    writer.write_u64(emitter.asset_id);
    writer.write_u64(emitter.seed);
    writer.write_u8(emitter.playing ? 1u : 0u);
    writer.write_f32(emitter.time_scale);
    writer.write_u32(emitter.priority);
    writer.write_u32(emitter.max_particles_override);
}

bool load_particle_emitter(BinaryReader& reader, u32 payload_size, void* value,
                           const ComponentReadContext&) {
    if (payload_size < kParticleEmitterPayloadSize) {
        return false;
    }
    auto& emitter = *static_cast<ParticleEmitterComponent*>(value);
    emitter = ParticleEmitterComponent{};
    u8 playing = 1;
    if (!reader.read_u64(emitter.asset_id) || !reader.read_u64(emitter.seed) ||
        !reader.read_u8(playing) || !reader.read_f32(emitter.time_scale) ||
        !reader.read_u32(emitter.priority) || !reader.read_u32(emitter.max_particles_override)) {
        emitter = ParticleEmitterComponent{};
        return false;
    }
    emitter.playing = playing != 0u;
    return true;
}

} // namespace

void register_particle_components(ComponentRegistry& registry) {
    registry.register_component<ParticleEmitterComponent>(
        "ParticleEmitterComponent", 1, save_particle_emitter, load_particle_emitter);
}

} // namespace whale

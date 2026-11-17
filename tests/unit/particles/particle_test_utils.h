#pragma once

#include <bit>
#include <cstdint>
#include <vector>

#include "whale/particles/EmitterAsset.h"
#include "whale/particles/ParticleSystem.h"

namespace particle_test {

inline whale::particles::EmitterAsset point_emitter() {
    using namespace whale::particles;
    EmitterAsset asset;
    asset.name = "test.point";
    asset.duration = 0.0f;
    asset.looping = true;
    asset.emission_rate = ScalarRange{60.0f, 60.0f};
    asset.lifetime = ScalarRange{10.0f, 10.0f};
    asset.initial_speed = ScalarRange{0.0f, 0.0f};
    asset.initial_size = ScalarRange{0.5f, 0.5f};
    asset.gravity = whale::Vec3::zero();
    asset.shape = EmissionShape::Point;
    asset.direction = whale::Vec3::unit_y();
    asset.max_particles = 1000;
    asset.cull_distance = 0.0f;
    asset.random_seed = 1;
    return asset;
}

inline whale::u64 hash_particles(const std::vector<whale::particles::Particle>& particles) {
    whale::u64 hash = 1469598103934665603ull;
    const auto mix = [&hash](whale::u32 value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    for (const auto& particle : particles) {
        mix(std::bit_cast<whale::u32>(particle.position.x));
        mix(std::bit_cast<whale::u32>(particle.position.y));
        mix(std::bit_cast<whale::u32>(particle.position.z));
        mix(std::bit_cast<whale::u32>(particle.velocity.x));
        mix(std::bit_cast<whale::u32>(particle.velocity.y));
        mix(std::bit_cast<whale::u32>(particle.velocity.z));
        mix(std::bit_cast<whale::u32>(particle.age));
        mix(particle.serial);
    }
    return hash;
}

inline whale::particles::Particle make_particle(whale::Vec3 position, whale::f32 age, whale::f32 lifetime,
                                              whale::u32 serial, whale::f32 size_random = 0.5f) {
    whale::particles::Particle particle;
    particle.position = position;
    particle.age = age;
    particle.lifetime = lifetime;
    particle.serial = serial;
    particle.size_random = size_random;
    return particle;
}

} // namespace particle_test

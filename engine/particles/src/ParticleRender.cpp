#include "whale/particles/ParticleRender.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace whale::particles {
namespace {

struct VisibleParticle {
    u32 index = 0;
    f32 distance_squared = 0.0f;
    u32 serial = 0;
};

[[nodiscard]] f32 particle_size(const Particle& particle, const EmitterAsset& asset) {
    const f32 life = clamp(particle.lifetime > 0.0f ? particle.age / particle.lifetime : 1.0f, 0.0f,
                           1.0f);
    return std::max(0.0f, asset.initial_size.eval(life, particle.size_random));
}

[[nodiscard]] Vec4 particle_color(const Particle& particle, const EmitterAsset& asset) {
    const f32 life = clamp(particle.lifetime > 0.0f ? particle.age / particle.lifetime : 1.0f, 0.0f,
                           1.0f);
    const Vec4 gradient = asset.color_over_life.eval(life);
    return Vec4{gradient.x * asset.tint.x, gradient.y * asset.tint.y, gradient.z * asset.tint.z,
                gradient.w * asset.tint.w};
}

[[nodiscard]] AABB particle_bounds(std::span<const Particle> particles, const EmitterAsset& asset) {
    AABB bounds;
    for (const Particle& particle : particles) {
        const f32 size = particle_size(particle, asset);
        // Billboard quads can rotate around the view axis; the half diagonal
        // (0.707 * size) is the conservative world-space extent. Mesh cubes
        // use the same bound.
        const f32 extent = size * 0.75f;
        bounds.expand(particle.position + Vec3{extent, extent, extent});
        bounds.expand(particle.position - Vec3{extent, extent, extent});
    }
    return bounds;
}

void sort_visible(std::vector<VisibleParticle>& visible, ParticleSortMode mode) {
    switch (mode) {
    case ParticleSortMode::BackToFront:
        std::stable_sort(visible.begin(), visible.end(),
                         [](const VisibleParticle& a, const VisibleParticle& b) {
                             if (a.distance_squared != b.distance_squared) {
                                 return a.distance_squared > b.distance_squared;
                             }
                             return a.serial < b.serial;
                         });
        break;
    case ParticleSortMode::FrontToBack:
        std::stable_sort(visible.begin(), visible.end(),
                         [](const VisibleParticle& a, const VisibleParticle& b) {
                             if (a.distance_squared != b.distance_squared) {
                                 return a.distance_squared < b.distance_squared;
                             }
                             return a.serial < b.serial;
                         });
        break;
    case ParticleSortMode::None:
    case ParticleSortMode::ByMaterial:
        // Particles are stored in spawn order and the serial is monotonic.
        // Material batching is the caller's draw order; within one material
        // the stable spawn order is deterministic.
        std::stable_sort(visible.begin(), visible.end(),
                         [](const VisibleParticle& a, const VisibleParticle& b) {
                             return a.serial < b.serial;
                         });
        break;
    }
}

void append_billboard(ParticleRenderPacket& out, const Particle& particle, const EmitterAsset& asset,
                      const Vec3& right, const Vec3& up) {
    const f32 size = particle_size(particle, asset);
    const Vec4 color = particle_color(particle, asset);
    const f32 half = size * 0.5f;
    const f32 cosine = std::cos(particle.rotation);
    const f32 sine = std::sin(particle.rotation);

    const Vec2 corners[4] = {
        {-1.0f, -1.0f},
        {1.0f, -1.0f},
        {1.0f, 1.0f},
        {-1.0f, 1.0f},
    };
    Vec3 positions[4];
    for (usize index = 0; index < 4; ++index) {
        const f32 x = corners[index].x * cosine - corners[index].y * sine;
        const f32 y = corners[index].x * sine + corners[index].y * cosine;
        positions[index] = particle.position + right * (x * half) + up * (y * half);
    }

    static constexpr Vec2 kUvs[4] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}};
    static constexpr u32 kOrder[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    for (const u32 corner : kOrder) {
        out.billboard_vertices.push_back(
            ParticleBillboardVertex{positions[corner], kUvs[corner], color});
    }
}

void append_mesh(ParticleRenderPacket& out, const Particle& particle, const EmitterAsset& asset) {
    const f32 size = particle_size(particle, asset);
    ParticleMeshInstance instance;
    instance.world = Mat4::translation(particle.position) * Mat4::rotation_y(particle.rotation) *
                     Mat4::scale(Vec3{size, size, size});
    instance.color = particle_color(particle, asset);
    instance.mesh = asset.mesh;
    out.mesh_instances.push_back(instance);
}

} // namespace

void build_particle_render_data(std::span<const Particle> particles, const EmitterAsset& asset,
                                const ParticleRenderContext& context, ParticleRenderPacket& out) {
    out.clear();
    out.source_particles = static_cast<u32>(particles.size());
    if (particles.empty()) {
        return;
    }

    const AABB emitter_bounds = particle_bounds(particles, asset);
    if (context.cull_by_frustum && !context.frustum.intersects(emitter_bounds)) {
        out.culled_emitter = true;
        out.culled_particles = static_cast<u32>(particles.size());
        return;
    }

    const f32 cull_distance_squared =
        asset.cull_distance > 0.0f ? asset.cull_distance * asset.cull_distance : 0.0f;
    std::vector<VisibleParticle> visible;
    visible.reserve(particles.size());
    u32 culled = 0;
    for (u32 index = 0; index < static_cast<u32>(particles.size()); ++index) {
        const Particle& particle = particles[index];
        if (particle_size(particle, asset) <= 0.0f) {
            ++culled;
            continue;
        }
        const Vec3 offset = particle.position - context.camera_position;
        const f32 distance_squared = length_squared(offset);
        if (context.cull_by_distance && cull_distance_squared > 0.0f &&
            distance_squared > cull_distance_squared) {
            ++culled;
            continue;
        }
        visible.push_back(VisibleParticle{index, distance_squared, particle.serial});
    }

    sort_visible(visible, asset.sort_mode);

    if (context.budget != 0u && visible.size() > context.budget) {
        out.budget_dropped = static_cast<u32>(visible.size()) - context.budget;
        visible.resize(context.budget);
    }
    out.culled_particles = culled;

    if (visible.empty()) {
        return;
    }

    Vec3 right{1.0f, 0.0f, 0.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    if (asset.render_mode == ParticleRenderMode::Billboard) {
        // A view matrix's rows 0 and 1 are the world-space right/up axes.
        const Vec3 view_right{context.view.m[0], context.view.m[4], context.view.m[8]};
        const Vec3 view_up{context.view.m[1], context.view.m[5], context.view.m[9]};
        right = length_squared(view_right) > kEpsilon ? normalize(view_right) : Vec3::unit_x();
        up = length_squared(view_up) > kEpsilon ? normalize(view_up) : Vec3::unit_y();
    }

    AABB bounds;
    for (const VisibleParticle& entry : visible) {
        const Particle& particle = particles[entry.index];
        if (asset.render_mode == ParticleRenderMode::Mesh) {
            append_mesh(out, particle, asset);
        } else {
            append_billboard(out, particle, asset, right, up);
        }
        const f32 size = particle_size(particle, asset);
        const f32 extent = size * 0.75f;
        bounds.expand(particle.position + Vec3{extent, extent, extent});
        bounds.expand(particle.position - Vec3{extent, extent, extent});
    }
    out.bounds = bounds;

    // One draw per emitter/material. Billboard range is in vertices (six per
    // particle); mesh range is in instances.
    ParticleDrawBatch batch;
    batch.material = asset.material;
    batch.mesh = asset.render_mode == ParticleRenderMode::Mesh ? asset.mesh : 0u;
    batch.first = 0u;
    batch.count = asset.render_mode == ParticleRenderMode::Mesh
                      ? static_cast<u32>(out.mesh_instances.size())
                      : static_cast<u32>(out.billboard_vertices.size());
    batch.mode = asset.render_mode;
    if (batch.count > 0u) {
        out.batches.push_back(batch);
    }
}

void append_particle_render_packet(ParticleRenderPacket& destination,
                                   ParticleRenderPacket&& source) {
    const u32 vertex_base = static_cast<u32>(destination.billboard_vertices.size());
    const u32 instance_base = static_cast<u32>(destination.mesh_instances.size());

    for (ParticleDrawBatch batch : source.batches) {
        if (batch.mode == ParticleRenderMode::Billboard) {
            batch.first += vertex_base;
        } else {
            batch.first += instance_base;
        }
        destination.batches.push_back(batch);
    }

    destination.billboard_vertices.insert(destination.billboard_vertices.end(),
                                          std::make_move_iterator(source.billboard_vertices.begin()),
                                          std::make_move_iterator(source.billboard_vertices.end()));
    destination.mesh_instances.insert(destination.mesh_instances.end(),
                                      std::make_move_iterator(source.mesh_instances.begin()),
                                      std::make_move_iterator(source.mesh_instances.end()));

    if (source.bounds.is_valid()) {
        if (destination.bounds.is_valid()) {
            destination.bounds.expand(source.bounds);
        } else {
            destination.bounds = source.bounds;
        }
    }
    destination.source_particles += source.source_particles;
    destination.culled_particles += source.culled_particles;
    destination.budget_dropped += source.budget_dropped;
    destination.culled_emitter = destination.culled_emitter || source.culled_emitter;
}

} // namespace whale::particles

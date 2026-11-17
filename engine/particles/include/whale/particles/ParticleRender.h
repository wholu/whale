#pragma once

#include <span>
#include <vector>

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/particles/EmitterAsset.h"
#include "whale/particles/ParticleSystem.h"

namespace whale::particles {

// Camera and budget inputs for one render collection. The view matrix supplies
// the billboard basis (rows 0 and 1); the view-projection/frustum are optional
// emitter-level culling inputs.
struct ParticleRenderContext {
    Mat4 view = Mat4::identity();
    Mat4 view_projection = Mat4::identity();
    Vec3 camera_position{};
    Frustum frustum{};
    bool cull_by_frustum = false;
    bool cull_by_distance = true;
    // 0 means unlimited. The packet is clipped deterministically after sorting.
    u32 budget = 0;
};

// Six vertices per billboard, emitted as two triangles in this order:
// bottom-left, bottom-right, top-right, bottom-left, top-right, top-left.
struct ParticleBillboardVertex {
    Vec3 position{};
    Vec2 uv{};
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
};

struct ParticleMeshInstance {
    Mat4 world = Mat4::identity();
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    u32 mesh = 0;
};

// One draw per emitter/material. `first` indexes either the billboard vertex
// array (six vertices per particle) or the mesh instance array, depending on
// `mode`.
struct ParticleDrawBatch {
    u32 material = 0;
    u32 mesh = 0;
    u32 first = 0;
    u32 count = 0;
    ParticleRenderMode mode = ParticleRenderMode::Billboard;

    bool operator==(const ParticleDrawBatch&) const = default;
};

struct ParticleRenderPacket {
    std::vector<ParticleBillboardVertex> billboard_vertices;
    std::vector<ParticleMeshInstance> mesh_instances;
    std::vector<ParticleDrawBatch> batches;
    AABB bounds{};
    u32 source_particles = 0;
    u32 culled_particles = 0;
    u32 budget_dropped = 0;
    bool culled_emitter = false;

    void clear() {
        billboard_vertices.clear();
        mesh_instances.clear();
        batches.clear();
        bounds = AABB{};
        source_particles = 0;
        culled_particles = 0;
        budget_dropped = 0;
        culled_emitter = false;
    }
};

// Builds billboard vertices or mesh instances from an arbitrary particle list.
// Taking the list directly keeps the renderer independent of the emitter's
// animation state and makes sorting/budget behaviour directly testable.
void build_particle_render_data(std::span<const Particle> particles, const EmitterAsset& asset,
                                const ParticleRenderContext& context, ParticleRenderPacket& out);

// Appends a packet, rebasing batch ranges and merging bounds/counters. The
// destination keeps its existing draw order.
void append_particle_render_packet(ParticleRenderPacket& destination, ParticleRenderPacket&& source);

} // namespace whale::particles

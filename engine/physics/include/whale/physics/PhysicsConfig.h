#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

namespace whale::physics {

// One PhysicsWorld per scene. Capacities are intentionally generous: Jolt
// allocates fixed pools during Init, so growing them later is not possible.
struct PhysicsConfig {
    u32 max_bodies = 65'536;
    u32 max_body_pairs = 65'536;
    u32 max_contact_constraints = 10'240;

    // Persistent temp allocator used by simulation steps and character calls.
    usize temp_allocator_bytes = 32u * 1024u * 1024u;

    u32 max_jobs = 2'048;
    u32 max_barriers = 8;
    // -1 uses hardware_concurrency() - 1, clamped to at least one worker.
    i32 worker_threads = -1;

    Vec3 gravity{0.0f, -9.81f, 0.0f};
};

} // namespace whale::physics

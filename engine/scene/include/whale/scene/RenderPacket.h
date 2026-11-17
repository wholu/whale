#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

namespace whale {

// Renderer-neutral CPU payload. Nothing in this header may include an RHI
// type or a GPU handle; the game layer copies a RenderWorld snapshot across
// the renderer boundary.

struct RenderableComponent {
    u32 mesh = 0;
    u32 material = 0;
    AABB bounds{};
    u32 flags = 0;
};

struct RenderInstance {
    Mat4 world = Mat4::identity();
    u32 mesh = 0;
    u32 material = 0;
    u32 entity = 0;
    AABB bounds{};
    u32 flags = 0;
    // Slice of RenderWorld::palette_matrices for skinned instances; count 0 is static.
    u32 palette_offset = 0;
    u32 palette_count = 0;
};

struct CameraData {
    Mat4 view = Mat4::identity();
    Mat4 projection = Mat4::identity();
    Vec3 position{};
    f32 near_plane = 0.1f;
    f32 far_plane = 1000.0f;
};

struct LightData {
    u32 type = 0;
    Vec3 position{};
    Vec3 direction{0.0f, -1.0f, 0.0f};
    Vec3 color{1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
};

struct RenderWorld {
    Array<RenderInstance> instances;
    CameraData camera;
    Array<LightData> lights;
    // Model-space skinning matrices appended by extraction, indexed by RenderInstance.
    Array<Mat4> palette_matrices;
    u64 frame = 0;
};

} // namespace whale

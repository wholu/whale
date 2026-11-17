#pragma once

// Per-frame render scene snapshot (architecture step 2).
//
// The renderer must never read gameplay objects. It reads this: flat arrays of what is visible this frame,
// rebuilt by a snapshot step and then consumed read-only by `SceneRenderer` and the passes. That split is
// the whole point — a pass cannot accidentally depend on an entity, and a snapshot can be produced from
// ECS, from a cooked scene file or from a test fixture without the renderer noticing.
//
// Rules, taken from what a mature engine's scene container actually holds (arrays of registered proxies plus
// a frame stamp, never gameplay state):
//  * `begin_frame()` is the only writer's entry point. It clears the per-frame arrays and bumps the frame
//    counter; nothing else may reset them, so "the renderer sees a half-filled scene" cannot happen.
//  * Elements are appended in a deterministic order (the snapshot's order), and an element's index is its
//    identity for the frame. Indices are never reused inside a frame.
//  * Everything here is device-free. Uploading is the uploader's job, so the snapshot is testable without a
//    GPU and the pass code cannot smuggle in a `vk*` call.

#include "whale/asset/AssetId.h"
#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <span>
#include <vector>

namespace whale::renderer {

// Flags a primitive can carry into the passes. Passes must not invent their own booleans for these.
inline constexpr u32 kScenePrimitiveCastsShadow = 1u << 0;
inline constexpr u32 kScenePrimitiveDoubleSided = 1u << 1;
inline constexpr u32 kScenePrimitiveSkinned = 1u << 2;
inline constexpr u32 kScenePrimitiveAlphaMask = 1u << 3;

struct ScenePrimitive {
    // Opaque handles into the uploader's tables. The renderer never resolves them to objects.
    u32 mesh = 0;
    u32 material = 0;
    u32 submesh = 0;
    u32 flags = 0;
    Mat4 transform = Mat4::identity();
    // World-space bounds, already transformed. The cull consumes these directly.
    AABB bounds{};
    // Draw-item identity, used for indirect arguments (`firstInstance`) and for per-item tables. Stable for
    // the frame; the sample may keep its own parallel arrays keyed by it.
    u32 id = 0;

    // Asset identity of the content this primitive draws, when the caller has one. Zero is "unnamed" (a
    // procedural mesh with no cooked source). The renderer never resolves these: they exist so a pass or a
    // debug view can ask the asset layer a question later without the draw list naming a renderer type.
    asset::AssetId mesh_asset{};
    asset::AssetId material_asset{};
};

struct SceneLight {
    u32 type = 0; // 0 directional, 1 point, 2 spot (the sample's own enum values travel through)
    u32 flags = 0;
    Vec3 position{};
    Vec3 direction{};
    f32 radius = 0.0f;
    f32 intensity = 1.0f;
    // Shadow tile key this light owns, or 0 when it does not cast. Lane E's packer is keyed by exactly
    // these values, so the snapshot does not need a translation table.
    u64 shadow_key = 0;
};

// The frame's snapshot. One instance per renderer, reused every frame: reallocation is what a mid-frame
// resize would cost, and the arrays are sized by what the scene actually holds.
class SceneData {
public:
    // Starts a frame. `frame_number` must increase; a repeated or older number is rejected and the previous
    // snapshot is kept, because a stale stamp silently reuses last frame's cull results.
    [[nodiscard]] bool begin_frame(u64 frame_number);

    // Appends. The returned index is the element's identity for this frame.
    [[nodiscard]] u32 add_primitive(const ScenePrimitive& primitive);
    [[nodiscard]] u32 add_light(const SceneLight& light);

    [[nodiscard]] u64 frame_number() const { return frame_number_; }
    [[nodiscard]] bool empty() const { return primitives_.empty() && lights_.empty(); }
    [[nodiscard]] u32 primitive_count() const { return static_cast<u32>(primitives_.size()); }
    [[nodiscard]] u32 light_count() const { return static_cast<u32>(lights_.size()); }
    [[nodiscard]] std::span<const ScenePrimitive> primitives() const { return primitives_; }
    [[nodiscard]] std::span<const SceneLight> lights() const { return lights_; }

    // Counts primitives carrying `flags` (any bit set), for logs and for the passes that want a quick
    // "is there anything to do" answer without walking the span themselves.
    [[nodiscard]] u32 count_primitive_flag(u32 flags) const;

    // Bounds of everything in the snapshot. With nothing added it returns the project's empty sentinel
    // (min > max, `AABB{}`), not a zero-sized box at the origin: "nothing to draw" and "everything at the
    // origin" must not look the same to a cull that decides whether to skip a pass.
    [[nodiscard]] AABB bounds() const;

    void clear();

private:
    u64 frame_number_ = 0;
    bool has_frame_ = false;
    std::vector<ScenePrimitive> primitives_;
    std::vector<SceneLight> lights_;
};

} // namespace whale::renderer

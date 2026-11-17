#pragma once

// Lux local-light shadow pages.
//
// Spot lights own one page; point lights own six pages (one per cube face) in the same 128 x 128
// depth atlas that Umbra uses for the directional clipmaps. The local pool starts at
// `LocalShadowConfig::first_page`, so the sample can lay local pages after Umbra's physical pages
// in one Depth32Float array texture. The directional page table never sees these layers.
//
// The module is device free: `LocalShadowAtlas::build_frame()` is deterministic and is what the
// unit tests exercise. Its std430/std140 records are mirrored in
// `shaders/glsl/include/local_shadow.glsl`.

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Pcss.h"

#include <cstddef>
#include <span>
#include <unordered_map>
#include <vector>

namespace whale::renderer::lux {

// Page size is deliberately the Umbra page size: both producers share one physical atlas and the
// same per-layer depth attachment path.
inline constexpr u32 kLocalShadowPageSize = 128;
inline constexpr u32 kLocalShadowDefaultPages = 64;
inline constexpr u32 kLocalShadowMaxPages = 512;
inline constexpr u32 kLocalShadowMaxLights = 256;
inline constexpr u32 kLocalShadowFacesPerPoint = 6;
inline constexpr u32 kLocalShadowInvalidRecord = 0xFFFFFFFFu;

enum class LocalShadowKind : u32 {
    Spot = 1,
    Point = 2,
};

struct LocalShadowConfig {
    // Physical pages reserved for local lights. At most `first_page + page_pool` layers are needed.
    u32 page_pool = kLocalShadowDefaultPages;
    // First layer of the shared atlas that belongs to this pool (Umbra's physical page count).
    u32 first_page = 0;
    u32 page_size = kLocalShadowPageSize;
    u32 max_lights = kLocalShadowMaxLights;
    // Near plane for both projections. Point faces use max(near_plane, range * point_near_fraction).
    f32 near_plane = 0.05f;
    f32 point_near_fraction = 0.01f;
    // The stored spot projection widens the cone by this factor so filtered taps at the cone edge
    // still land inside the page. Sampling uses the same widened matrix.
    f32 spot_fov_padding = 1.04f;
    // A light that is not requested for this many frames releases its pages.
    u32 retention_frames = 0;
    // Receiver bias shared with the directional path. Texels for the normal offset, metres for the
    // constant depth offset.
    f32 normal_bias = 1.5f;
    f32 constant_bias = 0.01f;
    // PCSS knobs. Off keeps the 3 x 3 hard comparison path.
    bool pcss = false;
    f32 pcss_light_size = kPcssDefaultLightSize;
    f32 pcss_max_penumbra = kPcssDefaultMaxPenumbra;
    u32 pcss_blocker_samples = kPcssDefaultBlockerSamples;
    u32 pcss_filter_samples = kPcssDefaultFilterSamples;
    f32 pcss_receiver_slope_bias = kPcssDefaultReceiverSlopeBias;

    [[nodiscard]] bool valid() const;
    [[nodiscard]] u32 faces_for(LocalShadowKind kind) const {
        return kind == LocalShadowKind::Point ? kLocalShadowFacesPerPoint : 1u;
    }
    [[nodiscard]] u64 atlas_bytes() const {
        return static_cast<u64>(page_pool) * page_size * page_size * 4ull;
    }
};

// One light candidate for this frame. `light_index` is the caller's stable key (the Lux light
// index) and is what keeps a light's pages resident across frames.
struct LocalShadowRequest {
    u32 light_index = 0;
    LocalShadowKind kind = LocalShadowKind::Spot;
    Vec3 position{};
    Vec3 direction{0.0f, 0.0f, -1.0f}; // travel direction
    f32 range = 1.0f;
    f32 outer_angle = 0.5f; // spot half angle, radians
};

// Per-request result. `record` indexes LocalShadowLightGpu; `face_count` 0 means "not shadowed".
struct LocalShadowAssignment {
    u32 record = kLocalShadowInvalidRecord;
    u32 face_count = 0;
    [[nodiscard]] bool valid() const { return record != kLocalShadowInvalidRecord && face_count > 0; }
};

// std430, 80 bytes: the light view-projection of one face and its atlas location.
//   record  x = atlas layer, y = face index, z = world texel size at mid range, w = depth range m
struct LocalShadowPageGpu {
    Mat4 world_to_clip{};
    Vec4 record{};
};
static_assert(sizeof(LocalShadowPageGpu) == 80);

// std430, 16 bytes.
//   pages   x = first page-record index, y = face count, z = light range m, w = kind
struct LocalShadowLightGpu {
    Vec4 pages{};
};
static_assert(sizeof(LocalShadowLightGpu) == 16);

// std140, 48 bytes.
//   params       x enabled, y page records, z light records, w debug
//   pcss         x enabled, y light size m, z max penumbra texels, w receiver slope bias m
//   pcss_samples x blocker samples, y filter samples, z page texels, w atlas layers
//   receiver     x normal bias texels, y constant bias m, z/w reserved
struct LocalShadowUniformsGpu {
    Vec4 params{};
    Vec4 pcss{};
    Vec4 pcss_samples{};
    Vec4 receiver{};
};
static_assert(sizeof(LocalShadowUniformsGpu) == 64);

// One face that must be rendered this frame. `cull` is the widened frustum; `cone` is an
// additional conservative cone test for spot lights (point faces have cone == false).
struct LocalShadowDraw {
    u32 light_index = 0;
    u32 page = 0;
    u32 layer = 0;
    u32 face = 0;
    Mat4 view_proj{};
    Frustum cull{};
    bool cone = false;
    Vec3 cone_origin{};
    Vec3 cone_axis{};
    f32 cone_cos = -1.0f;
    f32 cone_range = 0.0f;

    [[nodiscard]] bool accepts(const AABB& bounds) const;
};

struct LocalShadowStats {
    u32 requested_lights = 0;
    u32 shadowed_lights = 0;
    u32 resident_lights = 0;
    u32 pages_used = 0;
    u32 peak_pages_used = 0;
    u32 rendered_faces = 0;
    u32 evictions = 0;
    u32 released_lights = 0;
    u32 rejected_lights = 0;
    u32 pool_pages = 0;
    u64 atlas_bytes = 0;
};

struct LocalShadowPlan {
    std::vector<LocalShadowDraw> draws;
    std::vector<LocalShadowPageGpu> pages;   // fixed size == config.page_pool
    std::vector<LocalShadowLightGpu> lights; // fixed size == config.max_lights
    std::vector<LocalShadowAssignment> assignments;
    LocalShadowUniformsGpu gpu{};
    LocalShadowStats stats{};
};

// ---------------------------------------------------------------------------------------------
// Geometry helpers (also used by the unit tests)
// ---------------------------------------------------------------------------------------------

// Cube face order: +X, -X, +Y, -Y, +Z, -Z. The shader uses the same table and the same
// "largest absolute component" rule, so face selection is identical on both sides.
[[nodiscard]] u32 local_shadow_point_face(const Vec3& delta);

// 90 degree perspective face of a point light. `face` must be in 0..5.
[[nodiscard]] Mat4 local_shadow_face_view_proj(const Vec3& position, u32 face, f32 near_plane,
                                               f32 far_plane);

// Perspective spot projection. `outer_angle` is the cone half angle; `fov_padding` widens it.
[[nodiscard]] Mat4 local_shadow_spot_view_proj(const Vec3& position, const Vec3& direction,
                                               f32 outer_angle, f32 near_plane, f32 far_plane,
                                               f32 fov_padding = 1.0f);

// Conservative cone vs AABB test used to cull spot casters before the frustum test.
[[nodiscard]] bool local_shadow_cone_intersects_aabb(const Vec3& origin, const Vec3& axis,
                                                     f32 cos_outer, f32 range, const AABB& bounds);

// ---------------------------------------------------------------------------------------------
// CPU receiver reference
// ---------------------------------------------------------------------------------------------

// Raw depth lookup into one physical page of the atlas. Must return the stored normalized
// light-space depth; 1.0 is "no caster".
using LocalShadowDepthLookup = f32 (*)(void* user, u32 layer, f32 u, f32 v);

struct LocalShadowCpuQuery {
    std::span<const LocalShadowPageGpu> pages;
    std::span<const LocalShadowLightGpu> lights;
    u32 light_record = kLocalShadowInvalidRecord;
    u32 atlas_layers = 1;
    Vec3 world{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 light_position{};
    u32 page_texels = kLocalShadowPageSize;
    PcssSettings pcss{};
    f32 normal_bias = 1.5f;
    f32 constant_bias = 0.01f;
};

// Mirrors `local_shadow_visibility()` in shaders/glsl/include/local_shadow.glsl: invalid or
// missing records return 1 (lit), projections outside the page return 1, and the filter is either
// the shared 3 x 3 PCF kernel or the shared PCSS reference.
[[nodiscard]] f32 local_shadow_visibility_cpu(const LocalShadowCpuQuery& query,
                                              LocalShadowDepthLookup lookup, void* user);

// ---------------------------------------------------------------------------------------------
// Page allocator
// ---------------------------------------------------------------------------------------------

class LocalShadowAtlas {
public:
    LocalShadowAtlas() = default;

    void configure(const LocalShadowConfig& config);
    // Drops every allocation and restarts on the next build. Device resources are unaffected.
    void reset();
    [[nodiscard]] const LocalShadowConfig& config() const { return config_; }
    [[nodiscard]] u32 resident_lights() const { return resident_lights_; }
    [[nodiscard]] u32 used_pages() const;

    // Requests are processed in order. A new light takes free pages; when the pool is full the
    // least-recently-requested resident light (that was not requested earlier in this frame) is
    // evicted. A point light needs six contiguous pages and is rejected when that run cannot be
    // made available.
    [[nodiscard]] LocalShadowPlan build_frame(std::span<const LocalShadowRequest> requests,
                                              u64 frame_index);

private:
    struct LightSlot {
        u32 light_index = 0;
        LocalShadowKind kind = LocalShadowKind::Spot;
        u32 first_page = 0;
        u32 face_count = 0;
        bool occupied = false;
        u64 last_requested_frame = 0;
    };

    [[nodiscard]] u32 find_page_run(u32 count) const;
    [[nodiscard]] u32 evict_one(std::span<const u8> protected_lights);
    void release_light(u32 slot_index);

    LocalShadowConfig config_{};
    bool configured_ = false;
    std::vector<LightSlot> lights_;
    std::vector<u8> page_owner_; // page index -> 1 when a light owns it
    std::unordered_map<u32, u32> by_light_;
    u32 resident_lights_ = 0;
    u32 used_pages_ = 0;
    u32 peak_pages_ = 0;
};

} // namespace whale::renderer::lux

#pragma once

// Ray tracing (R1): CPU reference BVH + scene, capability gating, and the GPU effect facade.
//
// The CPU half is the specification the ray-query shaders mirror and is exercised on machines
// without any RT hardware. It owns:
//   - a deterministic, binned SAH-lite BVH over indexed triangles (BLAS),
//   - a deterministic instance BVH over world-space instance bounds (TLAS),
//   - closest-hit and any-hit traversal with instance masks and transforms,
//   - cone-jittered shadow visibility and GGX reflection sampling,
//   - a small edge-aware reflection denoiser.
//
// The GPU half is created only when rhi::RayTracingSupport reports build + query. On Intel UHD
// (no VK_KHR_ray_query) every factory returns false and the raster path is untouched.

#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/RtGpuParams.h"
#include "whale/renderer/ScreenSpace.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/RayTracing.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer {

// The three GPU effect passes are defined in src/RtGpuPasses.h. The public header only names
// them, so a caller that never enables ray tracing does not pull in the GPU pipeline types.
class RtShadowPass;
class RtReflectionPass;
class RtCompositePass;

// ---------------------------------------------------------------------------------------------
// CPU reference BVH
// ---------------------------------------------------------------------------------------------

inline constexpr u32 kRtLeafSize = 4;
inline constexpr u32 kRtBinCount = 12;

struct Ray {
    Vec3 origin{};
    Vec3 direction{0.0f, 0.0f, 1.0f};
    f32 t_min = 0.0f;
    f32 t_max = 3.402823466e+38f; // FLT_MAX
};

struct RayHit {
    bool hit = false;
    // Ray parameter. With a normalized direction this is the world-space distance.
    f32 t = 0.0f;
    u32 instance = 0;
    u32 primitive = 0;
    Vec2 barycentric{}; // (u, v) for the triangle, w = 1 - u - v
    Vec3 position{};
    Vec3 normal{};
    bool front_face = true;
};

struct RayTriangle {
    Vec3 v0{};
    Vec3 v1{};
    Vec3 v2{};

    [[nodiscard]] AABB bounds() const {
        AABB box;
        box.expand(v0);
        box.expand(v1);
        box.expand(v2);
        return box;
    }
};

// Leaf: count > 0 and first indexes primitive_indices. Internal: count == 0 and first is the
// left child; the right child is first + 1. Children are allocated as a pair, so a node never
// needs a second child index.
struct BvhNode {
    AABB bounds{};
    u32 first = 0;
    u32 count = 0;
};

struct BvhStats {
    u32 node_count = 0;
    u32 leaf_count = 0;
    u32 max_depth = 0;
    u32 primitive_count = 0;
    u64 memory_bytes = 0;
};

struct Bvh {
    std::vector<BvhNode> nodes;
    std::vector<u32> primitive_indices;
    BvhStats stats;

    [[nodiscard]] bool empty() const { return nodes.empty() || primitive_indices.empty(); }
};

// Optional per-query counters so tests can prove any-hit stops early instead of visiting every
// candidate. Both values are reset at the start of a query.
struct BvhQueryStats {
    u32 nodes_visited = 0;
    u32 triangles_tested = 0;
};

// Deterministic binned SAH-lite build. The same input always produces the same node array,
// leaf order and primitive permutation. Empty input returns an empty BVH.
[[nodiscard]] Bvh build_bvh(std::span<const RayTriangle> triangles);

// Traversal over a triangle BVH in the triangles' own space.
[[nodiscard]] bool bvh_closest_hit(const Bvh& bvh, std::span<const RayTriangle> triangles,
                                   const Ray& ray, RayHit& hit,
                                   BvhQueryStats* stats = nullptr,
                                   bool cull_back_faces = false);
[[nodiscard]] bool bvh_any_hit(const Bvh& bvh, std::span<const RayTriangle> triangles,
                               const Ray& ray, BvhQueryStats* stats = nullptr,
                               bool cull_back_faces = false);

// Exposed for tests and for the shader mirror.
[[nodiscard]] bool intersect_triangle(const Ray& ray, const RayTriangle& triangle,
                                      bool cull_back_faces, f32& t, f32& u, f32& v);
[[nodiscard]] bool intersect_aabb(const AABB& bounds, const Vec3& origin, const Vec3& direction,
                                  f32 t_min, f32 t_max);

// ---------------------------------------------------------------------------------------------
// Instance scene (TLAS + per-mesh BLAS)
// ---------------------------------------------------------------------------------------------

struct RtMesh {
    std::vector<RayTriangle> triangles;
    Bvh bvh;
    AABB bounds{};
    u64 memory_bytes = 0;
};

struct RtInstance {
    u32 mesh = 0;
    Mat4 transform = Mat4::identity();
    Mat4 inverse_transform = Mat4::identity();
    AABB world_bounds{};
    u32 visibility_mask = 0xFFu;
    u32 instance_id = 0;
    bool cull_back_faces = false;
};

struct RtSceneStats {
    u32 mesh_count = 0;
    u32 instance_count = 0;
    u32 triangle_count = 0;
    u64 geometry_bytes = 0;
    u64 bvh_bytes = 0;
    u32 max_bvh_depth = 0;
    u64 build_hash = 0; // FNV-1a over node bounds/indices: determinism fingerprint
};

// A self-contained CPU scene. Triangles are copied on add_mesh(), so callers may release the
// source buffers immediately. build() is idempotent and deterministic.
class CpuRayTracingScene {
public:
    CpuRayTracingScene();
    ~CpuRayTracingScene();

    CpuRayTracingScene(const CpuRayTracingScene&) = delete;
    CpuRayTracingScene& operator=(const CpuRayTracingScene&) = delete;
    CpuRayTracingScene(CpuRayTracingScene&&) = delete;
    CpuRayTracingScene& operator=(CpuRayTracingScene&&) = delete;

    // Returns the mesh id. An empty triangle list is valid (it never hits).
    [[nodiscard]] u32 add_mesh(std::span<const RayTriangle> triangles);
    // Returns the instance id. `transform` must be invertible; singular transforms are rejected
    // and return UINT32_MAX.
    [[nodiscard]] u32 add_instance(u32 mesh, const Mat4& transform,
                                   u32 visibility_mask = 0xFFu, u32 instance_id = 0,
                                   bool cull_back_faces = false);

    // Builds every mesh BVH and the instance BVH. Safe to call again after adding geometry.
    void build();
    void clear();

    [[nodiscard]] bool built() const;
    [[nodiscard]] bool closest_hit(const Ray& ray, RayHit& hit, u32 mask = 0xFFu,
                                   BvhQueryStats* stats = nullptr) const;
    [[nodiscard]] bool any_hit(const Ray& ray, u32 mask = 0xFFu,
                               BvhQueryStats* stats = nullptr) const;

    [[nodiscard]] const std::vector<RtMesh>& meshes() const;
    [[nodiscard]] const std::vector<RtInstance>& instances() const;
    [[nodiscard]] const std::vector<BvhNode>& instance_nodes() const;
    [[nodiscard]] const std::vector<u32>& instance_order() const;
    [[nodiscard]] const RtSceneStats& stats() const;
    [[nodiscard]] AABB bounds() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------------------------
// Shadow and reflection sampling
// ---------------------------------------------------------------------------------------------

struct RtShadowSettings {
    // One ray per sample slot. Callers can trace one slot per frame and average over frames.
    u32 samples = 4;
    // Half-angle of the cone in radians. 0 collapses to a hard shadow.
    f32 cone_angle = 0.012f;
    f32 normal_bias = 0.02f;
    f32 max_distance = 100.0f;
    // Instance mask used for shadow rays (opaque casters by default).
    u32 mask = 0xFFu;
};

// Visibility in [0, 1]: the fraction of cone samples that reach the light. Fully lit is 1.
// `sample_offset` rotates the low-discrepancy sequence so multi-frame accumulation is possible.
[[nodiscard]] f32 rt_shadow_visibility(const CpuRayTracingScene& scene, const Vec3& position,
                                       const Vec3& normal, const Vec3& light_direction,
                                       const RtShadowSettings& settings,
                                       u32 sample_offset = 0, u32 sample_count = 0);

// Direction of one cone-jittered shadow ray. Deterministic for (sample_index, sample_count).
[[nodiscard]] Vec3 rt_shadow_ray_direction(const Vec3& light_direction, f32 cone_angle,
                                           u32 sample_index, u32 sample_count,
                                           u32 sequence_offset = 0);

struct RtReflectionSettings {
    f32 max_roughness = 0.70f;
    f32 max_distance = 40.0f;
    f32 origin_bias = 0.01f;
    u32 mask = 0xFFu;
    // v2 opt-in (GetSpecularDominantDirFactor): bias each rough reflection
    // ray toward the surface normal. False keeps the v1 reflection bit-identical.
    bool dominant_dir_bias = false;
};

struct RtReflectionSample {
    bool valid = false;
    bool hit = false;
    Vec3 direction{};
    RayHit info{};
};

// Samples the GGX/Trowbridge-Reitz half-vector distribution (Karis 2013) and reflects the view
// direction. `u` is a uniform pair in [0,1)^2. This is the NDF lobe, not the Heitz VNDF: it is
// view-independent, cheap enough for the R1 reference path, and deterministic.
[[nodiscard]] Vec3 importance_sample_ggx(const Vec2& u, const Vec3& normal, f32 roughness);

// One reflection ray. Roughness above the cutoff returns `valid == false`; callers fall back to
// the IBL/screen-space path. The ray origin is offset along the normal by `origin_bias`.
[[nodiscard]] RtReflectionSample rt_reflection_ray(const CpuRayTracingScene& scene,
                                                   const Vec3& origin, const Vec3& normal,
                                                   const Vec3& view_direction, f32 roughness,
                                                   const RtReflectionSettings& settings,
                                                   const Vec2& sample);

struct RtDenoiseSettings {
    // Spatial radius in pixels (1 = 3x3, 2 = 5x5). The reference implementation clamps to 2.
    u32 radius = 1;
    // Weight = exp(-|dz| * depth_sigma) * max(dot(n0, n1), 0)^normal_power.
    f32 depth_sigma = 8.0f;
    f32 normal_power = 16.0f;
    // A sample whose hit distance differs from the centre by more than this is rejected.
    f32 distance_threshold = 2.0f;
    // v2 opt-in (AVBOIT weighted-blended weight). 0 keeps v1 denoise
    // byte-identical. When > 0, neighbour weight is multiplied by
    // (hit_distance / depth_start)^-exponent clamped to [1/255, 1], so nearer
    // hits dominate the bilateral average without reordering.
    f32 weighted_blended_depth_start = 0.0f;
    f32 weighted_blended_exponent = 2.0f;
};

// Edge-aware 3x3/5x5 reflection blur. `color` and `hit_distance` are width*height; `normals` may
// be empty, in which case only the depth term is used. Missing/background samples are skipped.
[[nodiscard]] std::vector<Vec3> rt_denoise_reflections(u32 width, u32 height,
                                                       std::span<const Vec3> color,
                                                       std::span<const f32> hit_distance,
                                                       std::span<const Vec3> normals,
                                                       const RtDenoiseSettings& settings);

// ---------------------------------------------------------------------------------------------
// Capability and GPU effect
// ---------------------------------------------------------------------------------------------

struct RayTracingState {
    bool supported = false;
    bool shadows = false;
    bool reflections = false;
    std::string reason;
};

// Reads the RHI capability and returns a renderer-level verdict. `ray_query` is required for
// both effects; without it (Intel UHD) `supported` is false and `reason` explains why.
[[nodiscard]] RayTracingState query_ray_tracing_state(const rhi::Device& device);

struct RtEffectSettings {
    bool shadows = true;
    bool reflections = true;
    // 0 = off, 1 = shadow visibility, 2 = reflection hit confidence, 3 = shadow ray cost heat.
    u32 debug = 0;
    u32 shadow_sample_slots = 1;
    RtShadowSettings shadow{};
    RtReflectionSettings reflection{};
    f32 reflection_strength = 1.0f;
    f32 shadow_strength = 1.0f;
    // Cap on traced reflection rays per pixel (1 in v1; the GPU shader loops this many times).
    u32 reflection_samples = 1;
    bool denoise = true;
    RtDenoiseSettings denoise_settings{};
};

struct RtEffectInputs {
    TextureHandle depth = FrameGraph::kInvalid;
    TextureHandle normals = FrameGraph::kInvalid;   // optional, RGB world-space
    TextureHandle material = FrameGraph::kInvalid;  // optional, r = roughness, g = metallic
    TextureHandle albedo = FrameGraph::kInvalid;    // optional, reflection hit tint
    TextureHandle scene_color = FrameGraph::kInvalid;
    TextureHandle fallback_ibl = FrameGraph::kInvalid;
    f32 fallback_max_lod = 8.0f;
};

// Owns the GPU geometry and BLAS/TLAS. create() returns false when the device lacks ray tracing
// or the CPU scene is empty; callers then keep the CSM/SSR fallback and never record an RT pass.
// The compute effect passes are not wired in R1 (see add_to_graph); the verified path on this
// lane is the CPU reference BVH plus this acceleration-structure build.
class RayTracedEffects {
public:
    RayTracedEffects();
    ~RayTracedEffects();

    RayTracedEffects(const RayTracedEffects&) = delete;
    RayTracedEffects& operator=(const RayTracedEffects&) = delete;
    RayTracedEffects(RayTracedEffects&&) = delete;
    RayTracedEffects& operator=(RayTracedEffects&&) = delete;

    // Uploads the CPU scene (positions, u32 indices, instance transforms) and builds the
    // acceleration structures once. The scene must already be built.
    [[nodiscard]] bool create(rhi::Device& device, const CpuRayTracingScene& scene,
                              const std::filesystem::path& shader_dir,
                              const RtEffectSettings& settings);
    void destroy();
    [[nodiscard]] bool valid() const;
    [[nodiscard]] bool shadows_enabled() const;
    [[nodiscard]] bool reflections_enabled() const;
    [[nodiscard]] u32 blas_count() const;
    [[nodiscard]] u64 acceleration_memory_bytes() const;

    // Adds the shadow-visibility compute pass, the reflection-trace compute pass and the
    // full-screen composite to `graph`. Returns the lit scene handle (the composite writes the
    // backbuffer), or kInvalid when the device lacks ray query, a shader is missing, or the
    // caller did not supply the GBuffer inputs a requested effect needs. Callers must keep their
    // raster fallback when this returns kInvalid.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, const RtEffectInputs& inputs,
                                             const ScreenSpaceView& view,
                                             const RtEffectSettings& settings);
    void set_view(const ScreenSpaceView& view) { view_ = view; }
    // The sun direction (towards the light) and colour the shadow pass traces against. The sample
    // sets these every frame from the same directional light the deferred pass uses.
    void set_sun(const Vec3& direction, const Vec3& color) {
        sun_direction_ = direction;
        sun_color_ = color;
    }

private:
    static constexpr u32 kRing = 3;

    struct Params;

    void record_shadow(rhi::CommandList& commands, u64 frame_index);
    void record_reflection(rhi::CommandList& commands, u64 frame_index);
    void record_composite(rhi::CommandList& commands, u64 frame_index);

    [[nodiscard]] rhi::TextureDesc make_effect_target(const char* name,
                                                      const ScreenSpaceView& view) const;
    [[nodiscard]] RtGpuShadowParams build_shadow_params(const RtEffectSettings& settings,
                                                        const ScreenSpaceView& view) const;
    [[nodiscard]] RtGpuReflectionParams build_reflection_params(const RtEffectSettings& settings,
                                                               const ScreenSpaceView& view) const;

    rhi::Device* device_ = nullptr;
    std::string failure_reason_;
    bool shadows_ = false;
    bool reflections_ = false;
    u64 acceleration_memory_ = 0;
    u32 blas_count_ = 0;

    struct GpuScene;
    std::unique_ptr<GpuScene> gpu_scene_;

    // One object per effect pass. The class declarations live in src/RtGpuPasses.h; the header
    // only forward-names them so a caller that never enables RT does not include the GPU types.
    std::unique_ptr<RtShadowPass> shadow_pass_;
    std::unique_ptr<RtReflectionPass> reflection_pass_;
    std::unique_ptr<RtCompositePass> composite_pass_;

    std::filesystem::path shader_directory_;
    TextureHandle visibility_ = FrameGraph::kInvalid;
    TextureHandle reflection_ = FrameGraph::kInvalid;
    // The composite's output. It is a fresh target, never the input lit image, so the pass can
    // read `scene_color` and write the composite in one submission.
    TextureHandle lit_ = FrameGraph::kInvalid;
    std::string shadow_pass_handle_;
    std::string reflection_pass_handle_;
    Vec3 sun_direction_{0.0f, 1.0f, 0.0f};
    Vec3 sun_color_{1.0f, 1.0f, 1.0f};
    u64 frame_index_ = 0;

    ScreenSpaceView view_{};
    RtEffectSettings settings_{};
    f32 fallback_max_lod_ = 8.0f;
    u32 width_ = 1;
    u32 height_ = 1;
};

} // namespace whale::renderer

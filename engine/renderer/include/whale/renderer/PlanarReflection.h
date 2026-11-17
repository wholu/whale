#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>

namespace whale::renderer {

// Plane equation dot(normal, point) = distance. `normal` is unit length and points to the
// reflecting side: the side that holds the real camera and the real scene.
struct ReflectionPlane {
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 distance = 0.0f;

    [[nodiscard]] static ReflectionPlane from_point_normal(const Vec3& point, const Vec3& normal);
    [[nodiscard]] bool valid() const;
    [[nodiscard]] f32 signed_distance(const Vec3& point) const;
    [[nodiscard]] Vec3 reflect_point(const Vec3& point) const;
    [[nodiscard]] Vec3 reflect_direction(const Vec3& direction) const;
    // Column-major mirror transform: p' = p - 2 (dot(n, p) - d) n.
    [[nodiscard]] Mat4 mirror_matrix() const;
};

// Source camera contract. `view` and `projection` must be the unjittered matrices used for the
// main view; the capture must not inherit a temporal jitter.
struct PlanarReflectionCamera {
    Mat4 view = Mat4::identity();
    Mat4 projection = Mat4::identity();
    Vec3 position{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    f32 near_plane = 0.1f;
    f32 far_plane = 1000.0f;
};

// Mirrored capture camera. The view is `source.view * mirror` in this engine's column-vector
// convention; the projection is the source projection with its third row replaced by the
// mirror-plane clip row (Lengyel 2005). The x/y/w rows are untouched, so a point on the plane
// projects to the same screen position in both views.
struct PlanarReflectionView {
    Mat4 view = Mat4::identity();
    Mat4 projection = Mat4::identity();
    Vec3 position{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    bool oblique_clip = false;
    bool valid = false;

    [[nodiscard]] Mat4 view_projection() const { return projection * view; }
};

// Returns an invalid view when the camera is on or below the plane, the plane is degenerate, or
// the projection cannot be inverted. `oblique_clip` reports whether the clip row was installed.
[[nodiscard]] PlanarReflectionView build_planar_reflection_view(const PlanarReflectionCamera& camera,
                                                               const ReflectionPlane& plane);

struct PlanarReflectionProjection {
    Vec2 uv{};
    // Clip-space depth / w in [0, 1] for a valid point.
    f32 depth = 0.0f;
    bool valid = false;
};

// Projects a world position into the reflection capture. For a receiver exactly on the mirror
// plane this equals the main-view UV, which is the screen-aligned capture contract. Off-plane the
// receiver instead samples the main-screen projection plus its optional normal-distortion offset.
[[nodiscard]] PlanarReflectionProjection
project_into_reflection(const PlanarReflectionView& reflection, const Vec3& world_position);

struct PlanarReflectionFadeSettings {
    f32 distance_start = 0.0f;
    f32 distance_end = 100.0f;
    Vec3 origin{};
    Vec3 axis_x{1.0f, 0.0f, 0.0f};
    Vec3 axis_y{0.0f, 0.0f, 1.0f};
    f32 extent_x = 100.0f;
    f32 extent_y = 100.0f;
    f32 angle_start_degrees = 10.0f;
    f32 angle_end_degrees = 80.0f;
    f32 roughness_start = 0.2f;
    f32 roughness_rate = 10.0f;
};

struct PlanarReflectionFade {
    f32 distance = 0.0f;
    f32 extent = 0.0f;
    f32 angle = 0.0f;
    f32 roughness = 0.0f;
    f32 weight = 0.0f;
};

[[nodiscard]] PlanarReflectionFade
evaluate_planar_reflection_fade(const ReflectionPlane& plane, const Vec3& position,
                                const Vec3& normal, f32 roughness,
                                const PlanarReflectionFadeSettings& settings);

// The caller renders the reflected scene with `build_planar_reflection_view()` into these two
// targets. Color is pre-exposed scene radiance; depth is the engine's [0, 1] depth.
struct PlanarReflectionCapture {
    TextureHandle color = FrameGraph::kInvalid;
    TextureHandle depth = FrameGraph::kInvalid;
};

struct PlanarReflectionPrefilterSettings {
    bool enabled = true;
    // [0, 0.04]. Zero skips the blur and only stamps coverage from depth.
    f32 prefilter_roughness = 0.0f;
    // Distance behind the plane over which the blur reaches full width.
    f32 prefilter_roughness_distance = 1000.0f;
};

// Depth-masked vertical prefilter for the reflected capture. The output is Rgba16Float:
// rgb is filtered capture radiance, alpha is coverage in [0, 1] (0 for background).
class PlanarReflectionPass {
public:
    static constexpr u32 kFramesInFlight = 3;

    PlanarReflectionPass();
    ~PlanarReflectionPass();

    PlanarReflectionPass(const PlanarReflectionPass&) = delete;
    PlanarReflectionPass& operator=(const PlanarReflectionPass&) = delete;
    PlanarReflectionPass(PlanarReflectionPass&&) = delete;
    PlanarReflectionPass& operator=(PlanarReflectionPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Allocates the filtered target and adds `planar.prefilter`. Returns kInvalid when the pass
    // is disabled, the view is invalid, or the capture handles do not resolve.
    [[nodiscard]] TextureHandle
    add_to_graph(FrameGraph& graph, const PlanarReflectionCamera& camera,
                 const ReflectionPlane& plane, const PlanarReflectionCapture& capture,
                 const PlanarReflectionPrefilterSettings& settings);

private:
    struct FrameSlot {
        std::unique_ptr<rhi::Buffer> params;
        std::unique_ptr<rhi::DescriptorSet> set;
    };

    void record(rhi::CommandList& commands, u64 frame_index);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::array<FrameSlot, kFramesInFlight> slots_{};

    // Per-add state consumed by record().
    ReflectionPlane plane_{};
    Vec3 camera_position_{};
    Mat4 inverse_view_projection_ = Mat4::identity();
    f32 kernel_radius_ = 0.0f;
    f32 inverse_roughness_distance_ = 0.0f;
    u32 width_ = 0;
    u32 height_ = 0;
};

struct PlanarReflectionCompositeInputs {
    TextureHandle scene_color = FrameGraph::kInvalid;
    TextureHandle reflection = FrameGraph::kInvalid;
    TextureHandle depth = FrameGraph::kInvalid;
    // Optional GBufferB world-space normals. When invalid the shader derives a face normal from
    // the reconstructed world position.
    TextureHandle normals = FrameGraph::kInvalid;
    // Optional GBufferC material target; red channel is roughness.
    TextureHandle material = FrameGraph::kInvalid;
};

struct PlanarReflectionCompositeSettings {
    bool enabled = true;
    bool normals_encoded = false;
    bool material_has_roughness = true;
    f32 default_roughness = 0.05f;
    f32 strength = 1.0f;
    // Offsets the lookup along the receiver's mirrored reflection vector before the main-screen
    // projection (the reference's virtual-sphere approximation). Zero keeps the exact
    // screen-aligned mirror lookup.
    f32 normal_distortion_strength = 0.0f;
    PlanarReflectionCamera camera{};
    ReflectionPlane plane{};
    PlanarReflectionFadeSettings fades{};
};

// Fullscreen receiver. The capture is screen-aligned with the main view, so the receiver samples
// its main-screen projection, offsets it by the optional mirrored-normal vector, then fades by
// plane distance / extents / normal angle / roughness before blending over the lit scene.
class PlanarReflectionComposite {
public:
    static constexpr u32 kFramesInFlight = 3;

    PlanarReflectionComposite();
    ~PlanarReflectionComposite();

    PlanarReflectionComposite(const PlanarReflectionComposite&) = delete;
    PlanarReflectionComposite& operator=(const PlanarReflectionComposite&) = delete;
    PlanarReflectionComposite(PlanarReflectionComposite&&) = delete;
    PlanarReflectionComposite& operator=(PlanarReflectionComposite&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Allocates the composited HDR target and adds `planar.composite`. Returns kInvalid when the
    // inputs do not resolve or the camera/plane is degenerate.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph,
                                             const PlanarReflectionCompositeInputs& inputs,
                                             const PlanarReflectionCompositeSettings& settings);

private:
    struct FrameSlot {
        std::unique_ptr<rhi::Buffer> params;
        std::unique_ptr<rhi::DescriptorSet> set;
    };

    void record(rhi::CommandList& commands, u64 frame_index);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    // 1x1 white stand-in for the optional normal/material bindings.
    std::unique_ptr<rhi::Texture> white_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::array<FrameSlot, kFramesInFlight> slots_{};

    Mat4 main_view_projection_ = Mat4::identity();
    Mat4 inverse_view_projection_ = Mat4::identity();
    Vec3 camera_position_{};
    ReflectionPlane plane_{};
    PlanarReflectionFadeSettings fades_{};
    f32 strength_ = 1.0f;
    f32 default_roughness_ = 0.05f;
    f32 normal_distortion_strength_ = 0.0f;
    u32 flags_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
};

} // namespace whale::renderer

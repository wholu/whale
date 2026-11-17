#pragma once

// The rift as geometry, built from `level.solids` on the CPU once and drawn every frame.
//
// A static rift deserves a static buffer: it is uploaded once and never touched again, which keeps the frame
// loop free of geometry work and the vertex count a fixed product of the seed.

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"
#include "level.h"

#include <filesystem>
#include <memory>
#include <vector>

namespace lantern_rift {

using whale::usize;

struct ScenePushConstants {
    whale::Mat4 view_proj;
    whale::Vec4 lantern[4];
    whale::Vec4 camera;  // xyz eye, w lantern count
    whale::Vec4 tint;    // rgb sun, w ambient
};

// Sky and atmosphere. A separate block from the scene's: the sky needs the camera basis, the scene needs the
// matrix, and neither wants the other's bytes.
struct SkyPush {
    whale::Vec4 forward;  // xyz forward, w sun intensity
    whale::Vec4 right;    // xyz right,   w sun height
    whale::Vec4 up;       // xyz up,      w time
    whale::Vec4 params;   // x tan_half_fov, y aspect, z fog density, w drift
};

class SceneRender {
public:
    // Uploads the rift: the ground as a tessellated quad, every solid as a box. Returns false when a device
    // allocation fails, so the caller can log and run with the clear colour only.
    // `scatter_rocks` exists so a capture can isolate a layer: rocks have been the suspect in more than one visual
    // bug, and turning one layer off is faster than guessing.
    [[nodiscard]] bool create(whale::rhi::Device& device, const Level& level,
                              const std::filesystem::path& shader_dir, bool scatter_rocks = true,
                              whale::rhi::DescriptorSetLayout* shadow_layout = nullptr,
                              whale::rhi::DescriptorSet* shadow_set = nullptr);

    void draw(whale::rhi::CommandList& commands, const ScenePushConstants& push);

    // Drawn before the rift, with depth test and write off: it fills whatever the geometry does not.
    void draw_sky(whale::rhi::CommandList& commands, const SkyPush& push);

    [[nodiscard]] usize vertex_count() const { return vertex_count_; }
    [[nodiscard]] const whale::rhi::Buffer& vertex_buffer() const { return *vertex_buffer_; }

private:
    std::unique_ptr<whale::rhi::Buffer> vertex_buffer_;
    std::unique_ptr<whale::rhi::Pipeline> pipeline_;
    std::unique_ptr<whale::rhi::Pipeline> sky_pipeline_;
    whale::rhi::DescriptorSet* shadow_set_ = nullptr;
    usize vertex_count_ = 0;
};

// The gate's box, shared by the renderer and the win check so the door the player walks through is the door that
// is drawn.
whale::AABB gate_bounds(const Level& level);

// Fills `fill` with the four lanterns nearest to `eye`, packed as xyz + radius.
void nearest_lanterns(const std::vector<Lantern>& lanterns, const whale::Vec3& eye, whale::Vec4* fill);

} // namespace lantern_rift

#pragma once

// Sun shadows.
//
// The rift's geometry and the sun never move, so the shadow map is rendered once and then only sampled. That is
// why the light matrix is not a per-frame constant: it is baked into every vertex as a shadow coordinate, so the
// fragment shader needs nothing but the map itself. A moving sun or moving geometry would have to pay for a per
// frame pass, which is the trade this level design allows.
//
// The depth map is sampled with a soft 3x3 comparison in the receiving shaders; the map holds linear depth in r,
// so no hardware comparison sampler is needed and the same texture works on the software backend.

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>

namespace lantern_rift {

// Baked per-vertex shadow coordinate: xy in [0,1] across the map, z the depth to compare against.
[[nodiscard]] whale::Vec4 shadow_coordinate(const whale::Mat4& light_view_projection, const whale::Vec3& world);

class SunShadows {
public:
    [[nodiscard]] bool create(whale::rhi::Device& device, const std::filesystem::path& shader_dir);

    // Renders the map once. Both buffers are drawn with the same pipeline: every vertex format in this game puts
    // position at offset zero with the same stride, which is what lets one depth pass cover the scene and the
    // vegetation.
    void render(whale::rhi::CommandList& commands, const whale::rhi::Buffer& scene_vertices,
                whale::u32 scene_vertex_count, const whale::rhi::Buffer* flora_vertices,
                whale::u32 flora_vertex_count);

    [[nodiscard]] bool ready() const { return shadow_texture_ != nullptr && pipeline_ != nullptr; }
    [[nodiscard]] whale::rhi::DescriptorSet* set() const { return shadow_set_.get(); }
    [[nodiscard]] whale::rhi::DescriptorSetLayout* layout() const { return layout_.get(); }
    [[nodiscard]] whale::rhi::Texture& texture() const { return *shadow_texture_; }
    [[nodiscard]] whale::rhi::Sampler& sampler() const { return *sampler_; }

    // Light-space matrix the level bakes into its vertices, and the sun direction it implies.
    [[nodiscard]] static whale::Mat4 light_view_projection();
    [[nodiscard]] static whale::Vec3 sun_direction();

private:
    std::unique_ptr<whale::rhi::Texture> shadow_texture_;
    std::unique_ptr<whale::rhi::Sampler> sampler_;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<whale::rhi::DescriptorSet> shadow_set_;
    std::unique_ptr<whale::rhi::Pipeline> pipeline_;
};

} // namespace lantern_rift

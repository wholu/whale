#pragma once

// Vegetation: grass, shrubs and dead branches, all from one buffer.
//
// The rift is procedurally generated, so its plants are too: blades are scattered by a seeded distribution, and the
// wind that moves them is evaluated in the vertex shader from the frame time. Nothing about a plant is uploaded
// per frame, which keeps a field of tens of thousands of blades inside one draw call.

#include "whale/math/Mat4.h"
#include "whale/rhi/Device.h"
#include "level.h"

namespace lantern_rift {
class SunShadows;
}


#include <filesystem>
#include <memory>

namespace lantern_rift {

struct FloraPush {
    whale::Mat4 view_proj;
    whale::Vec4 view;    // xyz camera forward (world), w ambient
    whale::Vec4 wind;    // x strength, y time, z gust frequency
    whale::Vec4 camera;  // xyz eye, w blade scale
};

struct FloraStats {
    whale::u32 blades = 0;
    whale::u32 shrubs = 0;
    whale::u32 branches = 0;
};

class Flora {
public:
    // SunShadows may be null: the vegetation then renders unshadowed, which is the fallback when the shadow map
    // could not be created.
    [[nodiscard]] bool create(whale::rhi::Device& device, const Level& level,
                              const std::filesystem::path& shader_dir, SunShadows* sun_shadows = nullptr);

    void draw(whale::rhi::CommandList& commands, const FloraPush& push);

    [[nodiscard]] const FloraStats& stats() const { return stats_; }
    [[nodiscard]] const whale::rhi::Buffer& vertex_buffer() const { return *vertex_buffer_; }
    [[nodiscard]] whale::u32 vertex_count() const { return vertex_count_; }

private:
    std::unique_ptr<whale::rhi::Buffer> vertex_buffer_;
    std::unique_ptr<whale::rhi::Pipeline> pipeline_;
    // One set for both surfaces the plants need: the sun shadow map and the leaf atlas.
    std::unique_ptr<whale::rhi::DescriptorSetLayout> surface_layout_;
    std::unique_ptr<whale::rhi::DescriptorSet> surface_set_;
    std::unique_ptr<whale::rhi::Texture> leaf_atlas_;
    std::unique_ptr<whale::rhi::Sampler> leaf_sampler_;
    FloraStats stats_{};
    whale::u32 vertex_count_ = 0;
};

} // namespace lantern_rift

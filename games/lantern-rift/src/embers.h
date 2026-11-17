#pragma once

// Embers: static particle buffer, animated entirely in the vertex shader.
//
// Nothing is uploaded per frame. Each ember carries its birth position and the shader derives its life, rise and
// sway from the frame time, so the cost per frame is one draw call regardless of count.

#include "whale/math/Mat4.h"
#include "whale/rhi/Device.h"
#include "level.h"

#include <filesystem>
#include <memory>

namespace lantern_rift {

struct EmberPush {
    whale::Mat4 view_proj;
    whale::Vec4 right;   // xyz right, w size
    whale::Vec4 up;      // xyz up,    w time
    whale::Vec4 camera;  // xyz eye
};

class Embers {
public:
    [[nodiscard]] bool create(whale::rhi::Device& device, const Level& level,
                              const std::filesystem::path& shader_dir);

    void draw(whale::rhi::CommandList& commands, const EmberPush& push);

    [[nodiscard]] whale::u32 count() const { return ember_count_; }

private:
    std::unique_ptr<whale::rhi::Buffer> vertex_buffer_;
    std::unique_ptr<whale::rhi::Pipeline> pipeline_;
    whale::u32 vertex_count_ = 0;
    whale::u32 ember_count_ = 0;
};

} // namespace lantern_rift

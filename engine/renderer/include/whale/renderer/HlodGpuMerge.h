#pragma once

#include "whale/rhi/Device.h"
#include "whale/rhi/Resources.h"

#include <cstddef>
#include <memory>
#include <span>
#include <string>

namespace whale::renderer {

// GPU-assisted HLOD group merge. The compute stage transforms source vertex
// positions into world space; index assembly and normal/UV work stay on the CPU.
// Buffers are sized once at create() and reused, so the audio/render callback
// never allocates. `transform()` is synchronous (immediate submit + readback),
// intended for the offline cook path, not the game frame.
class HlodGpuMerge {
public:
    HlodGpuMerge() = default;
    ~HlodGpuMerge();

    HlodGpuMerge(const HlodGpuMerge&) = delete;
    HlodGpuMerge& operator=(const HlodGpuMerge&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, std::span<const u8> spirv, u32 max_vertices,
                              u32 max_sources, std::string* error = nullptr);
    void destroy();
    [[nodiscard]] bool valid() const noexcept { return pipeline_ != nullptr; }

    // `positions` is 4 floats per vertex (w is preserved), `source_indices` one
    // u32 per vertex, `transforms` 16 floats per source in Mat4 column-major order.
    [[nodiscard]] bool transform(rhi::Device& device, std::span<f32> positions,
                                 std::span<const u32> source_indices, std::span<const f32> transforms,
                                 std::string* error = nullptr);

    [[nodiscard]] u32 max_vertices() const noexcept { return max_vertices_; }
    [[nodiscard]] u32 max_sources() const noexcept { return max_sources_; }

private:
    u32 max_vertices_ = 0;
    u32 max_sources_ = 0;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::DescriptorSet> descriptors_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Buffer> positions_;
    std::unique_ptr<rhi::Buffer> transforms_;
    std::unique_ptr<rhi::Buffer> indices_;
    std::unique_ptr<rhi::Buffer> staging_;
};

} // namespace whale::renderer

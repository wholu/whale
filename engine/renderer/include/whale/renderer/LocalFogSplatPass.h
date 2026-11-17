#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/LocalFogVolume.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/Resources.h"

#include <memory>
#include <span>

namespace whale::renderer {

class FrameGraph;

// v2 full-resolution analytic splat pass. Owns the pipeline and the per-frame
// parameter buffers; the work target is a transient frame-graph texture so it
// can be sampled by the final composite. The shader and CPU oracle live in
// tests/shaders/lfv_splat.comp and local_fog::splat_pixel respectively.
class LocalFogSplatPass {
public:
    LocalFogSplatPass() = default;
    ~LocalFogSplatPass();

    LocalFogSplatPass(const LocalFogSplatPass&) = delete;
    LocalFogSplatPass& operator=(const LocalFogSplatPass&) = delete;

    // v1 path: 16 records / 512 * 9 tile words, byte-identical to the original pass.
    [[nodiscard]] bool create(rhi::Device& device, std::span<const u8> spirv);
    // Opt-in capacity: 256 records / 512 * 33 tile words. The shader uses runtime-sized
    // storage arrays driven by the params buffer, so no shader change is required.
    [[nodiscard]] bool create(rhi::Device& device, std::span<const u8> spirv, bool high_capacity);
    void destroy();
    [[nodiscard]] bool valid() const noexcept { return pipeline_ != nullptr; }
    [[nodiscard]] bool high_capacity() const noexcept { return high_capacity_; }

    // Owned storage buffers (null until create() succeeds). Exposed for capacity diagnostics and
    // upload readback in tests; the pass still owns their lifetime.
    [[nodiscard]] rhi::Buffer* records_buffer() const noexcept { return records_.get(); }
    [[nodiscard]] rhi::Buffer* tiles_buffer() const noexcept { return tiles_.get(); }

    // Adds one named compute pass that splats `view` into a new RGBA16F target
    // of the frame's scene extent. Returns the handle to that target.
    [[nodiscard]] TextureHandle add_pass(FrameGraph& graph, const local_fog::View& view, Vec3 origin,
                                         Vec3 direction, Vec3 sun_color, Vec3 light_direction, f32 ambient,
                                         f32 max_distance, f32 global_start, f32 calibrated_gain = 1.0f);

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Buffer> records_;
    std::unique_ptr<rhi::Buffer> tiles_;
    std::unique_ptr<rhi::Buffer> params_;
    std::unique_ptr<rhi::DescriptorSet> descriptors_;
    bool high_capacity_ = false;
};

} // namespace whale::renderer

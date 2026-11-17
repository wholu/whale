#pragma once

#include "whale/core/Config.h"
#include "whale/renderer/CloudShadow.h"
#include "whale/rhi/Device.h"

#include <memory>
#include <string>

namespace whale::renderer {

// Descriptor defaults for the two cloud-shadow set-3 bindings.
//
// `shadow.glsl` always declares binding 4 (sampler2D) and binding 5 (CloudShadowUniforms), in
// both the CSM and UMBRA permutations. Subsystems that do not run a cloud shadow pass still
// need a complete set 3, so they bind this helper:
//   * a 1x1 white map, and
//   * a zeroed uniform block whose `params.y` strength is 0.
// The receiver tests strength before touching the matrix or the texture, so the disabled path
// is a descriptor-level no-op and never samples the fallback.
class CloudShadowFallback {
public:
    CloudShadowFallback();
    ~CloudShadowFallback();

    CloudShadowFallback(const CloudShadowFallback&) = delete;
    CloudShadowFallback& operator=(const CloudShadowFallback&) = delete;
    CloudShadowFallback(CloudShadowFallback&&) = delete;
    CloudShadowFallback& operator=(CloudShadowFallback&&) = delete;

    // Creates the 1x1 white texture, the zeroed 208-byte block and a linear clamp sampler.
    [[nodiscard]] bool create(rhi::Device& device, std::string* error = nullptr);

    [[nodiscard]] bool valid() const {
        return map_ != nullptr && uniforms_ != nullptr && sampler_ != nullptr;
    }

    [[nodiscard]] rhi::Texture* map() { return map_.get(); }
    [[nodiscard]] rhi::Buffer* uniforms() { return uniforms_.get(); }
    [[nodiscard]] rhi::Sampler* sampler() { return sampler_.get(); }

    // Releases every device object. Call before the device is destroyed.
    void destroy();

private:
    std::unique_ptr<rhi::Texture> map_;
    std::unique_ptr<rhi::Buffer> uniforms_;
    std::unique_ptr<rhi::Sampler> sampler_;
};

} // namespace whale::renderer

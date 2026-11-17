#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>

namespace whale::renderer {

// M5 hands off linear HDR with exposure outside the buffer. M7 reads exposure and bloom from
// textures so the tonemap never scales either twice.
//
// R9 adds the three display-referred effects the reference keeps in the tonemap pass: sharpen (with the
// HDR edge mask), vignette (cosine-fourth law) and film grain (luma-weighted, energy
// conserving). Colour grading is a separate pass (ColorGrading.h) so the LUT can be re-baked
// without rebuilding the tonemap pipeline.
struct TonemapParams {
    f32 exposure = 1.0f; // additional linear scale after the metered exposure texture
    u32 curve = 0;       // 0 = ACES fitted (default), 1 = AgX, 2 = neutral
    u32 flags = 0;
    f32 bloom_strength = 0.0f;
 // x: intensity, y: softness exponent, z: aspect ratio, w: unused
    Vec4 vignette{0.0f, 1.0f, 16.0f / 9.0f, 0.0f};
 // rgb: vignette border tint (black darkens), a: unused
    Vec4 vignette_color{0.0f, 0.0f, 0.0f, 0.0f};
 // x: sharpen 0..1, y: shadow grain, z: midtone grain, w: highlight grain
    Vec4 sharpen_grain{0.0f, 0.0f, 0.0f, 0.0f};
 // x: shadows max luma, y: highlights min luma, z: highlights max luma, w: unused
    Vec4 grain_range{0.25f, 0.70f, 1.0f, 0.0f};
    u32 grain_seed = 0;
    f32 white_point = 1.0f; // scene luminance reaching the operator's white end
    u32 pad[2] = {0, 0};
};

static_assert(sizeof(TonemapParams) == 96, "TonemapParams must match std140");

enum TonemapFlags : u32 {
    TonemapFlagEncodeSrgb = 1u << 0,
    TonemapFlagVignette = 1u << 1,
    TonemapFlagSharpen = 1u << 2,
    TonemapFlagFilmGrain = 1u << 3,
 // Test-only presentation-resolution checker used by the Rivet UI-smear gate (--rivet-hud).
    TonemapFlagHudChecker = 1u << 4,
 // 8x8 ordered dither at the 8-bit output. Off by default so golden captures are stable.
    TonemapFlagDither = 1u << 5,
 // Triangular grain deviate instead of the rectangular one (the reference's film-grain shape).
 // Off by default, so grain keeps the shape every existing capture was made with.
    TonemapFlagFilmGrainTriangular = 1u << 6,
};

// True for 8-bit UNORM swapchain/offscreen formats: the shader must apply the sRGB transfer
// because the hardware will not. sRGB formats encode on write and must not set the flag.
[[nodiscard]] constexpr bool tonemap_needs_shader_encode(rhi::TextureFormat format) {
    return format == rhi::TextureFormat::Rgba8Unorm || format == rhi::TextureFormat::Bgra8Unorm;
}

// Fullscreen ACES + exposure pass writing the swapchain. The swapchain is normally *Srgb, in
// which case the shader writes linear and hardware encodes; UNORM targets set the encode flag.
class TonemapPass {
public:
    TonemapPass();
    ~TonemapPass();

    TonemapPass(const TonemapPass&) = delete;
    TonemapPass& operator=(const TonemapPass&) = delete;
    TonemapPass(TonemapPass&&) = default;
    TonemapPass& operator=(TonemapPass&&) = default;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& fragment_shader,
                              rhi::TextureFormat color_format = rhi::TextureFormat::Bgra8Srgb,
                              bool use_swapchain_format = true);
    [[nodiscard]] bool set_source(rhi::Device& device, rhi::Texture& source);
 // Binds scene, 1x1 exposure and bloom. Fallbacks must be valid 1x1 textures.
    [[nodiscard]] bool set_sources(rhi::Device& device, rhi::Texture& source, rhi::Texture& exposure,
                                   rhi::Texture& bloom);
 // width/height == 0 uses the swapchain extent.
 // Optional v2: additive full-resolution local-fog scattering. Without a
 // source, a 1x1 black texture keeps the original tonemap bit-identical.
    [[nodiscard]] bool set_local_fog_source(rhi::Device& device, rhi::Texture& local_fog);
    void record(rhi::CommandList& commands, const TonemapParams& params, u32 width = 0, u32 height = 0);

    [[nodiscard]] bool valid() const;

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::DescriptorSet> set_;
    std::unique_ptr<rhi::Buffer> params_buffer_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    rhi::Texture* source_ = nullptr;
    rhi::Texture* exposure_ = nullptr;
    rhi::Texture* bloom_ = nullptr;
    rhi::Texture* local_fog_ = nullptr;
    std::unique_ptr<rhi::Texture> black_fallback_;
};

} // namespace whale::renderer

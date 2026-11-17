#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/VolumetricCloud.h"
#include "whale/rhi/Device.h"

#include <memory>
#include <string>
#include <vector>

// Texture-driven cloud shape/detail noise.
//
// cloud material samples authored shape/detail/erosion noise textures. This
// project has no 3D texture support in the RHI (only 2D / 2D-array / cubemap), so the volume is
// authored as the same flipbook layout the reference's material graph uses for pseudo-volumes and sampled
// with the exact convention of `PseudoVolumeTexture`

//
// Z = InPos.z - 0.5 / NumFrames (voxel value at the slice centre)
// ZFrame = floor(Z * NumFrames)
// ZPhase = frac(Z * NumFrames)
// UV = frac(InPos.xy) / XYSize
// tile = Tile1Dto2D(XYSize.x, ZFrame) / XYSize
// result = lerp(texture(UV + tile), texture(UV + next_tile), ZPhase)
//
// `NumFrames == XYSize.x * XYSize.y` so the frame-1 wrap at the end of the volume (and the
// frame-N wrap at the start) resolve through the repeat sampler to the first/last tile,
// exactly as in the reference's helper.
//
// The bake uses the same CPU hash/value-noise/fBm lattice as the procedural cloud field, so the
// opt-in texture path describes the same kind of field as the default path. It is deterministic:
// two bakes of the same layout are byte-identical.
namespace whale::renderer {

// Layout of one baked flipbook. `tile_size` is the XY resolution of a single z slice; the
// texture is `(tile_size * tiles_x) x (tile_size * tiles_y)` RGBA8. `domain` is the number of
// noise-lattice units covered by one volume tile (the shader maps `lattice_position / domain`).
struct CloudNoiseLayout {
    u32 tile_size = 64;
    u32 tiles_x = 8;
    u32 tiles_y = 8;
 // Must equal tiles_x * tiles_y: the last frame lerps into the first one through the repeat
 // sampler, which is what PseudoVolumeTexture relies on.
    u32 frame_count = 64;
    f32 domain = 12.0f;

    [[nodiscard]] u32 width() const { return tile_size * tiles_x; }
    [[nodiscard]] u32 height() const { return tile_size * tiles_y; }
    [[nodiscard]] bool valid() const {
        return tile_size > 0 && tiles_x > 0 && tiles_y > 0 && domain > 0.0f &&
               frame_count == tiles_x * tiles_y;
    }
};

struct CloudNoiseData {
    CloudNoiseLayout layout{};
 // Tightly packed RGBA8; `r` (and the replicated `g`/`b`) hold the fBm, `a` is 255.
    std::vector<u8> pixels;
    [[nodiscard]] bool valid() const { return layout.valid() && !pixels.empty(); }
};

// Bakes the deterministic flipbook on the CPU. Returns an empty pixel vector for an invalid
// layout. Cost is `tile_size^3 * frame_count`-style (64x64x64 by default), i.e. a startup bake.
[[nodiscard]] CloudNoiseData bake_cloud_noise(const CloudNoiseLayout& layout = {});

// CPU mirror of PseudoVolumeTexture for tests and the CPU cloud reference. `lattice_position`
// is the position in noise-lattice units (the same units `cloud_shape_fbm` takes); the function
// divides by the layout domain and wraps XY/Z as described above.
[[nodiscard]] f32 sample_cloud_noise(const CloudNoiseData& volume,
                                     const Vec3& lattice_position);

// Extinction per metre using the baked noise instead of the procedural fBm. Mirrors
// `cloud_density_at` exactly except for the two shape/detail lookups. Falls back to
// `cloud_density_at` when `volume` is invalid.
[[nodiscard]] f32 cloud_textured_density_at(const Vec3& position_m,
                                            const CloudLayerParams& layer,
                                            const CloudNoiseData& volume,
                                            f32 time_s = 0.0f);

// Shader-side packing for CloudField.noise / CloudField.noise_scale (see cloud_field.glsl).
// `enabled` false keeps the procedural branch; the flipbook dimensions are only read when true.
struct CloudNoiseParams {
    bool enabled = false;
    f32 tiles_x = 1.0f;
    f32 tiles_y = 1.0f;
    f32 frame_count = 1.0f;
    f32 domain = 1.0f;
};

[[nodiscard]] CloudNoiseParams cloud_noise_params(const CloudNoiseLayout& layout);

// Owns the baked bytes, the RGBA8 sampled texture and the repeat/linear sampler. `create()` with
// `bake == false` still creates a 1x1 white texture, so a pass can always bind binding 4/2 while
// the shader takes the procedural branch.
class CloudNoiseVolume {
public:
    CloudNoiseVolume();
    ~CloudNoiseVolume();

    CloudNoiseVolume(const CloudNoiseVolume&) = delete;
    CloudNoiseVolume& operator=(const CloudNoiseVolume&) = delete;
    CloudNoiseVolume(CloudNoiseVolume&&) = delete;
    CloudNoiseVolume& operator=(CloudNoiseVolume&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, bool bake,
                              const CloudNoiseLayout& layout = {},
                              std::string* error = nullptr);

    void destroy();

    [[nodiscard]] bool valid() const { return texture_ != nullptr && sampler_ != nullptr; }
    [[nodiscard]] bool baked() const { return baked_; }
    [[nodiscard]] const CloudNoiseLayout& layout() const { return data_.layout; }
    [[nodiscard]] const CloudNoiseData& data() const { return data_; }
 // The owned resources are logically immutable after create(); the accessors are const so a
 // shared volume can be bound by both the view and shadow passes without a mutable handle.
    [[nodiscard]] rhi::Texture* texture() const { return texture_.get(); }
    [[nodiscard]] rhi::Sampler* sampler() const { return sampler_.get(); }
    [[nodiscard]] CloudNoiseParams params() const;

private:
    [[nodiscard]] bool create_fallback(rhi::Device& device, std::string* error);

    CloudNoiseData data_{};
    bool baked_ = false;
    std::unique_ptr<rhi::Texture> texture_;
    std::unique_ptr<rhi::Sampler> sampler_;
};

} // namespace whale::renderer

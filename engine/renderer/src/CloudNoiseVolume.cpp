#include "whale/renderer/CloudNoiseVolume.h"

#include "CloudNoiseSupport.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale::renderer {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

f32 smoothstep01(f32 edge0, f32 edge1, f32 value) {
    const f32 t = saturate((value - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

u32 wrap_index(i32 value, u32 size) {
    const i32 signed_size = static_cast<i32>(size);
    i32 wrapped = value % signed_size;
    if (wrapped < 0) {
        wrapped += signed_size;
    }
    return static_cast<u32>(wrapped);
}

f32 texel_value(const CloudNoiseData& volume, i32 x, i32 y) {
    const u32 width = volume.layout.width();
    const u32 height = volume.layout.height();
    const u32 ix = wrap_index(x, width);
    const u32 iy = wrap_index(y, height);
    const usize index = (static_cast<usize>(iy) * width + ix) * 4u;
    return static_cast<f32>(volume.pixels[index]) * (1.0f / 255.0f);
}

// Hardware linear filtering of an RGBA8 texture: normalized UVs address texel centres at
// (i + 0.5) / size, and the repeat sampler wraps both axes. PseudoVolumeTexture's tile offsets
// rely on that wrap at the flipbook border.
f32 bilinear(const CloudNoiseData& volume, f32 u, f32 v) {
    const f32 width = static_cast<f32>(volume.layout.width());
    const f32 height = static_cast<f32>(volume.layout.height());
    const f32 x = u * width - 0.5f;
    const f32 y = v * height - 0.5f;
    const f32 x0f = std::floor(x);
    const f32 y0f = std::floor(y);
    const i32 x0 = static_cast<i32>(x0f);
    const i32 y0 = static_cast<i32>(y0f);
    const f32 fx = x - x0f;
    const f32 fy = y - y0f;
    const f32 top = texel_value(volume, x0, y0) +
                    (texel_value(volume, x0 + 1, y0) - texel_value(volume, x0, y0)) * fx;
    const f32 bottom = texel_value(volume, x0, y0 + 1) +
                       (texel_value(volume, x0 + 1, y0 + 1) -
                        texel_value(volume, x0, y0 + 1)) *
                           fx;
    return top + (bottom - top) * fy;
}

} // namespace

CloudNoiseData bake_cloud_noise(const CloudNoiseLayout& layout) {
    CloudNoiseData data;
    data.layout = layout;
    if (!layout.valid()) {
        return data;
    }

    const u32 width = layout.width();
    const u32 height = layout.height();
    data.pixels.resize(static_cast<usize>(width) * height * 4u);

    const f32 texel_step = layout.domain / static_cast<f32>(layout.tile_size);
    const f32 frame_step = layout.domain / static_cast<f32>(layout.frame_count);
    for (u32 frame = 0; frame < layout.frame_count; ++frame) {
        const u32 tile_x = frame % layout.tiles_x;
        const u32 tile_y = frame / layout.tiles_x;
        const f32 pz = (static_cast<f32>(frame) + 0.5f) * frame_step;
        for (u32 y = 0; y < layout.tile_size; ++y) {
            const f32 py = (static_cast<f32>(y) + 0.5f) * texel_step;
            const usize row = static_cast<usize>(tile_y * layout.tile_size + y) * width;
            for (u32 x = 0; x < layout.tile_size; ++x) {
                const f32 px = (static_cast<f32>(x) + 0.5f) * texel_step;
                const f32 value = std::clamp(
                    cloud_noise_detail::shape_fbm(Vec3{px, py, pz}), 0.0f, 1.0f);
                const u8 byte = static_cast<u8>(std::lround(value * 255.0f));
                const usize index = (row + tile_x * layout.tile_size + x) * 4u;
                data.pixels[index + 0] = byte;
                data.pixels[index + 1] = byte;
                data.pixels[index + 2] = byte;
                data.pixels[index + 3] = 255;
            }
        }
    }
    return data;
}

f32 sample_cloud_noise(const CloudNoiseData& volume, const Vec3& lattice_position) {
    if (!volume.valid()) {
        return 0.0f;
    }

    const CloudNoiseLayout& layout = volume.layout;
    const f32 inv_domain = 1.0f / layout.domain;
    const f32 px = cloud_noise_detail::fract(lattice_position.x * inv_domain);
    const f32 py = cloud_noise_detail::fract(lattice_position.y * inv_domain);
    const f32 pz = cloud_noise_detail::fract(lattice_position.z * inv_domain);

    // VolumetricCloud.usf / Common.ush:357-403. The half-frame offset makes the voxel value live
    // at the slice centre.
    const f32 frames = static_cast<f32>(layout.frame_count);
    const f32 z = pz - 0.5f / frames;
    const f32 z_scaled = z * frames;
    const f32 z_frame = std::floor(z_scaled);
    const f32 z_phase = z_scaled - z_frame;

    const f32 tiles_x = static_cast<f32>(layout.tiles_x);
    const f32 tiles_y = static_cast<f32>(layout.tiles_y);
    const f32 uv_x = cloud_noise_detail::fract(px) / tiles_x;
    const f32 uv_y = cloud_noise_detail::fract(py) / tiles_y;

    const f32 current_y = std::floor(z_frame / tiles_x);
    const f32 current_x = z_frame - tiles_x * current_y;
    const f32 next_frame = z_frame + 1.0f;
    const f32 next_y = std::floor(next_frame / tiles_x);
    const f32 next_x = next_frame - tiles_x * next_y;

    const f32 sample_a =
        bilinear(volume, uv_x + current_x / tiles_x, uv_y + current_y / tiles_y);
    const f32 sample_b = bilinear(volume, uv_x + next_x / tiles_x, uv_y + next_y / tiles_y);
    return sample_a + (sample_b - sample_a) * z_phase;
}

f32 cloud_textured_density_at(const Vec3& position_m, const CloudLayerParams& layer,
                              const CloudNoiseData& volume, f32 time_s) {
    if (!volume.valid()) {
        return cloud_density_at(position_m, layer, time_s);
    }

    const f32 altitude = cloud_normalized_altitude(position_m, layer);
    if (altitude <= 0.0f || altitude >= 1.0f) {
        return 0.0f;
    }
    const f32 coverage = saturate(layer.coverage);
    if (coverage <= 0.0f || layer.density <= 0.0f) {
        return 0.0f;
    }

    Vec3 shape_position = position_m * layer.shape_scale;
    shape_position.x += layer.wind.x * time_s * layer.shape_scale;
    shape_position.z += layer.wind.y * time_s * layer.shape_scale;
    const f32 shape = sample_cloud_noise(volume, shape_position);
    const f32 base = saturate((shape - (1.0f - coverage)) / std::max(coverage, 0.05f));
    const f32 profile =
        smoothstep01(0.0f, 0.10f, altitude) * (1.0f - smoothstep01(0.62f, 1.0f, altitude));
    const f32 detail = sample_cloud_noise(
                           volume, position_m * layer.detail_scale + Vec3{17.0f, 5.0f, 11.0f}) *
                       layer.erosion * (1.0f - altitude);
    return layer.density * profile * saturate(base - detail);
}

CloudNoiseParams cloud_noise_params(const CloudNoiseLayout& layout) {
    CloudNoiseParams params;
    params.enabled = layout.valid();
    params.tiles_x = static_cast<f32>(layout.tiles_x);
    params.tiles_y = static_cast<f32>(layout.tiles_y);
    params.frame_count = static_cast<f32>(layout.frame_count);
    params.domain = layout.domain;
    return params;
}

CloudNoiseVolume::CloudNoiseVolume() = default;
CloudNoiseVolume::~CloudNoiseVolume() = default;

bool CloudNoiseVolume::create_fallback(rhi::Device& device, std::string* error) {
    rhi::TextureDesc desc;
    desc.width = 1;
    desc.height = 1;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = "cloud_noise_fallback";
    texture_ = device.create_texture(desc);
    if (!texture_) {
        set_error(error, "failed to create the cloud noise fallback texture");
        return false;
    }
    const u8 white[4] = {255, 255, 255, 255};
    if (!device.upload_texture(*texture_, white, sizeof(white))) {
        texture_.reset();
        set_error(error, "failed to upload the cloud noise fallback texel");
        return false;
    }
    baked_ = false;
    data_ = CloudNoiseData{};
    return true;
}

bool CloudNoiseVolume::create(rhi::Device& device, bool bake, const CloudNoiseLayout& layout,
                              std::string* error) {
    destroy();

    // Repeat filtering is required by PseudoVolumeTexture: the last frame's next tile wraps to
    // the first one, and the first frame's previous tile wraps to the last one.
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = true;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        set_error(error, "failed to create the cloud noise sampler");
        return false;
    }

    if (!bake) {
        return create_fallback(device, error);
    }

    data_ = bake_cloud_noise(layout);
    if (!data_.valid()) {
        set_error(error, "invalid cloud noise layout (frame_count must equal tiles_x * tiles_y)");
        return create_fallback(device, error);
    }

    rhi::TextureDesc desc;
    desc.width = layout.width();
    desc.height = layout.height();
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    desc.name = "cloud_noise_volume";
    texture_ = device.create_texture(desc);
    if (!texture_ ||
        !device.upload_texture(*texture_, data_.pixels.data(), data_.pixels.size())) {
        texture_.reset();
        set_error(error, "failed to upload the cloud noise flipbook");
        return create_fallback(device, error);
    }
    baked_ = true;
    return true;
}

void CloudNoiseVolume::destroy() {
    sampler_.reset();
    texture_.reset();
    data_ = CloudNoiseData{};
    baked_ = false;
}

CloudNoiseParams CloudNoiseVolume::params() const {
    return baked_ ? cloud_noise_params(data_.layout) : CloudNoiseParams{};
}

} // namespace whale::renderer

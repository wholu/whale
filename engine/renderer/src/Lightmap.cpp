#include "whale/renderer/Lightmap.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::renderer {
namespace {

constexpr f32 kEpsilon = 1.0e-6f;

[[nodiscard]] f32 clamp01(f32 value) {
    return std::min(std::max(value, 0.0f), 1.0f);
}

[[nodiscard]] f32 safe_scale(f32 value) {
    return std::max(std::abs(value), kEpsilon);
}

struct MinMax4 {
    Vec4 min{std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
             std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max()};
    Vec4 max{std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest(),
             std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest()};
    bool any = false;

    void add(const Vec4& value) {
        min.x = std::min(min.x, value.x);
        min.y = std::min(min.y, value.y);
        min.z = std::min(min.z, value.z);
        min.w = std::min(min.w, value.w);
        max.x = std::max(max.x, value.x);
        max.y = std::max(max.y, value.y);
        max.z = std::max(max.z, value.z);
        max.w = std::max(max.w, value.w);
        any = true;
    }

    [[nodiscard]] LightmapRange range() const {
        if (!any) {
            return {};
        }
        LightmapRange result;
        result.add = min;
        result.scale = Vec4(std::max(max.x - min.x, kEpsilon),
                            std::max(max.y - min.y, kEpsilon),
                            std::max(max.z - min.z, kEpsilon),
                            std::max(max.w - min.w, kEpsilon));
        return result;
    }
};

[[nodiscard]] f32 encode_component(f32 value, f32 add, f32 scale) {
    return clamp01((value - add) / safe_scale(scale));
}

} // namespace

Vec4 LightmapAllocation::uv_transform(u32 atlas_width, u32 atlas_height) const {
    if (!valid || atlas_width == 0 || atlas_height == 0) {
        return {0.0f, 0.0f, 1.0f, 1.0f};
    }
    return {static_cast<f32>(x) / static_cast<f32>(atlas_width),
            static_cast<f32>(y) / static_cast<f32>(atlas_height),
            static_cast<f32>(width) / static_cast<f32>(atlas_width),
            static_cast<f32>(height) / static_cast<f32>(atlas_height)};
}

LightmapAtlasLayout pack_lightmap_charts(u32 atlas_width, u32 atlas_height, u32 padding,
                                         std::span<const LightmapChartSize> charts) {
    LightmapAtlasLayout layout;
    layout.width = atlas_width;
    layout.height = atlas_height;
    layout.padding = padding;
    layout.allocations.resize(charts.size());
    if (atlas_width == 0 || atlas_height == 0) {
        return layout;
    }

    // Reserve the outer border. Charts advance left-to-right; a new shelf starts below the
    // tallest chart of the previous shelf. This is the same padded-shelf contract the reference
    // asset pipeline needs for bilinear filtering and mip safety.
    u32 cursor_x = padding;
    u32 cursor_y = padding;
    u32 shelf_height = 0;
    bool ok = true;
    for (usize index = 0; index < charts.size(); ++index) {
        const LightmapChartSize chart = charts[index];
        if (chart.width == 0 || chart.height == 0 ||
            chart.width > atlas_width || chart.height > atlas_height) {
            ok = false;
            continue;
        }
        if (cursor_x + chart.width + padding > atlas_width) {
            cursor_x = padding;
            cursor_y += shelf_height + padding;
            shelf_height = 0;
        }
        if (cursor_y + chart.height + padding > atlas_height) {
            ok = false;
            continue;
        }
        LightmapAllocation& allocation = layout.allocations[index];
        allocation.x = cursor_x;
        allocation.y = cursor_y;
        allocation.width = chart.width;
        allocation.height = chart.height;
        allocation.valid = true;
        layout.used_texels += chart.width * chart.height;
        cursor_x += chart.width + padding;
        shelf_height = std::max(shelf_height, chart.height);
    }
    layout.valid = ok;
    return layout;
}

bool stationary_lights_overlap(const StationaryLightBounds& a, const StationaryLightBounds& b) {
    if (!a.enabled || !b.enabled) {
        return false;
    }
    const bool a_unbounded = !(a.radius > 0.0f) || !std::isfinite(a.radius);
    const bool b_unbounded = !(b.radius > 0.0f) || !std::isfinite(b.radius);
    if (a_unbounded || b_unbounded) {
        return true;
    }
    return distance(a.center, b.center) < a.radius + b.radius;
}

StationaryChannelAssignment
assign_stationary_light_channels(std::span<const StationaryLightBounds> lights) {
    StationaryChannelAssignment result;
    result.channels.assign(lights.size(), StationaryChannelAssignment::kUnassigned);
    for (usize index = 0; index < lights.size(); ++index) {
        if (lights[index].enabled) {
            ++result.unassigned_count; // Decremented when a channel is found.
        }
    }

    for (usize index = 0; index < lights.size(); ++index) {
        const StationaryLightBounds& light = lights[index];
        if (!light.enabled) {
            continue;
        }
        u32 forbidden = 0;
        for (usize other = 0; other < index; ++other) {
            const u32 channel = result.channels[other];
            if (channel != StationaryChannelAssignment::kUnassigned &&
                stationary_lights_overlap(light, lights[other])) {
                forbidden |= 1u << channel;
            }
        }
        u32 channel = 0;
        while (channel < kLightmapStationaryChannelCount &&
               (forbidden & (1u << channel)) != 0u) {
            ++channel;
        }
        if (channel < kLightmapStationaryChannelCount) {
            result.channels[index] = channel;
            ++result.assigned_count;
            --result.unassigned_count;
        }
    }

    for (usize a = 0; a < lights.size(); ++a) {
        for (usize b = a + 1; b < lights.size(); ++b) {
            if (stationary_lights_overlap(lights[a], lights[b])) {
                ++result.overlap_pairs;
            }
        }
    }
    return result;
}

Vec4 stationary_shadow_mask(u32 channel) {
    if (channel >= kLightmapStationaryChannelCount) {
        return Vec4{};
    }
    Vec4 mask{};
    (&mask.x)[channel] = 1.0f;
    return mask;
}

f32 stationary_static_shadowing(const Vec4& masks, u32 channel) {
    if (channel >= kLightmapStationaryChannelCount) {
        return 1.0f;
    }
    return dot(masks, stationary_shadow_mask(channel));
}

f32 lightmap_luminance(const Vec3& color) {
    // Rec. 709 luminance, the linear working-space reference factors.
    return 0.2126f * color.x + 0.7152f * color.y + 0.0722f * color.z;
}

f32 lightmap_clamp01(f32 value) {
    return clamp01(value);
}

Vec4 lightmap_sh_from_direction(const Vec3& incoming_direction, f32 ambient, f32 gain) {
    const Vec3 direction = normalize(incoming_direction);
    return {direction.y * gain, direction.z * gain, direction.x * gain, ambient};
}

f32 lightmap_directionality(const Vec4& sh, const Vec3& normal) {
    const Vec4 packed_normal{normal.y, normal.z, normal.x, 1.0f};
    return std::max(0.0f, dot(sh, packed_normal));
}

std::array<LightmapRange, 2>
fit_lightmap_hq_ranges(std::span<const LightmapHqTexel> texels) {
    MinMax4 color;
    MinMax4 sh;
    for (const LightmapHqTexel& texel : texels) {
        color.add(Vec4(texel.uvw, texel.log_luminance));
        sh.add(texel.sh);
    }
    return {color.range(), sh.range()};
}

std::array<LightmapRange, 2>
fit_lightmap_lq_ranges(std::span<const LightmapLqTexel> texels) {
    MinMax4 color;
    MinMax4 sh;
    for (const LightmapLqTexel& texel : texels) {
        color.add(Vec4(texel.log_rgb, 0.0f));
        sh.add(texel.sh);
    }
    return {color.range(), sh.range()};
}

LightmapEncodedTexel encode_lightmap_hq(const LightmapHqTexel& texel,
                                        const std::array<LightmapRange, 2>& ranges) {
    const LightmapRange& color = ranges[0];
    const LightmapRange& sh = ranges[1];
    LightmapEncodedTexel encoded;
    encoded.coefficient0 = Vec4(
        std::sqrt(encode_component(texel.uvw.x, color.add.x, color.scale.x)),
        std::sqrt(encode_component(texel.uvw.y, color.add.y, color.scale.y)),
        std::sqrt(encode_component(texel.uvw.z, color.add.z, color.scale.z)),
        encode_component(texel.log_luminance, color.add.w, color.scale.w));
    encoded.coefficient1 = Vec4(encode_component(texel.sh.x, sh.add.x, sh.scale.x),
                                encode_component(texel.sh.y, sh.add.y, sh.scale.y),
                                encode_component(texel.sh.z, sh.add.z, sh.scale.z),
                                encode_component(texel.sh.w, sh.add.w, sh.scale.w));
    return encoded;
}

LightmapEncodedTexel encode_lightmap_lq(const LightmapLqTexel& texel,
                                        const std::array<LightmapRange, 2>& ranges) {
    const LightmapRange& color = ranges[0];
    const LightmapRange& sh = ranges[1];
    LightmapEncodedTexel encoded;
    encoded.coefficient0 = Vec4(encode_component(texel.log_rgb.x, color.add.x, color.scale.x),
                                encode_component(texel.log_rgb.y, color.add.y, color.scale.y),
                                encode_component(texel.log_rgb.z, color.add.z, color.scale.z),
                                0.0f);
    encoded.coefficient1 = Vec4(encode_component(texel.sh.x, sh.add.x, sh.scale.x),
                                encode_component(texel.sh.y, sh.add.y, sh.scale.y),
                                encode_component(texel.sh.z, sh.add.z, sh.scale.z),
                                encode_component(texel.sh.w, sh.add.w, sh.scale.w));
    return encoded;
}

Vec3 decode_lightmap_hq(const LightmapEncodedTexel& texel, const LightmapSceneData& data,
                        const Vec3& normal) {
    const Vec4& color_scale = data.lightmap_scale[0];
    const Vec4& color_add = data.lightmap_add[0];
    const Vec4& sh_scale = data.lightmap_scale[1];
    const Vec4& sh_add = data.lightmap_add[1];

    const Vec3 uvw{texel.coefficient0.x * texel.coefficient0.x * color_scale.x + color_add.x,
                   texel.coefficient0.y * texel.coefficient0.y * color_scale.y + color_add.y,
                   texel.coefficient0.z * texel.coefficient0.z * color_scale.z + color_add.z};
    const f32 log_luminance = texel.coefficient0.w * color_scale.w + color_add.w;
    const Vec4 sh{texel.coefficient1.x * sh_scale.x + sh_add.x,
                  texel.coefficient1.y * sh_scale.y + sh_add.y,
                  texel.coefficient1.z * sh_scale.z + sh_add.z,
                  texel.coefficient1.w * sh_scale.w + sh_add.w};
    const f32 directionality = lightmap_directionality(sh, normal);
    const f32 luminance = std::max(0.0f, std::exp2(log_luminance) - kLightmapHqBlackPoint);
    return uvw * (luminance * directionality);
}

Vec3 decode_lightmap_lq(const LightmapEncodedTexel& texel, const LightmapSceneData& data,
                        const Vec3& normal) {
    const Vec4& color_scale = data.lightmap_scale[0];
    const Vec4& color_add = data.lightmap_add[0];
    const Vec4& sh_scale = data.lightmap_scale[1];
    const Vec4& sh_add = data.lightmap_add[1];

    const Vec3 log_rgb{texel.coefficient0.x * color_scale.x + color_add.x,
                       texel.coefficient0.y * color_scale.y + color_add.y,
                       texel.coefficient0.z * color_scale.z + color_add.z};
    const f32 log_luminance = lightmap_luminance(log_rgb);
    const f32 luminance =
        std::max(0.0f, std::exp2(log_luminance * 16.0f - 8.0f) - kLightmapLqBlackPoint);
    const Vec4 sh{texel.coefficient1.x * sh_scale.x + sh_add.x,
                  texel.coefficient1.y * sh_scale.y + sh_add.y,
                  texel.coefficient1.z * sh_scale.z + sh_add.z,
                  texel.coefficient1.w * sh_scale.w + sh_add.w};
    const f32 directionality = lightmap_directionality(sh, normal);
    return log_rgb * (luminance * directionality / std::max(log_luminance, 1.0e-5f));
}

LightmapHqTexel make_lightmap_hq_texel(const Vec3& irradiance,
                                       const Vec3& incoming_direction) {
    LightmapHqTexel texel;
    const f32 luminance = std::max(0.0f, lightmap_luminance(irradiance));
    texel.uvw = luminance > kEpsilon ? irradiance / luminance : Vec3{};
    texel.log_luminance = std::log2(luminance + kLightmapHqBlackPoint);
    texel.sh = lightmap_sh_from_direction(incoming_direction);
    return texel;
}

LightmapLqTexel make_lightmap_lq_texel(const Vec3& irradiance,
                                       const Vec3& incoming_direction) {
    LightmapLqTexel texel;
    const f32 luminance = std::max(0.0f, lightmap_luminance(irradiance));
    const f32 log_luminance = (std::log2(luminance + kLightmapLqBlackPoint) + 8.0f) / 16.0f;
    texel.log_rgb =
        luminance > kEpsilon ? irradiance / luminance * log_luminance : Vec3{};
    texel.sh = lightmap_sh_from_direction(incoming_direction);
    return texel;
}

} // namespace whale::renderer

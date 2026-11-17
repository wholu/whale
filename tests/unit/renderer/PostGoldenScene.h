#pragma once

// Deterministic CPU scene and post pipeline used by the R9 golden toggle matrix.
//
// It mirrors the GPU order (motion blur -> DoF -> grading -> tonemap with
// sharpen/vignette/grain) and calls the same PostReference functions the passes use, so the
// golden PNGs are a regression gate for the effect ordering and the reference maths.

#include "whale/golden/Image.h"
#include "whale/math/Math.h"
#include "whale/math/Vec.h"
#include "whale/renderer/ColorGrading.h"
#include "whale/renderer/DepthOfField.h"
#include "whale/renderer/MotionBlur.h"
#include "whale/renderer/PostReference.h"
#include "whale/renderer/PostStack.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string_view>
#include <vector>

namespace whale {
namespace post_golden {

using renderer::PostStackEffect;

// --- CPU post pipeline -----------------------------------------------------------------------
//
// A tiny deterministic image pipeline that mirrors the GPU order (completion order in the
// FrameGraph): motion blur, DoF, grading, then tonemap with sharpen/vignette/grain. The
// per-effect golden images are produced from it, and the property tests call the same
// PostReference functions the passes use.

constexpr u32 kWidth = 48;
constexpr u32 kHeight = 27;

struct Scene {
    std::vector<Vec3> color;
    std::vector<f32> depth;
    std::vector<Vec2> velocity;
};

[[nodiscard]] f32 smoothstep01(f32 x) {
    const f32 t = clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

[[nodiscard]] Scene make_scene() {
    Scene scene;
    scene.color.resize(static_cast<std::size_t>(kWidth) * kHeight);
    scene.depth.resize(scene.color.size());
    scene.velocity.resize(scene.color.size());

    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * kWidth + x;
            const f32 fx = static_cast<f32>(x) / static_cast<f32>(kWidth - 1u);
            const f32 fy = static_cast<f32>(y) / static_cast<f32>(kHeight - 1u);

            Vec3 color{0.04f + 0.90f * fx, 0.10f + 0.45f * fy, 0.62f - 0.46f * fx};
            if (y > kHeight / 3u && y < 2u * kHeight / 3u && x > kWidth / 4u && x < 3u * kWidth / 4u) {
                color = color + Vec3{0.28f, 0.24f, 0.16f};
            }
            scene.color[index] = color;

            const f32 dx = fx - 0.5f;
            const f32 dy = (fy - 0.5f) * static_cast<f32>(kHeight) / static_cast<f32>(kWidth);
            const f32 radius = std::sqrt(dx * dx + dy * dy) * 2.0f;
            scene.depth[index] = 2.0f + 28.0f * smoothstep01(radius);
            scene.velocity[index] = {0.22f * (1.0f - fy), 0.0f};
        }
    }
    return scene;
}

[[nodiscard]] Vec3 bilinear(const std::vector<Vec3>& image, f32 x, f32 y) {
    const f32 clamped_x = clamp(x, 0.0f, static_cast<f32>(kWidth - 1u));
    const f32 clamped_y = clamp(y, 0.0f, static_cast<f32>(kHeight - 1u));
    const u32 x0 = static_cast<u32>(std::floor(clamped_x));
    const u32 y0 = static_cast<u32>(std::floor(clamped_y));
    const u32 x1 = std::min(x0 + 1u, kWidth - 1u);
    const u32 y1 = std::min(y0 + 1u, kHeight - 1u);
    const f32 fx = clamped_x - static_cast<f32>(x0);
    const f32 fy = clamped_y - static_cast<f32>(y0);
    const auto at = [&](u32 px, u32 py) {
        return image[static_cast<std::size_t>(py) * kWidth + px];
    };
    const Vec3 top = at(x0, y0) + (at(x1, y0) - at(x0, y0)) * fx;
    const Vec3 bottom = at(x0, y1) + (at(x1, y1) - at(x0, y1)) * fx;
    return top + (bottom - top) * fy;
}

void apply_motion_blur(Scene& scene, const renderer::MotionBlurSettings& settings) {
    const std::vector<Vec3> source = scene.color;
    const renderer::MotionBlurParams params{settings.shutter, settings.max_pixels, settings.taps,
                                            renderer::MotionBlurPass::kTileSize};
    const std::span<const f32> taps = renderer::motion_blur_tap_offsets(params.taps);
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * kWidth + x;
            const Vec2 pixels = renderer::clamp_motion_vector(params, scene.velocity[index], kWidth,
                                                              kHeight);
            if (length(pixels) < 0.5f) {
                continue;
            }
            Vec3 accum{};
            for (const f32 tap : taps) {
                accum = accum + bilinear(source, static_cast<f32>(x) + pixels.x * tap,
                                         static_cast<f32>(y) + pixels.y * tap);
            }
            scene.color[index] = accum / static_cast<f32>(taps.size());
        }
    }
}

void apply_depth_of_field(Scene& scene, const renderer::DepthOfFieldSettings& settings) {
    renderer::DepthOfFieldParams params;
    params.focal_distance = settings.focal_distance;
    params.focal_region = settings.focal_region;
    params.near_transition = settings.near_transition;
    params.far_transition = settings.far_transition;
    params.focal_length_mm = settings.focal_length_mm;
    params.aperture = settings.aperture;
    params.max_coc_pixels = settings.max_coc_pixels;

    std::vector<f32> coc(scene.depth.size());
    for (std::size_t index = 0; index < scene.depth.size(); ++index) {
        coc[index] = renderer::dof_coc_pixels(params, scene.depth[index]);
    }
    const std::vector<Vec3> sharp = scene.color;
    const std::span<const Vec2> disk = renderer::dof_gather_disk();
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * kWidth + x;
            const f32 center_radius = std::fabs(coc[index]);
            if (center_radius < 0.5f) {
                continue;
            }
            Vec3 accum = sharp[index];
            f32 total = 1.0f;
            for (const Vec2 offset : disk) {
                const f32 tap_radius = length(offset) * center_radius;
                const f32 sx = static_cast<f32>(x) + offset.x * center_radius;
                const f32 sy = static_cast<f32>(y) + offset.y * center_radius;
                const u32 px = static_cast<u32>(clamp(sx, 0.0f, static_cast<f32>(kWidth - 1u)));
                const u32 py = static_cast<u32>(clamp(sy, 0.0f, static_cast<f32>(kHeight - 1u)));
                const f32 sample_radius = std::fabs(coc[static_cast<std::size_t>(py) * kWidth + px]);
                const f32 limit = std::min(sample_radius, center_radius);
                const f32 edge0 = tap_radius - 0.5f;
                const f32 edge1 = tap_radius + 0.5f;
                const f32 t = clamp((limit - edge0) / (edge1 - edge0), 0.0f, 1.0f);
                const f32 weight = t * t * (3.0f - 2.0f * t);
                accum = accum + bilinear(sharp, sx, sy) * weight;
                total += weight;
            }
            const Vec3 blurred = accum / total;
            const f32 mix_amount = smoothstep01((center_radius - 0.5f) / 1.0f);
            scene.color[index] = sharp[index] + (blurred - sharp[index]) * mix_amount;
        }
    }
}

void apply_grading(Scene& scene, const std::vector<u8>& lut) {
    for (Vec3& color : scene.color) {
        color = renderer::sample_grading_lut(lut, renderer::kGradingLutSize, color);
    }
}

void apply_tonemap_post(Scene& scene, const renderer::PostStackSettings& settings, u32 frame) {
    const std::vector<Vec3> source = scene.color;
    renderer::FilmGrainParams grain;
    grain.shadows = settings.grain_shadows;
    grain.midtones = settings.grain_midtones;
    grain.highlights = settings.grain_highlights;
    grain.shadows_max = settings.grain_shadows_max;
    grain.highlights_min = settings.grain_highlights_min;
    grain.highlights_max = settings.grain_highlights_max;
    grain.frame = frame;

    renderer::VignetteParams vignette;
    vignette.intensity = settings.vignette_intensity;
    vignette.softness = settings.vignette_softness;
    vignette.aspect_ratio = static_cast<f32>(kWidth) / static_cast<f32>(kHeight);

    const auto at = [&](i32 x, i32 y) {
        const u32 px = static_cast<u32>(clamp(x, 0, static_cast<i32>(kWidth) - 1));
        const u32 py = static_cast<u32>(clamp(y, 0, static_cast<i32>(kHeight) - 1));
        return source[static_cast<std::size_t>(py) * kWidth + px];
    };

    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * kWidth + x;
            Vec3 color = scene.color[index];
            if (settings.enabled(PostStackEffect::Sharpen)) {
                color = renderer::sharpen_cross(color, at(static_cast<i32>(x) - 1, static_cast<i32>(y)),
                                                at(static_cast<i32>(x) + 1, static_cast<i32>(y)),
                                                at(static_cast<i32>(x), static_cast<i32>(y) - 1),
                                                at(static_cast<i32>(x), static_cast<i32>(y) + 1),
                                                settings.sharpen, 1.0f);
            }
            if (settings.enabled(PostStackEffect::Vignette)) {
                const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(kWidth);
                const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(kHeight);
                color = color * renderer::vignette_mask(vignette, u, v);
            }
            if (settings.enabled(PostStackEffect::FilmGrain)) {
                color = renderer::apply_film_grain(grain, color, x, y);
            }
            scene.color[index] = color;
        }
    }
}

[[nodiscard]] whale::golden::Image to_image(const Scene& scene) {
    whale::golden::Image image;
    image.width = kWidth;
    image.height = kHeight;
    image.rgba.resize(static_cast<std::size_t>(kWidth) * kHeight * 4u);
    for (std::size_t index = 0; index < scene.color.size(); ++index) {
        const Vec3 display =
            renderer::linear_to_srgb(renderer::aces_fitted({max_value(scene.color[index].x, 0.0f),
                                                            max_value(scene.color[index].y, 0.0f),
                                                            max_value(scene.color[index].z, 0.0f)}));
        image.rgba[index * 4u + 0u] = static_cast<u8>(std::lround(clamp(display.x, 0.0f, 1.0f) * 255.0f));
        image.rgba[index * 4u + 1u] = static_cast<u8>(std::lround(clamp(display.y, 0.0f, 1.0f) * 255.0f));
        image.rgba[index * 4u + 2u] = static_cast<u8>(std::lround(clamp(display.z, 0.0f, 1.0f) * 255.0f));
        image.rgba[index * 4u + 3u] = 255;
    }
    return image;
}

[[nodiscard]] whale::golden::Image render_case(renderer::PostEffectMask mask) {
    Scene scene = make_scene();

    renderer::PostStackSettings settings;
    settings.mask = mask;
    // Visible, deterministic art direction for the golden captures.
    settings.grade_exposure = 1.10f;
    settings.grade_contrast = 1.20f;
    settings.grade_saturation = 1.25f;

    if (settings.enabled(PostStackEffect::MotionBlur)) {
        renderer::MotionBlurSettings blur;
        blur.shutter = settings.motion_blur_shutter;
        blur.max_pixels = settings.motion_blur_max_pixels;
        apply_motion_blur(scene, blur);
    }
    if (settings.enabled(PostStackEffect::DepthOfField)) {
        renderer::DepthOfFieldSettings dof;
        dof.focal_distance = settings.dof_focal_distance;
        dof.focal_region = settings.dof_focal_region;
        dof.near_transition = settings.dof_near_transition;
        dof.far_transition = settings.dof_far_transition;
        dof.aperture = settings.dof_aperture;
        dof.max_coc_pixels = settings.dof_max_coc_pixels;
        dof.near_plane = 0.1f;
        dof.far_plane = 200.0f;
        apply_depth_of_field(scene, dof);
    }
    if (settings.enabled(PostStackEffect::Grading)) {
        renderer::ColorGradingParams grading;
        grading.exposure = settings.grade_exposure;
        grading.contrast = settings.grade_contrast;
        grading.saturation = settings.grade_saturation;
        grading.gamma = settings.grade_gamma;
        grading.gain = settings.grade_gain;
        grading.white_balance = {settings.grade_white_balance_r, settings.grade_white_balance_g,
                                 settings.grade_white_balance_b};
        std::vector<u8> lut(static_cast<std::size_t>(renderer::kGradingLutSize) *
                            renderer::kGradingLutSize * renderer::kGradingLutSize * 4u);
        renderer::bake_grading_lut(grading, renderer::kGradingLutSize, lut);
        apply_grading(scene, lut);
    }
    apply_tonemap_post(scene, settings, 0u);
    return to_image(scene);
}

} // namespace post_golden
} // namespace whale

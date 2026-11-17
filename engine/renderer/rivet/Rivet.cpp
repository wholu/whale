#include "rivet/Rivet.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer::rivet {
namespace {

// Projection-space guard (clip w). The resolve shader uses the same 1e-6.
constexpr f32 kDepthEpsilon = 1.0e-6f;
// Linearisation floors, copied from rivet_resolve.frag / rivet_upscale.frag:
//   near = max(near, 1e-4), far = max(far, near + 1e-4), denominator = max(denominator, 1e-5).
constexpr f32 kLinearizePlaneEpsilon = 1.0e-4f;
constexpr f32 kLinearizeDenominatorEpsilon = 1.0e-5f;
// Lower bound on the disocclusion threshold, matching max(depth_epsilon, 1e-5) in the shader.
constexpr f32 kDisocclusionEpsilon = 1.0e-5f;
// Lens/tangent guard used by depth_tolerance (the shader guards tan_half_fov_y with 1e-5).
constexpr f32 kLensEpsilon = 1.0e-5f;

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

[[nodiscard]] Vec3 lerp_color(const Vec3& a, const Vec3& b, f32 t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

[[nodiscard]] bool finite_color(const Vec3& color) {
    return std::isfinite(color.x) && std::isfinite(color.y) && std::isfinite(color.z);
}

} // namespace

// ---------------------------------------------------------------- jitter

f32 halton(u32 index, u32 base) {
    if (base < 2u) {
        return 0.0f;
    }
    f32 result = 0.0f;
    f32 fraction = 1.0f;
    u32 value = index;
    while (value > 0u) {
        fraction /= static_cast<f32>(base);
        result += fraction * static_cast<f32>(value % base);
        value /= base;
    }
    return result;
}

Vec2 jitter_offset(u32 frame_index, u32 sample_count) {
    const u32 count = std::clamp(sample_count, 1u, kMaxJitterSamples);
    // Halton(2,3), index 1..count. The +1 skips the origin, which provides no new coverage.
    const u32 index = frame_index % count + 1u;
    return {halton(index, 2u) - 0.5f, halton(index, 3u) - 0.5f};
}

// ---------------------------------------------------------------- reprojection

f32 linearize_depth(f32 device_depth, f32 near_plane, f32 far_plane) {
    const f32 near_value = std::max(near_plane, kLinearizePlaneEpsilon);
    const f32 far_value = std::max(far_plane, near_value + kLinearizePlaneEpsilon);
    const f32 depth = std::clamp(device_depth, 0.0f, 1.0f);
    // Reverse of the [0, 1] right-handed projection used by Camera::projection():
    // device_depth = (far / (near - far) * -z + far * near / (near - far)) / -z.
    const f32 denominator = far_value - (far_value - near_value) * depth;
    return (near_value * far_value) /
           std::max(denominator, kLinearizeDenominatorEpsilon);
}

Reprojection project_previous_uv(const Mat4& previous_view_projection,
                                 const Mat4& inverse_current_view_projection, const Vec2& uv,
                                 f32 device_depth) {
    Reprojection result;
    const Vec4 clip{uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, device_depth, 1.0f};
    const Vec4 world = inverse_current_view_projection * clip;
    if (std::fabs(world.w) < kDepthEpsilon) {
        return result;
    }
    const Vec4 previous_clip = previous_view_projection * world;
    if (previous_clip.w <= kDepthEpsilon) {
        return result;
    }
    const f32 ndc_x = previous_clip.x / previous_clip.w;
    const f32 ndc_y = previous_clip.y / previous_clip.w;
    result.uv = {ndc_x * 0.5f + 0.5f, 0.5f - ndc_y * 0.5f};
    result.on_screen = result.uv.x >= 0.0f && result.uv.x <= 1.0f && result.uv.y >= 0.0f &&
                       result.uv.y <= 1.0f;
    return result;
}

f32 depth_tolerance(f32 linear_depth, f32 tan_half_fov_y, u32 viewport_height,
                    f32 pixel_radius) {
    const f32 height = static_cast<f32>(std::max(1u, viewport_height));
    const f32 pixel_world = 2.0f * std::max(tan_half_fov_y, kLensEpsilon) *
                            std::max(linear_depth, 0.0f) / height;
    // Spec: pixel_depth_error (3) * radius_to_diameter (2) * one-pixel world size.
    return pixel_world * std::max(pixel_radius, 0.0f) * 2.0f;
}

bool is_disoccluded(f32 current_linear_depth, f32 previous_linear_depth, f32 epsilon) {
    if (current_linear_depth <= 0.0f || previous_linear_depth <= 0.0f) {
        return false;
    }
    return std::fabs(current_linear_depth - previous_linear_depth) >
           std::max(epsilon, kDisocclusionEpsilon);
}

// ---------------------------------------------------------------- colour analysis

f32 luminance(const Vec3& color) {
    return 0.2126f * color.x + 0.7152f * color.y + 0.0722f * color.z;
}

ClampBox neighbourhood_box(std::span<const Vec3> samples, f32 gamma) {
    ClampBox box;
    if (samples.empty()) {
        return box;
    }
    Vec3 sum{};
    for (const Vec3& sample : samples) {
        sum += sample;
    }
    const f32 count = static_cast<f32>(samples.size());
    const Vec3 mean = sum / count;
    Vec3 variance{};
    for (const Vec3& sample : samples) {
        const Vec3 delta = sample - mean;
        variance += delta * delta;
    }
    variance /= count;
    const Vec3 deviation{std::sqrt(std::max(variance.x, 0.0f)), std::sqrt(std::max(variance.y, 0.0f)),
                         std::sqrt(std::max(variance.z, 0.0f))};
    const f32 width = std::clamp(gamma, 0.0f, 4.0f);
    box.minimum = mean - deviation * width;
    box.maximum = mean + deviation * width;
    return box;
}

bool box_contains(const ClampBox& box, const Vec3& color) {
    return color.x >= box.minimum.x && color.x <= box.maximum.x && color.y >= box.minimum.y &&
           color.y <= box.maximum.y && color.z >= box.minimum.z && color.z <= box.maximum.z;
}

Vec3 clip_to_box(const ClampBox& box, const Vec3& history) {
    // Defensive ordering: a degenerate or non-finite box must never trip the debug STL's
    // invalid-bounds assertion, and a NaN box should fall back to the history unchanged.
    const auto safe_clamp = [](f32 value, f32 low, f32 high) {
        if (!std::isfinite(value) || !std::isfinite(low) || !std::isfinite(high)) {
            return value;
        }
        return std::clamp(value, std::min(low, high), std::max(low, high));
    };
    return {safe_clamp(history.x, box.minimum.x, box.maximum.x),
            safe_clamp(history.y, box.minimum.y, box.maximum.y),
            safe_clamp(history.z, box.minimum.z, box.maximum.z)};
}

bool is_luma_rejected(const Vec3& current, const Vec3& history, f32 threshold) {
    const f32 current_luma = std::fabs(luminance(current));
    const f32 history_luma = std::fabs(luminance(history));
    const f32 denominator = std::max(std::max(current_luma, history_luma), 1.0e-3f);
    return std::fabs(current_luma - history_luma) / denominator > threshold;
}

Vec3 rectify_history(const Vec3& history, const Vec3& blurred, f32 strength) {
    const f32 amount = std::clamp(strength, 0.0f, 0.5f);
    const Vec3 rectified = history + (history - blurred) * amount;
    return {std::max(rectified.x, 0.0f), std::max(rectified.y, 0.0f),
            std::max(rectified.z, 0.0f)};
}

// ---------------------------------------------------------------- temporal quality (v2)

Vec3 encode_ycocg(const Vec3& rgb) {
    return {(rgb.x + 2.0f * rgb.y + rgb.z) * 0.25f, (rgb.x - rgb.z) * 0.5f,
            (-rgb.x + 2.0f * rgb.y - rgb.z) * 0.25f};
}

Vec3 decode_ycocg(const Vec3& ycocg) {
    return {ycocg.x + ycocg.y - ycocg.z, ycocg.x + ycocg.z, ycocg.x - ycocg.y - ycocg.z};
}

NeighbourhoodStats neighbourhood_stats(std::span<const Vec3> samples) {
    NeighbourhoodStats stats;
    if (samples.empty()) {
        return stats;
    }
    Vec3 sum{};
    stats.minimum = samples.front();
    stats.maximum = samples.front();
    for (const Vec3& sample : samples) {
        sum += sample;
        stats.minimum = {std::min(stats.minimum.x, sample.x), std::min(stats.minimum.y, sample.y),
                         std::min(stats.minimum.z, sample.z)};
        stats.maximum = {std::max(stats.maximum.x, sample.x), std::max(stats.maximum.y, sample.y),
                         std::max(stats.maximum.z, sample.z)};
    }
    stats.mean = sum / static_cast<f32>(samples.size());
    Vec3 variance{};
    for (const Vec3& sample : samples) {
        const Vec3 delta = sample - stats.mean;
        variance += delta * delta;
    }
    variance /= static_cast<f32>(samples.size());
    stats.deviation = {std::sqrt(std::max(variance.x, 0.0f)),
                       std::sqrt(std::max(variance.y, 0.0f)),
                       std::sqrt(std::max(variance.z, 0.0f))};
    return stats;
}

Vec3 clamp_history(std::span<const Vec3> samples, const Vec3& history,
                   const ClampSettings& settings) {
    if (!settings.enabled || samples.empty()) {
        return history;
    }
    const bool ycocg = settings.space == ClampSpace::YCoCg;
    const auto to_space = [ycocg](const Vec3& rgb) { return ycocg ? encode_ycocg(rgb) : rgb; };
    const auto from_space = [ycocg](const Vec3& value) {
        return ycocg ? decode_ycocg(value) : value;
    };

    const f32 gamma = std::clamp(settings.gamma, 0.0f, 4.0f);
    // Statistics in the clamp space: transform each tap once. Tap counts are small (9 or 25),
    // and the shader performs the same operation inline over its radius.
    Vec3 sum{};
    Vec3 sum_squared{};
    Vec3 minimum = to_space(samples.front());
    Vec3 maximum = minimum;
    for (const Vec3& sample : samples) {
        const Vec3 value = to_space(sample);
        sum += value;
        sum_squared += value * value;
        minimum = {std::min(minimum.x, value.x), std::min(minimum.y, value.y),
                   std::min(minimum.z, value.z)};
        maximum = {std::max(maximum.x, value.x), std::max(maximum.y, value.y),
                   std::max(maximum.z, value.z)};
    }
    const f32 count = static_cast<f32>(samples.size());
    const Vec3 mean = sum / count;
    const Vec3 variance = sum_squared / count - mean * mean;
    const Vec3 deviation{std::sqrt(std::max(variance.x, 0.0f)),
                         std::sqrt(std::max(variance.y, 0.0f)),
                         std::sqrt(std::max(variance.z, 0.0f))};
    const Vec3 box_min{std::max(minimum.x, mean.x - deviation.x * gamma),
                       std::max(minimum.y, mean.y - deviation.y * gamma),
                       std::max(minimum.z, mean.z - deviation.z * gamma)};
    const Vec3 box_max{std::min(maximum.x, mean.x + deviation.x * gamma),
                       std::min(maximum.y, mean.y + deviation.y * gamma),
                       std::min(maximum.z, mean.z + deviation.z * gamma)};
    const Vec3 value = to_space(history);
    const auto safe_clamp = [](f32 channel, f32 low, f32 high) {
        if (!std::isfinite(channel) || !std::isfinite(low) || !std::isfinite(high)) {
            return channel;
        }
        return std::clamp(channel, std::min(low, high), std::max(low, high));
    };
    const Vec3 clamped{safe_clamp(value.x, box_min.x, box_max.x),
                       safe_clamp(value.y, box_min.y, box_max.y),
                       safe_clamp(value.z, box_min.z, box_max.z)};
    return from_space(clamped);
}

VelocityValidation validate_velocity(const Vec2& velocity, f32 max_screen_fraction) {
    VelocityValidation result;
    const bool finite = std::isfinite(velocity.x) && std::isfinite(velocity.y);
    if (!finite) {
        result.velocity = Vec2{};
        result.valid = false;
        result.corrected = true;
        return result;
    }
    const f32 limit = std::max(max_screen_fraction, 0.0f);
    const f32 speed = length(velocity);
    if (speed > limit) {
        result.velocity = speed > 0.0f ? velocity * (limit / speed) : Vec2{};
        result.valid = false;
        result.corrected = true;
        return result;
    }
    result.velocity = velocity;
    return result;
}

HistoryConfidence history_confidence(const DisocclusionInputs& inputs) {
    HistoryConfidence result;
    const bool cop_rejected =
        inputs.cop_rejected || inputs.cop_missing || inputs.cop_velocity_rejected;
    const bool invalid = inputs.reset || !inputs.on_screen || inputs.velocity_rejected ||
                         inputs.depth_rejected || inputs.normal_rejected || cop_rejected;
    result.valid = !invalid;
    // A reset or an off-screen reprojection has no meaningful current neighbourhood to average;
    // those pixels use the current sample. Spatial fallback is for an on-screen surface change.
    // `inputs.on_screen` is the reprojection validity, not the post-velocity-rejection flag:
    // a rejected velocity still lands on screen, which is exactly what the shader's
    // `on_screen_reproj` preserves.
    result.use_spatial_fallback =
        !inputs.reset && inputs.on_screen &&
        (inputs.velocity_rejected || inputs.depth_rejected || inputs.normal_rejected ||
         cop_rejected);
    if (invalid) {
        result.value = 0.0f;
    } else if (inputs.luma_rejected) {
        result.value = 0.5f;
    } else {
        result.value = 1.0f;
    }
    return result;
}

Vec3 spatial_fallback_3x3(std::span<const Vec3, 9> taps, f32 luma_threshold) {
    static constexpr f32 kWeights[9] = {1.0f, 2.0f, 1.0f, 2.0f, 4.0f,
                                        2.0f, 1.0f, 2.0f, 1.0f};
    const f32 threshold = std::clamp(luma_threshold, 0.0f, 4.0f);
    const f32 centre_luma = std::fabs(luminance(taps[4]));
    Vec3 sum{};
    f32 total = 0.0f;
    for (usize index = 0; index < taps.size(); ++index) {
        if (index != 4) {
            const f32 sample_luma = std::fabs(luminance(taps[index]));
            const f32 denominator = std::max(std::max(centre_luma, sample_luma), 1.0e-3f);
            if (std::fabs(centre_luma - sample_luma) / denominator > threshold) {
                continue;
            }
        }
        sum += taps[index] * kWeights[index];
        total += kWeights[index];
    }
    return total > 0.0f ? sum / total : taps[4];
}

// ---------------------------------------------------------------- closest-occluder packing (v3)

namespace {

// Soft normal agreement for the packed candidate. Eligibility still uses the hard threshold;
// the weight is the confidence reported to the resolve/debug view.
[[nodiscard]] f32 normal_consistency_weight(f32 dot_value, f32 threshold) {
    if (dot_value >= threshold) {
        return 1.0f;
    }
    if (dot_value <= 0.5f) {
        return 0.0f;
    }
    return std::clamp((dot_value - 0.5f) / std::max(threshold - 0.5f, 1.0e-4f), 0.0f, 1.0f);
}

// Nearest depth wins; equal depths prefer the centre tap, then the lower row-major index.
[[nodiscard]] bool closer_candidate(const PackedOccluder& candidate, const PackedOccluder& best) {
    if (!best.valid) {
        return true;
    }
    if (candidate.depth < best.depth) {
        return true;
    }
    if (candidate.depth > best.depth) {
        return false;
    }
    if (candidate.center != best.center) {
        return candidate.center;
    }
    return candidate.index < best.index;
}

} // namespace

PackedOccluder pack_closest_occluder(std::span<const OccluderSample> samples,
                                     const Vec3& current_normal, const Vec2& current_velocity,
                                     const Vec2& resolution, const OccluderSettings& settings) {
    PackedOccluder best_overall;
    PackedOccluder best_consistent;
    if (samples.empty()) {
        return best_overall;
    }
    const u32 radius = std::clamp(settings.radius, 1u, 2u);
    const u32 side = radius * 2u + 1u;
    const u32 count = static_cast<u32>(std::min<usize>(samples.size(), side * side));
    const u32 center_index = radius * side + radius;
    const f32 threshold = std::clamp(settings.normal_threshold, -1.0f, 1.0f);
    const f32 tolerance = std::max(settings.velocity_tolerance, 0.0f);
    const f32 current_normal_sq = length_squared(current_normal);
    const bool usable_velocity =
        std::isfinite(current_velocity.x) && std::isfinite(current_velocity.y);
    const bool usable_resolution = resolution.x > 0.0f && resolution.y > 0.0f;
    PackedOccluder center_consistent;

    for (u32 index = 0; index < count; ++index) {
        const OccluderSample& sample = samples[index];
        if (!std::isfinite(sample.linear_depth) || sample.linear_depth <= 0.0f) {
            continue;
        }
        const f32 sample_normal_sq = length_squared(sample.normal);
        const bool has_normal = sample.has_normal && sample_normal_sq > 1.0e-6f &&
                                current_normal_sq > 1.0e-6f;
        bool normal_ok = true;
        f32 weight = 1.0f;
        if (has_normal) {
            const f32 agreement = dot(normalize(current_normal), normalize(sample.normal));
            weight = normal_consistency_weight(agreement, threshold);
            normal_ok = agreement >= threshold;
        }
        f32 error = 0.0f;
        if (usable_velocity && usable_resolution) {
            const Vec2 delta{(sample.velocity.x - current_velocity.x) * resolution.x,
                             (sample.velocity.y - current_velocity.y) * resolution.y};
            error = length(delta);
        } else {
            error = usable_velocity ? 0.0f : std::numeric_limits<f32>::infinity();
        }

        PackedOccluder candidate;
        candidate.valid = true;
        candidate.depth = sample.linear_depth;
        candidate.normal = sample.normal;
        candidate.uv = sample.uv;
        candidate.velocity = sample.velocity;
        candidate.normal_weight = weight;
        candidate.velocity_error = error;
        candidate.index = index;
        candidate.center = index == center_index;
        candidate.has_normal = has_normal;
        candidate.consistent = normal_ok && weight >= 0.5f && error <= tolerance;

        if (closer_candidate(candidate, best_overall)) {
            best_overall = candidate;
        }
        if (candidate.consistent && closer_candidate(candidate, best_consistent)) {
            best_consistent = candidate;
        }
        if (candidate.center && candidate.consistent) {
            center_consistent = candidate;
        }
    }
    // Keep the sub-pixel reprojection on a smooth surface: the centre candidate wins when its
    // depth is within 5% of the closest consistent candidate. A thin/foreground candidate is
    // farther from the centre depth than that and still wins, which is the point of the gather.
    if (center_consistent.valid && best_consistent.valid &&
        center_consistent.depth <= best_consistent.depth * 1.05f) {
        return center_consistent;
    }
    return best_consistent.valid ? best_consistent : best_overall;
}

ResolveOutput resolve_pixel(const ResolveInputs& inputs) {
    ResolveOutput output;
    // A dilated COP candidate is an exact texel of the thin surface's own history. The shader
    // skips rectification for it because the current neighbourhood is background-dominated and
    // the high-pass term would amplify that background.
    const Vec3 rectified =
        inputs.cop_dilated
            ? inputs.history
            : rectify_history(inputs.history, inputs.history_blurred, inputs.rectification);
    const bool rejected = inputs.reset || !inputs.on_screen || inputs.disoccluded ||
                          inputs.velocity_rejected || inputs.cop_rejected ||
                          inputs.cop_velocity_rejected || inputs.cop_missing;
    const bool luma_rejected =
        !rejected && is_luma_rejected(inputs.current, rectified, inputs.luma_rejection);

    const f32 history_count = std::clamp(inputs.history_sample_count, 1.0f,
                                         static_cast<f32>(kHistorySampleCap));
    f32 alpha = 1.0f;
    if (!rejected) {
        // Running average including this frame (history_count counts what is already stored),
        // then a faster floor under motion.
        alpha = 1.0f / std::min(history_count + 1.0f, static_cast<f32>(kHistorySampleCap));
        // Static pixels may trust the full history; fast pixels fade towards a fresh sample so
        // a moving silhouette cannot leave a long trail.
        const f32 motion = std::clamp(inputs.motion_pixels / 16.0f, 0.0f, 1.0f);
        const f32 motion_alpha = 0.0625f + (0.25f - 0.0625f) * motion;
        alpha = std::max(alpha, motion_alpha);
        if (luma_rejected) {
            alpha = std::max(alpha, 0.5f);
        }
    }
    alpha = std::clamp(alpha, 0.0f, 1.0f);

    // The shader skips the variance clamp for a dilated COP candidate for the same reason it
    // skips rectification: the candidate has already passed the normal, velocity and depth
    // guards, and the current 3x3 belongs to the background behind the thin surface.
    const bool clamp_enabled = inputs.clamp_enabled && !inputs.cop_dilated;
    // The shader computes `clipped` only inside its `!reset && on_screen` block; a reset or
    // off-screen pixel reports the current sample with the debug flag clear.
    const bool clipped = !inputs.reset && inputs.on_screen && clamp_enabled &&
                         !box_contains(inputs.box, rectified);
    const Vec3 clamped = clamp_enabled ? clip_to_box(inputs.box, rectified) : rectified;
    if (rejected) {
        // A rejected history falls back to the current frame, or to the caller's spatial
        // estimate when disocclusion fallback is enabled. Reset and off-screen reprojections
        // keep the current sample, matching the shader's `use_spatial` guards: a camera cut
        // must not average the previous view, and an off-screen pixel has no current 3x3.
        const bool use_spatial =
            inputs.spatial_fallback_valid && !inputs.reset && inputs.on_screen;
        output.color = use_spatial ? inputs.spatial_fallback : inputs.current;
        output.alpha = 1.0f;
    } else {
        output.color = lerp_color(clamped, inputs.current, alpha);
        output.alpha = alpha;
    }
    output.rejected = rejected || luma_rejected;
    output.clipped = clipped;
    output.confidence = rejected ? 0.0f : (luma_rejected ? 0.5f : 1.0f);
    // A non-finite history must never poison the next frame.
    if (!finite_color(output.color)) {
        output.color = finite_color(inputs.current) ? inputs.current : Vec3{};
        output.alpha = 1.0f;
        output.rejected = true;
        output.confidence = 0.0f;
    }
    output.sample_count = output.alpha >= 0.999f
                              ? 1.0f
                              : std::min(history_count + 1.0f,
                                         static_cast<f32>(kHistorySampleCap));
    return output;
}

// ---------------------------------------------------------------- quality ladder

const char* quality_name(RivetQuality quality) {
    switch (quality) {
    case RivetQuality::Performance:
        return "performance";
    case RivetQuality::Quality:
        return "quality";
    case RivetQuality::Balanced:
    default:
        return "balanced";
    }
}

RivetQualityProfile quality_profile(RivetQuality quality) {
    RivetQualityProfile profile;
    profile.quality = quality;
    switch (quality) {
    case RivetQuality::Performance:
        // One bilinear history fetch, the legacy 3x3 RGB box, no rectification, no sharpen
        // and a bilinear reconstruction. This is the cheapest point that still reprojects and
        // rejects; it is intended for 1.5x-2x on integrated GPUs.
        profile.settings.sharpness = 0.0f;
        profile.settings.clamp_mode = 0;
        profile.settings.clamp_radius = 1;
        profile.settings.spatial_fallback = false;
        profile.settings.cop = false;
        profile.settings.rectification = 0.0f;
        profile.settings.history_filter = 0;
        profile.settings.reconstruction = 0;
        profile.resolve_taps = 13;       // 9 clamp + 4 bilinear history, no blur taps
        profile.reconstruction_taps = 4; // 2x2 bilinear
        break;
    case RivetQuality::Quality:
        // YCoCg 5x5 clamp, closest-occluder packing, Catmull-Rom history and reconstruction,
        // plus the output sharpen. This is the reference-quality point.
        profile.settings.sharpness = 0.25f;
        profile.settings.clamp_mode = 1;
        profile.settings.clamp_radius = 2;
        profile.settings.spatial_fallback = true;
        profile.settings.cop = true;
        profile.settings.cop_radius = 1;
        profile.settings.rectification = 0.30f;
        profile.settings.history_filter = 1;
        profile.settings.reconstruction = 2;
        profile.resolve_taps = 65;        // 25 clamp + 9 history + 4 blur + 27 COP reads
        profile.reconstruction_taps = 16; // 4x4 Catmull-Rom
        break;
    case RivetQuality::Balanced:
    default:
        // YCoCg 3x3 clamp, Catmull-Rom history, Lanczos-lite reconstruction and the default
        // sharpen. No COP gather; the cheapest point that keeps sub-pixel history detail.
        profile.settings.sharpness = 0.20f;
        profile.settings.clamp_mode = 1;
        profile.settings.clamp_radius = 1;
        profile.settings.spatial_fallback = true;
        profile.settings.cop = false;
        profile.settings.rectification = 0.25f;
        profile.settings.history_filter = 1;
        profile.settings.reconstruction = 1;
        profile.resolve_taps = 22;        // 9 clamp + 9 history + 4 blur
        profile.reconstruction_taps = 25; // 5x5 Lanczos-lite at 2x
        break;
    }
    const f32 sharpen_taps = profile.settings.sharpness > 0.0f ? 9.0f : 0.0f;
    profile.relative_cost = (static_cast<f32>(profile.resolve_taps) +
                             static_cast<f32>(profile.reconstruction_taps) + sharpen_taps) /
                            17.0f; // Performance = 17 taps -> 1.0
    return profile;
}

// ---------------------------------------------------------------- reconstruction

f32 lanczos_lite_weight(f32 upscale_factor, const Vec2& delta) {
    const f32 factor = std::fabs(upscale_factor);
    const f32 x2 = std::clamp(factor * factor * length_squared(delta), 0.0f, 1.0f);
    // 1 - 1.9 x^2 + 0.9 x^4: equals 1 at the centre, 0 at |delta| = 1/factor.
    return std::clamp((0.9f * x2 - 1.9f) * x2 + 1.0f, 0.0f, 1.0f);
}

u32 lanczos_lite_radius(f32 upscale) {
    // The shader clamps `upscale = max(params.control.x, 1.0)` and uses `int(ceil(upscale))`.
    return static_cast<u32>(std::ceil(std::max(upscale, 1.0f)));
}

u32 lanczos_lite_tap_count(f32 upscale) {
    const u32 radius = lanczos_lite_radius(upscale);
    return (2u * radius + 1u) * (2u * radius + 1u);
}

f32 effective_output_scale(u32 output_width, u32 internal_width) {
    if (internal_width == 0u || output_width == 0u) {
        return 1.0f;
    }
    return static_cast<f32>(output_width) / static_cast<f32>(internal_width);
}

f32 reconstruction_depth_similarity(f32 tap_linear_depth, f32 center_linear_depth,
                                    f32 depth_epsilon, f32 similarity_floor) {
    const f32 delta_depth = std::fabs(tap_linear_depth - center_linear_depth);
    const f32 epsilon = std::max(depth_epsilon, 1.0e-4f);
    if (!std::isfinite(delta_depth) || !std::isfinite(epsilon)) {
        return std::clamp(similarity_floor, 0.0f, 1.0f);
    }
    if (delta_depth <= depth_epsilon) {
        return 1.0f;
    }
    return std::max(std::clamp(similarity_floor, 0.0f, 1.0f),
                    1.0f - delta_depth / epsilon);
}

SharpenKernel sharpen_kernel(f32 strength) {
    const f32 amount = std::clamp(strength, 0.0f, 1.0f);
    SharpenKernel kernel{};
    kernel.fill(-amount / 9.0f);
    kernel[4] = 1.0f + amount * 8.0f / 9.0f;
    return kernel;
}

Vec3 apply_sharpen(const SharpenKernel& kernel, std::span<const Vec3, 9> taps) {
    Vec3 result{};
    for (usize index = 0; index < taps.size(); ++index) {
        result += taps[index] * kernel[index];
    }
    return {std::max(result.x, 0.0f), std::max(result.y, 0.0f), std::max(result.z, 0.0f)};
}

CatmullRomWeights catmull_rom_weights(f32 t) {
    const f32 x = std::clamp(t, 0.0f, 1.0f);
    const f32 x2 = x * x;
    const f32 x3 = x2 * x;
    return {-0.5f * x3 + x2 - 0.5f * x, 1.5f * x3 - 2.5f * x2 + 1.0f,
            -1.5f * x3 + 2.0f * x2 + 0.5f * x, 0.5f * x3 - 0.5f * x2};
}

Vec3 reconstruct_bilinear(std::span<const Vec3, 4> taps, const Vec2& fraction) {
    const f32 fx = std::clamp(fraction.x, 0.0f, 1.0f);
    const f32 fy = std::clamp(fraction.y, 0.0f, 1.0f);
    const Vec3 top = lerp_color(taps[0], taps[1], fx);
    const Vec3 bottom = lerp_color(taps[2], taps[3], fx);
    return lerp_color(top, bottom, fy);
}

Vec3 reconstruct_lanczos_lite(std::span<const Vec3> taps,
                              std::span<const Vec2> deltas, f32 upscale_factor,
                              std::span<const f32> depth_similarity) {
    if (taps.size() != deltas.size()) {
        return Vec3{};
    }
    if (!depth_similarity.empty() && depth_similarity.size() != taps.size()) {
        return Vec3{};
    }
    Vec3 sum{};
    f32 sum_weight = 0.0f;
    for (usize index = 0; index < taps.size(); ++index) {
        const Vec2& delta = deltas[index];
        if (!std::isfinite(delta.x) || !std::isfinite(delta.y) || !finite_color(taps[index])) {
            // The GPU kernel's NaN guard falls back to its nearest tap; the oracle drops the
            // contaminated tap so a host-side reconstruction can never emit NaN.
            continue;
        }
        f32 weight = lanczos_lite_weight(upscale_factor, delta);
        if (!depth_similarity.empty()) {
            const f32 similarity = depth_similarity[index];
            if (!std::isfinite(similarity)) {
                continue;
            }
            weight *= similarity;
        }
        if (weight <= 0.0f) {
            continue;
        }
        sum += taps[index] * weight;
        sum_weight += weight;
    }
    return sum_weight > 1.0e-6f ? sum / sum_weight : Vec3{};
}

Vec3 reconstruct_catmull_rom(std::span<const Vec3, 16> taps, const Vec2& fraction) {
    const CatmullRomWeights wx = catmull_rom_weights(fraction.x);
    const CatmullRomWeights wy = catmull_rom_weights(fraction.y);
    Vec3 result{};
    for (u32 y = 0; y < 4u; ++y) {
        for (u32 x = 0; x < 4u; ++x) {
            result += taps[y * 4u + x] * (wx[x] * wy[y]);
        }
    }
    return {std::max(result.x, 0.0f), std::max(result.y, 0.0f), std::max(result.z, 0.0f)};
}

// ---------------------------------------------------------------- history guard

bool HistoryGuard::update(const Vec3& position, const Mat4& view, u32 width, u32 height,
                          const HistoryLimits& limits) {
    const Vec3 forward = normalize(Vec3{-view.m[2], -view.m[6], -view.m[10]});
    bool reset = reset_pending_ || !valid_;
    if (!reset) {
        if (width != width_ || height != height_) {
            reset = true;
        } else if (length(position - position_) > limits.max_position_delta) {
            reset = true;
        } else {
            const f32 angle = degrees(std::acos(std::clamp(dot(forward, forward_), -1.0f, 1.0f)));
            reset = angle > limits.max_forward_angle;
        }
    }
    position_ = position;
    forward_ = forward;
    width_ = width;
    height_ = height;
    valid_ = true;
    reset_pending_ = false;
    return reset;
}

// ---------------------------------------------------------------- GPU pass

RivetPass::RivetPass() = default;
RivetPass::~RivetPass() = default;

bool RivetPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                     const std::filesystem::path& resolve_shader,
                     const std::filesystem::path& upscale_shader,
                     const std::filesystem::path& sharpen_shader) {
    // A second create() without destroy() would leak the old pipelines, samplers and history,
    // and the resize() no-op could keep stale history from the previous device.
    destroy();
    device_ = &device;
    const std::vector<u8> vertex = read_binary_file(vertex_shader);
    const std::vector<u8> resolve = read_binary_file(resolve_shader);
    const std::vector<u8> upscale = read_binary_file(upscale_shader);
    const std::vector<u8> sharpen = read_binary_file(sharpen_shader);
    if (vertex.empty() || resolve.empty() || upscale.empty() || sharpen.empty()) {
        WHALE_LOG_ERROR("rivet", "failed to read the Rivet shaders");
        return false;
    }

    static const rhi::DescriptorBinding resolve_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {7, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding upscale_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding sharpen_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    resolve_layout_ = device.create_descriptor_set_layout(resolve_bindings);
    upscale_layout_ = device.create_descriptor_set_layout(upscale_bindings);
    sharpen_layout_ = device.create_descriptor_set_layout(sharpen_bindings);

    rhi::SamplerDesc linear_desc;
    linear_desc.linear = true;
    linear_desc.repeat = false;
    linear_desc.mip_linear = false;
    linear_sampler_ = device.create_sampler(linear_desc);

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);

    if (!resolve_layout_ || !upscale_layout_ || !sharpen_layout_ || !linear_sampler_ ||
        !point_sampler_) {
        WHALE_LOG_ERROR("rivet", "failed to create the Rivet layouts/samplers");
        return false;
    }

    const auto make_pipeline = [&](const std::vector<u8>& fragment,
                                   const rhi::DescriptorSetLayout& layout, u32 attachments,
                                   bool with_depth) -> std::unique_ptr<rhi::Pipeline> {
        const rhi::DescriptorSetLayout* layouts[] = {&layout};
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex;
        desc.fragment_spirv = fragment;
        desc.descriptor_layouts = layouts;
        desc.vertex_stride = 0;
        desc.depth_test = false;
        desc.depth_write = false;
        desc.cull_back_faces = false;
        desc.use_swapchain_format = false;
        desc.color_format = rhi::TextureFormat::Rgba16Float;
        // Attachment 1 is the linear-depth MRT and attachment 2 is the world normal. The extra
        // formats are ignored for the single-attachment upscale/sharpen pipelines.
        desc.color_format1 = with_depth ? rhi::TextureFormat::R32Float
                                        : rhi::TextureFormat::Rgba16Float;
        desc.color_format2 = rhi::TextureFormat::Rgba16Float;
        desc.color_format3 = rhi::TextureFormat::Rgba16Float;
        desc.depth_attachment = false;
        desc.color_attachment_count = attachments;
        return device.create_pipeline(desc);
    };

    resolve_pipeline_ = make_pipeline(resolve, *resolve_layout_, 4u, true);
    upscale_pipeline_ = make_pipeline(upscale, *upscale_layout_, 1u, false);
    sharpen_pipeline_ = make_pipeline(sharpen, *sharpen_layout_, 1u, false);
    if (!resolve_pipeline_ || !upscale_pipeline_ || !sharpen_pipeline_) {
        WHALE_LOG_ERROR("rivet", "failed to create the Rivet pipelines");
        return false;
    }

    // 1x1 neutral normal for the forward path, where no normal target exists.
    rhi::TextureDesc normal_desc;
    normal_desc.width = 1;
    normal_desc.height = 1;
    normal_desc.format = rhi::TextureFormat::Rgba16Float;
    normal_desc.usage = rhi::TextureUsage::Sampled;
    normal_desc.name = "rivet_neutral_normal";
    dummy_normal_ = device.create_texture(normal_desc);
    if (!dummy_normal_) {
        WHALE_LOG_ERROR("rivet", "failed to create the neutral normal texture");
        return false;
    }

    resize(device, upscale_);
    return valid();
}

void RivetPass::destroy() {
    for (auto& set : resolve_sets_) {
        set.reset();
    }
    for (auto& set : upscale_sets_) {
        set.reset();
    }
    for (auto& set : sharpen_sets_) {
        set.reset();
    }
    for (auto& buffer : resolve_params_) {
        buffer.reset();
    }
    for (auto& buffer : upscale_params_) {
        buffer.reset();
    }
    for (auto& buffer : sharpen_params_) {
        buffer.reset();
    }
    dummy_normal_.reset();
    history_normal_.reset();
    history_depth_.reset();
    history_color_.reset();
    sharpen_pipeline_.reset();
    upscale_pipeline_.reset();
    resolve_pipeline_.reset();
    point_sampler_.reset();
    linear_sampler_.reset();
    sharpen_layout_.reset();
    upscale_layout_.reset();
    resolve_layout_.reset();
    device_ = nullptr;
}

void RivetPass::resize(rhi::Device& device, f32 upscale) {
    // Pipelines, samplers and the persistent history belong to the device passed to create().
    // Creating the new history on a different device would leave the pass internally
    // inconsistent, so reject the call instead of silently ignoring the argument.
    if (device_ != nullptr && device_ != &device) {
        WHALE_LOG_ERROR("rivet", "resize() received a device different from create()");
        return;
    }
    const f32 requested_upscale = std::clamp(upscale, 1.0f, 4.0f);
    const Extent2D output{std::max(1u, device.width()), std::max(1u, device.height())};
    const Extent2D internal =
        render_extent(output.width, output.height, 1.0f / requested_upscale);
    // An unrelated graph rebuild (a shadow, exposure or DoF flag) calls resize with the same
    // extent and scale. Recreating the history there would discard temporal accumulation and
    // flash for three frames, so the no-op is the correct response.
    if (device_ == &device && std::fabs(requested_upscale - upscale_) <= 1.0e-3f &&
        output.width == output_.width && output.height == output_.height &&
        internal.width == internal_.width && internal.height == internal_.height &&
        history_color_ != nullptr && history_depth_ != nullptr && history_normal_ != nullptr) {
        return;
    }
    device_ = &device;
    upscale_ = requested_upscale;
    output_ = output;
    internal_ = internal;
    effective_upscale_ = effective_output_scale(output_.width, internal_.width);

    const auto create = [&device](Extent2D extent, rhi::TextureFormat format, const char* name,
                                  bool transfer_src) {
        rhi::TextureDesc desc;
        desc.width = extent.width;
        desc.height = extent.height;
        desc.format = format;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc |
                     rhi::TextureUsage::TransferDst;
        if (!transfer_src) {
            desc.usage = rhi::TextureUsage::Sampled;
        }
        desc.name = name;
        return device.create_texture(desc);
    };

    history_color_ = create(internal_, rhi::TextureFormat::Rgba16Float, "rivet_history_color", true);
    history_depth_ = create(internal_, rhi::TextureFormat::R32Float, "rivet_history_depth", true);
    history_normal_ = create(internal_, rhi::TextureFormat::Rgba16Float, "rivet_history_normal", true);
    pending_resets_ = 3;
    reset_pending_ = true;
}

bool RivetPass::valid() const {
    return resolve_pipeline_ != nullptr && upscale_pipeline_ != nullptr &&
           sharpen_pipeline_ != nullptr && resolve_layout_ != nullptr &&
           upscale_layout_ != nullptr && sharpen_layout_ != nullptr && history_color_ != nullptr &&
           history_depth_ != nullptr && history_normal_ != nullptr && dummy_normal_ != nullptr &&
           linear_sampler_ != nullptr && point_sampler_ != nullptr;
}

void RivetPass::set_frame(const Mat4& inverse_view_projection,
                        const Mat4& previous_view_projection, f32 near_plane, f32 far_plane,
                        f32 tan_half_fov_y) {
    inverse_view_projection_ = inverse_view_projection;
    previous_view_projection_ = previous_view_projection;
    near_plane_ = near_plane;
    far_plane_ = far_plane;
    tan_half_fov_y_ = tan_half_fov_y;
}

TextureHandle RivetPass::add_to_graph(FrameGraph& graph, TextureHandle color, TextureHandle velocity,
                                    TextureHandle depth, TextureHandle normals,
                                    const RivetSettings& settings) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    // `RivetSettings::upscale` is authoritative: a host that changes it without calling
    // resize() still gets the requested internal extent. The resize discards history, which is
    // the correct response to a scale change (the old history has the wrong resolution).
    const f32 requested_upscale = std::clamp(settings.upscale, 1.0f, 4.0f);
    if (std::fabs(requested_upscale - upscale_) > 1.0e-3f) {
        WHALE_LOG_INFO("rivet", "upscale changed from {:.2f} to {:.2f}; recreating history",
                     upscale_, requested_upscale);
        resize(*device_, requested_upscale);
    }
    rhi::Texture* color_texture = graph.texture(color);
    rhi::Texture* velocity_texture = graph.texture(velocity);
    rhi::Texture* depth_texture = graph.texture(depth);
    rhi::Texture* normal_texture = normals != FrameGraph::kInvalid ? graph.texture(normals) : nullptr;
    if (color_texture == nullptr || velocity_texture == nullptr || depth_texture == nullptr) {
        WHALE_LOG_ERROR("rivet", "invalid resolve inputs");
        return FrameGraph::kInvalid;
    }
    if (color_texture->width() != internal_.width || color_texture->height() != internal_.height) {
        WHALE_LOG_ERROR("rivet", "scene target {}x{} does not match the internal extent {}x{}",
                      color_texture->width(), color_texture->height(), internal_.width,
                      internal_.height);
        return FrameGraph::kInvalid;
    }

    const TextureHandle history_color = graph.import_texture(*history_color_);
    const TextureHandle history_depth = graph.import_texture(*history_depth_);
    const TextureHandle history_normal = graph.import_texture(*history_normal_);
    normals_bound_ = normal_texture != nullptr;
    const TextureHandle current_normal =
        normal_texture != nullptr ? normals : graph.import_texture(*dummy_normal_);

    const auto create_color = [&graph](Extent2D extent, const char* name, bool transfer_src) {
        rhi::TextureDesc desc;
        desc.width = extent.width;
        desc.height = extent.height;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        if (transfer_src) {
            desc.usage = desc.usage | rhi::TextureUsage::TransferSrc;
        }
        desc.name = name;
        return graph.create_texture(desc);
    };
    const auto create_scalar = [&graph](Extent2D extent, const char* name) {
        rhi::TextureDesc desc;
        desc.width = extent.width;
        desc.height = extent.height;
        desc.format = rhi::TextureFormat::R32Float;
        desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc;
        desc.name = name;
        return graph.create_texture(desc);
    };

    const TextureHandle resolved = create_color(internal_, "rivet_resolved", true);
    const TextureHandle resolved_depth = create_scalar(internal_, "rivet_resolved_depth");
    const TextureHandle resolved_normal = create_color(internal_, "rivet_resolved_normal", true);
    // History keeps the resolved colour even in a debug view, otherwise next frame would reject
    // against the previous frame's mask instead of the actual image.
    const TextureHandle resolved_history = create_color(internal_, "rivet_resolved_history", true);
    const TextureHandle upscaled = create_color(output_, "rivet_upscaled", false);
    if (resolved == FrameGraph::kInvalid || resolved_depth == FrameGraph::kInvalid ||
        resolved_normal == FrameGraph::kInvalid || resolved_history == FrameGraph::kInvalid ||
        upscaled == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    const bool sharpen = settings.sharpness > 0.0f && settings.debug == 0u;
    const TextureHandle sharpened =
        sharpen ? create_color(output_, "rivet_sharpened", false) : FrameGraph::kInvalid;
    if (sharpen && sharpened == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    // Resolve: internal resolution, writes colour + linear depth + normal for the next frame.
    for (u32 slot = 0; slot < kRing; ++slot) {
        resolve_params_[slot] =
            device_->create_buffer(nullptr, sizeof(ResolveParams), rhi::BufferUsage::Uniform);
        resolve_sets_[slot] = device_->create_descriptor_set(*resolve_layout_);
        if (!resolve_params_[slot] || !resolve_sets_[slot]) {
            return FrameGraph::kInvalid;
        }
        resolve_sets_[slot]->write_uniform_buffer(0, *resolve_params_[slot], sizeof(ResolveParams));
        resolve_sets_[slot]->write_combined_image_sampler(1, *color_texture, *point_sampler_);
        resolve_sets_[slot]->write_combined_image_sampler(2, *velocity_texture, *point_sampler_);
        resolve_sets_[slot]->write_combined_image_sampler(3, *depth_texture, *point_sampler_);
        resolve_sets_[slot]->write_combined_image_sampler(4, *history_color_, *linear_sampler_);
        resolve_sets_[slot]->write_combined_image_sampler(5, *history_depth_, *point_sampler_);
        resolve_sets_[slot]->write_combined_image_sampler(6, *history_normal_, *point_sampler_);
        rhi::Texture* normal_input = graph.texture(current_normal);
        if (normal_input == nullptr) {
            return FrameGraph::kInvalid;
        }
        resolve_sets_[slot]->write_combined_image_sampler(7, *normal_input, *point_sampler_);
    }

    rhi::Texture* resolved_texture = graph.texture(resolved);
    rhi::Texture* upscaled_texture = graph.texture(upscaled);
    if (resolved_texture == nullptr || upscaled_texture == nullptr) {
        return FrameGraph::kInvalid;
    }
    for (u32 slot = 0; slot < kRing; ++slot) {
        upscale_params_[slot] =
            device_->create_buffer(nullptr, sizeof(UpscaleParams), rhi::BufferUsage::Uniform);
        upscale_sets_[slot] = device_->create_descriptor_set(*upscale_layout_);
        if (!upscale_params_[slot] || !upscale_sets_[slot]) {
            return FrameGraph::kInvalid;
        }
        upscale_sets_[slot]->write_uniform_buffer(0, *upscale_params_[slot], sizeof(UpscaleParams));
        upscale_sets_[slot]->write_combined_image_sampler(1, *resolved_texture, *point_sampler_);
        upscale_sets_[slot]->write_combined_image_sampler(2, *depth_texture, *point_sampler_);
    }
    if (sharpen) {
        rhi::Texture* sharpened_texture = graph.texture(sharpened);
        if (sharpened_texture == nullptr) {
            return FrameGraph::kInvalid;
        }
        for (u32 slot = 0; slot < kRing; ++slot) {
            sharpen_params_[slot] =
                device_->create_buffer(nullptr, sizeof(SharpenParams), rhi::BufferUsage::Uniform);
            sharpen_sets_[slot] = device_->create_descriptor_set(*sharpen_layout_);
            if (!sharpen_params_[slot] || !sharpen_sets_[slot]) {
                return FrameGraph::kInvalid;
            }
            sharpen_sets_[slot]->write_uniform_buffer(0, *sharpen_params_[slot],
                                                      sizeof(SharpenParams));
            sharpen_sets_[slot]->write_combined_image_sampler(1, *upscaled_texture,
                                                              *point_sampler_);
        }
    }

    // One MRT pass writes the display colour, linear depth, world normal and a separate resolved
    // colour for history (so debug masks never enter it). The auxiliary targets are colour-aspect
    // R32F/RGBA16F textures; copying them is a normal colour copy (a depth-aspect copy is not
    // available in RHI v1).
    FrameGraph::RasterTargets resolve_targets;
    resolve_targets.color = resolved;
    resolve_targets.color1 = resolved_depth;
    resolve_targets.color2 = resolved_normal;
    resolve_targets.color3 = resolved_history;
    resolve_targets.load_color = false;
    resolve_targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
    graph.add_raster_pass("rivet.resolve", resolve_targets,
                          [this, settings](rhi::CommandList& commands) {
                              record_resolve(commands, device_->frame_index(), settings);
                          });
    graph.add_read("rivet.resolve", color);
    graph.add_read("rivet.resolve", velocity);
    graph.add_read("rivet.resolve", depth);
    graph.add_read("rivet.resolve", current_normal);
    graph.add_read("rivet.resolve", history_color);
    graph.add_read("rivet.resolve", history_depth);
    graph.add_read("rivet.resolve", history_normal);

    graph.add_copy_pass("rivet.history", resolved_history, history_color);
    graph.add_copy_pass("rivet.history_depth", resolved_depth, history_depth);
    graph.add_copy_pass("rivet.history_normal", resolved_normal, history_normal);
    graph.add_side_effect(history_color);
    graph.add_side_effect(history_depth);
    graph.add_side_effect(history_normal);

    graph.add_raster_pass("rivet.upscale", upscaled, false, {0.0f, 0.0f, 0.0f, 1.0f},
                          [this, settings](rhi::CommandList& commands) {
                              record_upscale(commands, device_->frame_index(), settings);
                          });
    graph.add_read("rivet.upscale", resolved);
    graph.add_read("rivet.upscale", depth);

    if (!sharpen) {
        return upscaled;
    }
    graph.add_raster_pass("rivet.sharpen", sharpened, false, {0.0f, 0.0f, 0.0f, 1.0f},
                          [this, settings](rhi::CommandList& commands) {
                              record_sharpen(commands, device_->frame_index(), settings);
                          });
    graph.add_read("rivet.sharpen", upscaled);
    return sharpened;
}

void RivetPass::record_resolve(rhi::CommandList& commands, u64 frame_index,
                             const RivetSettings& settings) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!resolve_params_[slot] || !resolve_sets_[slot]) {
        return;
    }
    // HistoryGuard and transient view changes request a reset between graph builds, so consume
    // the request here (once per recorded frame) rather than in add_to_graph.
    if (reset_pending_) {
        pending_resets_ = 3;
        reset_pending_ = false;
    }
    ResolveParams params;
    params.viewport = Vec4(static_cast<f32>(internal_.width), static_cast<f32>(internal_.height),
                           static_cast<f32>(output_.width), static_cast<f32>(output_.height));
    params.lens = Vec4(near_plane_, far_plane_, tan_half_fov_y_, 0.0f);
    params.inverse_view_projection = inverse_view_projection_;
    params.previous_view_projection = previous_view_projection_;
    params.control =
        Vec4(pending_resets_ > 0 ? 1.0f : 0.0f, static_cast<f32>(settings.debug),
             settings.clamp_gamma, settings.luma_rejection);
    params.rejection = Vec4(settings.depth_reject_pixels, settings.rectification,
                            normals_bound_ ? 1.0f : 0.0f,
                            settings.spatial_fallback ? 1.0f : 0.0f);
    params.quality =
        Vec4(static_cast<f32>(settings.clamp_mode), static_cast<f32>(settings.clamp_radius),
             settings.max_velocity_screen, settings.velocity_validation ? 1.0f : 0.0f);
    params.closest = Vec4(settings.cop ? 1.0f : 0.0f,
                          static_cast<f32>(std::clamp(settings.cop_radius, 1u, 2u)),
                          settings.cop_normal_threshold, settings.cop_velocity_tolerance);
    params.ladder = Vec4(static_cast<f32>(std::min(settings.history_filter, 1u)),
                         static_cast<f32>(std::min(settings.reconstruction, 2u)), 0.0f, 0.0f);
    params.frame = static_cast<u32>(frame_index);
    resolve_params_[slot]->write(&params, sizeof(params));
    if (pending_resets_ > 0) {
        --pending_resets_;
    }

    commands.bind_pipeline(*resolve_pipeline_);
    commands.bind_descriptor_set(0, *resolve_sets_[slot]);
    // Positive height: gl_FragCoord addresses the same top-down texel as the scene targets,
    // which were written with the engine's negative-height viewport.
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(internal_.width),
                          static_cast<f32>(internal_.height));
    commands.set_scissor(0, 0, internal_.width, internal_.height);
    commands.draw(3);
}

void RivetPass::record_upscale(rhi::CommandList& commands, u64 frame_index,
                             const RivetSettings& settings) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!upscale_params_[slot] || !upscale_sets_[slot]) {
        return;
    }
    UpscaleParams params;
    params.extents = Vec4(static_cast<f32>(output_.width), static_cast<f32>(output_.height),
                          static_cast<f32>(internal_.width), static_cast<f32>(internal_.height));
    params.control = Vec4(effective_upscale_, static_cast<f32>(settings.debug),
                          settings.depth_reject_pixels,
                          static_cast<f32>(std::min(settings.reconstruction, 2u)));
    params.lens = Vec4(near_plane_, far_plane_, tan_half_fov_y_, 0.0f);
    upscale_params_[slot]->write(&params, sizeof(params));

    commands.bind_pipeline(*upscale_pipeline_);
    commands.bind_descriptor_set(0, *upscale_sets_[slot]);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(output_.width),
                          static_cast<f32>(output_.height));
    commands.set_scissor(0, 0, output_.width, output_.height);
    commands.draw(3);
}

void RivetPass::record_sharpen(rhi::CommandList& commands, u64 frame_index,
                             const RivetSettings& settings) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!sharpen_params_[slot] || !sharpen_sets_[slot]) {
        return;
    }
    SharpenParams params;
    params.control = Vec4(static_cast<f32>(output_.width), static_cast<f32>(output_.height),
                          settings.sharpness, 0.0f);
    sharpen_params_[slot]->write(&params, sizeof(params));

    commands.bind_pipeline(*sharpen_pipeline_);
    commands.bind_descriptor_set(0, *sharpen_sets_[slot]);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(output_.width),
                          static_cast<f32>(output_.height));
    commands.set_scissor(0, 0, output_.width, output_.height);
    commands.draw(3);
}

} // namespace whale::renderer::rivet

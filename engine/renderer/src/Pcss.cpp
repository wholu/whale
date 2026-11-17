#include "whale/renderer/Pcss.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kGoldenAngle = 2.399963229728653f;
constexpr f32 kMinDepth = 1.0e-5f;

[[nodiscard]] u32 sample_count(u32 requested) {
    return std::clamp(requested, 1u, kPcssMaxSamples);
}

} // namespace

f32 pcss_receiver_plane_bias(f32 n_dot_l, f32 slope_bias, f32 depth_range) {
    if (!(depth_range > kMinDepth) || !(slope_bias > 0.0f)) {
        return 0.0f;
    }
    // Grazing receivers see a stretched shadow texel. tan(acos(x)) / x is the standard
    // slope-scale factor; clamping the cosine keeps a fully edge-on receiver finite.
    const f32 cosine = std::clamp(n_dot_l, 0.05f, 1.0f);
    const f32 slope = (1.0f - cosine) / cosine;
    return slope_bias * slope / depth_range;
}

Vec2 pcss_tap(u32 index, u32 count) {
    const u32 total = sample_count(count);
    const u32 clamped_index = std::min(index, total - 1u);
    const f32 fraction = (static_cast<f32>(clamped_index) + 0.5f) / static_cast<f32>(total);
    const f32 radius = std::sqrt(fraction);
    const f32 angle = static_cast<f32>(clamped_index) * kGoldenAngle;
    return {std::cos(angle) * radius, std::sin(angle) * radius};
}

f32 pcss_hard_visibility(f32 receiver_depth, f32 occluder_depth) {
    return receiver_depth <= occluder_depth ? 1.0f : 0.0f;
}

PcssResult pcss_shadow_cpu(const PcssQuery& query, const PcssSettings& settings,
                           PcssDepthLookup lookup, void* user) {
    PcssResult result;
    if (lookup == nullptr || !query.mapped) {
        // Outside the cascade or an unmapped Umbra page: treat as lit rather than clamping a
        // stale or missing occluder across the receiver.
        return result;
    }

    // The disabled path is exactly the previous hard test: one center lookup, no plane bias and
    // no taps. This is the bit-compatible fallback the samples keep when `--shadow-pcss` is off.
    if (!settings.enabled) {
        const f32 depth = lookup(user, 0.0f, 0.0f);
        result.visibility = pcss_hard_visibility(query.receiver_depth, depth);
        result.blocker_depth = depth;
        result.lit = result.visibility >= 1.0f;
        return result;
    }

    const f32 max_penumbra = std::clamp(settings.max_penumbra, 1.0f, kPcssMaxPenumbra);
    const f32 flat_texel = std::max(query.texel_world_size, kMinDepth);
    const f32 receiver = std::clamp(
        query.receiver_depth - pcss_receiver_plane_bias(query.n_dot_l, settings.receiver_slope_bias,
                                                        query.depth_range),
        0.0f, 1.0f);

    // Blocker search. Depths smaller than the receiver are between the receiver and the light.
    const u32 blocker_count = sample_count(settings.blocker_samples);
    f32 blocker_sum = 0.0f;
    u32 blockers = 0;
    for (u32 index = 0; index < blocker_count; ++index) {
        const Vec2 tap = pcss_tap(index, blocker_count);
        const f32 depth = lookup(user, tap.x * max_penumbra, tap.y * max_penumbra);
        if (depth < receiver) {
            blocker_sum += depth;
            ++blockers;
        }
    }
    result.blockers = blockers;
    if (blockers == 0) {
        result.blocker_depth = 1.0f;
        result.lit = true;
        return result;
    }

    const f32 blocker_depth = blocker_sum / static_cast<f32>(blockers);
    result.blocker_depth = blocker_depth;

    // Penumbra estimate: (receiver - blocker) * light_size / blocker. Normalized depths share the
    // same scale, so the ratio is dimensionless while light_size stays in world metres.
    const f32 penumbra_world =
        (receiver - blocker_depth) * std::max(settings.light_size, 0.0f) /
        std::max(blocker_depth, kMinDepth);
    const f32 penumbra_texels =
        std::clamp(penumbra_world / flat_texel, 0.0f, max_penumbra);
    result.penumbra_texels = penumbra_texels;

    if (penumbra_texels < 1.0f) {
        // Contact shadow: below one texel the filter would only add noise.
        result.visibility = pcss_hard_visibility(receiver, lookup(user, 0.0f, 0.0f));
        result.lit = result.visibility >= 1.0f;
        return result;
    }

    const u32 filter_count = sample_count(settings.filter_samples);
    f32 sum = 0.0f;
    for (u32 index = 0; index < filter_count; ++index) {
        const Vec2 tap = pcss_tap(index, filter_count);
        const f32 depth = lookup(user, tap.x * penumbra_texels, tap.y * penumbra_texels);
        sum += pcss_hard_visibility(receiver, depth);
    }
    result.visibility = sum / static_cast<f32>(filter_count);
    result.lit = result.visibility >= 1.0f;
    return result;
}

} // namespace whale::renderer

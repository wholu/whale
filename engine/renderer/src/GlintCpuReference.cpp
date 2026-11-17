// GlintCpuReference.cpp - The CPU reference: relocation, probes, Hi-Z and tracing.
//
// Split out of engine/renderer/src/Glint.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in GlintSupport.h.

#include "whale/renderer/Glint.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>


#include "GlintSupport.h"

namespace whale::renderer {


GlintWorldSelection glint_world_select(const GlintVolume& base, f32 radius, f32 core_fraction,
                                       f32 snap_fraction, const Vec3& camera,
                                       const GlintWorldSelection& previous) {
    GlintWorldSelection result = previous;
    if (!(radius > 0.0f) || base.dims[0] < 2 || base.dims[1] < 2 || base.dims[2] < 2) {
        return result;
    }
    if (!std::isfinite(camera.x) || !std::isfinite(camera.y) || !std::isfinite(camera.z)) {
        // A non-finite camera would make the integer anchor unspecified and overflow the
        // anchor multiply. Keep the previous selection instead.
        return result;
    }
    const f32 extent_x = 2.0f * radius;
    const f32 extent_z = 2.0f * radius;
    const Vec3 spacing{extent_x / static_cast<f32>(base.dims[0]),
                       base.extent.y / static_cast<f32>(base.dims[1]),
                       extent_z / static_cast<f32>(base.dims[2])};
    const Vec3 base_center = base.origin + base.extent * 0.5f;
    const f32 core = radius * std::clamp(core_fraction, 0.05f, 0.95f);
    const f32 snap = std::clamp(snap_fraction, 0.05f, 1.0f);
    const u32 snap_cells_x =
        std::max(1u, static_cast<u32>(std::lround(radius * snap / spacing.x)));
    const u32 snap_cells_z =
        std::max(1u, static_cast<u32>(std::lround(radius * snap / spacing.z)));
    // The anchor is an integer number of snap steps from the authored centre. Reuse the previous
    // anchor while the camera stays inside the core so jitter cannot re-snap.
    const bool reuse = previous.active;
    const i64 old_anchor_x = previous.anchor[0];
    const i64 old_anchor_z = previous.anchor[2];
    const f32 step_x = static_cast<f32>(snap_cells_x) * spacing.x;
    const f32 step_z = static_cast<f32>(snap_cells_z) * spacing.z;

    const auto axis_anchor = [&](f32 camera_axis, f32 base_axis, f32 step, i64 old_anchor,
                                 bool keep) -> i64 {
        if (keep) {
            return old_anchor;
        }
        // A finite but huge camera would make llround undefined and the later
        // anchor * snap_cells product overflow i64. Bound the world extent; the
        // anchor is a streaming index, not a precision-critical quantity.
        const f64 raw = (static_cast<f64>(camera_axis) - static_cast<f64>(base_axis)) /
                        static_cast<f64>(step);
        const f64 bounded = std::clamp(raw, -4096.0, 4096.0);
        return static_cast<i64>(std::llround(bounded));
    };
    const bool keep_x = reuse && std::fabs(camera.x - previous.center.x) <= core;
    const bool keep_z = reuse && std::fabs(camera.z - previous.center.z) <= core;
    const i64 anchor_x = axis_anchor(camera.x, base_center.x, step_x, old_anchor_x, keep_x);
    const i64 anchor_z = axis_anchor(camera.z, base_center.z, step_z, old_anchor_z, keep_z);

    result.center = {base_center.x + static_cast<f32>(anchor_x) * step_x, base_center.y,
                     base_center.z + static_cast<f32>(anchor_z) * step_z};
    result.origin = {result.center.x - radius, base.origin.y, result.center.z - radius};
    result.anchor = {anchor_x, 0, anchor_z};
    const i64 shift_x = anchor_x * static_cast<i64>(snap_cells_x);
    const i64 shift_z = anchor_z * static_cast<i64>(snap_cells_z);
    result.rotation[0] = static_cast<u32>(
        floor_mod_i64(shift_x, static_cast<i64>(base.dims[0])));
    result.rotation[1] = 0u;
    result.rotation[2] = static_cast<u32>(
        floor_mod_i64(shift_z, static_cast<i64>(base.dims[2])));
    result.moved = previous.active && (result.origin.x != previous.origin.x ||
                                      result.origin.z != previous.origin.z);
    result.generation = previous.active ? previous.generation + (result.moved ? 1u : 0u) : 1u;
    result.active = true;
    return result;
}

GlintVolume glint_world_volume(const GlintVolume& base, const GlintWorldSelection& selection,
                               f32 radius) {
    GlintVolume volume = base;
    if (!selection.active || !(radius > 0.0f)) {
        return volume;
    }
    volume.origin = selection.origin;
    volume.extent.x = 2.0f * radius;
    volume.extent.z = 2.0f * radius;
    return volume;
}

u32 glint_world_slot(const GlintVolume& volume, const GlintWorldSelection& selection, u32 local) {
    const u32 x = local % volume.dims[0];
    const u32 y = (local / volume.dims[0]) % volume.dims[1];
    const u32 z = local / (volume.dims[0] * volume.dims[1]);
    const u32 sx = selection.active ? (x + selection.rotation[0]) % volume.dims[0] : x;
    const u32 sy = selection.active ? (y + selection.rotation[1]) % volume.dims[1] : y;
    const u32 sz = selection.active ? (z + selection.rotation[2]) % volume.dims[2] : z;
    return (sz * volume.dims[1] + sy) * volume.dims[0] + sx;
}

Vec3 glint_world_probe_position(const GlintVolume& volume, const GlintWorldSelection& selection,
                                u32 local) {
    const u32 x = local % volume.dims[0];
    const u32 y = (local / volume.dims[0]) % volume.dims[1];
    const u32 z = local / (volume.dims[0] * volume.dims[1]);
    const Vec3 step = volume.spacing();
    const Vec3 origin = selection.active ? selection.origin : volume.origin;
    return {origin.x + (static_cast<f32>(x) + 0.5f) * step.x,
            origin.y + (static_cast<f32>(y) + 0.5f) * step.y,
            origin.z + (static_cast<f32>(z) + 0.5f) * step.z};
}

namespace {

// Camera-proximity class of a probe: 0 within four spacing steps of the camera, 1 within eight,
// 2 within twelve, 3 beyond. This is the relevance axis the staleness histogram divides by — near
// probes age into importance faster, matching how their irradiance changes per unit camera
// motion. Four classes keep the normalization gentle (the reference divides by its clipmap index,
// 1..4), so a stale far probe still outranks a fresh near one.
u32 glint_probe_distance_ring(const GlintVolume& volume, const GlintWorldSelection& selection,
                              u32 local, const Vec3& camera) {
    const Vec3 position = glint_world_probe_position(volume, selection, local);
    const f32 distance = length(position - camera);
    const f32 spacing = std::max(volume.spacing().x, 1.0e-4f);
    return std::min(static_cast<u32>(distance / (spacing * 4.0f)), 3u);
}

} // namespace

u32 glint_world_schedule(const GlintVolume& volume, const GlintWorldSelection& selection,
                         const Vec3& camera, u32 budget, u64 frame_index, std::span<u32> out,
                         std::span<const u32> last_traced) {
    const u32 count = volume.probe_count();
    if (out.empty() || count == 0u) {
        return 0u;
    }
    budget = std::min({budget, count, static_cast<u32>(out.size())});
    if (budget == 0u) {
        return 0u;
    }
    // Staleness-priority mode (see Glint.h): never-traced probes take bucket 0, then probes ascend
    // a log2 staleness histogram normalized by a camera-proximity ring, each bucket walked with a
    // per-frame rotation. Deterministic in (frame_index, index); every probe falls in exactly one
    // bucket, so the budget always fills.
    if (!last_traced.empty()) {
        u32 written = 0u;
        for (u32 probe = 0; probe < count && written < budget; ++probe) {
            const u32 traced = probe < last_traced.size() ? last_traced[probe] : kGlintProbeNeverTraced;
            if (traced == kGlintProbeNeverTraced) {
                out[written++] = probe;
            }
        }
        // Buckets walk DOWN from 15: a higher bucket means a staler probe, and the fixed trace
        // budget lands on the most-stale set first. Freshly traced probes (bucket 1) are last;
        // bucket 0 above already took the never-traced ones.
        for (u32 bucket = 15u; bucket >= 1u && written < budget; --bucket) {
            // A per-bucket rotation start so the bucket's membership order shifts every frame and
            // no probe inside a bucket is permanently first.
            const u32 scan = static_cast<u32>(frame_index) + bucket * 37u;
            for (u32 offset = 0; offset < count && written < budget; ++offset) {
                const u32 probe = (scan + offset) % count;
                const u32 traced =
                    probe < last_traced.size() ? last_traced[probe] : kGlintProbeNeverTraced;
                if (traced == kGlintProbeNeverTraced) {
                    continue; // bucket 0 already took it
                }
                const u64 staleness = frame_index > traced ? frame_index - traced : 1u;
                const u64 ring = glint_probe_distance_ring(volume, selection, probe, camera);
                u64 importance = staleness / (1u + ring);
                u32 probe_bucket = 1u;
                while (importance > 1u && probe_bucket < 15u) {
                    importance >>= 1u;
                    ++probe_bucket;
                }
                if (probe_bucket == bucket) {
                    out[written++] = probe;
                }
            }
        }
        return written;
    }
    if (!selection.active) {
        const u32 cursor = static_cast<u32>((frame_index * budget) % count);
        for (u32 index = 0; index < budget; ++index) {
            out[index] = (cursor + index) % count;
        }
        return budget;
    }
    u32 near_count = budget / 2u;
    if (near_count == 0u && (frame_index & 1u) == 0u) {
        // A single slot alternates between the nearest probe and the round-robin
        // cursor; otherwise block == 0 would starve every probe except the nearest.
        near_count = 1u;
    }
    // Scratch reused across frames: scheduling runs every frame and the two arrays are
    // count-sized (up to 16k probes). thread_local keeps concurrent callers safe without a
    // per-frame allocation after the first call.
    static thread_local std::vector<u32> candidates;
    static thread_local std::vector<u8> selected;
    candidates.resize(count);
    for (u32 probe = 0; probe < count; ++probe) {
        candidates[probe] = probe;
    }
    const auto nearer = [&](u32 a, u32 b) {
        const Vec3 pa = volume.position(a) - camera;
        const Vec3 pb = volume.position(b) - camera;
        const f32 da = dot(pa, pa);
        const f32 db = dot(pb, pb);
        if (da != db) {
            return da < db;
        }
        return a < b;
    };
    std::partial_sort(candidates.begin(), candidates.begin() + near_count, candidates.end(),
                      nearer);
    selected.assign(count, 0u);
    for (u32 index = 0; index < near_count; ++index) {
        out[index] = candidates[index];
        selected[candidates[index]] = 1u;
    }
    // The remaining budget is a contiguous round-robin block. It advances by that block size per
    // frame, so every probe is scheduled within ceil(count / block) frames even when the camera
    // stays still. Distance priority only reorders work; it never evicts resident state.
    const u32 block = budget - near_count;
    if (block > 0u) {
        const u32 cursor = static_cast<u32>((frame_index * block) % count);
        u32 written = near_count;
        for (u32 scan = 0; scan < count && written < budget; ++scan) {
            const u32 probe = (cursor + scan) % count;
            if (selected[probe] == 0u) {
                out[written++] = probe;
            }
        }
    }
    return budget;
}

Vec3 glint_far_field_irradiance(const GlintSun& sun, const Vec3& direction, f32 weight) {
    const f32 amount = std::clamp(weight, 0.0f, 1.0f);
    if (amount <= 0.0f) {
        return Vec3::zero();
    }
    const Vec3 normal = safe_light_direction(direction);
    const Vec3 light = safe_light_direction(sun.direction);
    const f32 cosine = std::max(dot(normal, light), 0.0f);
    return sun.color * (cosine / kPi * kGlintFarSunVisibility * amount);
}

Vec3 glint_far_field_radiance(const GlintSun& sun, const Vec3& direction, f32 weight) {
    // A trace ray stores radiance. The lobe is scaled by 3/2 so the probe update's
    // cosine-weighted average reproduces the irradiance the deferred pixel term uses
    // for a surface facing the sun. See shaders/glsl/include/glint.glsl for the GPU twin.
    return glint_far_field_irradiance(sun, direction, weight) * 1.5f;
}

f32 glint_volume_exit_distance(const GlintVolume& volume, const Vec3& origin,
                               const Vec3& direction, f32 max_distance) {
    if (!volume.valid() || !(max_distance > 0.0f)) {
        return max_distance;
    }
    const Vec3 maximum = volume.origin + volume.extent;
    const f32 slack = 1.0e-4f;
    if (origin.x < volume.origin.x - slack || origin.y < volume.origin.y - slack ||
        origin.z < volume.origin.z - slack || origin.x > maximum.x + slack ||
        origin.y > maximum.y + slack || origin.z > maximum.z + slack) {
        return max_distance;
    }
    f32 distance = max_distance;
    const auto axis = [&](f32 component, f32 start, f32 low, f32 high) {
        if (std::fabs(component) < 1.0e-7f) {
            return;
        }
        const f32 limit = component > 0.0f ? (high - start) / component : (low - start) / component;
        distance = std::min(distance, limit);
    };
    axis(direction.x, origin.x, volume.origin.x, maximum.x);
    axis(direction.y, origin.y, volume.origin.y, maximum.y);
    axis(direction.z, origin.z, volume.origin.z, maximum.z);
    return std::max(distance, 0.0f);
}

f32 glint_world_temporal_alpha(f32 base_hysteresis, f32 age, f32 previous, f32 current,
                               bool resident_changed, f32 max_history) {
    if (resident_changed) {
        return 1.0f;
    }
    const f32 ceiling = std::clamp(max_history, 0.0f, 0.99f);
    const f32 clamped_age = std::clamp(age, 0.0f, 8.0f);
    const f32 hysteresis = std::clamp(base_hysteresis, 0.0f, ceiling);
    f32 alpha = std::max(1.0f / (1.0f + clamped_age), 1.0f - hysteresis);
    const f32 change = std::fabs(current - previous) /
                       (std::fabs(previous) + std::fabs(current) + 1.0e-4f);
    if (change > kGlintWorldRejectRatio) {
        alpha = std::max(alpha, kGlintWorldRejectAlpha);
    }
    return std::clamp(alpha, 1.0f - ceiling, 1.0f);
}

GlintAmbientBlend glint_blend_world_ambient(bool enabled, const GlintAmbientBlend& near_blend,
                                            const GlintSun& sun, const Vec3& normal,
                                            f32 far_weight, const Vec3& albedo, const Vec3& kd,
                                            f32 ao) {
    GlintAmbientBlend result = near_blend;
    if (!enabled) {
        return result;
    }
    const f32 far_amount =
        std::clamp(far_weight, 0.0f, 1.0f) * (1.0f - std::clamp(near_blend.coverage, 0.0f, 1.0f));
    if (far_amount <= 0.0f) {
        return result;
    }
    const Vec3 far_energy = glint_far_field_irradiance(sun, normal, 1.0f);
    const Vec3 far_diffuse = albedo * kd * far_energy * ao;
    if (!(far_diffuse.x == far_diffuse.x) || !(far_diffuse.y == far_diffuse.y) ||
        !(far_diffuse.z == far_diffuse.z)) {
        return result;
    }
    result.diffuse = near_blend.diffuse + far_diffuse * far_amount;
    return result;
}

// ---------------------------------------------------------------------------------------------
// P1 quality: neighbour bounds, adaptive rays, confidence, HZB
// ---------------------------------------------------------------------------------------------

f32 glint_probe_confidence_cpu(f32 variance, f32 mean) {
    if (!(mean > 0.0f) || !(variance >= 0.0f)) {
        return 0.0f;
    }
    const f32 relative = std::sqrt(variance) / std::max(mean, 1.0e-3f);
    return 1.0f / (1.0f + 16.0f * relative * relative);
}

u32 glint_adaptive_ray_budget_cpu(u32 base_rays, f32 variance, f32 mean, f32 coverage,
                                  f32 distance) {
    const f32 min_scale = std::clamp(kGlintAdaptiveMinScale, 0.05f, 1.0f);
    if (base_rays == 0u) {
        return 0u;
    }
    if (!(coverage > 0.0f)) {
        // Never traced: spend the full budget so the first sample converges.
        return base_rays;
    }
    const f32 relative = std::sqrt(std::max(variance, 0.0f)) / std::max(mean, 1.0e-3f);
    const f32 variance_factor = std::clamp(relative * 4.0f, 0.0f, 1.0f);
    const f32 coverage_factor = std::clamp(coverage, 0.0f, 1.0f);
    const f32 proximity = std::clamp(1.0f - distance / 12.0f, 0.0f, 1.0f);
    const f32 scale = min_scale + (1.0f - min_scale) *
                                      (0.6f * variance_factor + 0.3f * coverage_factor +
                                       0.1f * proximity);
    const f32 requested = static_cast<f32>(base_rays) * std::clamp(scale, min_scale, 1.0f);
    const u32 minimum = std::max(8u, static_cast<u32>(std::ceil(
                                        static_cast<f32>(base_rays) * min_scale)));
    return std::clamp(static_cast<u32>(requested + 0.5f), std::min(minimum, base_rays), base_rays);
}

GlintProbeBounds glint_compute_probe_bounds_cpu(const GlintVolume& volume,
                                                std::span<const Vec3> irradiance,
                                                std::span<const u8> probe_validity, u32 probe,
                                                const Vec3& camera_position) {
    GlintProbeBounds result;
    if (!volume.valid() || probe >= volume.probe_count()) {
        return result;
    }
    const u32 x = probe % volume.dims[0];
    const u32 y = (probe / volume.dims[0]) % volume.dims[1];
    const u32 z = probe / (volume.dims[0] * volume.dims[1]);
    const Vec3 probe_position = volume.position(probe);
    bool any = false;
    f32 luminance_sum = 0.0f;
    f32 luminance_squared = 0.0f;
    f32 samples = 0.0f;
    f32 own_valid = 0.0f;
    f32 own_total = 0.0f;
    const auto visit = [&](u32 sx, u32 sy, u32 sz, bool own) {
        if (sx >= volume.dims[0] || sy >= volume.dims[1] || sz >= volume.dims[2]) {
            return;
        }
        const u32 neighbour = volume.index(sx, sy, sz);
        const bool valid = probe_validity.empty() || probe_validity[neighbour] != 0;
        for (u32 ty = 0; ty < kGlintIrradianceTexels; ++ty) {
            for (u32 tx = 0; tx < kGlintIrradianceTexels; ++tx) {
                if (own) {
                    own_total += 1.0f;
                }
                if (!valid) {
                    continue;
                }
                const usize index = static_cast<usize>(neighbour) * kGlintIrradianceTexels *
                                        kGlintIrradianceTexels +
                                    static_cast<usize>(ty) * kGlintIrradianceTexels + tx;
                if (index >= irradiance.size()) {
                    continue;
                }
                if (own) {
                    own_valid += 1.0f;
                }
                const Vec3& value = irradiance[index];
                if (!any) {
                    result.minimum = value;
                    result.maximum = value;
                    any = true;
                } else {
                    result.minimum.x = std::min(result.minimum.x, value.x);
                    result.minimum.y = std::min(result.minimum.y, value.y);
                    result.minimum.z = std::min(result.minimum.z, value.z);
                    result.maximum.x = std::max(result.maximum.x, value.x);
                    result.maximum.y = std::max(result.maximum.y, value.y);
                    result.maximum.z = std::max(result.maximum.z, value.z);
                }
                const f32 luminance = 0.2126f * value.x + 0.7152f * value.y + 0.0722f * value.z;
                luminance_sum += luminance;
                luminance_squared += luminance * luminance;
                samples += 1.0f;
            }
        }
    };
    visit(x, y, z, true);
    if (x > 0) visit(x - 1, y, z, false);
    if (x + 1 < volume.dims[0]) visit(x + 1, y, z, false);
    if (y > 0) visit(x, y - 1, z, false);
    if (y + 1 < volume.dims[1]) visit(x, y + 1, z, false);
    if (z > 0) visit(x, y, z - 1, false);
    if (z + 1 < volume.dims[2]) visit(x, y, z + 1, false);
    result.valid = any;
    if (!any || samples <= 0.0f) {
        result.ray_scale = 1.0f;
        return result;
    }
    result.mean = luminance_sum / samples;
    result.variance = std::max(luminance_squared / samples - result.mean * result.mean, 0.0f);
    result.coverage = own_total > 0.0f ? own_valid / own_total : 0.0f;
    result.confidence = glint_probe_confidence_cpu(result.variance, result.mean);
    const f32 distance = length(probe_position - camera_position);
    result.ray_scale = static_cast<f32>(glint_adaptive_ray_budget_cpu(
                           volume.rays, result.variance, result.mean, result.coverage, distance)) /
                       static_cast<f32>(std::max(volume.rays, 1u));
    return result;
}

Vec3 glint_clamp_to_bounds_cpu(const Vec3& value, const GlintProbeBounds& bounds, f32 expand) {
    if (!bounds.valid || !(value.x == value.x) || !(value.y == value.y) || !(value.z == value.z)) {
        return value;
    }
    const f32 amount = std::clamp(expand, 0.0f, 1.0f);
    const auto clamp_channel = [&](f32 component, f32 lo, f32 hi) {
        const f32 span = std::max(hi - lo, 1.0e-4f);
        const f32 slack = span * amount + 1.0e-5f;
        return std::clamp(component, lo - slack, hi + slack);
    };
    return {clamp_channel(value.x, bounds.minimum.x, bounds.maximum.x),
            clamp_channel(value.y, bounds.minimum.y, bounds.maximum.y),
            clamp_channel(value.z, bounds.minimum.z, bounds.maximum.z)};
}

f32 glint_confidence_weight_cpu(f32 weight, f32 confidence, bool quality) {
    if (!quality) {
        return weight;
    }
    return weight * std::clamp(confidence, 0.0f, 1.0f);
}

GlintHzb glint_hzb_build_cpu(u32 width, u32 height, std::span<const f32> depth) {
    GlintHzb result;
    if (width == 0u || height == 0u || depth.size() < static_cast<usize>(width) * height) {
        return result;
    }
    result.width = width;
    result.height = height;
    u32 w = width;
    u32 h = height;
    u32 offset = 0;
    bool first_level = true;
    while (true) {
        GlintHzbLevel level;
        level.width = w;
        level.height = h;
        level.offset = offset;
        result.levels.push_back(level);
        const usize count = static_cast<usize>(w) * h;
        result.data.resize(offset + count);
        if (first_level) {
            // Far-plane texels are "empty" and encode as 0; a max pyramid over 0 and a real
            // depth then keeps the real depth in a mixed cell.
            for (usize index = 0; index < count; ++index) {
                const f32 value = depth[index];
                result.data[offset + index] = value < 0.9999f ? value : 0.0f;
            }
        } else {
            const GlintHzbLevel& parent = result.levels[result.levels.size() - 2];
            for (u32 y = 0; y < h; ++y) {
                for (u32 x = 0; x < w; ++x) {
                    f32 maximum = 0.0f;
                    for (u32 oy = 0; oy < 2; ++oy) {
                        for (u32 ox = 0; ox < 2; ++ox) {
                            const u32 sx = std::min(x * 2u + ox, parent.width - 1u);
                            const u32 sy = std::min(y * 2u + oy, parent.height - 1u);
                            maximum = std::max(maximum,
                                               result.data[parent.offset +
                                                           static_cast<usize>(sy) * parent.width +
                                                           sx]);
                        }
                    }
                    result.data[offset + static_cast<usize>(y) * w + x] = maximum;
                }
            }
        }
        offset += static_cast<u32>(count);
        first_level = false;
        if (w == 1u && h == 1u) {
            break;
        }
        w = std::max(w / 2u, 1u);
        h = std::max(h / 2u, 1u);
    }
    return result;
}


} // namespace whale::renderer

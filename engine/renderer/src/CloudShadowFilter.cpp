#include "whale/renderer/CloudShadowFilter.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

// Row-major texel fetch with an edge clamp, so a 2x2 quad on an odd-sized map stays defined.
const CloudShadowTexel& fetch(std::span<const CloudShadowTexel> map, u32 resolution, i32 x,
                              i32 y) {
    x = std::clamp(x, 0, static_cast<i32>(resolution) - 1);
    y = std::clamp(y, 0, static_cast<i32>(resolution) - 1);
    return map[static_cast<usize>(y) * resolution + static_cast<u32>(x)];
}

CloudShadowTexel gather_quad(std::span<const CloudShadowTexel> map, u32 resolution, u32 x,
                             u32 y) {
 // VolumetricCloud.usf:2069-2084. The destination texel reads the 2x2 source quad that starts
 // at twice its own coordinate, so each iteration halves the map.
    const CloudShadowTexel& d0 = fetch(map, resolution, static_cast<i32>(x * 2 + 0),
                                       static_cast<i32>(y * 2 + 0));
    const CloudShadowTexel& d1 = fetch(map, resolution, static_cast<i32>(x * 2 + 1),
                                       static_cast<i32>(y * 2 + 0));
    const CloudShadowTexel& d2 = fetch(map, resolution, static_cast<i32>(x * 2 + 1),
                                       static_cast<i32>(y * 2 + 1));
    const CloudShadowTexel& d3 = fetch(map, resolution, static_cast<i32>(x * 2 + 0),
                                       static_cast<i32>(y * 2 + 1));

    CloudShadowTexel out;
    const f32 mean = (d0.front_depth_km + d1.front_depth_km + d2.front_depth_km +
                      d3.front_depth_km) * 0.25f;
 // The depth shrink is intentional: a shallower front depth removes the shadow sooner, which
 // avoids a dark band where the gathering quad straddles a cloud edge (the reference: "Filtered front
 // depth instead of only mean").
    const f32 deviation = (std::fabs(d0.front_depth_km - mean) +
                           std::fabs(d1.front_depth_km - mean) +
                           std::fabs(d2.front_depth_km - mean) +
                           std::fabs(d3.front_depth_km - mean)) * 0.25f;
    out.front_depth_km = mean - deviation;
    out.mean_extinction = (d0.mean_extinction + d1.mean_extinction + d2.mean_extinction +
                           d3.mean_extinction) * 0.25f;
    out.max_optical_depth = (d0.max_optical_depth + d1.max_optical_depth + d2.max_optical_depth +
                             d3.max_optical_depth) * 0.25f;
    return out;
}

CloudShadowTexel bilinear(std::span<const CloudShadowTexel> map, u32 resolution, f32 u, f32 v) {
    const f32 fx =
        std::clamp(u * static_cast<f32>(resolution) - 0.5f, 0.0f,
                   static_cast<f32>(resolution) - 1.0f);
    const f32 fy =
        std::clamp(v * static_cast<f32>(resolution) - 0.5f, 0.0f,
                   static_cast<f32>(resolution) - 1.0f);
    const u32 x0 = static_cast<u32>(fx);
    const u32 y0 = static_cast<u32>(fy);
    const u32 x1 = std::min(x0 + 1u, resolution - 1u);
    const u32 y1 = std::min(y0 + 1u, resolution - 1u);
    const f32 tx = fx - static_cast<f32>(x0);
    const f32 ty = fy - static_cast<f32>(y0);
    const auto at = [&](u32 sx, u32 sy) {
        return map[static_cast<usize>(sy) * resolution + sx];
    };
    const CloudShadowTexel& p00 = at(x0, y0);
    const CloudShadowTexel& p10 = at(x1, y0);
    const CloudShadowTexel& p01 = at(x0, y1);
    const CloudShadowTexel& p11 = at(x1, y1);
    CloudShadowTexel out;
    out.front_depth_km = (p00.front_depth_km * (1.0f - tx) + p10.front_depth_km * tx) *
                             (1.0f - ty) +
                         (p01.front_depth_km * (1.0f - tx) + p11.front_depth_km * tx) * ty;
    out.mean_extinction =
        (p00.mean_extinction * (1.0f - tx) + p10.mean_extinction * tx) * (1.0f - ty) +
        (p01.mean_extinction * (1.0f - tx) + p11.mean_extinction * tx) * ty;
    out.max_optical_depth = (p00.max_optical_depth * (1.0f - tx) + p10.max_optical_depth * tx) *
                                (1.0f - ty) +
                            (p01.max_optical_depth * (1.0f - tx) + p11.max_optical_depth * tx) *
                                ty;
    return out;
}

bool finite_direction(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// The reprojection shared by the v1 and v2 paths. VolumetricCloud.usf:2187-2192: rebuild a world
// position from the dummy near-plane depth (standard Z -> 0), then project into the previous light
// clip. A missing result means "no history for this texel", so the caller keeps the current trace.
struct Reprojected {
    bool found = false;
    CloudShadowTexel texel{};
};

Reprojected reproject_history(const CloudShadowFrame& current, const CloudShadowFrame& previous,
                              std::span<const CloudShadowTexel> history, u32 resolution, u32 x,
                              u32 y) {
    const f32 inverse_resolution = 1.0f / static_cast<f32>(resolution);
    const f32 u = (static_cast<f32>(x) + 0.5f) * inverse_resolution;
    const f32 v = (static_cast<f32>(y) + 0.5f) * inverse_resolution;
    const Vec4 clip{u * 2.0f - 1.0f, 1.0f - v * 2.0f, 0.0f, 1.0f};
    const Vec4 world_h = current.light_clip_to_world * clip;
    if (std::fabs(world_h.w) <= 1.0e-8) {
        return {};
    }
    const Vec3 world_m{world_h.x / world_h.w, world_h.y / world_h.w, world_h.z / world_h.w};
    const Vec4 prev_clip = previous.world_to_light_clip * Vec4(world_m, 1.0f);
    if (std::fabs(prev_clip.w) <= 1.0e-8) {
        return {};
    }
    const f32 prev_ndc_x = prev_clip.x / prev_clip.w;
    const f32 prev_ndc_y = prev_clip.y / prev_clip.w;
    if (std::fabs(prev_ndc_x) > 1.0f || std::fabs(prev_ndc_y) > 1.0f) {
        return {};
    }
    return {true, bilinear(history, resolution, 0.5f + 0.5f * prev_ndc_x,
                           0.5f - 0.5f * prev_ndc_y)};
}

} // namespace

bool cloud_shadow_rotation_cut(const Vec3& prev_light_direction,
                               const Vec3& curr_light_direction, f32 cos_threshold) {
    if (!finite_direction(prev_light_direction) || !finite_direction(curr_light_direction)) {
        return true;
    }
    return dot(prev_light_direction, curr_light_direction) < cos_threshold;
}

bool cloud_shadow_anchor_moved(const Vec3& prev_anchor_m, const Vec3& curr_anchor_m,
                               f32 epsilon_m2) {
    if (!finite_direction(prev_anchor_m) || !finite_direction(curr_anchor_m)) {
        return false;
    }
    return length_squared(curr_anchor_m - prev_anchor_m) > epsilon_m2;
}

f32 rebase_cloud_shadow_depth_km(f32 prev_depth_km, const Vec3& prev_light_position_m,
                                 const Vec3& prev_light_direction,
                                 const Vec3& curr_light_position_m,
                                 const Vec3& curr_light_direction) {
 // f64 re-derivation (the test oracle uses the same unit contract). Whale stores front depth in
 // km and world positions in metres, so the round trip is 1000 rather than the reference's km<->cm 100000.
    const f64 depth_m = static_cast<f64>(prev_depth_km) * 1000.0;
    const f64 world_x = static_cast<f64>(prev_light_position_m.x) +
                        static_cast<f64>(prev_light_direction.x) * depth_m;
    const f64 world_y = static_cast<f64>(prev_light_position_m.y) +
                        static_cast<f64>(prev_light_direction.y) * depth_m;
    const f64 world_z = static_cast<f64>(prev_light_position_m.z) +
                        static_cast<f64>(prev_light_direction.z) * depth_m;
    const f64 projected_m =
        (world_x - static_cast<f64>(curr_light_position_m.x)) *
            static_cast<f64>(curr_light_direction.x) +
        (world_y - static_cast<f64>(curr_light_position_m.y)) *
            static_cast<f64>(curr_light_direction.y) +
        (world_z - static_cast<f64>(curr_light_position_m.z)) *
            static_cast<f64>(curr_light_direction.z);
    return static_cast<f32>(projected_m / 1000.0);
}

std::vector<u8> cloud_shadow_half_res_new_data_mask(u32 resolution) {
    std::vector<u8> mask(static_cast<usize>(resolution) * resolution, 0);
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            if (x % 2 == 0 && y % 2 == 0) {
                mask[static_cast<usize>(y) * resolution + x] = 1;
            }
        }
    }
    return mask;
}

std::vector<CloudShadowTexel> filter_cloud_shadow_map(std::span<const CloudShadowTexel> src,
                                                      u32 src_resolution) {
    std::vector<CloudShadowTexel> out;
    if (src_resolution < 2) {
        return out;
    }
    const u32 dst_resolution = src_resolution / 2;
    out.resize(static_cast<usize>(dst_resolution) * dst_resolution);
    for (u32 y = 0; y < dst_resolution; ++y) {
        for (u32 x = 0; x < dst_resolution; ++x) {
            out[static_cast<usize>(y) * dst_resolution + x] =
                gather_quad(src, src_resolution, x, y);
        }
    }
    return out;
}

std::vector<CloudShadowTexel> filter_cloud_shadow_map_chain(std::span<const CloudShadowTexel> src,
                                                            u32 src_resolution, u32 iterations) {
    if (iterations == 0) {
        return std::vector<CloudShadowTexel>(src.begin(), src.end());
    }
    std::vector<CloudShadowTexel> current(src.begin(), src.end());
    u32 resolution = src_resolution;
    for (u32 iteration = 0; iteration < iterations; ++iteration) {
        if (resolution < 2) {
            break;
        }
        current = filter_cloud_shadow_map(current, resolution);
        resolution /= 2;
    }
    return current;
}

std::vector<CloudShadowTexel> blend_cloud_shadow_temporal(
    const CloudShadowFrame& current, std::span<const CloudShadowTexel> current_map,
    CloudShadowTemporalState& state, f32 new_frame_weight,
    const CloudShadowTemporalValidity& validity) {
    const u32 resolution = current.resolution;
    const usize texel_count = static_cast<usize>(resolution) * resolution;
    std::vector<CloudShadowTexel> out;
    if (resolution == 0 || current_map.size() != texel_count) {
        return out;
    }
    out.assign(current_map.begin(), current_map.end());

    if (!validity.enabled) {
 // ---- v1 path (default): the original body, bit-for-bit. ----
 // No valid history (first frame or a light-rotation cut): the current trace is the answer,
 // matching the reference's `PreviousDataIsValid == 0` path.
        if (!state.valid || state.history.size() != texel_count) {
            state.history = out;
            state.previous_frame = current;
            state.valid = true;
            return out;
        }

 // the reference's CVar default is 1.0, which makes `prev + 1.0 * (curr - prev)` exactly `curr`; the pass
 // therefore keeps the trace and the history is still advanced.
        const f32 weight = std::clamp(new_frame_weight, 0.0f, 1.0f);
        for (u32 y = 0; y < resolution; ++y) {
            for (u32 x = 0; x < resolution; ++x) {
                const usize index = static_cast<usize>(y) * resolution + x;
                const Reprojected reprojected = reproject_history(
                    current, state.previous_frame, state.history, resolution, x, y);
                if (!reprojected.found) {
                    continue;
                }
                const CloudShadowTexel& prev = reprojected.texel;

 // VolumetricCloud.usf:2208-2209: blend the extinction, never filter the depth.
                out[index].front_depth_km = current_map[index].front_depth_km;
                out[index].mean_extinction = std::max(
                    0.0f, prev.mean_extinction + weight * (current_map[index].mean_extinction -
                                                           prev.mean_extinction));
                out[index].max_optical_depth = std::max(
                    0.0f, prev.max_optical_depth + weight * (current_map[index].max_optical_depth -
                                                             prev.max_optical_depth));
            }
        }
        state.history = out;
        state.previous_frame = current;
        return out;
    }

 // ---- v2 path (opt-in) ----
    if (!state.valid || state.history.size() != texel_count) {
        ++state.stats.invalid_history_frames;
        state.history = out;
        state.previous_frame = current;
        state.valid = true;
        return out;
    }

 // Rotation cut: history is invalid. Modeled as a flag (the reference substitutes a black dummy texture and
 // identity matrices); the output is the current trace, which seeds the next frame's history.
    const bool rotation_cut =
        cloud_shadow_rotation_cut(state.previous_frame.light_direction, current.light_direction,
                                  validity.rotation_cut_cos);
    if (rotation_cut) {
        ++state.stats.rotation_cuts;
        ++state.stats.invalid_history_frames;
        state.history = out;
        state.previous_frame = current;
        state.valid = true;
        return out;
    }

 // Anchor move is separate from the rotation cut so a small rotation stays temporally smoothed.
    const bool anchor_moved =
        cloud_shadow_anchor_moved(state.previous_frame.look_at_m, current.look_at_m,
                                  validity.anchor_move_epsilon_m2);
    if (anchor_moved) {
        ++state.stats.anchor_rebases;
    }
    const f32 weight = std::clamp(new_frame_weight, 0.0f, 1.0f);
 // Empty (or a mismatched size) means every texel has new data: Whale's full-res trace.
    const bool all_new_data = validity.new_data_mask.size() != texel_count;
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            const usize index = static_cast<usize>(y) * resolution + x;
            const Reprojected reprojected = reproject_history(
                current, state.previous_frame, state.history, resolution, x, y);
            if (!reprojected.found) {
                continue;
            }
            const CloudShadowTexel& prev = reprojected.texel;
            if (!all_new_data && validity.new_data_mask[index] == 0) {
 // No new trace data: pure reprojected history. The anchor rebase runs before the
 // temporal blend and rewrites the history depth in the current orthographic volume.
                out[index].front_depth_km =
                    anchor_moved
                        ? rebase_cloud_shadow_depth_km(
                              prev.front_depth_km, state.previous_frame.light_position_m,
                              state.previous_frame.light_direction, current.light_position_m,
                              current.light_direction)
                        : prev.front_depth_km;
                out[index].mean_extinction = std::max(0.0f, prev.mean_extinction);
                out[index].max_optical_depth = std::max(0.0f, prev.max_optical_depth);
                continue;
            }
 // Depth is never filtered: it always comes from the current trace, even after a rebase.
            out[index].front_depth_km = current_map[index].front_depth_km;
            out[index].mean_extinction = std::max(
                0.0f, prev.mean_extinction + weight * (current_map[index].mean_extinction -
                                                       prev.mean_extinction));
            out[index].max_optical_depth = std::max(
                0.0f, prev.max_optical_depth + weight * (current_map[index].max_optical_depth -
                                                         prev.max_optical_depth));
        }
    }
    state.history = out;
    state.previous_frame = current;
    return out;
}

} // namespace whale::renderer

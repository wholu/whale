#include "strata/StrataHzb.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::renderer::strata {
namespace {

struct ScreenBox {
    bool valid = false;
    i32 x0 = 0;
    i32 y0 = 0;
    i32 x1 = 0;
    i32 y1 = 0;
    f32 nearest = 1.0f;
};

ScreenBox project_bounds(const StrataHzbPyramid& pyramid, const Mat4& view_projection, const Vec3& bounds_min,
                         const Vec3& bounds_max, const Mat4& model) {
    ScreenBox box;
    if (!pyramid.valid()) {
        return box;
    }
    // Project into the sampled-depth pixel space. With a half-resolution mip 0 this is *not*
    // pyramid.width/height; the rect is mapped down by strata_hzb_texel_rect_cpu().
    const f32 width = static_cast<f32>(pyramid.pixel_width != 0u ? pyramid.pixel_width : pyramid.width);
    const f32 height = static_cast<f32>(pyramid.pixel_height != 0u ? pyramid.pixel_height : pyramid.height);
    f32 min_x = std::numeric_limits<f32>::max();
    f32 min_y = std::numeric_limits<f32>::max();
    f32 max_x = -std::numeric_limits<f32>::max();
    f32 max_y = -std::numeric_limits<f32>::max();
    f32 nearest = std::numeric_limits<f32>::max();
    for (u32 corner = 0; corner < 8u; ++corner) {
        const Vec3 local{(corner & 1u) != 0u ? bounds_max.x : bounds_min.x,
                         (corner & 2u) != 0u ? bounds_max.y : bounds_min.y,
                         (corner & 4u) != 0u ? bounds_max.z : bounds_min.z};
        const Vec3 world = model.transform_point(local);
        const Vec4 clip = view_projection * Vec4{world.x, world.y, world.z, 1.0f};
        // A corner at or behind the near plane makes the projected rect unbounded. The
        // conservative answer is "visible"; the unfiltered cut already handled the frustum.
        if (!(clip.w > 1.0e-4f) || clip.z < 0.0f) {
            return box;
        }
        const f32 inverse = 1.0f / clip.w;
        const f32 ndc_x = clip.x * inverse;
        const f32 ndc_y = clip.y * inverse;
        const f32 ndc_z = clip.z * inverse;
        const f32 px = (ndc_x * 0.5f + 0.5f) * width;
        const f32 py = (0.5f - ndc_y * 0.5f) * height;
        min_x = std::min(min_x, px);
        max_x = std::max(max_x, px);
        min_y = std::min(min_y, py);
        max_y = std::max(max_y, py);
        nearest = std::min(nearest, ndc_z);
    }
    if (!(nearest >= 0.0f) || nearest >= 1.0f) {
        return box;
    }
    // Pixel-centre footprint: a rect that misses every centre cannot rasterize.
    const i32 px0 = static_cast<i32>(std::ceil(min_x - 0.5f));
    const i32 px1 = static_cast<i32>(std::floor(max_x - 0.5f));
    const i32 py0 = static_cast<i32>(std::ceil(min_y - 0.5f));
    const i32 py1 = static_cast<i32>(std::floor(max_y - 0.5f));
    if (px1 < px0 || py1 < py0) {
        return box;
    }
    box.x0 = std::clamp(px0, 0, static_cast<i32>(width) - 1);
    box.y0 = std::clamp(py0, 0, static_cast<i32>(height) - 1);
    box.x1 = std::clamp(px1, 0, static_cast<i32>(width) - 1);
    box.y1 = std::clamp(py1, 0, static_cast<i32>(height) - 1);
    box.nearest = nearest;
    box.valid = box.x1 >= box.x0 && box.y1 >= box.y0;
    return box;
}

f32 occlusion_bias(f32 nearest, const StrataHzbTestOptions& options) {
    return options.depth_bias + options.relative_bias * std::max(nearest, 0.0f);
}

} // namespace

u32 strata_hzb_mip0_extent(u32 full_extent, bool half_mip0) {
    if (!half_mip0) {
        return full_extent;
    }
    return std::max((full_extent + 1u) / 2u, 1u);
}

u32 strata_hzb_level_count(u32 width, u32 height) {
    if (width == 0u || height == 0u) {
        return 0u;
    }
    u32 w = width;
    u32 h = height;
    u32 levels = 1;
    while ((w > 1u || h > 1u) && levels < kStrataHzbMaxLevels) {
        w = std::max(w / 2u, 1u);
        h = std::max(h / 2u, 1u);
        ++levels;
    }
    return levels;
}

StrataHzbTexelRect strata_hzb_texel_rect_cpu(const StrataHzbPyramid& pyramid, i32 pixel_x0, i32 pixel_y0,
                                             i32 pixel_x1, i32 pixel_y1, u32 level) {
    StrataHzbTexelRect rect;
    if (!pyramid.valid() || level >= pyramid.levels.size()) {
        return rect;
    }
    const i32 full_width = static_cast<i32>(
        pyramid.pixel_width != 0u ? pyramid.pixel_width : pyramid.width);
    const i32 full_height = static_cast<i32>(
        pyramid.pixel_height != 0u ? pyramid.pixel_height : pyramid.height);
    const i32 x0 = std::clamp(pixel_x0, 0, full_width - 1);
    const i32 x1 = std::clamp(pixel_x1, 0, full_width - 1);
    const i32 y0 = std::clamp(pixel_y0, 0, full_height - 1);
    const i32 y1 = std::clamp(pixel_y1, 0, full_height - 1);
    if (x1 < x0 || y1 < y0) {
        return rect;
    }
    const StrataHzbLevel& info = pyramid.levels[level];
    // A level-l texel covers `span` pixels of the sampled depth along each axis. Mip 0 covers 2
    // pixels per texel in half mode; every coarser level doubles the span.
    const i32 span = static_cast<i32>(1u << (level + (pyramid.half_mip0 ? 1u : 0u)));
    const auto covered = [span](i32 low, i32 high, i32 extent, i32 level_extent, i32& out0,
                                i32& out1) {
        // First texel whose whole span starts at or after `low`.
        out0 = (low + span - 1) / span;
        // Last texel whose whole span ends at or before `high`. The final texel may be clipped
        // by an odd extent; it is fully covered as soon as the rect reaches the last pixel.
        out1 = (high >= extent - 1) ? level_extent - 1 : (high + 1) / span - 1;
        out1 = std::min(out1, level_extent - 1);
        return out0 <= out1 && out0 < level_extent;
    };
    if (!covered(x0, x1, full_width, static_cast<i32>(info.width), rect.x0, rect.x1) ||
        !covered(y0, y1, full_height, static_cast<i32>(info.height), rect.y0, rect.y1)) {
        return rect;
    }
    rect.valid = true;
    return rect;
}

StrataHzbPyramid strata_hzb_build_cpu(u32 width, u32 height, std::span<const f32> depth,
                                      const StrataHzbBuildOptions& options) {
    StrataHzbPyramid pyramid;
    if (width == 0u || height == 0u || depth.size() < static_cast<usize>(width) * height) {
        return pyramid;
    }
    pyramid.width = strata_hzb_mip0_extent(width, options.half_mip0);
    pyramid.height = strata_hzb_mip0_extent(height, options.half_mip0);
    pyramid.pixel_width = width;
    pyramid.pixel_height = height;
    pyramid.half_mip0 = options.half_mip0;
    const u32 level_count = strata_hzb_level_count(pyramid.width, pyramid.height);
    if (level_count == 0u) {
        return pyramid;
    }
    pyramid.levels.reserve(level_count);
    usize total = 0;
    u32 w = pyramid.width;
    u32 h = pyramid.height;
    for (u32 level = 0; level < level_count; ++level) {
        StrataHzbLevel info;
        info.width = w;
        info.height = h;
        info.offset = static_cast<u32>(total);
        pyramid.levels.push_back(info);
        total += static_cast<usize>(w) * h;
        if (w == 1u && h == 1u) {
            break;
        }
        w = std::max(w / 2u, 1u);
        h = std::max(h / 2u, 1u);
    }
    pyramid.min_depth.assign(total, 1.0f);
    pyramid.max_depth.assign(total, 0.0f);

    const StrataHzbLevel& base = pyramid.levels[0];
    // Level 0 either copies one sampled-depth texel or reduces the 2 x 2 block it covers. The
    // reduction rule is identical to the shader: complete only when all covered pixels are
    // non-empty.
    const u32 block = options.half_mip0 ? 2u : 1u;
    for (u32 y = 0; y < base.height; ++y) {
        for (u32 x = 0; x < base.width; ++x) {
            f32 minimum = 1.0f;
            f32 maximum = 0.0f;
            bool complete = true;
            for (u32 oy = 0; oy < block; ++oy) {
                for (u32 ox = 0; ox < block; ++ox) {
                    const u32 sx = std::min(x * block + ox, width - 1u);
                    const u32 sy = std::min(y * block + oy, height - 1u);
                    const f32 value = depth[static_cast<usize>(sy) * width + sx];
                    if (!(value < kStrataHzbEmptyDepth) || value < 0.0f) {
                        complete = false;
                    } else {
                        minimum = std::min(minimum, value);
                        maximum = std::max(maximum, value);
                    }
                }
            }
            if (complete) {
                const usize index = static_cast<usize>(base.offset) + static_cast<usize>(y) * base.width + x;
                pyramid.min_depth[index] = minimum;
                pyramid.max_depth[index] = maximum;
            }
        }
    }
    for (usize level = 1; level < pyramid.levels.size(); ++level) {
        const StrataHzbLevel& source = pyramid.levels[level - 1];
        const StrataHzbLevel& destination = pyramid.levels[level];
        for (u32 y = 0; y < destination.height; ++y) {
            for (u32 x = 0; x < destination.width; ++x) {
                f32 minimum = 1.0f;
                f32 maximum = 0.0f;
                bool complete = true;
                for (u32 oy = 0; oy < 2u; ++oy) {
                    for (u32 ox = 0; ox < 2u; ++ox) {
                        const u32 sx = std::min(x * 2u + ox, source.width - 1u);
                        const u32 sy = std::min(y * 2u + oy, source.height - 1u);
                        const usize index =
                            static_cast<usize>(source.offset) + static_cast<usize>(sy) * source.width + sx;
                        minimum = std::min(minimum, pyramid.min_depth[index]);
                        const f32 value = pyramid.max_depth[index];
                        if (!(value > 0.0f)) {
                            complete = false;
                        } else {
                            maximum = std::max(maximum, value);
                        }
                    }
                }
                const usize index =
                    static_cast<usize>(destination.offset) + static_cast<usize>(y) * destination.width + x;
                if (complete) {
                    pyramid.min_depth[index] = minimum;
                    pyramid.max_depth[index] = maximum;
                }
            }
        }
    }
    return pyramid;
}

StrataHzbTest strata_hzb_test_bounds_cpu(const StrataHzbPyramid& pyramid, const Mat4& view_projection,
                                         const Vec3& bounds_min, const Vec3& bounds_max, const Mat4& model,
                                         const StrataHzbTestOptions& options) {
    StrataHzbTest result;
    const ScreenBox box = project_bounds(pyramid, view_projection, bounds_min, bounds_max, model);
    if (!box.valid) {
        return result;
    }
    const f32 width =
        static_cast<f32>(pyramid.pixel_width != 0u ? pyramid.pixel_width : pyramid.width);
    const f32 height =
        static_cast<f32>(pyramid.pixel_height != 0u ? pyramid.pixel_height : pyramid.height);
    const f32 area = (static_cast<f32>(box.x1 - box.x0 + 1)) * (static_cast<f32>(box.y1 - box.y0 + 1));
    if (area > std::max(options.max_screen_area, 0.0f) * width * height) {
        return result;
    }
    const f32 bias = occlusion_bias(box.nearest, options);

    u32 chosen = 0;
    bool have_choice = false;
    for (u32 level = 0; level < pyramid.levels.size(); ++level) {
        const StrataHzbTexelRect rect =
            strata_hzb_texel_rect_cpu(pyramid, box.x0, box.y0, box.x1, box.y1, level);
        if (!rect.valid) {
            break;
        }
        const u64 count = static_cast<u64>(rect.x1 - rect.x0 + 1) * (rect.y1 - rect.y0 + 1);
        if (count > options.max_cells) {
            continue;
        }
        chosen = level;
        have_choice = true;
    }
    if (!have_choice) {
        return result;
    }

    for (i32 level = static_cast<i32>(chosen); level >= 0; --level) {
        const StrataHzbLevel& info = pyramid.levels[static_cast<usize>(level)];
        const StrataHzbTexelRect rect = strata_hzb_texel_rect_cpu(
            pyramid, box.x0, box.y0, box.x1, box.y1, static_cast<u32>(level));
        if (!rect.valid) {
            break;
        }
        const u64 count = static_cast<u64>(rect.x1 - rect.x0 + 1) * (rect.y1 - rect.y0 + 1);
        if (count > options.max_cells) {
            break;
        }
        bool all_occluding = true;
        for (i32 y = rect.y0; y <= rect.y1 && all_occluding; ++y) {
            for (i32 x = rect.x0; x <= rect.x1; ++x) {
                const usize index = static_cast<usize>(info.offset) +
                                    static_cast<usize>(y) * info.width + static_cast<usize>(x);
                const f32 maximum = pyramid.max_depth[index];
                if (!(maximum > 0.0f) || !(box.nearest > maximum + bias)) {
                    all_occluding = false;
                    break;
                }
            }
        }
        if (all_occluding) {
            result.occluded = true;
            result.level = static_cast<u32>(level);
            result.cells = static_cast<u32>(count);
            return result;
        }
    }
    return result;
}

bool strata_hzb_filter_cut_cpu(const asset::StrataAsset& strata, const asset::StrataCut& cut,
                               const StrataHzbPyramid& pyramid, const asset::StrataView& view,
                               asset::StrataCut& out, StrataHzbFilterStats* stats,
                               const StrataHzbTestOptions& options, std::vector<u32>* rejected) {
    out.clusters.clear();
    out.triangle_count = 0;
    out.max_error_px = 0.0f;
    if (rejected != nullptr) {
        rejected->clear();
    }
    if (stats != nullptr) {
        *stats = {};
        stats->tested = static_cast<u32>(cut.clusters.size());
    }
    if (!pyramid.valid()) {
        out = cut;
        return true;
    }
    out.clusters.reserve(cut.clusters.size());
    for (const u32 index : cut.clusters) {
        if (index >= strata.clusters.size()) {
            return false;
        }
        const asset::StrataCluster& cluster = strata.clusters[index];
        const Vec3 minimum{cluster.bounds_min[0], cluster.bounds_min[1], cluster.bounds_min[2]};
        const Vec3 maximum{cluster.bounds_max[0], cluster.bounds_max[1], cluster.bounds_max[2]};
        const StrataHzbTest test =
            strata_hzb_test_bounds_cpu(pyramid, view.view_projection, minimum, maximum, view.model, options);
        if (stats != nullptr) {
            stats->cells += test.cells;
        }
        if (test.occluded) {
            if (stats != nullptr) {
                ++stats->rejected;
            }
            if (rejected != nullptr) {
                rejected->push_back(index);
            }
            continue;
        }
        out.clusters.push_back(index);
        out.triangle_count += cluster.index_count / 3u;
        out.max_error_px =
            std::max(out.max_error_px,
                     asset::projected_cluster_error_px(cluster, view.eye, view.forward, view.viewport_height,
                                                       view.tan_half_fov_y, view.near_plane, view.model));
    }
    return true;
}

bool strata_hzb_repair_cut_cpu(const asset::StrataAsset& strata, std::span<const u32> rejected,
                               const StrataHzbPyramid& current, const asset::StrataView& view,
                               asset::StrataCut& out, StrataHzbRepairStats* stats,
                               const StrataHzbTestOptions& options) {
    out.clusters.clear();
    out.triangle_count = 0;
    out.max_error_px = 0.0f;
    if (stats != nullptr) {
        *stats = {};
        stats->tested = static_cast<u32>(rejected.size());
    }
    if (!current.valid()) {
        if (stats != nullptr) {
            stats->still_rejected = static_cast<u32>(rejected.size());
        }
        return true;
    }
    out.clusters.reserve(rejected.size());
    for (const u32 index : rejected) {
        if (index >= strata.clusters.size()) {
            return false;
        }
        const asset::StrataCluster& cluster = strata.clusters[index];
        const Vec3 minimum{cluster.bounds_min[0], cluster.bounds_min[1], cluster.bounds_min[2]};
        const Vec3 maximum{cluster.bounds_max[0], cluster.bounds_max[1], cluster.bounds_max[2]};
        const StrataHzbTest test =
            strata_hzb_test_bounds_cpu(current, view.view_projection, minimum, maximum, view.model, options);
        if (stats != nullptr) {
            stats->cells += test.cells;
        }
        if (test.occluded) {
            if (stats != nullptr) {
                ++stats->still_rejected;
            }
            continue;
        }
        if (stats != nullptr) {
            ++stats->restored;
        }
        out.clusters.push_back(index);
        out.triangle_count += cluster.index_count / 3u;
        out.max_error_px =
            std::max(out.max_error_px,
                     asset::projected_cluster_error_px(cluster, view.eye, view.forward, view.viewport_height,
                                                       view.tan_half_fov_y, view.near_plane, view.model));
    }
    return true;
}

bool strata_hzb_frame_cpu(const asset::StrataAsset& strata, const asset::StrataCut& cut,
                          const StrataHzbPyramid& previous, const StrataHzbPyramid& current,
                          const asset::StrataView& view, asset::StrataCut& main_out,
                          asset::StrataCut& repair_out, StrataHzbFrameStats* stats,
                          const StrataHzbTestOptions& options) {
    if (stats != nullptr) {
        *stats = {};
    }
    std::vector<u32> rejected;
    StrataHzbFilterStats filter_stats;
    if (!strata_hzb_filter_cut_cpu(strata, cut, previous, view, main_out, &filter_stats, options,
                                   &rejected)) {
        return false;
    }
    StrataHzbRepairStats repair_stats;
    if (!strata_hzb_repair_cut_cpu(strata, rejected, current, view, repair_out, &repair_stats,
                                   options)) {
        return false;
    }
    if (stats != nullptr) {
        stats->tested = filter_stats.tested;
        stats->pre_repair_rejected = filter_stats.rejected;
        stats->repaired = repair_stats.restored;
        stats->still_rejected = repair_stats.still_rejected;
        stats->final_visible =
            static_cast<u32>(main_out.clusters.size() + repair_out.clusters.size());
        stats->cells = filter_stats.cells + repair_stats.cells;
    }
    return true;
}

bool strata_hzb_view_compatible_cpu(const StrataHzbViewStamp& previous, const StrataHzbViewStamp& current,
                                    f32 max_distance, f32 max_angle_radians) {
    if (previous.width != current.width || previous.height != current.height) {
        return false;
    }
    if (!(previous.near_plane > 0.0f) ||
        std::abs(previous.near_plane - current.near_plane) > previous.near_plane * 1.0e-3f) {
        return false;
    }
    if (std::abs(previous.tan_half_fov_y - current.tan_half_fov_y) >
        std::max(previous.tan_half_fov_y, 1.0e-3f) * 1.0e-3f) {
        return false;
    }
    const Vec3 delta = current.eye - previous.eye;
    if (std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z) > max_distance) {
        return false;
    }
    Vec3 previous_forward = previous.forward;
    Vec3 current_forward = current.forward;
    const f32 previous_length =
        std::sqrt(previous_forward.x * previous_forward.x + previous_forward.y * previous_forward.y +
                  previous_forward.z * previous_forward.z);
    const f32 current_length =
        std::sqrt(current_forward.x * current_forward.x + current_forward.y * current_forward.y +
                  current_forward.z * current_forward.z);
    if (!(previous_length > 1.0e-6f) || !(current_length > 1.0e-6f)) {
        return false;
    }
    previous_forward = previous_forward * (1.0f / previous_length);
    current_forward = current_forward * (1.0f / current_length);
    const f32 cosine = dot(previous_forward, current_forward);
    return cosine >= std::cos(max_angle_radians);
}

} // namespace whale::renderer::strata

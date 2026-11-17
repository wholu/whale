#include "whale/renderer/Foliage.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace whale::renderer {
namespace {

u32 hash_u32(u32 value) {
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

u32 hash_combine(u32 a, u32 b, u32 c, u32 d) {
    u32 value = a * 0x9e3779b9u;
    value ^= hash_u32(b + 0x85ebca6bu);
    value ^= hash_u32(c + 0xc2b2ae35u);
    value ^= hash_u32(d + 0x27d4eb2fu);
    return hash_u32(value);
}

f32 hash_unit(u32 value) {
    return static_cast<f32>(value & 0x00ffffffu) / 16777216.0f;
}

f32 splat_channel(const Vec4& weights, u32 channel) {
    switch (channel) {
    case 0:
        return weights.x;
    case 1:
        return weights.y;
    case 2:
        return weights.z;
    default:
        return weights.w;
    }
}

struct Candidate {
    FoliageInstance instance;
    u32 cell = 0;
};

} // namespace

FoliageSettings default_foliage_settings() {
    FoliageSettings settings;
    settings.seed = 1337;
    settings.cell_size = 64;
    settings.density_scale = 1.0f;
    settings.target_instances = 50000;
    settings.max_instances = 50000;

    FoliageType& grass = settings.types[0];
    grass.tint = Vec4{0.32f, 0.56f, 0.23f, 1.0f};
    grass.density_per_100m2 = 6.0f;
    grass.min_scale = 0.55f;
    grass.max_scale = 1.15f;
    grass.max_distance = 190.0f;
    grass.wind_strength = 0.20f;
    grass.max_slope_cos = 0.80f;
    grass.layer_threshold = 0.18f;
    grass.sink = 0.04f;
    grass.preferred_layer = 0;

    FoliageType& bush = settings.types[1];
    bush.tint = Vec4{0.21f, 0.42f, 0.17f, 1.0f};
    bush.density_per_100m2 = 2.0f;
    bush.min_scale = 0.80f;
    bush.max_scale = 1.55f;
    bush.max_distance = 260.0f;
    bush.wind_strength = 0.12f;
    bush.max_slope_cos = 0.68f;
    bush.layer_threshold = 0.22f;
    bush.sink = 0.08f;
    bush.preferred_layer = 0;

    FoliageType& tree = settings.types[2];
    tree.tint = Vec4{0.15f, 0.33f, 0.13f, 1.0f};
    tree.density_per_100m2 = 1.0f;
    tree.min_scale = 2.20f;
    tree.max_scale = 4.20f;
    tree.max_distance = 560.0f;
    tree.wind_strength = 0.08f;
    tree.max_slope_cos = 0.60f;
    tree.layer_threshold = 0.26f;
    tree.sink = 0.20f;
    tree.preferred_layer = 0;

    FoliageType& flower = settings.types[3];
    flower.tint = Vec4{0.88f, 0.68f, 0.30f, 1.0f};
    flower.density_per_100m2 = 0.8f;
    flower.min_scale = 0.25f;
    flower.max_scale = 0.55f;
    flower.max_distance = 90.0f;
    flower.wind_strength = 0.30f;
    flower.max_slope_cos = 0.84f;
    flower.layer_threshold = 0.16f;
    flower.sink = 0.02f;
    flower.preferred_layer = 0;

    return settings;
}

bool FoliageField::create(const Landscape& landscape, const FoliageSettings& settings) {
    instances_.clear();
    cells_.clear();
    ranges_.clear();
    cells_x_ = 0;
    cells_z_ = 0;
    settings_ = settings;

    if (!landscape.valid() || settings_.cell_size == 0 || settings_.max_instances == 0) {
        return false;
    }

    const f32 cell_size = static_cast<f32>(settings_.cell_size);
    const f32 size_x = landscape.total_size_x();
    const f32 size_z = landscape.total_size_z();
    cells_x_ = std::max(1u, static_cast<u32>(std::ceil(size_x / cell_size)));
    cells_z_ = std::max(1u, static_cast<u32>(std::ceil(size_z / cell_size)));
    const Vec3 origin = landscape.desc().origin;
    const f32 cell_area = cell_size * cell_size;

    std::vector<Candidate> candidates;
    candidates.reserve(static_cast<usize>(settings_.max_instances) * 2);

    for (u32 cell_z = 0; cell_z < cells_z_; ++cell_z) {
        for (u32 cell_x = 0; cell_x < cells_x_; ++cell_x) {
            const u32 cell_index = cell_z * cells_x_ + cell_x;
            const f32 cell_min_x = origin.x + static_cast<f32>(cell_x) * cell_size;
            const f32 cell_min_z = origin.z + static_cast<f32>(cell_z) * cell_size;
            for (u32 type_index = 0; type_index < kFoliageTypeCount; ++type_index) {
                const FoliageType& type = settings_.types[type_index];
                const f32 expected = type.density_per_100m2 * (cell_area / 100.0f) * settings_.density_scale;
                if (expected <= 0.0f) {
                    continue;
                }
                const u32 grid = std::max(1u, static_cast<u32>(std::ceil(std::sqrt(expected))));
                const f32 sub_cell = cell_size / static_cast<f32>(grid);
                const f32 probability = expected / static_cast<f32>(grid * grid);
                for (u32 gy = 0; gy < grid; ++gy) {
                    for (u32 gx = 0; gx < grid; ++gx) {
                        const u32 drop_hash = hash_combine(cell_x, cell_z, type_index, gy * 131u + gx);
                        if (hash_unit(drop_hash) >= probability) {
                            continue;
                        }
                        const f32 jitter_x = hash_unit(hash_combine(drop_hash, 1u, type_index, gy));
                        const f32 jitter_z = hash_unit(hash_combine(drop_hash, 2u, type_index, gx));
                        const f32 world_x = cell_min_x + (static_cast<f32>(gx) + jitter_x) * sub_cell;
                        const f32 world_z = cell_min_z + (static_cast<f32>(gy) + jitter_z) * sub_cell;
                        if (!landscape.contains(world_x, world_z)) {
                            continue;
                        }
                        const Vec3 normal = landscape.normal_at(world_x, world_z);
                        if (normal.y < type.max_slope_cos) {
                            continue;
                        }
                        const Vec4 weights = landscape.splat_at(world_x, world_z);
                        if (splat_channel(weights, type.preferred_layer) < type.layer_threshold) {
                            continue;
                        }

                        const u32 place_hash = hash_combine(drop_hash, static_cast<u32>(world_x * 16.0f),
                                                            static_cast<u32>(world_z * 16.0f), type_index);
                        const f32 scale_unit = hash_unit(hash_combine(place_hash, 3u, 0u, 0u));
                        const f32 yaw_unit = hash_unit(hash_combine(place_hash, 4u, 0u, 0u));
                        const f32 phase_unit = hash_unit(hash_combine(place_hash, 5u, 0u, 0u));
                        const f32 tint_unit = hash_unit(hash_combine(place_hash, 6u, 0u, 0u));

                        FoliageInstance instance;
                        instance.position =
                            Vec3{world_x, landscape.height_at(world_x, world_z) - type.sink, world_z};
                        instance.scale = lerp(type.min_scale, type.max_scale, scale_unit);
                        instance.yaw = yaw_unit * kTwoPi;
                        instance.phase = phase_unit * kTwoPi;
                        instance.type = type_index;
                        instance.seed = place_hash;
                        const f32 brightness = 0.84f + tint_unit * 0.32f;
                        instance.tint = Vec4{type.tint.x * brightness, type.tint.y * brightness,
                                             type.tint.z * brightness, 1.0f};
                        instance.params =
                            Vec4{type.max_distance * 0.72f, type.max_distance, type.wind_strength, 0.0f};

                        candidates.push_back({instance, cell_index});
                        if (candidates.size() >= static_cast<usize>(settings_.max_instances) * 4) {
                            break;
                        }
                    }
                    if (candidates.size() >= static_cast<usize>(settings_.max_instances) * 4) {
                        break;
                    }
                }
                if (candidates.size() >= static_cast<usize>(settings_.max_instances) * 4) {
                    break;
                }
            }
            if (candidates.size() >= static_cast<usize>(settings_.max_instances) * 4) {
                break;
            }
        }
        if (candidates.size() >= static_cast<usize>(settings_.max_instances) * 4) {
            break;
        }
    }

    if (candidates.empty()) {
        return false;
    }

    // Deterministic target trim: walk the candidate list with an even stride. The scatter order
    // is cell/type/sub-cell, so the stride preserves spatial coverage instead of cutting off
    // the last rows of the terrain.
    std::vector<Candidate> selected;
    const usize cap = static_cast<usize>(settings_.max_instances);
    const usize requested = settings_.target_instances == 0
                                ? std::min<usize>(candidates.size(), cap)
                                : std::min<usize>(settings_.target_instances, candidates.size());
    const usize target = std::min(requested, cap);
    selected.reserve(target);
    for (usize index = 0; index < target; ++index) {
        const usize source = (index * candidates.size()) / target;
        selected.push_back(candidates[source]);
    }

    std::sort(selected.begin(), selected.end(), [](const Candidate& a, const Candidate& b) {
        if (a.cell != b.cell) {
            return a.cell < b.cell;
        }
        if (a.instance.type != b.instance.type) {
            return a.instance.type < b.instance.type;
        }
        if (a.instance.seed != b.instance.seed) {
            return a.instance.seed < b.instance.seed;
        }
        return a.instance.position.z < b.instance.position.z;
    });

    instances_.reserve(selected.size());
    for (const Candidate& candidate : selected) {
        instances_.push_back(candidate.instance);
    }

    cells_.resize(static_cast<usize>(cells_x_) * cells_z_);
    for (u32 cell_z = 0; cell_z < cells_z_; ++cell_z) {
        for (u32 cell_x = 0; cell_x < cells_x_; ++cell_x) {
            FoliageCell& cell = cells_[cell_z * cells_x_ + cell_x];
            cell.x = cell_x;
            cell.z = cell_z;
            cell.bounds = AABB{};
        }
    }
    for (const FoliageInstance& instance : instances_) {
        const i32 cell_x = std::clamp(static_cast<i32>((instance.position.x - origin.x) / cell_size), 0,
                                      static_cast<i32>(cells_x_) - 1);
        const i32 cell_z = std::clamp(static_cast<i32>((instance.position.z - origin.z) / cell_size), 0,
                                      static_cast<i32>(cells_z_) - 1);
        FoliageCell& cell = cells_[static_cast<usize>(cell_z) * cells_x_ + cell_x];
        const f32 radius = std::max(0.25f, instance.scale * 0.65f);
        cell.bounds.expand(
            Vec3{instance.position.x - radius, instance.position.y - 0.3f, instance.position.z - radius});
        cell.bounds.expand(Vec3{instance.position.x + radius, instance.position.y + instance.scale,
                                instance.position.z + radius});
    }

    const auto cell_index_of = [&](const FoliageInstance& instance) {
        const i32 cell_x = std::clamp(static_cast<i32>((instance.position.x - origin.x) / cell_size), 0,
                                      static_cast<i32>(cells_x_) - 1);
        const i32 cell_z = std::clamp(static_cast<i32>((instance.position.z - origin.z) / cell_size), 0,
                                      static_cast<i32>(cells_z_) - 1);
        return static_cast<u32>(cell_z) * cells_x_ + static_cast<u32>(cell_x);
    };

    // A cell with no instances keeps an invalid AABB; the cull loop rejects it naturally.
    for (usize index = 0; index < instances_.size();) {
        const u32 cell = cell_index_of(instances_[index]);
        usize end = index + 1;
        f32 max_distance = 0.0f;
        while (end < instances_.size() && cell_index_of(instances_[end]) == cell) {
            max_distance = std::max(max_distance, instances_[end].params.y);
            ++end;
        }
        max_distance = std::max(max_distance, instances_[index].params.y);
        FoliageRange range;
        range.cell = cell;
        range.first_instance = static_cast<u32>(index);
        range.instance_count = static_cast<u32>(end - index);
        range.max_distance = max_distance;
        ranges_.push_back(range);
        index = end;
    }

    return true;
}

FoliageCullResult FoliageField::cull(const Frustum& frustum, const Vec3& camera_position,
                                     f32 density_scale) const {
    const auto start = std::chrono::steady_clock::now();
    FoliageCullResult result;
    result.total_instances = instance_count();
    result.draws.reserve(ranges_.size());
    const f32 safe_density = clamp(density_scale, 0.0f, 1.0f);

    for (const FoliageRange& range : ranges_) {
        if (range.cell >= cells_.size()) {
            continue;
        }
        const FoliageCell& cell = cells_[range.cell];
        if (!cell.bounds.is_valid() || !frustum.intersects(cell.bounds)) {
            result.culled_instances += range.instance_count;
            continue;
        }
        const Vec3 centre = cell.bounds.center();
        const f32 distance = length(centre - camera_position);
        const f32 radius = length(cell.bounds.extents());
        if ((distance - radius) > range.max_distance) {
            result.culled_instances += range.instance_count;
            continue;
        }
        // Density is a coarse per-range selector: it can thin whole tiles without breaking the
        // contiguous instance run that the instanced draw consumes. Fine-grained density is
        // controlled by the scatter density at build time.
        if (safe_density < 1.0f) {
            const f32 roll = hash_unit(hash_combine(cell.x, cell.z, 0u, settings_.seed));
            if (roll > safe_density) {
                result.culled_instances += range.instance_count;
                continue;
            }
        }

        FoliageDraw draw;
        draw.cell_x = cell.x;
        draw.cell_z = cell.z;
        draw.first_instance = range.first_instance;
        draw.instance_count = range.instance_count;
        draw.distance = distance;
        // Adjacent visible cells are contiguous in the instance buffer. Merging them keeps the
        // draw count low when the whole terrain is in view (a top-down camera would otherwise
        // issue one draw per cell).
        if (!result.draws.empty()) {
            FoliageDraw& previous = result.draws.back();
            if (previous.first_instance + previous.instance_count == draw.first_instance) {
                previous.instance_count += draw.instance_count;
                previous.distance = std::min(previous.distance, draw.distance);
                result.visible_instances += range.instance_count;
                continue;
            }
        }
        result.visible_instances += range.instance_count;
        result.draws.push_back(draw);
    }

    const auto end = std::chrono::steady_clock::now();
    result.cull_ms = std::chrono::duration<f64, std::milli>(end - start).count();
    return result;
}

FoliageMesh build_foliage_quad_mesh() {
    FoliageMesh mesh;
    mesh.vertices = {
        // Quad facing +Z.
        FoliageVertex{{-0.5f, 0.0f, 0.0f}, Vec3::unit_y(), {0.0f, 0.0f}},
        FoliageVertex{{0.5f, 0.0f, 0.0f}, Vec3::unit_y(), {1.0f, 0.0f}},
        FoliageVertex{{0.5f, 1.0f, 0.0f}, Vec3::unit_y(), {1.0f, 1.0f}},
        FoliageVertex{{-0.5f, 1.0f, 0.0f}, Vec3::unit_y(), {0.0f, 1.0f}},
        // Quad facing +X, perpendicular to the first.
        FoliageVertex{{0.0f, 0.0f, -0.5f}, Vec3::unit_y(), {0.0f, 0.0f}},
        FoliageVertex{{0.0f, 0.0f, 0.5f}, Vec3::unit_y(), {1.0f, 0.0f}},
        FoliageVertex{{0.0f, 1.0f, 0.5f}, Vec3::unit_y(), {1.0f, 1.0f}},
        FoliageVertex{{0.0f, 1.0f, -0.5f}, Vec3::unit_y(), {0.0f, 1.0f}},
    };
    mesh.indices = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    return mesh;
}

} // namespace whale::renderer

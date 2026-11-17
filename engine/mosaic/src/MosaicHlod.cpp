#include "whale/mosaic/MosaicHlod.h"

#include "whale/scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <utility>

namespace whale {

namespace {

// Exact AABB of a local box after an affine transform. Eight corners keep a
// rotated or non-uniformly scaled actor from under-reporting its world extent.
[[nodiscard]] AABB transform_bounds(const AABB& local, const Mat4& transform) {
    if (!local.is_valid()) {
        return AABB{};
    }
    AABB result;
    for (u32 corner = 0; corner < 8; ++corner) {
        const Vec3 point{(corner & 1u) != 0 ? local.max.x : local.min.x,
                         (corner & 2u) != 0 ? local.max.y : local.min.y,
                         (corner & 4u) != 0 ? local.max.z : local.min.z};
        result.expand(transform.transform_point(point));
    }
    return result;
}

// World-space bounds of the unit box after `transform` (conservative under
// rotation because it sums the absolute axis contributions).
[[nodiscard]] AABB unit_box_at(const Mat4& transform) {
    const Vec3 center = transform.transform_point(Vec3::zero());
    const Vec3 axis_x = transform.transform_direction(Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 axis_y = transform.transform_direction(Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 axis_z = transform.transform_direction(Vec3{0.0f, 0.0f, 1.0f});
    const Vec3 extents{0.5f * (std::fabs(axis_x.x) + std::fabs(axis_y.x) + std::fabs(axis_z.x)),
                       0.5f * (std::fabs(axis_x.y) + std::fabs(axis_y.y) + std::fabs(axis_z.y)),
                       0.5f * (std::fabs(axis_x.z) + std::fabs(axis_y.z) + std::fabs(axis_z.z))};
    if (!(extents.x > 0.0f) || !(extents.y > 0.0f) || !(extents.z > 0.0f)) {
        return AABB::from_center_extents(center, Vec3{0.5f, 0.5f, 0.5f});
    }
    return AABB::from_center_extents(center, extents);
}

// Renderable bounds are authored in the actor's local space. A parented actor
// must contribute its full world transform, otherwise a proxy built from its
// children lands at the local offset instead of the streamed position.
[[nodiscard]] AABB entity_bounds(Scene& scene, Entity entity) {
    const Mat4 world = scene.transforms().world_matrix(entity);
    const RenderableComponent* renderable = scene.registry().try_get<RenderableComponent>(entity);
    if (renderable != nullptr && renderable->bounds.is_valid()) {
        const AABB bounds = transform_bounds(renderable->bounds, world);
        if (bounds.is_valid()) {
            return bounds;
        }
    }
    if (scene.registry().has<TransformComponent>(entity)) {
        return unit_box_at(world);
    }
    return AABB::from_center_extents(Vec3::zero(), Vec3{0.5f, 0.5f, 0.5f});
}

} // namespace

MosaicHlod::MosaicHlod(MosaicHlodConfig config) {
    set_config(config);
    handoff_.set_switch_settings(scene::HlodSwitchSettings{config_.fade_seconds, 0.1f});
}

void MosaicHlod::set_config(const MosaicHlodConfig& config) {
    config_ = config;
    config_.near_transition_m = std::max(config_.near_transition_m, 1.0f);
    config_.far_transition_m = std::max(config_.far_transition_m, config_.near_transition_m);
    config_.fade_seconds = std::clamp(config_.fade_seconds, 0.0f, 1.0f);
    config_.far_group_cells = std::clamp(config_.far_group_cells, 1u, 32u);
    handoff_.set_switch_settings(scene::HlodSwitchSettings{config_.fade_seconds, 0.1f});
    handoff_.set_transition_measure(config_.nearest_point_transition
                                        ? scene::HlodTransitionMeasure::NearestPoint
                                        : scene::HlodTransitionMeasure::Centre);
}

void MosaicHlod::reset() {
    handoff_.reset();
    proxy_by_cell_.clear();
    stats_ = {};
}

u32 MosaicHlod::proxy_for_cell(const CellCoord& cell) const {
    const auto found = proxy_by_cell_.find(cell);
    return found == proxy_by_cell_.end() ? scene::kInvalidHlodId : found->second;
}

void MosaicHlod::update(Scene& scene, const Mosaic& partition, const Vec3& camera,
                                i32 cell_radius, f32 dt) {
    if (!config_.enabled) {
        reset();
        return;
    }

    const CellGrid& grid = partition.grid();
    const CellCoord camera_cell = grid.cell_at(camera);
    std::vector<CellCoord> cells =
        grid.contains(camera_cell) ? grid.cells_in_radius(camera_cell, std::max(cell_radius, 0))
                                   : std::vector<CellCoord>{};

    std::vector<scene::HlodSourceItem> sources;
    std::map<CellCoord, std::vector<u32>> cell_sources;
    std::map<CellCoord, AABB> cell_source_bounds;
    u32 next_source_id = 0;
    for (const CellCoord& cell : cells) {
        if (!partition.is_loaded(cell)) {
            continue;
        }
        std::vector<Entity> entities = partition.owned_entities(cell);
        std::sort(entities.begin(), entities.end());
        for (const Entity entity : entities) {
            if (!scene.registry().valid(entity) || scene.registry().has<HiddenTag>(entity)) {
                continue;
            }
            scene::HlodSourceItem source;
            source.id = next_source_id++;
            source.entity = entity;
            const RenderableComponent* renderable = scene.registry().try_get<RenderableComponent>(entity);
            source.mesh = renderable != nullptr ? renderable->mesh : 0u;
            source.material = renderable != nullptr ? renderable->material : 0u;
            source.bounds = entity_bounds(scene, entity);
            sources.push_back(source);
            cell_sources[cell].push_back(source.id);
            cell_source_bounds[cell].expand(source.bounds);
        }
    }

    // One near proxy per visible cell. Cells with no resident sources still get
    // a proxy so the unloaded ring keeps a coarse representation.
    std::vector<scene::HlodProxy> proxies;
    std::map<CellCoord, u32> near_index_by_cell;
    std::map<std::pair<i32, i32>, std::vector<u32>> far_groups;
    u32 next_proxy_id = 0;
    std::size_t fallback_proxies = 0;

    for (const CellCoord& cell : cells) {
        const bool resident = partition.is_loaded(cell);
        const CellLod lod = partition.lod_level(cell);
        scene::HlodProxy proxy;
        proxy.id = next_proxy_id++;
        proxy.level = 0;
        proxy.bounds = grid.cell_bounds(cell);
        if (const auto found = cell_source_bounds.find(cell); found != cell_source_bounds.end()) {
            proxy.bounds.expand(found->second);
        }
        // Synthetic coarse mesh id. R6 supplies the real cooked `.kmesh` and
        // replaces this with the uploaded proxy handle; the renderer skips
        // mesh 0, which is only used when a cell has no geometry.
        proxy.mesh = 0x80000000u | (static_cast<u32>(cell.x) << 12u) | static_cast<u32>(cell.z);
        proxy.material = 0;
        // LOD fallback: a fine cell that is not resident (source missing,
        // budget-deferred, or still in flight) engages its coarse proxy at any
        // distance. Otherwise the distance transition still applies.
        // A missing/deferred fine cell inside the cell-proxy range engages its
        // per-cell proxy immediately. A Group-tier cell keeps the normal near
        // transition so the far parent group takes over beyond the far
        // breakpoint instead of drawing the per-cell proxy at world distance.
        const bool fallback =
            config_.fallback_missing_fine && !resident && lod == CellLod::Coarse;
        proxy.transition_distance = fallback ? 0.0f : config_.near_transition_m;
        if (fallback) {
            ++fallback_proxies;
        }
        proxy.collision.bounds = proxy.bounds;
        proxy.collision.layer = 0;
        proxy.collision.enabled = true;
        proxy.resident = true; // metadata proxy is always available in v1
        if (const auto found = cell_sources.find(cell); found != cell_sources.end()) {
            proxy.sources = found->second;
        }
        near_index_by_cell[cell] = static_cast<u32>(proxies.size());
        proxies.push_back(std::move(proxy));

        const i32 group = static_cast<i32>(config_.far_group_cells);
        const auto key = std::make_pair(cell.x / group, cell.z / group);
        far_groups[key].push_back(static_cast<u32>(proxies.size() - 1));
    }

    // Far proxies: union of the near proxies in one 4 x 4 group. Parent links
    // must point at a level-1 proxy, so they are patched after the ids exist.
    std::map<std::pair<i32, i32>, u32> far_id_by_group;
    for (const auto& [key, near_indices] : far_groups) {
        scene::HlodProxy far;
        far.id = next_proxy_id++;
        far.level = 1;
        far.transition_distance = config_.far_transition_m;
        far.material = 0;
        far.mesh = 0x90000000u | (static_cast<u32>(key.first) << 12u) |
                   static_cast<u32>(key.second);
        far.resident = true;
        far.collision.layer = 1;
        bool bounds_valid = false;
        for (const u32 near_index : near_indices) {
            far.bounds.expand(proxies[near_index].bounds);
            bounds_valid = true;
            far.sources.insert(far.sources.end(), proxies[near_index].sources.begin(),
                               proxies[near_index].sources.end());
            proxies[near_index].parent = far.id;
        }
        far.collision.bounds = far.bounds;
        far.collision.enabled = bounds_valid;
        far_id_by_group[key] = far.id;
        proxies.push_back(std::move(far));
    }
    (void)near_index_by_cell;

    proxy_by_cell_.clear();
    for (const auto& [cell, index] : near_index_by_cell) {
        proxy_by_cell_[cell] = proxies[index].id;
    }

    stats_.source_items = sources.size();
    stats_.cell_proxies = near_index_by_cell.size();
    stats_.far_proxies = far_groups.size();
    stats_.fallback_proxies = fallback_proxies;

    if (!handoff_.set_scene(sources, proxies)) {
        // Invalid topology (duplicate ids, bad parent) leaves the handoff empty
        // so the renderer falls back to drawing sources directly.
        stats_.draws = 0;
        stats_.source_draws = 0;
        stats_.proxy_draws = 0;
        return;
    }
    handoff_.update(camera, dt);

    stats_.draws = handoff_.frame().draws.size();
    stats_.source_draws = 0;
    stats_.proxy_draws = 0;
    for (const scene::HlodDraw& draw : handoff_.frame().draws) {
        if (draw.proxy) {
            ++stats_.proxy_draws;
        } else {
            ++stats_.source_draws;
        }
    }
}

} // namespace whale

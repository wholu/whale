#include "umbra/PagedShadowMap.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::renderer::umbra {
namespace {

constexpr f32 kMinDirectionLengthSquared = 1.0e-8f;

[[nodiscard]] Vec3 safe_light_direction(const Vec3& direction) {
    if (length_squared(direction) < kMinDirectionLengthSquared) {
        return {0.0f, -1.0f, 0.0f};
    }
    return normalize(direction);
}

// Eight world-space corners of the camera sub-frustum used to mark receiver pages.
void camera_frustum_corners(const ShadowCameraView& camera, f32 near_plane, f32 far_plane,
                            Vec3 (&corners)[8]) {
    const Vec3 forward = normalize(camera.forward);
    const Vec3 right = normalize(camera.right);
    const Vec3 up = normalize(camera.up);
    const f32 aspect = camera.aspect > 0.0f ? camera.aspect : 1.0f;
    usize index = 0;
    for (const f32 distance : {near_plane, far_plane}) {
        const f32 half_h = distance * camera.tan_half_fov_y;
        const f32 half_w = half_h * aspect;
        const Vec3 center = camera.position + forward * distance;
        corners[index++] = center - right * half_w - up * half_h;
        corners[index++] = center + right * half_w - up * half_h;
        corners[index++] = center - right * half_w + up * half_h;
        corners[index++] = center + right * half_w + up * half_h;
    }
}

void aabb_corners(const AABB& box, Vec3 (&corners)[8]) {
    usize index = 0;
    for (const f32 z : {box.min.z, box.max.z}) {
        for (const f32 y : {box.min.y, box.max.y}) {
            for (const f32 x : {box.min.x, box.max.x}) {
                corners[index++] = {x, y, z};
            }
        }
    }
}

[[nodiscard]] u32 clamp_page(f32 value, u32 pages) {
    const i32 page = static_cast<i32>(std::floor(value));
    return static_cast<u32>(std::clamp(page, 0, static_cast<i32>(pages) - 1));
}

} // namespace

bool UmbraConfig::valid() const {
    if (physical_pages == 0 || physical_pages > kMaxPhysicalPages) {
        return false;
    }
    if (page_size == 0 || page_size > 512) {
        return false;
    }
    if (pages_per_level_axis != kPagesPerLevelAxis) {
        return false;
    }
    if (near_levels == 0 || far_levels == 0 || level_count() > kMaxLevels) {
        return false;
    }
    if (!(near_first_extent > 0.0f) || !(max_distance > 0.0f)) {
        return false;
    }
    if (!(fade_fraction >= 0.0f) || !(fade_fraction <= 0.5f)) {
        return false;
    }
    if (max_age_frames == 0) {
        return false;
    }
    return true;
}

UmbraSupport query_umbra_support(const rhi::DeviceCapabilities& capabilities) {
    UmbraSupport support;
    support.max_array_layers = capabilities.max_image_array_layers;
    support.max_texture_dimension = capabilities.max_texture_dimension_2d;
    support.depth_pages = capabilities.max_texture_dimension_2d >= kPageSize;
    return support;
}

ShadowPath select_shadow_path(bool requested, const UmbraConfig& config, const UmbraSupport& support,
                              const char** reason) {
    const auto reject = [reason](const char* text) {
        if (reason != nullptr) {
            *reason = text;
        }
        return ShadowPath::Csm;
    };
    if (!requested) {
        return reject("disabled (--umbra not set)");
    }
    if (!config.valid()) {
        return reject("invalid configuration");
    }
    if (!support.depth_pages || support.max_texture_dimension < config.page_size) {
        return reject("depth page textures unsupported");
    }
    if (support.max_array_layers < config.physical_pages) {
        return reject("physical page pool exceeds max array layers");
    }
    if (reason != nullptr) {
        *reason = "paged shadow atlas";
    }
    return ShadowPath::Umbra;
}

void PagedShadowMap::configure(const UmbraConfig& config) {
    config_ = config;
    configured_ = config_.valid();
    reset();
}

void PagedShadowMap::reset() {
    levels_.clear();
    slots_.clear();
    free_slots_.clear();
    map_.clear();
    resident_ = 0;
    peak_resident_ = 0;
    depth_origin_ = 0.0f;
    depth_origin_valid_ = false;
    light_dirty_ = true;
    if (!configured_) {
        return;
    }
    slots_.resize(config_.physical_pages);
    free_slots_.reserve(config_.physical_pages);
    // Reverse order so pop_back() hands out slot 0 first. Deterministic across runs.
    for (u32 index = config_.physical_pages; index-- > 0;) {
        free_slots_.push_back(index);
    }
}

void PagedShadowMap::invalidate_all() {
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        if (slots_[slot].occupied) {
            mark_dirty(slot);
        }
    }
}

void PagedShadowMap::notify_light_changed() { light_dirty_ = true; }

void PagedShadowMap::mark_dirty(u32 slot) {
    Slot& record = slots_[slot];
    if (record.state != kPageStateDirty) {
        record.state = kPageStateDirty;
        ++frame_invalidations_;
    }
}

void PagedShadowMap::release_slot(u32 slot) {
    Slot& record = slots_[slot];
    if (!record.occupied) {
        return;
    }
    map_.erase(record.key);
    record = Slot{};
    free_slots_.push_back(slot);
    if (resident_ > 0) {
        --resident_;
    }
}

u32 PagedShadowMap::evict_lru(std::span<const u8> protected_slots) {
    u32 victim = std::numeric_limits<u32>::max();
    u64 oldest = std::numeric_limits<u64>::max();
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        const Slot& record = slots_[slot];
        if (!record.occupied) {
            continue;
        }
        if (slot < protected_slots.size() && protected_slots[slot] != 0) {
            continue;
        }
        if (record.last_requested_frame < oldest) {
            oldest = record.last_requested_frame;
            victim = slot;
        }
    }
    return victim;
}

u32 PagedShadowMap::allocate_slot(u64 frame_index, std::span<const u8> protected_slots) {
    if (!free_slots_.empty()) {
        const u32 slot = free_slots_.back();
        free_slots_.pop_back();
        slots_[slot] = Slot{};
        slots_[slot].occupied = true;
        slots_[slot].last_requested_frame = frame_index;
        ++resident_;
        peak_resident_ = std::max(peak_resident_, resident_);
        return slot;
    }
    if (resident_ == 0 || slots_.empty()) {
        return std::numeric_limits<u32>::max();
    }
    const u32 victim = evict_lru(protected_slots);
    if (victim == std::numeric_limits<u32>::max()) {
        return std::numeric_limits<u32>::max();
    }
    release_slot(victim);
    const u32 slot = free_slots_.back();
    free_slots_.pop_back();
    slots_[slot] = Slot{};
    slots_[slot].occupied = true;
    slots_[slot].last_requested_frame = frame_index;
    ++resident_;
    peak_resident_ = std::max(peak_resident_, resident_);
    return slot;
}

u32 PagedShadowMap::encode_entry(u32 slot, u32 state, u32 confidence,
                                 bool rendered_this_frame) const {
    return (slot & 0xFFFu) | ((confidence & 0xFFu) << 12u) | ((state & 0x3u) << 20u) |
           (rendered_this_frame ? kPageRenderedThisFrameBit : 0u);
}

void PagedShadowMap::build_levels(const UmbraFrameInput& input) {
    levels_.clear();
    const u32 count = config_.level_count();
    levels_.reserve(count);
    const Vec3 direction = safe_light_direction(input.light_travel_direction);
    const Vec3 up = stable_up(direction);
    const Mat4 light_rotation = Mat4::look_at_rh(Vec3::zero(), direction, up);
    const Mat4 inverse_rotation = light_rotation.inverse();

    // Light-space camera position. View-space Z runs opposite to the light travel direction, so
    // an eye plane with a larger Z sits upstream toward the light.
    const Vec3 camera_light = light_rotation.transform_point(input.camera.position);
    const f32 z_range = 4.0f * config_.max_distance;
    const f32 depth_step = std::max(config_.max_distance * 0.5f, 1.0f);
    // Quantize the depth origin so cached page depth stays valid across small camera motion.
    // Crossing an epoch invalidates the cache (the depth origin moved).
    const f32 depth_origin = std::ceil(camera_light.z / depth_step) * depth_step;
    if (depth_origin_valid_ && std::fabs(depth_origin - depth_origin_) > 1.0e-3f) {
        light_dirty_ = true;
    }
    depth_origin_ = depth_origin;
    depth_origin_valid_ = true;

    const u32 pages = std::max(1u, config_.pages_per_level_axis);
    const i32 page_radius = static_cast<i32>(pages / 2u);

    for (u32 clipmap = 0; clipmap < 2; ++clipmap) {
        const u32 local_count = clipmap == 0 ? config_.near_levels : config_.far_levels;
        for (u32 local = 0; local < local_count; ++local) {
            ClipmapLevel level;
            level.index = static_cast<u32>(levels_.size());
            level.clipmap = clipmap;
            level.local_level = local;
            const u32 exponent = clipmap == 0 ? local : config_.near_levels - 1 + local;
            level.extent =
                config_.near_first_extent * std::pow(2.0f, static_cast<f32>(exponent));
            level.page_world_size = level.extent / static_cast<f32>(pages);
            level.texel_world_size =
                level.page_world_size / static_cast<f32>(config_.page_size);
            level.receiver_distance = level.extent * 0.5f;
            level.depth_origin = depth_origin;

            // Snap each level's light-space center to its own page grid. Page cells are then
            // world aligned: a given absolute page coordinate always covers the same world
            // region, so a scroll only renders newly exposed pages.
            const i32 center_page_x =
                static_cast<i32>(std::round(camera_light.x / level.page_world_size));
            const i32 center_page_y =
                static_cast<i32>(std::round(camera_light.y / level.page_world_size));
            level.base_page_x = center_page_x - page_radius;
            level.base_page_y = center_page_y - page_radius;
            const Vec3 snapped_center_light{
                static_cast<f32>(center_page_x) * level.page_world_size,
                static_cast<f32>(center_page_y) * level.page_world_size, depth_origin};
            level.center = inverse_rotation.transform_point(snapped_center_light);

            // Stable light-space depth origin: the eye sits on the quantized Z plane, upstream
            // of the level center by max_distance. Ortho Z then covers [0, 4 * max_distance]
            // and the depth stored in a page does not change when the camera pans in X/Y.
            const Vec3 eye_light{snapped_center_light.x, snapped_center_light.y, depth_origin};
            const Vec3 target_light{snapped_center_light.x, snapped_center_light.y,
                                    depth_origin - config_.max_distance};
            const Vec3 eye = inverse_rotation.transform_point(eye_light);
            const Vec3 target = inverse_rotation.transform_point(target_light);
            level.light_view = Mat4::look_at_rh(eye, target, up);

            const f32 half = level.extent * 0.5f;
            const Mat4 projection = Mat4::ortho_rh_zo(-half, half, -half, half, 0.0f, z_range);
            level.full_view_proj = projection * level.light_view;
            levels_.push_back(level);
        }
    }
}

void PagedShadowMap::page_range_for_bounds(const ClipmapLevel& level, const AABB& bounds,
                                           i32& min_x, i32& min_y, i32& max_x, i32& max_y) const {
    const f32 pages = static_cast<f32>(config_.pages_per_level_axis);
    f32 min_page_x = std::numeric_limits<f32>::max();
    f32 min_page_y = std::numeric_limits<f32>::max();
    f32 max_page_x = std::numeric_limits<f32>::lowest();
    f32 max_page_y = std::numeric_limits<f32>::lowest();
    Vec3 corners[8];
    aabb_corners(bounds, corners);
    for (const Vec3& corner : corners) {
        const Vec3 ndc = level.full_view_proj.transform_point(corner);
        const f32 page_x = static_cast<f32>(level.base_page_x) +
                           (ndc.x * 0.5f + 0.5f) * pages;
        const f32 page_y = static_cast<f32>(level.base_page_y) +
                           (ndc.y * 0.5f + 0.5f) * pages;
        min_page_x = std::min(min_page_x, page_x);
        min_page_y = std::min(min_page_y, page_y);
        max_page_x = std::max(max_page_x, page_x);
        max_page_y = std::max(max_page_y, page_y);
    }
    // Resident pages can sit outside the current 8x8 window after a scroll. Invalidate any
    // that the caster touches, but bound the search to keep the loop predictable.
    constexpr i32 kGuard = 64;
    const i32 last_local = static_cast<i32>(config_.pages_per_level_axis) - 1;
    min_x = std::max(static_cast<i32>(std::floor(min_page_x)) - 1,
                     level.base_page_x - kGuard);
    min_y = std::max(static_cast<i32>(std::floor(min_page_y)) - 1,
                     level.base_page_y - kGuard);
    max_x = std::min(static_cast<i32>(std::floor(max_page_x)) + 1,
                     level.base_page_x + last_local + kGuard);
    max_y = std::min(static_cast<i32>(std::floor(max_page_y)) + 1,
                     level.base_page_y + last_local + kGuard);
}

void PagedShadowMap::apply_light_invalidation() {
    if (!light_dirty_) {
        return;
    }
    invalidate_all();
    light_dirty_ = false;
}

void PagedShadowMap::apply_moving_bounds(const AABB& bounds) {
    if (!bounds.is_valid()) {
        return;
    }
    for (const ClipmapLevel& level : levels_) {
        i32 min_x = 0;
        i32 min_y = 0;
        i32 max_x = -1;
        i32 max_y = -1;
        page_range_for_bounds(level, bounds, min_x, min_y, max_x, max_y);
        for (i32 y = min_y; y <= max_y; ++y) {
            for (i32 x = min_x; x <= max_x; ++x) {
                const PageKey key{level.clipmap, level.index, x, y};
                const auto found = map_.find(key);
                if (found != map_.end()) {
                    mark_dirty(found->second);
                }
            }
        }
    }
}

UmbraFramePlan PagedShadowMap::build_frame(const UmbraFrameInput& input) {
    UmbraFramePlan plan;
    plan.stats.atlas_bytes = config_.atlas_bytes();
    if (!configured_) {
        plan.stats.hit_rate = 0.0f;
        return plan;
    }

    // The first build always invalidates: the atlas contents are undefined.
    if (input.light_changed) {
        light_dirty_ = true;
    }
    frame_invalidations_ = 0;
    build_levels(input);
    apply_light_invalidation();
    for (const AABB& bounds : input.moving_bounds) {
        apply_moving_bounds(bounds);
    }

    const u32 pages_axis = config_.pages_per_level_axis;
    std::vector<u8> requested_slots(slots_.size(), 0);
    std::vector<UmbraPageDraw> draws;

    // Mark receiver pages by projecting the visible camera sub-frustum into every level.
    const f32 far_plane =
        std::min(config_.max_distance, std::max(input.camera.near_plane, input.camera.far_plane));
    Vec3 corners[8];
    camera_frustum_corners(input.camera, input.camera.near_plane, far_plane, corners);
    for (const ClipmapLevel& level : levels_) {
        const f32 pages = static_cast<f32>(pages_axis);
        f32 min_page_x = std::numeric_limits<f32>::max();
        f32 min_page_y = std::numeric_limits<f32>::max();
        f32 max_page_x = std::numeric_limits<f32>::lowest();
        f32 max_page_y = std::numeric_limits<f32>::lowest();
        for (const Vec3& corner : corners) {
            const Vec3 ndc = level.full_view_proj.transform_point(corner);
            const f32 page_x = (ndc.x * 0.5f + 0.5f) * pages;
            const f32 page_y = (ndc.y * 0.5f + 0.5f) * pages;
            min_page_x = std::min(min_page_x, page_x);
            min_page_y = std::min(min_page_y, page_y);
            max_page_x = std::max(max_page_x, page_x);
            max_page_y = std::max(max_page_y, page_y);
        }
        if (max_page_x < 0.0f || max_page_y < 0.0f || min_page_x > pages || min_page_y > pages) {
            continue;
        }
        const u32 min_x = clamp_page(min_page_x, pages_axis);
        const u32 min_y = clamp_page(min_page_y, pages_axis);
        const u32 max_x = clamp_page(max_page_x, pages_axis);
        const u32 max_y = clamp_page(max_page_y, pages_axis);
        for (u32 y = min_y; y <= max_y; ++y) {
            for (u32 x = min_x; x <= max_x; ++x) {
                const PageKey key{level.clipmap, level.index,
                                  level.base_page_x + static_cast<i32>(x),
                                  level.base_page_y + static_cast<i32>(y)};
                ++plan.stats.requested_pages;
                bool needs_render = false;
                u32 slot = 0;
                const auto found = map_.find(key);
                if (found != map_.end()) {
                    slot = found->second;
                    Slot& record = slots_[slot];
                    record.last_requested_frame = input.frame_index;
                    if (record.state != kPageStateDirty &&
                        input.frame_index - record.last_rendered_frame > config_.max_age_frames) {
                        mark_dirty(slot);
                    }
                    needs_render = record.state == kPageStateDirty;
                    if (needs_render) {
                        ++plan.stats.misses;
                    } else {
                        ++plan.stats.hits;
                    }
                } else {
                    const bool needs_evict = free_slots_.empty() && resident_ > 0;
                    slot = allocate_slot(input.frame_index, requested_slots);
                    if (slot == std::numeric_limits<u32>::max()) {
                        ++plan.stats.misses;
                        continue;
                    }
                    if (needs_evict) {
                        ++plan.stats.evictions;
                    }
                    Slot& record = slots_[slot];
                    record.key = key;
                    record.state = kPageStateDirty;
                    record.last_requested_frame = input.frame_index;
                    map_[key] = slot;
                    needs_render = true;
                    ++plan.stats.misses;
                }
                requested_slots[slot] = 1;
                if (needs_render) {
                    const i32 local_x = key.x - level.base_page_x;
                    const i32 local_y = key.y - level.base_page_y;
                    const f32 x0 = -level.extent * 0.5f +
                                   static_cast<f32>(local_x) * level.page_world_size;
                    const f32 y0 = -level.extent * 0.5f +
                                   static_cast<f32>(local_y) * level.page_world_size;
                    const f32 guard = 2.0f * level.texel_world_size;
                    const f32 z_range = 4.0f * config_.max_distance;
                    const Mat4 projection =
                        Mat4::ortho_rh_zo(x0, x0 + level.page_world_size, y0,
                                          y0 + level.page_world_size, 0.0f, z_range);
                    const Mat4 cull_projection =
                        Mat4::ortho_rh_zo(x0 - guard, x0 + level.page_world_size + guard,
                                          y0 - guard, y0 + level.page_world_size + guard, 0.0f,
                                          z_range);
                    UmbraPageDraw draw;
                    draw.key = key;
                    draw.slot = slot;
                    draw.level = level.index;
                    draw.view_proj = projection * level.light_view;
                    draw.cull = Frustum::from_view_projection(cull_projection * level.light_view);
                    draws.push_back(draw);

                    // Rendering happens before sampling in the same frame; the page is a cache
                    // hit from the next frame onward.
                    Slot& record = slots_[slot];
                    record.state = kPageStateCached;
                    record.last_rendered_frame = input.frame_index;
                }
            }
        }
    }

    // Release pages that have not been requested for the retention window.
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        if (!slots_[slot].occupied || requested_slots[slot] != 0) {
            continue;
        }
        const u64 age = input.frame_index - slots_[slot].last_requested_frame;
        if (age > config_.retention_frames) {
            release_slot(slot);
            ++plan.stats.freed;
        }
    }

    // GPU parameters.
    plan.gpu.params = Vec4(static_cast<f32>(levels_.size()),
                           static_cast<f32>(config_.physical_pages),
                           static_cast<f32>(config_.max_age_frames), config_.fade_fraction);
    plan.gpu.light_direction = Vec4(safe_light_direction(input.light_travel_direction), 0.0f);
    plan.gpu.debug = Vec4(0.0f, static_cast<f32>(config_.page_size), 0.0f, 0.0f);
    plan.gpu.pcss = Vec4(config_.pcss ? 1.0f : 0.0f, config_.pcss_light_size,
                         config_.pcss_max_penumbra, config_.pcss_receiver_slope_bias);
    plan.gpu.pcss_samples = Vec4(static_cast<f32>(config_.pcss_blocker_samples),
                                 static_cast<f32>(config_.pcss_filter_samples), 0.0f, 0.0f);
    for (const ClipmapLevel& level : levels_) {
        UmbraGpuLevel& output = plan.gpu.levels[level.index];
        output.world_to_clip = level.full_view_proj;
        output.grid = Vec4(static_cast<f32>(pages_axis), static_cast<f32>(config_.page_size),
                           static_cast<f32>(level.index), level.receiver_distance);
        output.bias = Vec4(level.texel_world_size, config_.normal_bias, config_.constant_bias,
                           4.0f * config_.max_distance);
    }

    // Refresh the page table for every resident page inside the current window; entries default
    // to unmapped. Pages from an older scroll position stay resident but are not addressable by
    // the receiver until they scroll back into the window.
    std::fill(std::begin(plan.table.entries), std::end(plan.table.entries), 0u);
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        const Slot& record = slots_[slot];
        if (!record.occupied || record.key.level >= levels_.size()) {
            continue;
        }
        const ClipmapLevel& level = levels_[record.key.level];
        const i32 local_x = record.key.x - level.base_page_x;
        const i32 local_y = record.key.y - level.base_page_y;
        if (local_x < 0 || local_y < 0 || local_x >= static_cast<i32>(pages_axis) ||
            local_y >= static_cast<i32>(pages_axis)) {
            continue;
        }
        const u32 age = static_cast<u32>(input.frame_index - record.last_rendered_frame);
        const u32 max_age = std::max(1u, config_.max_age_frames);
        const u32 confidence = 255u - std::min(255u, (age * 255u) / max_age);
        const u32 state = age > config_.max_age_frames ? kPageStateStale : kPageStateCached;
        const u32 index = record.key.level * kPagesPerLevel +
                          static_cast<u32>(local_y) * pages_axis + static_cast<u32>(local_x);
        if (index < kMaxPageTableEntries) {
            plan.table.entries[index] =
                encode_entry(slot, state, confidence,
                             record.last_rendered_frame == input.frame_index);
        }
    }

    plan.pages = std::move(draws);
    plan.stats.rendered = static_cast<u32>(plan.pages.size());
    plan.stats.dirty_pages = plan.stats.rendered;
    plan.stats.resident_pages = resident_;
    plan.stats.peak_resident_pages = peak_resident_;
    plan.stats.invalidations = frame_invalidations_;
    const u32 lookups = plan.stats.hits + plan.stats.misses;
    plan.stats.hit_rate =
        lookups == 0 ? 0.0f : static_cast<f32>(plan.stats.hits) / static_cast<f32>(lookups);
    for (const Slot& record : slots_) {
        if (!record.occupied) {
            continue;
        }
        const u32 age = static_cast<u32>(input.frame_index - record.last_rendered_frame);
        if (age > config_.max_age_frames) {
            ++plan.stats.stale_pages;
        }
    }
    return plan;
}

std::vector<UmbraPageInfo> PagedShadowMap::page_infos() const {
    std::vector<UmbraPageInfo> result;
    result.reserve(resident_);
    for (u32 slot = 0; slot < slots_.size(); ++slot) {
        const Slot& record = slots_[slot];
        if (!record.occupied) {
            continue;
        }
        UmbraPageInfo info;
        info.key = record.key;
        info.slot = slot;
        info.state = record.state;
        info.last_requested_frame = record.last_requested_frame;
        info.last_rendered_frame = record.last_rendered_frame;
        result.push_back(info);
    }
    return result;
}

i32 PagedShadowMap::select_level(f32 view_depth) const {
    if (levels_.empty()) {
        return -1;
    }
    for (usize index = 0; index < levels_.size(); ++index) {
        if (view_depth <= levels_[index].receiver_distance) {
            return static_cast<i32>(index);
        }
    }
    return static_cast<i32>(levels_.size()) - 1;
}

f32 PagedShadowMap::level_blend_weight(f32 view_depth) const {
    const i32 level = select_level(view_depth);
    if (level < 0 || static_cast<usize>(level) + 1 >= levels_.size()) {
        return 0.0f;
    }
    const f32 boundary = levels_[static_cast<usize>(level)].receiver_distance;
    const f32 fade = std::clamp(config_.fade_fraction, 0.0f, 0.5f);
    const f32 fade_start = boundary * (1.0f - fade);
    if (view_depth <= fade_start) {
        return 0.0f;
    }
    const f32 t = std::clamp((view_depth - fade_start) / std::max(boundary - fade_start, 1.0e-6f),
                             0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

const UmbraPageInfo* PagedShadowMap::find_page(const PageKey& key) const {    const auto found = map_.find(key);
    if (found == map_.end()) {
        return nullptr;
    }
    const Slot& record = slots_[found->second];
    // Thread-unsafe scratch used only by tests/debug; callers copy immediately.
    thread_local UmbraPageInfo info;
    info = UmbraPageInfo{};
    info.key = record.key;
    info.slot = found->second;
    info.state = record.state;
    info.last_requested_frame = record.last_requested_frame;
    info.last_rendered_frame = record.last_rendered_frame;
    return &info;
}

} // namespace whale::renderer::umbra

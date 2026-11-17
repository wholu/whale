#include "lux/LocalShadowAtlas.h"

#include "whale/math/ShadowCascade.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::renderer::lux {
namespace {

constexpr f32 kMinDirectionLengthSquared = 1.0e-8f;
constexpr f32 kMinRange = 1.0e-3f;
constexpr f32 kMaxSpotHalfAngle = 1.50f; // just under 90 degrees

[[nodiscard]] Vec3 safe_direction(const Vec3& direction) {
    if (length_squared(direction) < kMinDirectionLengthSquared) {
        return {0.0f, 0.0f, -1.0f};
    }
    return normalize(direction);
}

// Cube face basis. Order matches local_shadow_point_face(): +X, -X, +Y, -Y, +Z, -Z.
struct FaceBasis {
    Vec3 direction;
    Vec3 up;
};

constexpr FaceBasis kFaceBasis[kLocalShadowFacesPerPoint] = {
    {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
    {{-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
    {{0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},
    {{0.0f, -1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
    {{0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}},
    {{0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}},
};

[[nodiscard]] f32 texel_world_size(f32 field_of_view_y, f32 far_plane, u32 page_size) {
    const f32 half_extent = std::tan(std::clamp(field_of_view_y, 0.05f, 1.56f) * 0.5f) *
                            std::max(far_plane, kMinRange);
    return 2.0f * half_extent / static_cast<f32>(std::max(page_size, 1u));
}

} // namespace

bool LocalShadowConfig::valid() const {
    if (page_pool == 0 || page_pool > kLocalShadowMaxPages) {
        return false;
    }
    if (page_size < 32 || page_size > 512) {
        return false;
    }
    if (max_lights == 0 || max_lights > 4096) {
        return false;
    }
    if (!(near_plane > 0.0f) || !(point_near_fraction > 0.0f)) {
        return false;
    }
    if (!(spot_fov_padding >= 1.0f) || spot_fov_padding > 1.5f) {
        return false;
    }
    if (pcss_blocker_samples == 0 || pcss_blocker_samples > kPcssMaxSamples ||
        pcss_filter_samples == 0 || pcss_filter_samples > kPcssMaxSamples) {
        return false;
    }
    return true;
}

u32 local_shadow_point_face(const Vec3& delta) {
    const f32 ax = std::fabs(delta.x);
    const f32 ay = std::fabs(delta.y);
    const f32 az = std::fabs(delta.z);
    if (ax >= ay && ax >= az) {
        return delta.x >= 0.0f ? 0u : 1u;
    }
    if (ay >= az) {
        return delta.y >= 0.0f ? 2u : 3u;
    }
    return delta.z >= 0.0f ? 4u : 5u;
}

Mat4 local_shadow_face_view_proj(const Vec3& position, u32 face, f32 near_plane, f32 far_plane) {
    const u32 index = std::min(face, kLocalShadowFacesPerPoint - 1u);
    const FaceBasis& basis = kFaceBasis[index];
    const Mat4 view = Mat4::look_at_rh(position, position + basis.direction, basis.up);
    // The six 90 degree faces form a closed cube: tan(45) = 1, so the extent is the range.
    const Mat4 projection = Mat4::perspective_rh_zo(1.57079632679f, 1.0f,
                                                    std::max(near_plane, kMinRange),
                                                    std::max(far_plane, near_plane + 0.01f));
    return projection * view;
}

Mat4 local_shadow_spot_view_proj(const Vec3& position, const Vec3& direction, f32 outer_angle,
                                 f32 near_plane, f32 far_plane, f32 fov_padding) {
    const Vec3 travel = safe_direction(direction);
    const f32 half_angle = std::clamp(outer_angle * std::max(fov_padding, 1.0f), 0.01f,
                                      kMaxSpotHalfAngle);
    const Mat4 view = Mat4::look_at_rh(position, position + travel, stable_up(travel));
    const Mat4 projection = Mat4::perspective_rh_zo(2.0f * half_angle, 1.0f,
                                                    std::max(near_plane, kMinRange),
                                                    std::max(far_plane, near_plane + 0.01f));
    return projection * view;
}

bool local_shadow_cone_intersects_aabb(const Vec3& origin, const Vec3& axis, f32 cos_outer,
                                       f32 range, const AABB& bounds) {
    if (!bounds.is_valid() || !(range > 0.0f)) {
        return false;
    }
    const Vec3 center = (bounds.min + bounds.max) * 0.5f;
    const Vec3 extent = (bounds.max - bounds.min) * 0.5f;
    const f32 radius = length(extent);
    const Vec3 direction = safe_direction(axis);
    const Vec3 to_center = center - origin;
    const f32 axial = dot(to_center, direction);
    if (axial < -radius || axial > range + radius) {
        return false;
    }
    const f32 radial_squared = std::max(dot(to_center, to_center) - axial * axial, 0.0f);
    const f32 radial = std::sqrt(radial_squared);
    const f32 cosine = std::clamp(cos_outer, 0.0f, 1.0f);
    const f32 tangent = std::sqrt(std::max(1.0f - cosine * cosine, 0.0f)) /
                        std::max(cosine, 1.0e-4f);
    const f32 cone_radius = std::max(axial, 0.0f) * tangent;
    return radial <= cone_radius + radius;
}

bool LocalShadowDraw::accepts(const AABB& bounds) const {
    if (!cull.intersects(bounds)) {
        return false;
    }
    if (cone) {
        return local_shadow_cone_intersects_aabb(cone_origin, cone_axis, cone_cos, cone_range,
                                                 bounds);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// CPU receiver
// ---------------------------------------------------------------------------------------------
namespace {

struct CpuLookupContext {
    LocalShadowDepthLookup lookup = nullptr;
    void* user = nullptr;
    u32 layer = 0;
    u32 page_texels = kLocalShadowPageSize;
    Vec2 uv{0.0f, 0.0f};
};

f32 cpu_page_depth(void* user, f32 offset_x, f32 offset_y) {
    auto* context = static_cast<CpuLookupContext*>(user);
    if (context == nullptr || context->lookup == nullptr) {
        return 1.0f;
    }
    const f32 texel = 1.0f / static_cast<f32>(std::max(context->page_texels, 1u));
    const f32 inset = 0.5f * texel;
    const f32 u = std::clamp(context->uv.x + offset_x * texel, inset, 1.0f - inset);
    const f32 v = std::clamp(context->uv.y + offset_y * texel, inset, 1.0f - inset);
    return context->lookup(context->user, context->layer, u, v);
}

} // namespace

f32 local_shadow_visibility_cpu(const LocalShadowCpuQuery& query, LocalShadowDepthLookup lookup,
                                void* user) {
    if (lookup == nullptr || query.light_record == kLocalShadowInvalidRecord ||
        query.light_record >= query.lights.size()) {
        return 1.0f;
    }
    const LocalShadowLightGpu light = query.lights[query.light_record];
    const u32 first_page = static_cast<u32>(light.pages.x + 0.5f);
    const u32 face_count = static_cast<u32>(light.pages.y + 0.5f);
    if (face_count == 0 || first_page >= query.pages.size()) {
        return 1.0f;
    }
    u32 page_index = first_page;
    if (face_count > 1) {
        page_index += local_shadow_point_face(query.world - query.light_position);
    }
    if (page_index >= query.pages.size()) {
        return 1.0f;
    }
    const LocalShadowPageGpu& page = query.pages[page_index];
    const f32 depth_range = std::max(page.record.w, kMinRange);
    const Vec3 biased = query.world + query.normal * (page.record.z * std::max(query.normal_bias, 0.0f));
    const Vec4 clip = page.world_to_clip * Vec4(biased, 1.0f);
    if (!(clip.w > 1.0e-6f)) {
        return 1.0f;
    }
    const Vec3 ndc{clip.x / clip.w, clip.y / clip.w, clip.z / clip.w};
    if (ndc.z < 0.0f || ndc.z > 1.0f) {
        return 1.0f;
    }
    const Vec2 uv{ndc.x * 0.5f + 0.5f, ndc.y * 0.5f + 0.5f};
    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) {
        return 1.0f;
    }
    const f32 reference = std::clamp(ndc.z - query.constant_bias / depth_range, 0.0f, 1.0f);

    CpuLookupContext context;
    context.lookup = lookup;
    context.user = user;
    context.layer = static_cast<u32>(page.record.x + 0.5f);
    context.page_texels = query.page_texels;
    context.uv = uv;

    PcssQuery pcss_query;
    pcss_query.receiver_depth = reference;
    pcss_query.texel_world_size = std::max(page.record.z, 1.0e-6f);
    pcss_query.depth_range = depth_range;
    pcss_query.mapped = true;
    pcss_query.n_dot_l = 1.0f; // caller supplies a receiver; the plane bias is optional
    if (query.pcss.enabled) {
        const Vec3 to_light = normalize(query.light_position - query.world);
        pcss_query.n_dot_l = std::clamp(dot(query.normal, to_light), 0.0f, 1.0f);
        return pcss_shadow_cpu(pcss_query, query.pcss, cpu_page_depth, &context).visibility;
    }

    // 3 x 3 hard comparison, matching the disabled-PCSS local path in the shader.
    const f32 texel = 1.0f / static_cast<f32>(std::max(query.page_texels, 1u));
    const f32 inset = 0.5f * texel;
    f32 sum = 0.0f;
    for (i32 y = -1; y <= 1; ++y) {
        for (i32 x = -1; x <= 1; ++x) {
            const f32 u = std::clamp(uv.x + static_cast<f32>(x) * texel, inset, 1.0f - inset);
            const f32 v = std::clamp(uv.y + static_cast<f32>(y) * texel, inset, 1.0f - inset);
            const f32 stored = lookup(user, context.layer, u, v);
            sum += reference <= stored ? 1.0f : 0.0f;
        }
    }
    return sum * (1.0f / 9.0f);
}

// ---------------------------------------------------------------------------------------------
// Allocator
// ---------------------------------------------------------------------------------------------

void LocalShadowAtlas::configure(const LocalShadowConfig& config) {
    config_ = config;
    configured_ = config_.valid();
    reset();
}

void LocalShadowAtlas::reset() {
    lights_.clear();
    page_owner_.clear();
    by_light_.clear();
    resident_lights_ = 0;
    used_pages_ = 0;
    peak_pages_ = 0;
    if (!configured_) {
        return;
    }
    lights_.resize(config_.max_lights);
    page_owner_.assign(config_.page_pool, 0);
}

u32 LocalShadowAtlas::used_pages() const {
    return static_cast<u32>(std::count(page_owner_.begin(), page_owner_.end(), u8{1}));
}

u32 LocalShadowAtlas::find_page_run(u32 count) const {
    if (count == 0 || count > page_owner_.size()) {
        return std::numeric_limits<u32>::max();
    }
    u32 run = 0;
    for (u32 page = 0; page < page_owner_.size(); ++page) {
        if (page_owner_[page] == 0) {
            ++run;
            if (run == count) {
                return page + 1u - count;
            }
        } else {
            run = 0;
        }
    }
    return std::numeric_limits<u32>::max();
}

void LocalShadowAtlas::release_light(u32 slot_index) {
    if (slot_index >= lights_.size()) {
        return;
    }
    LightSlot& slot = lights_[slot_index];
    if (!slot.occupied) {
        return;
    }
    for (u32 face = 0; face < slot.face_count; ++face) {
        const u32 page = slot.first_page + face;
        if (page < page_owner_.size()) {
            page_owner_[page] = 0;
        }
    }
    by_light_.erase(slot.light_index);
    slot = LightSlot{};
    if (resident_lights_ > 0) {
        --resident_lights_;
    }
}

u32 LocalShadowAtlas::evict_one(std::span<const u8> protected_lights) {
    u32 victim = std::numeric_limits<u32>::max();
    u64 oldest = std::numeric_limits<u64>::max();
    for (u32 slot_index = 0; slot_index < lights_.size(); ++slot_index) {
        const LightSlot& slot = lights_[slot_index];
        if (!slot.occupied) {
            continue;
        }
        if (slot_index < protected_lights.size() && protected_lights[slot_index] != 0) {
            continue;
        }
        if (slot.last_requested_frame < oldest) {
            oldest = slot.last_requested_frame;
            victim = slot_index;
        }
    }
    if (victim == std::numeric_limits<u32>::max()) {
        return victim;
    }
    release_light(victim);
    return victim;
}

LocalShadowPlan LocalShadowAtlas::build_frame(std::span<const LocalShadowRequest> requests,
                                              u64 frame_index) {
    LocalShadowPlan plan;
    plan.stats.pool_pages = config_.page_pool;
    plan.stats.atlas_bytes = config_.atlas_bytes();
    plan.pages.assign(config_.page_pool, LocalShadowPageGpu{});
    plan.lights.assign(config_.max_lights, LocalShadowLightGpu{});
    plan.assignments.assign(requests.size(), LocalShadowAssignment{});
    if (!configured_) {
        return plan;
    }

    std::vector<u8> protected_lights(lights_.size(), 0);
    // Per-request resolved geometry, reused when the page records are written.
    struct Resolved {
        bool shadowed = false;
        u32 first_page = 0;
        u32 face_count = 0;
        LocalShadowKind kind = LocalShadowKind::Spot;
        Vec3 position{};
        Vec3 direction{};
        f32 range = 1.0f;
        f32 outer_angle = 0.5f;
    };
    std::vector<Resolved> resolved(requests.size());

    for (usize index = 0; index < requests.size(); ++index) {
        const LocalShadowRequest& request = requests[index];
        ++plan.stats.requested_lights;
        if (index >= config_.max_lights) {
            ++plan.stats.rejected_lights;
            continue;
        }
        const u32 face_count = config_.faces_for(request.kind);

        u32 slot_index = std::numeric_limits<u32>::max();
        const auto found = by_light_.find(request.light_index);
        if (found != by_light_.end()) {
            LightSlot& slot = lights_[found->second];
            if (slot.kind == request.kind) {
                slot_index = found->second;
            } else {
                release_light(found->second);
            }
        }

        if (slot_index == std::numeric_limits<u32>::max() && index < config_.max_lights) {
            // Find a free record slot. Request order is stable, so the first free slot is
            // deterministic.
            for (u32 candidate = 0; candidate < lights_.size(); ++candidate) {
                if (!lights_[candidate].occupied) {
                    slot_index = candidate;
                    break;
                }
            }
        }

        if (slot_index == std::numeric_limits<u32>::max() || face_count > config_.page_pool) {
            ++plan.stats.rejected_lights;
            continue;
        }

        LightSlot& slot = lights_[slot_index];
        if (!slot.occupied) {
            u32 first_page = find_page_run(face_count);
            while (first_page == std::numeric_limits<u32>::max()) {
                const u32 victim = evict_one(protected_lights);
                if (victim == std::numeric_limits<u32>::max()) {
                    break;
                }
                ++plan.stats.evictions;
                first_page = find_page_run(face_count);
            }
            if (first_page == std::numeric_limits<u32>::max()) {
                ++plan.stats.rejected_lights;
                continue;
            }
            slot.occupied = true;
            slot.light_index = request.light_index;
            slot.kind = request.kind;
            slot.first_page = first_page;
            slot.face_count = face_count;
            for (u32 face = 0; face < face_count; ++face) {
                page_owner_[first_page + face] = 1;
            }
            by_light_[request.light_index] = slot_index;
            ++resident_lights_;
        }

        slot.last_requested_frame = frame_index;
        protected_lights[slot_index] = 1;
        plan.assignments[index].record = static_cast<u32>(index);
        plan.assignments[index].face_count = slot.face_count;
        Resolved& entry = resolved[index];
        entry.shadowed = true;
        entry.first_page = slot.first_page;
        entry.face_count = slot.face_count;
        entry.kind = request.kind;
        entry.position = request.position;
        entry.direction = request.direction;
        entry.range = std::max(request.range, kMinRange);
        entry.outer_angle = request.outer_angle;
    }

    // Retain lights that disappeared from the request list for a short grace period.
    for (u32 slot_index = 0; slot_index < lights_.size(); ++slot_index) {
        const LightSlot& slot = lights_[slot_index];
        if (!slot.occupied || protected_lights[slot_index] != 0) {
            continue;
        }
        if (frame_index - slot.last_requested_frame > config_.retention_frames) {
            release_light(slot_index);
            ++plan.stats.released_lights;
        }
    }

    const u32 page_size = std::max(config_.page_size, 1u);
    for (usize index = 0; index < requests.size(); ++index) {
        const Resolved& entry = resolved[index];
        if (!entry.shadowed) {
            continue;
        }
        const f32 near_plane =
            entry.kind == LocalShadowKind::Point
                ? std::max(config_.near_plane, entry.range * config_.point_near_fraction)
                : config_.near_plane;
        const f32 far_plane = std::max(entry.range, near_plane + 0.01f);
        for (u32 face = 0; face < entry.face_count; ++face) {
            const u32 page_index = entry.first_page + face;
            const u32 layer = config_.first_page + page_index;

            Mat4 view_proj;
            f32 texel_world = 0.0f;
            LocalShadowDraw draw;
            draw.light_index = requests[index].light_index;
            draw.page = page_index;
            draw.layer = layer;
            draw.face = face;
            if (entry.kind == LocalShadowKind::Point) {
                view_proj = local_shadow_face_view_proj(entry.position, face, near_plane, far_plane);
                texel_world = texel_world_size(1.57079632679f, far_plane, page_size);
                draw.cull = Frustum::from_view_projection(view_proj);
            } else {
                view_proj = local_shadow_spot_view_proj(entry.position, entry.direction,
                                                        entry.outer_angle, near_plane, far_plane,
                                                        config_.spot_fov_padding);
                const f32 padded_angle =
                    std::clamp(entry.outer_angle * config_.spot_fov_padding, 0.01f, kMaxSpotHalfAngle);
                texel_world = texel_world_size(2.0f * padded_angle, far_plane, page_size);
                draw.cull = Frustum::from_view_projection(view_proj);
                draw.cone = true;
                draw.cone_origin = entry.position;
                draw.cone_axis = safe_direction(entry.direction);
                draw.cone_cos = std::cos(std::clamp(entry.outer_angle, 0.01f, kMaxSpotHalfAngle));
                draw.cone_range = far_plane;
            }
            draw.view_proj = view_proj;
            plan.pages[page_index].world_to_clip = view_proj;
            plan.pages[page_index].record =
                Vec4(static_cast<f32>(layer), static_cast<f32>(face), texel_world, far_plane);
            plan.draws.push_back(draw);

            if (index < plan.lights.size()) {
                LocalShadowLightGpu& light = plan.lights[index];
                light.pages = Vec4(static_cast<f32>(entry.first_page),
                                   static_cast<f32>(entry.face_count), entry.range,
                                   static_cast<f32>(entry.kind));
            }
        }
    }

    // Lights that were rejected still get a record (face count 0) so the shader's lookup is
    // always in range; the default-constructed record already says "lit".
    plan.gpu.params = Vec4(1.0f, static_cast<f32>(config_.page_pool),
                           static_cast<f32>(config_.max_lights), 0.0f);
    plan.gpu.pcss = Vec4(config_.pcss ? 1.0f : 0.0f, config_.pcss_light_size,
                         std::clamp(config_.pcss_max_penumbra, 1.0f, kPcssMaxPenumbra),
                         config_.pcss_receiver_slope_bias);
    plan.gpu.pcss_samples = Vec4(static_cast<f32>(config_.pcss_blocker_samples),
                                 static_cast<f32>(config_.pcss_filter_samples),
                                 static_cast<f32>(page_size),
                                 static_cast<f32>(config_.first_page + config_.page_pool));
    plan.gpu.receiver = Vec4(config_.normal_bias, config_.constant_bias, 0.0f, 0.0f);

    plan.stats.shadowed_lights = 0;
    for (const LocalShadowAssignment& assignment : plan.assignments) {
        if (assignment.valid()) {
            ++plan.stats.shadowed_lights;
        }
    }
    plan.stats.resident_lights = resident_lights_;
    plan.stats.pages_used = used_pages();
    peak_pages_ = std::max(peak_pages_, plan.stats.pages_used);
    plan.stats.peak_pages_used = peak_pages_;
    plan.stats.rendered_faces = static_cast<u32>(plan.draws.size());
    return plan;
}

} // namespace whale::renderer::lux

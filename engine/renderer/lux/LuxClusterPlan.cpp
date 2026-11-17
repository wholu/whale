#include "lux/LuxClusterPlan.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>

namespace whale::renderer::lux {
namespace {

constexpr f32 kMinDistanceSquared = 1.0e-4f;

f32 luminance_of(const Vec3& value) {
    return 0.2126f * value.x + 0.7152f * value.y + 0.0722f * value.z;
}

u32 mix_key(u32 key, u32 word) {
    // FNV-1a style byte fold, kept integer-only so the key is identical on every host.
    key ^= word;
    key *= 16777619u;
    return key;
}

u32 mix_float(u32 key, f32 value) {
    static_assert(sizeof(f32) == sizeof(u32), "f32 must be 32-bit");
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    // Normalise -0.0 to +0.0 so a sign-only change cannot produce a different ordering.
    if (bits == 0x80000000u) {
        bits = 0u;
    }
    return mix_key(key, bits);
}

struct RankedEntry {
    u32 cluster = 0;
    u32 light_index = 0;
    u64 key = 0;
    f32 importance = 0.0f;
};

bool rank_before(const RankedEntry& a, const RankedEntry& b) {
    if (a.importance != b.importance) {
        return a.importance > b.importance;
    }
    if (a.key != b.key) {
        return a.key < b.key;
    }
    if (a.cluster != b.cluster) {
        return a.cluster < b.cluster;
    }
    return a.light_index < b.light_index;
}

bool cluster_order_before(const RankedEntry& a, const RankedEntry& b) {
    if (a.cluster != b.cluster) {
        return a.cluster < b.cluster;
    }
    if (a.key != b.key) {
        return a.key < b.key;
    }
    if (a.importance != b.importance) {
        return a.importance > b.importance;
    }
    return a.light_index < b.light_index;
}

} // namespace

f32 cluster_light_importance(const cluster::ClusterLight& light, const cluster::ClusterAabb& box) {
    const Vec3 position{light.position_range.x, light.position_range.y, light.position_range.z};
    const Vec3 closest{std::clamp(position.x, box.min_point.x, box.max_point.x),
                       std::clamp(position.y, box.min_point.y, box.max_point.y),
                       std::clamp(position.z, box.min_point.z, box.max_point.z)};
    const Vec3 offset = position - closest;
    const f32 distance_squared = std::max(dot(offset, offset), kMinDistanceSquared);
    const f32 range = light.position_range.w;
    if (!(range > 0.0f)) {
        return 0.0f;
    }
    const f32 ratio = std::sqrt(distance_squared) / std::max(range, 1.0e-3f);
    const f32 radial = std::max(1.0f - ratio * ratio * ratio * ratio, 0.0f);
    const f32 energy = std::max(light.color_intensity.w, 0.0f) *
                       std::max(luminance_of(Vec3{light.color_intensity.x, light.color_intensity.y,
                                                  light.color_intensity.z}),
                                0.0f);
    const f32 importance = energy * radial * radial / distance_squared;
    // A non-finite importance would break std::sort's strict weak ordering.
    return std::isfinite(importance) ? importance : 0.0f;
}

u64 cluster_light_content_key(const cluster::ClusterLight& light) {
    const auto fold = [&light](u32 seed) {
        u32 key = seed;
        for (const Vec4* value :
             {&light.position_range, &light.direction_kind, &light.color_intensity, &light.spot}) {
            key = mix_float(key, value->x);
            key = mix_float(key, value->y);
            key = mix_float(key, value->z);
            key = mix_float(key, value->w);
        }
        return key;
    };
    const u64 low = fold(2166136261u);
    const u64 high = fold(0x9E3779B9u);
    return (high << 32u) | low;
}

ClusterPlan build_cluster_plan(const cluster::ClusterGridDesc& desc,
                               std::span<const cluster::ClusterAabb> aabbs,
                               std::span<const cluster::ClusterLight> view_lights,
                               std::span<const u64> keys,
                               const ClusterPlanConfig& config) {
    ClusterPlan plan;
    const u32 cluster_count = desc.cluster_count();
    plan.stats.index_capacity = config.index_capacity();

    if (!desc.valid() || cluster_count == 0 || aabbs.size() < cluster_count) {
        WHALE_LOG_WARN("lux-cluster", "cluster plan skipped: invalid grid or missing AABBs");
        return plan;
    }

    plan.ranges.assign(cluster_count, cluster::ClusterRange{});
    plan.stats.cluster_count = cluster_count;
    if (config.max_lights_per_cluster == 0 && config.index_capacity() > 0) {
        WHALE_LOG_WARN("lux-cluster", "cluster plan has a zero per-cluster cap");
    }

    const u32 light_count = config.max_lights == 0
                                ? static_cast<u32>(view_lights.size())
                                : std::min(static_cast<u32>(view_lights.size()), config.max_lights);
    if (!keys.empty() && keys.size() < view_lights.size()) {
        WHALE_LOG_WARN("lux-cluster", "{} light keys cannot cover {} lights; deriving the tail", keys.size(),
                     view_lights.size());
    }

    // Phase 1: per-cluster cull, cap and ranking. Entries are ranked by importance and key so
    // both the per-cluster cap and the global budget make the same decision under a permutation.
    std::vector<RankedEntry> kept;
    kept.reserve(static_cast<usize>(cluster_count) * 4u);
    const u32 per_cluster_cap = config.max_lights_per_cluster;
    // Reused across clusters: one scratch vector instead of one allocation per cluster.
    std::vector<RankedEntry> candidates;
    for (u32 cluster = 0; cluster < cluster_count; ++cluster) {
        candidates.clear();
        for (u32 light_index = 0; light_index < light_count; ++light_index) {
            const cluster::ClusterLight& light = view_lights[light_index];
            if (!cluster::light_reaches_aabb(light, aabbs[cluster])) {
                continue;
            }
            const u64 key = light_index < keys.size() ? keys[light_index] : cluster_light_content_key(light);
            candidates.push_back(
                RankedEntry{cluster, light_index, key, cluster_light_importance(light, aabbs[cluster])});
        }
        plan.stats.candidate_pairs += static_cast<u32>(candidates.size());
        std::sort(candidates.begin(), candidates.end(), rank_before);

        u32 stored = static_cast<u32>(candidates.size());
        if (stored > per_cluster_cap) {
            plan.stats.per_cluster_dropped += stored - per_cluster_cap;
            stored = per_cluster_cap;
        }
        plan.stats.peak_cluster_size = std::max(plan.stats.peak_cluster_size, stored);
        for (u32 index = 0; index < stored; ++index) {
            kept.push_back(candidates[index]);
        }
    }

    // Phase 2: enforce the global memory budget. The default keeps the highest-energy entries;
    // the deterministic fallback keeps the first entries in cluster order.
    const u32 capacity = config.index_capacity();
    if (kept.size() > capacity) {
        plan.stats.budget_dropped = static_cast<u32>(kept.size()) - capacity;
        if (config.importance_eviction) {
            std::sort(kept.begin(), kept.end(), rank_before);
        }
        kept.resize(capacity);
    }

    // Phase 3: emit the compact GPU format. Inside one cluster the order is key-ascending so it is
    // independent of the caller's light-array order.
    std::sort(kept.begin(), kept.end(), cluster_order_before);
    plan.indices.reserve(kept.size());
    u32 cursor = 0;
    usize entry = 0;
    for (u32 cluster = 0; cluster < cluster_count; ++cluster) {
        const u32 start = cursor;
        while (entry < kept.size() && kept[entry].cluster == cluster) {
            plan.indices.push_back(kept[entry].light_index);
            ++cursor;
            ++entry;
        }
        plan.ranges[cluster].offset = cursor > start ? start : 0u;
        plan.ranges[cluster].count = cursor - start;
    }

    plan.stats.stored_indices = static_cast<u32>(plan.indices.size());
    plan.stats.index_bytes = static_cast<u64>(plan.indices.size()) * sizeof(u32);
    return plan;
}

} // namespace whale::renderer::lux

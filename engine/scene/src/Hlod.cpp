#include "whale/scene/Hlod.h"

#include <algorithm>
#include <cmath>
#include <compare>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace whale::scene {
namespace {

constexpr f32 kOpacityEpsilon = 1.0e-4f;

struct CellKey {
    i32 x = 0;
    i32 z = 0;

    [[nodiscard]] auto operator<=>(const CellKey&) const = default;
};

struct CellBucket {
    AABB bounds{};
    std::vector<u32> sources;
    CellKey far_key{};
};

[[nodiscard]] i32 cell_index(f32 coordinate, f32 cell_size) {
    if (!(cell_size > 0.0f)) {
        cell_size = 1.0f;
    }
    const f32 scaled = coordinate / cell_size;
    if (!std::isfinite(scaled)) {
        return 0;
    }
    return static_cast<i32>(std::floor(scaled));
}

[[nodiscard]] f32 approach(f32 current, f32 target, f32 max_delta) {
    if (!(max_delta > 0.0f) || current == target) {
        return target;
    }
    if (target > current) {
        return std::min(target, current + max_delta);
    }
    return std::max(target, current - max_delta);
}

[[nodiscard]] f32 cluster_distance(const AABB& bounds, const Vec3& camera_position) {
    if (!bounds.is_valid()) {
        return 0.0f;
    }
    // Use the cluster centre, not the bounds surface: a camera standing inside a
    // 64 m cell must keep the detailed source meshes, not switch to its proxy.
    return distance(bounds.center(), camera_position);
}

[[nodiscard]] f32 nearest_cluster_distance(const AABB& bounds, const Vec3& camera_position) {
    if (!bounds.is_valid()) {
        return 0.0f;
    }
    // Distance to the closest point of the box (0 when the camera is inside it),
    // so a threshold is a distance from geometry rather than from a centroid.
    const Vec3 nearest{std::clamp(camera_position.x, bounds.min.x, bounds.max.x),
                       std::clamp(camera_position.y, bounds.min.y, bounds.max.y),
                       std::clamp(camera_position.z, bounds.min.z, bounds.max.z)};
    return distance(nearest, camera_position);
}

[[nodiscard]] bool update_engaged(bool engaged, f32 distance_to_cluster, f32 enter_distance,
                                  f32 release_fraction) {
    const f32 clamped_release = std::clamp(release_fraction, 0.0f, 0.99f);
    const f32 release_distance = enter_distance * (1.0f - clamped_release);
    if (!engaged) {
        return distance_to_cluster >= enter_distance;
    }
    return distance_to_cluster > release_distance;
}

[[nodiscard]] f32 fade_step(f32 dt, f32 fade_duration) {
    if (!(fade_duration > 0.0f)) {
        return 1.0f;
    }
    const f32 clamped_dt = std::clamp(dt, 0.0f, fade_duration);
    return clamped_dt / fade_duration;
}

[[nodiscard]] HlodProxy make_proxy(u32 id, u32 level, const CellBucket& bucket, f32 transition_distance) {
    HlodProxy proxy;
    proxy.id = id;
    proxy.level = level;
    proxy.bounds = bucket.bounds;
    proxy.transition_distance = transition_distance;
    proxy.sources = bucket.sources;
    proxy.collision.bounds = bucket.bounds;
    proxy.collision.layer = level;
    proxy.collision.enabled = bucket.bounds.is_valid();
    return proxy;
}

} // namespace

std::vector<HlodProxy> HlodProxyBuilder::build(std::span<const HlodSourceItem> sources,
                                               const HlodBuildSettings& settings) {
    const f32 near_size = settings.near_cell_size > 0.0f ? settings.near_cell_size : 64.0f;
    const f32 far_size = settings.far_cell_size >= near_size ? settings.far_cell_size : near_size;
    const u32 min_sources = std::max(settings.min_sources_per_proxy, 1u);

    std::map<CellKey, CellBucket> near_buckets;
    std::map<CellKey, CellBucket> far_buckets;
    for (const HlodSourceItem& source : sources) {
        if (source.dynamic && !settings.include_dynamic) {
            continue;
        }
        if (!source.bounds.is_valid()) {
            continue;
        }
        const Vec3 center = source.bounds.center();
        const CellKey near_key{cell_index(center.x, near_size), cell_index(center.z, near_size)};
        const CellKey far_key{cell_index(center.x, far_size), cell_index(center.z, far_size)};

        CellBucket& near_bucket = near_buckets[near_key];
        near_bucket.bounds.expand(source.bounds);
        near_bucket.sources.push_back(source.id);
        near_bucket.far_key = far_key;

        CellBucket& far_bucket = far_buckets[far_key];
        far_bucket.bounds.expand(source.bounds);
        far_bucket.sources.push_back(source.id);
        far_bucket.far_key = far_key;
    }

    std::vector<HlodProxy> near_proxies;
    std::vector<CellKey> near_keys;
    u32 next_id = 0;
    for (const auto& [key, bucket] : near_buckets) {
        if (bucket.sources.size() < min_sources) {
            continue;
        }
        near_proxies.push_back(make_proxy(next_id, 0, bucket, settings.near_transition_distance));
        near_keys.push_back(key);
        ++next_id;
    }

    std::vector<HlodProxy> far_proxies;
    std::map<CellKey, u32> far_ids;
    for (const auto& [key, bucket] : far_buckets) {
        if (bucket.sources.size() < min_sources) {
            continue;
        }
        far_proxies.push_back(make_proxy(next_id, 1, bucket, settings.far_transition_distance));
        far_ids.emplace(key, next_id);
        ++next_id;
    }

    for (usize index = 0; index < near_proxies.size(); ++index) {
        const auto bucket_it = near_buckets.find(near_keys[index]);
        if (bucket_it == near_buckets.end()) {
            continue;
        }
        const auto far_it = far_ids.find(bucket_it->second.far_key);
        if (far_it != far_ids.end()) {
            near_proxies[index].parent = far_it->second;
        }
    }

    std::vector<HlodProxy> result;
    result.reserve(near_proxies.size() + far_proxies.size());
    for (HlodProxy& proxy : near_proxies) {
        result.push_back(std::move(proxy));
    }
    for (HlodProxy& proxy : far_proxies) {
        result.push_back(std::move(proxy));
    }
    return result;
}

struct HlodHandoff::Impl {
    std::vector<HlodSourceItem> sources;
    std::vector<HlodProxy> proxies;
    std::vector<u32> source_near;
    std::vector<u32> source_far;
    std::vector<u32> parent_index;
    std::vector<bool> resident;
    std::vector<bool> engaged;
    std::vector<f32> weight;
    std::unordered_map<u32, u32> source_by_id;
    std::unordered_map<u32, u32> proxy_by_id;
    HlodSwitchSettings switch_settings;
    HlodTransitionMeasure measure = HlodTransitionMeasure::Centre;
    HlodFrame frame;
    bool valid = false;

    void clear_frame() {
        frame.draws.clear();
        frame.collisions.clear();
        frame.stats = {};
        frame.stats.source_items = static_cast<u32>(sources.size());
    }
};

HlodHandoff::HlodHandoff() : impl_(std::make_unique<Impl>()) {}
HlodHandoff::~HlodHandoff() = default;

void HlodHandoff::reset() {
    impl_->sources.clear();
    impl_->proxies.clear();
    impl_->source_near.clear();
    impl_->source_far.clear();
    impl_->parent_index.clear();
    impl_->resident.clear();
    impl_->engaged.clear();
    impl_->weight.clear();
    impl_->source_by_id.clear();
    impl_->proxy_by_id.clear();
    impl_->valid = false;
    impl_->frame = {};
}

void HlodHandoff::set_switch_settings(const HlodSwitchSettings& settings) {
    impl_->switch_settings.fade_duration = std::max(settings.fade_duration, 0.0f);
    impl_->switch_settings.release_fraction = std::clamp(settings.release_fraction, 0.0f, 0.99f);
}

void HlodHandoff::set_transition_measure(HlodTransitionMeasure measure) noexcept {
    impl_->measure = measure;
}

HlodTransitionMeasure HlodHandoff::transition_measure() const noexcept {
    return impl_->measure;
}

bool HlodHandoff::set_scene(std::span<const HlodSourceItem> sources, std::span<const HlodProxy> proxies) {
    // Callers rebuild the scene every frame as streaming state changes. Keep the
    // cross-fade state for proxies that survive the rebuild, otherwise a fade
    // restarts from zero on every call and never reaches full weight. Proxy ids are
    // not guaranteed to be stable for the same cell across a ring shift (MosaicHlod
    // assigns them by ordinal), so the preserved state is keyed by id *and* the
    // proxy's identity: level, bounds, and source set. A different cell that reuses
    // an id must start at zero rather than inherit the previous cell's fade.
    struct ProxyIdentity {
        u32 level = 0;
        Vec3 minimum{};
        Vec3 maximum{};
        std::vector<u32> sources;

        [[nodiscard]] bool operator==(const ProxyIdentity& other) const {
            return level == other.level && minimum.x == other.minimum.x &&
                   minimum.y == other.minimum.y && minimum.z == other.minimum.z &&
                   maximum.x == other.maximum.x && maximum.y == other.maximum.y &&
                   maximum.z == other.maximum.z && sources == other.sources;
        }
    };
    std::unordered_map<u32, ProxyIdentity> previous_identity;
    std::unordered_map<u32, f32> previous_weight;
    std::unordered_set<u32> previous_engaged;
    previous_identity.reserve(impl_->proxies.size());
    previous_weight.reserve(impl_->proxies.size());
    for (usize index = 0; index < impl_->proxies.size(); ++index) {
        const HlodProxy& proxy = impl_->proxies[index];
        ProxyIdentity identity;
        identity.level = proxy.level;
        identity.minimum = proxy.bounds.min;
        identity.maximum = proxy.bounds.max;
        identity.sources = proxy.sources;
        std::sort(identity.sources.begin(), identity.sources.end());
        previous_identity[proxy.id] = std::move(identity);
        previous_weight[proxy.id] = impl_->weight[index];
        if (impl_->engaged[index]) {
            previous_engaged.insert(proxy.id);
        }
    }

    reset();
    Impl& state = *impl_;

    for (usize index = 0; index < sources.size(); ++index) {
        if (!state.source_by_id.emplace(sources[index].id, static_cast<u32>(index)).second) {
            reset();
            return false;
        }
    }

    state.sources.assign(sources.begin(), sources.end());
    state.proxies.assign(proxies.begin(), proxies.end());
    state.source_near.assign(sources.size(), kInvalidHlodId);
    state.source_far.assign(sources.size(), kInvalidHlodId);
    state.parent_index.assign(proxies.size(), kInvalidHlodId);
    state.resident.assign(proxies.size(), false);
    state.engaged.assign(proxies.size(), false);
    state.weight.assign(proxies.size(), 0.0f);

    // Source and proxy id spaces are independent: HlodDraw::proxy disambiguates
    // a draw record, so id 4 may be both a source and a proxy.
    for (usize index = 0; index < proxies.size(); ++index) {
        if (proxies[index].level > 1) {
            reset();
            return false;
        }
        if (!state.proxy_by_id.emplace(proxies[index].id, static_cast<u32>(index)).second) {
            reset();
            return false;
        }
    }

    for (usize proxy_index_value = 0; proxy_index_value < state.proxies.size(); ++proxy_index_value) {
        const HlodProxy& proxy = state.proxies[proxy_index_value];
        state.resident[proxy_index_value] = proxy.resident;
        const u32 proxy_slot = static_cast<u32>(proxy_index_value);
        ProxyIdentity identity;
        identity.level = proxy.level;
        identity.minimum = proxy.bounds.min;
        identity.maximum = proxy.bounds.max;
        identity.sources = proxy.sources;
        std::sort(identity.sources.begin(), identity.sources.end());
        const auto previous = previous_identity.find(proxy.id);
        if (previous != previous_identity.end() && previous->second == identity) {
            state.weight[proxy_index_value] = previous_weight[proxy.id];
            state.engaged[proxy_index_value] = previous_engaged.contains(proxy.id);
        }

        if (proxy.level == 0 && proxy.parent != kInvalidHlodId) {
            const auto parent_it = state.proxy_by_id.find(proxy.parent);
            if (parent_it == state.proxy_by_id.end() || state.proxies[parent_it->second].level != 1) {
                reset();
                return false;
            }
            state.parent_index[proxy_index_value] = parent_it->second;
        }

        for (const u32 source_id : proxy.sources) {
            const auto source_it = state.source_by_id.find(source_id);
            if (source_it == state.source_by_id.end()) {
                reset();
                return false;
            }
            const u32 source_index = source_it->second;
            std::vector<u32>& slot = proxy.level == 0 ? state.source_near : state.source_far;
            if (slot[source_index] != kInvalidHlodId) {
                reset();
                return false;
            }
            slot[source_index] = proxy_slot;
        }
    }

    state.valid = true;
    state.clear_frame();
    return true;
}

bool HlodHandoff::set_scene(std::span<const HlodSourceItem> sources, const IHlodProxyProvider& provider) {
    const std::span<const HlodProxy> proxies = provider.proxies();
    if (!set_scene(sources, proxies)) {
        return false;
    }
    for (HlodProxy& proxy : impl_->proxies) {
        proxy.resident = proxy.resident || provider.proxy_resident(proxy.id);
    }
    for (usize index = 0; index < impl_->proxies.size(); ++index) {
        impl_->resident[index] = impl_->proxies[index].resident;
    }
    return true;
}

bool HlodHandoff::set_proxy_resident(u32 proxy_id, bool resident) {
    const auto it = impl_->proxy_by_id.find(proxy_id);
    if (!impl_->valid || it == impl_->proxy_by_id.end()) {
        return false;
    }
    impl_->resident[it->second] = resident;
    impl_->proxies[it->second].resident = resident;
    return true;
}

void HlodHandoff::update(const Vec3& camera_position, f32 dt) {
    Impl& state = *impl_;
    state.clear_frame();
    if (!state.valid) {
        return;
    }

    const f32 step = fade_step(dt, state.switch_settings.fade_duration);

    // Advance every tier's blend first so parent and child use this frame's
    // weights.
    for (usize index = 0; index < state.proxies.size(); ++index) {
        const HlodProxy& proxy = state.proxies[index];
        const f32 camera_distance = state.measure == HlodTransitionMeasure::NearestPoint
                                        ? nearest_cluster_distance(proxy.bounds, camera_position)
                                        : cluster_distance(proxy.bounds, camera_position);
        state.engaged[index] =
            update_engaged(state.engaged[index], camera_distance, proxy.transition_distance,
                           state.switch_settings.release_fraction);
        const f32 target = (state.resident[index] && state.engaged[index]) ? 1.0f : 0.0f;
        state.weight[index] = approach(state.weight[index], target, step);
    }

    std::vector<f32> source_opacity(state.sources.size(), 1.0f);
    std::vector<f32> near_opacity(state.proxies.size(), 0.0f);

    for (usize index = 0; index < state.proxies.size(); ++index) {
        const HlodProxy& proxy = state.proxies[index];
        if (proxy.level != 0) {
            continue;
        }
        const f32 near_weight = state.weight[index];
        near_opacity[index] = near_weight;
        for (const u32 source_id : proxy.sources) {
            const auto it = state.source_by_id.find(source_id);
            if (it != state.source_by_id.end()) {
                source_opacity[it->second] = 1.0f - near_weight;
            }
        }

        const u32 parent = state.parent_index[index];
        if (parent != kInvalidHlodId) {
            const f32 remaining = 1.0f - state.weight[parent];
            near_opacity[index] *= remaining;
            for (const u32 source_id : proxy.sources) {
                const auto it = state.source_by_id.find(source_id);
                if (it != state.source_by_id.end()) {
                    source_opacity[it->second] *= remaining;
                }
            }
        }
    }

    // Sources outside any near cell still need to hand off directly to the far
    // proxy when one covers them.
    for (usize source_index = 0; source_index < state.sources.size(); ++source_index) {
        if (state.source_near[source_index] != kInvalidHlodId) {
            continue;
        }
        const u32 far_slot = state.source_far[source_index];
        source_opacity[source_index] = far_slot == kInvalidHlodId ? 1.0f : 1.0f - state.weight[far_slot];
    }

    state.frame.draws.reserve(state.sources.size() + state.proxies.size());
    for (usize index = 0; index < state.sources.size(); ++index) {
        const f32 opacity = source_opacity[index];
        if (opacity <= kOpacityEpsilon) {
            continue;
        }
        const HlodSourceItem& source = state.sources[index];
        HlodDraw draw;
        draw.proxy = false;
        draw.id = source.id;
        draw.entity = source.entity;
        draw.mesh = source.mesh;
        draw.material = source.material;
        draw.bounds = source.bounds;
        draw.opacity = opacity;
        draw.level = 0;
        state.frame.draws.push_back(draw);
    }

    for (usize index = 0; index < state.proxies.size(); ++index) {
        const HlodProxy& proxy = state.proxies[index];
        const f32 opacity = proxy.level == 0 ? near_opacity[index] : state.weight[index];
        if (opacity <= kOpacityEpsilon) {
            continue;
        }
        HlodDraw draw;
        draw.proxy = true;
        draw.id = proxy.id;
        draw.mesh = proxy.mesh;
        draw.material = proxy.material;
        draw.bounds = proxy.bounds;
        draw.opacity = opacity;
        draw.level = proxy.level == 0 ? 1 : 2;
        state.frame.draws.push_back(draw);
    }

    for (usize index = 0; index < state.proxies.size(); ++index) {
        const HlodProxy& proxy = state.proxies[index];
        if (!proxy.collision.enabled) {
            continue;
        }
        const f32 opacity = proxy.level == 0 ? near_opacity[index] : state.weight[index];
        if (opacity < 0.5f) {
            continue;
        }
        HlodCollisionDraw collision;
        collision.proxy_id = proxy.id;
        collision.bounds = proxy.collision.bounds;
        collision.layer = proxy.collision.layer;
        collision.opacity = opacity;
        collision.level = proxy.level == 0 ? 1 : 2;
        collision.sources = proxy.sources;
        state.frame.collisions.push_back(std::move(collision));
    }

    for (const HlodDraw& draw : state.frame.draws) {
        if (draw.proxy) {
            if (draw.level == 1) {
                ++state.frame.stats.rendered_near;
            } else {
                ++state.frame.stats.rendered_far;
            }
        } else {
            ++state.frame.stats.rendered_sources;
        }
    }
    state.frame.stats.source_items = static_cast<u32>(state.sources.size());
    state.frame.stats.drawables = static_cast<u32>(state.frame.draws.size());
    ++state.frame.frame;
}

const HlodFrame& HlodHandoff::frame() const noexcept {
    return impl_->frame;
}

u32 HlodHandoff::proxy_count() const noexcept {
    return static_cast<u32>(impl_->proxies.size());
}

bool HlodHandoff::valid() const noexcept {
    return impl_->valid;
}

f32 HlodHandoff::proxy_weight(u32 proxy_id) const {
    const auto it = impl_->proxy_by_id.find(proxy_id);
    if (!impl_->valid || it == impl_->proxy_by_id.end()) {
        return 0.0f;
    }
    return impl_->weight[it->second];
}

} // namespace whale::scene

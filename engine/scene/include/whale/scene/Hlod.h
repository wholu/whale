#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Vec.h"

#include <memory>
#include <span>
#include <vector>

namespace whale::scene {

inline constexpr u32 kInvalidHlodId = 0xffffffffu;

// HLOD handoff is renderer-neutral. It consumes the scene's static renderable
// bounds and the cooked cluster/proxy records produced by R6, then emits the
// source/proxy draws and their fade weights for the renderer to consume. No RHI
// type, GPU handle, or physics body appears in this interface.

// One static scene renderable considered for hierarchical clustering. `id` must
// be stable across frames and unique within a scene. `mesh` and `material` are
// opaque renderer ids; the module never dereferences them.
struct HlodSourceItem {
    u32 id = 0;
    u32 entity = 0;
    u32 mesh = 0;
    u32 material = 0;
    AABB bounds{};
    bool dynamic = false;
};

// Collision stand-in for a cluster. G3 does not create Jolt bodies; physics can
// mirror this bounds/layer pair while the source colliders are suppressed.
struct HlodCollisionShape {
    AABB bounds{};
    u32 layer = 0;
    bool enabled = true;
};

// One cooked cluster proxy. `level` 0 is the near (64 m cell by default) tier,
// level 1 is the far (256 m cell) tier. The proxy is safe to draw when
// `resident` is true; otherwise the handoff keeps the source items visible.
struct HlodProxy {
    u32 id = 0;
    u32 level = 0;
    AABB bounds{};
    u32 mesh = 0;
    u32 material = 0;
    // Camera distance at which this tier takes over. Tests and the builder use
    // the cluster's bounds centre so a camera inside a cell never switches.
    f32 transition_distance = 64.0f;
    // For level-0 proxies, the id of the covering level-1 proxy (or invalid).
    u32 parent = kInvalidHlodId;
    std::vector<u32> sources;
    HlodCollisionShape collision{};
    bool resident = false;
};

// R6 (LOD + HLOD cook) implements this once the cooker emits proxy meshes and
// the streaming layer knows residency. Until then HlodProxyBuilder supplies
// metadata-only proxies and the handoff leaves source geometry untouched.
class IHlodProxyProvider {
public:
    virtual ~IHlodProxyProvider() = default;

    [[nodiscard]] virtual std::span<const HlodProxy> proxies() const = 0;

    // Overrides HlodProxy::resident. Called after the proxy list is copied.
    [[nodiscard]] virtual bool proxy_resident(u32 proxy_id) const {
        (void)proxy_id;
        return true;
    }
};

struct HlodBuildSettings {
    f32 near_cell_size = 64.0f;
    f32 far_cell_size = 256.0f;
    f32 near_transition_distance = 64.0f;
    f32 far_transition_distance = 256.0f;
    u32 min_sources_per_proxy = 1;
    bool include_dynamic = false;
};

// Deterministic spatial binning used until R6's baked records land. Static
// sources are grouped by 64 m and 256 m XZ cells; each proxy gets the union
// bounds, the source id list, and a collision AABB stub. Ids are assigned in
// sorted cell order so two builds of the same input are byte-for-byte stable.
class HlodProxyBuilder {
public:
    [[nodiscard]] static std::vector<HlodProxy> build(std::span<const HlodSourceItem> sources,
                                                      const HlodBuildSettings& settings = {});
};

struct HlodSwitchSettings {
    // Renderer2 spec section 5: LOD transitions cross-fade over 0.1 s.
    f32 fade_duration = 0.1f;
    // Release a tier only after the camera moves this fraction inside the
    // enter threshold. Keeps camera jitter from toggling the proxy each frame.
    f32 release_fraction = 0.1f;
};

// How a tier's `transition_distance` is compared against the camera.
//
// (a distance threshold replaces
// the screen-size threshold so meshes of different sizes swap at the same
// distance
// Whale already measures in metres; what the port
// adds is that the measurement reaches the *surface* rather than the centre, so
// a wide cluster and a narrow one with the same threshold switch at the same
// distance from their geometry.
//
// Centre is the default and keeps the v1 numbers: a camera inside a 64 m cell
// stays nearer to that cell's centre than to its surface, so the detailed
// sources keep drawing. NearestPoint is opt-in.
enum class HlodTransitionMeasure {
    Centre,
    NearestPoint,
};

struct HlodDraw {
    bool proxy = false;
    u32 id = kInvalidHlodId; // source id when !proxy, proxy id when proxy
    u32 entity = 0;
    u32 mesh = 0;
    u32 material = 0;
    AABB bounds{};
    f32 opacity = 1.0f;
    // 0 = source mesh, 1 = near proxy, 2 = far proxy.
    u32 level = 0;
};

struct HlodCollisionDraw {
    u32 proxy_id = kInvalidHlodId;
    AABB bounds{};
    u32 layer = 0;
    f32 opacity = 0.0f;
    u32 level = 0;
    // Source ids covered by this proxy; the caller suppresses their colliders
    // while this draw is active.
    std::vector<u32> sources;
};

struct HlodStats {
    u32 source_items = 0;
    u32 rendered_sources = 0;
    u32 rendered_near = 0;
    u32 rendered_far = 0;
    u32 drawables = 0;
};

struct HlodFrame {
    std::vector<HlodDraw> draws;
    std::vector<HlodCollisionDraw> collisions;
    HlodStats stats{};
    u64 frame = 0;
};

// Selects source meshes or cluster proxies per camera distance and produces
// complementary opacity weights. Weights sum to one for every source during a
// transition, so a moved camera never drops a cluster between tiers.
class HlodHandoff {
public:
    HlodHandoff();
    ~HlodHandoff();

    HlodHandoff(const HlodHandoff&) = delete;
    HlodHandoff& operator=(const HlodHandoff&) = delete;
    HlodHandoff(HlodHandoff&&) = delete;
    HlodHandoff& operator=(HlodHandoff&&) = delete;

    void reset();

    // Optional override of the default 0.1 s fade and 10% release hysteresis.
    void set_switch_settings(const HlodSwitchSettings& settings);

    // Opt-in distance measurement for `transition_distance` (default Centre,
    // byte-identical to v1). NearestPoint compares the camera against the
    // nearest point of a proxy's bounds, so a tier switches at the distance its
    // threshold names, measured from geometry, whatever the cluster spans.
    // Changing it re-evaluates on the next update(); it never rewrites a
    // proxy's stored `transition_distance`.
    void set_transition_measure(HlodTransitionMeasure measure) noexcept;
    [[nodiscard]] HlodTransitionMeasure transition_measure() const noexcept;

    // Returns false for duplicate/unknown source or proxy ids, bad level values,
    // or a level-0 parent that is not a level-1 proxy. On failure the handoff is
    // left empty and source geometry should be drawn normally.
    [[nodiscard]] bool set_scene(std::span<const HlodSourceItem> sources, std::span<const HlodProxy> proxies);
    [[nodiscard]] bool set_scene(std::span<const HlodSourceItem> sources, const IHlodProxyProvider& provider);

    // Streaming/R6 hook. A non-resident proxy never replaces sources.
    [[nodiscard]] bool set_proxy_resident(u32 proxy_id, bool resident);

    // Advances the 0.1 s fade and rebuilds frame(). `dt` is clamped to one fade
    // duration so a teleport cannot snap a tier in a single frame.
    void update(const Vec3& camera_position, f32 dt);

    [[nodiscard]] const HlodFrame& frame() const noexcept;
    [[nodiscard]] u32 proxy_count() const noexcept;
    [[nodiscard]] bool valid() const noexcept;

    // Current blended weight of a proxy in [0, 1]; 0 for an unknown id.
    [[nodiscard]] f32 proxy_weight(u32 proxy_id) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::scene

#include "whale/scene/Hlod.h"
#include "test_framework.h"

#include <cmath>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::scene;

namespace {

HlodSourceItem make_source(u32 id, f32 x, f32 z, bool dynamic = false) {
    HlodSourceItem source;
    source.id = id;
    source.entity = id + 100;
    source.mesh = 1000 + id;
    source.material = 7;
    source.bounds = AABB::from_center_extents({x, 0.5f, z}, {0.25f, 0.5f, 0.25f});
    source.dynamic = dynamic;
    return source;
}

std::vector<HlodSourceItem> make_cluster(u32 count) {
    std::vector<HlodSourceItem> sources;
    sources.reserve(count);
    for (u32 index = 0; index < count; ++index) {
 // Keep the whole cluster inside one positive 64 m cell: cells are
 // floor-binned, so a grid straddling 0 would split across cells and
 // these fixtures assume exactly one near and one far proxy.
        const f32 x = 0.25f + static_cast<f32>(index % 4) * 0.5f;
        const f32 z = 0.25f + static_cast<f32>(index / 4) * 0.5f;
        sources.push_back(make_source(index + 1, x, z));
    }
    return sources;
}

void make_resident(std::vector<HlodProxy>& proxies) {
    for (HlodProxy& proxy : proxies) {
        proxy.resident = true;
        proxy.mesh = 9000 + proxy.id;
        proxy.material = 11;
    }
}

u32 proxy_at_level(const std::vector<HlodProxy>& proxies, u32 level) {
    for (const HlodProxy& proxy : proxies) {
        if (proxy.level == level) {
            return proxy.id;
        }
    }
    return kInvalidHlodId;
}

f32 draw_opacity(const HlodFrame& frame, bool proxy, u32 id) {
    f32 result = 0.0f;
    for (const HlodDraw& draw : frame.draws) {
        if (draw.proxy == proxy && draw.id == id) {
            result += draw.opacity;
        }
    }
    return result;
}

f32 representation_total(const HlodFrame& frame, u32 source_id, u32 near_id, u32 far_id) {
    return draw_opacity(frame, false, source_id) + draw_opacity(frame, true, near_id) +
           draw_opacity(frame, true, far_id);
}

const HlodCollisionDraw* find_collision(const HlodFrame& frame, u32 proxy_id) {
    for (const HlodCollisionDraw& collision : frame.collisions) {
        if (collision.proxy_id == proxy_id) {
            return &collision;
        }
    }
    return nullptr;
}

struct FakeProxyProvider final : IHlodProxyProvider {
    std::vector<HlodProxy> list;
    bool resident = true;

    [[nodiscard]] std::span<const HlodProxy> proxies() const override { return list; }

    [[nodiscard]] bool proxy_resident(u32 proxy_id) const override {
        (void)proxy_id;
        return resident;
    }
};

} // namespace

TEST_CASE(hlod_builder_clusters_stably_at_64m_and_256m) {
    std::vector<HlodSourceItem> sources;
    for (u32 index = 0; index < 6; ++index) {
        sources.push_back(make_source(index + 1, 10.0f + static_cast<f32>(index), 10.0f));
    }
    sources.push_back(make_source(20, 100.0f, 10.0f));
    sources.push_back(make_source(21, 101.0f, 10.0f));

    const std::vector<HlodProxy> first = HlodProxyBuilder::build(sources);
    const std::vector<HlodProxy> second = HlodProxyBuilder::build(sources);

    REQUIRE(first.size() == 3);
    REQUIRE(second.size() == first.size());
    for (usize index = 0; index < first.size(); ++index) {
        CHECK(first[index].id == second[index].id);
        CHECK(first[index].level == second[index].level);
        CHECK(first[index].sources == second[index].sources);
        CHECK_NEAR(first[index].bounds.min.x, second[index].bounds.min.x, 1.0e-6);
        CHECK_NEAR(first[index].bounds.max.z, second[index].bounds.max.z, 1.0e-6);
    }

    CHECK(first[0].level == 0);
    CHECK(first[1].level == 0);
    CHECK(first[0].sources.size() == 6);
    CHECK(first[1].sources.size() == 2);
    CHECK_NEAR(first[0].transition_distance, 64.0f, 1.0e-6);
    CHECK(first[0].parent == first[2].id);
    CHECK(first[1].parent == first[2].id);

    CHECK(first[2].level == 1);
    CHECK(first[2].sources.size() == 8);
    CHECK_NEAR(first[2].transition_distance, 256.0f, 1.0e-6);
    CHECK(first[2].parent == kInvalidHlodId);

    CHECK(first[2].collision.enabled);
    CHECK_NEAR(first[2].collision.bounds.min.x, 9.75f, 1.0e-5);
    CHECK_NEAR(first[2].collision.bounds.max.x, 101.25f, 1.0e-5);
    CHECK(first[2].collision.layer == 1);

    CHECK(first[2].bounds.contains(first[0].bounds.min));
    CHECK(first[2].bounds.contains(first[1].bounds.max));
    CHECK(!first[0].resident);
    CHECK(first[0].mesh == 0);
}

TEST_CASE(hlod_builder_handles_negative_cells_and_dynamic_sources) {
    std::vector<HlodSourceItem> sources = {
        make_source(1, -300.0f, -10.0f),
        make_source(2, -299.0f, -11.0f),
        make_source(3, -300.0f, -10.0f, true),
        make_source(4, 5.0f, 5.0f, true),
    };

    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    REQUIRE(proxies.size() == 2);
    for (const HlodProxy& proxy : proxies) {
        for (const u32 source_id : proxy.sources) {
            CHECK(source_id == 1 || source_id == 2);
        }
    }
    CHECK(proxies[0].bounds.min.x < -300.0f);
    CHECK(proxies[1].bounds.max.x < 10.0f);

    HlodHandoff handoff;
    make_resident(proxies);
    REQUIRE(handoff.set_scene(sources, proxies));
    CHECK(handoff.proxy_count() == 2);

 // Dynamic sources are never clustered, but they must still be drawn.
    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({300.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(draw_opacity(handoff.frame(), false, 3) > 0.99f);
    CHECK(draw_opacity(handoff.frame(), false, 4) > 0.99f);
    CHECK(draw_opacity(handoff.frame(), false, 1) < 0.01f);
    CHECK(draw_opacity(handoff.frame(), false, 2) < 0.01f);
}

TEST_CASE(hlod_distance_switch_keeps_complementary_fade_over_600m) {
    std::vector<HlodSourceItem> sources = make_cluster(8);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 near_id = proxy_at_level(proxies, 0);
    const u32 far_id = proxy_at_level(proxies, 1);
    REQUIRE(near_id != kInvalidHlodId);
    REQUIRE(far_id != kInvalidHlodId);

    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, proxies));

    const f32 dt = 1.0f / 60.0f;
    const f32 max_step = dt / 0.1f;
    f32 previous_near = 0.0f;
    f32 previous_far = 0.0f;

    for (u32 frame = 0; frame <= 600; ++frame) {
        const f32 camera_x = static_cast<f32>(frame);
        handoff.update({camera_x, 1.0f, 0.0f}, dt);
        const HlodFrame& output = handoff.frame();

        const f32 near_weight = handoff.proxy_weight(near_id);
        const f32 far_weight = handoff.proxy_weight(far_id);
        CHECK(std::fabs(near_weight - previous_near) <= max_step + 1.0e-4f);
        CHECK(std::fabs(far_weight - previous_far) <= max_step + 1.0e-4f);
        previous_near = near_weight;
        previous_far = far_weight;

        for (const HlodSourceItem& source : sources) {
            CHECK_NEAR(representation_total(output, source.id, near_id, far_id), 1.0f, 1.0e-4);
        }

        if (frame == 30) {
            CHECK(near_weight < 0.01f);
            CHECK(far_weight < 0.01f);
            CHECK_NEAR(draw_opacity(output, false, sources[0].id), 1.0f, 1.0e-4);
        }
        if (frame == 150) {
            CHECK_NEAR(near_weight, 1.0f, 1.0e-4);
            CHECK(far_weight < 0.01f);
            CHECK(draw_opacity(output, false, sources[0].id) < 1.0e-4f);
            CHECK_NEAR(draw_opacity(output, true, near_id), 1.0f, 1.0e-4);
        }
        if (frame == 350) {
            CHECK_NEAR(near_weight, 1.0f, 1.0e-4);
            CHECK_NEAR(far_weight, 1.0f, 1.0e-4);
            CHECK_NEAR(draw_opacity(output, true, far_id), 1.0f, 1.0e-4);
            CHECK(draw_opacity(output, true, near_id) < 1.0e-4f);
        }
        if (frame == 600) {
            CHECK(output.stats.rendered_far == 1);
            CHECK(output.stats.rendered_near == 0);
            CHECK(output.stats.rendered_sources == 0);
        }
    }

 // Move back to the source tier; the same continuity must hold.
    previous_near = handoff.proxy_weight(near_id);
    previous_far = handoff.proxy_weight(far_id);
    for (u32 frame = 600; frame > 0; --frame) {
        handoff.update({static_cast<f32>(frame), 1.0f, 0.0f}, dt);
        const f32 near_weight = handoff.proxy_weight(near_id);
        const f32 far_weight = handoff.proxy_weight(far_id);
        CHECK(std::fabs(near_weight - previous_near) <= max_step + 1.0e-4f);
        CHECK(std::fabs(far_weight - previous_far) <= max_step + 1.0e-4f);
        previous_near = near_weight;
        previous_far = far_weight;
        for (const HlodSourceItem& source : sources) {
            CHECK_NEAR(representation_total(handoff.frame(), source.id, near_id, far_id), 1.0f, 1.0e-4);
        }
    }
    CHECK(handoff.proxy_weight(near_id) < 0.01f);
    CHECK(handoff.proxy_weight(far_id) < 0.01f);
    CHECK_NEAR(draw_opacity(handoff.frame(), false, sources[0].id), 1.0f, 1.0e-4);
}

TEST_CASE(hlod_hysteresis_holds_the_tier_at_the_boundary) {
    std::vector<HlodSourceItem> sources = make_cluster(4);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 near_id = proxy_at_level(proxies, 0);

    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, proxies));
    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({100.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK_NEAR(handoff.proxy_weight(near_id), 1.0f, 1.0e-4);

 // Enter threshold is 64 m and release is 57.6 m: 60 m must stay on the proxy.
    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({60.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK_NEAR(handoff.proxy_weight(near_id), 1.0f, 1.0e-4);

    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({50.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(handoff.proxy_weight(near_id) < 0.01f);
    CHECK_NEAR(draw_opacity(handoff.frame(), false, sources[0].id), 1.0f, 1.0e-4);
}

TEST_CASE(hlod_switch_settings_can_snap_when_fade_is_disabled) {
    std::vector<HlodSourceItem> sources = make_cluster(4);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 near_id = proxy_at_level(proxies, 0);

    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, proxies));
    HlodSwitchSettings settings;
    settings.fade_duration = 0.0f;
    settings.release_fraction = 0.0f;
    handoff.set_switch_settings(settings);
    handoff.update({150.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    CHECK_NEAR(handoff.proxy_weight(near_id), 1.0f, 1.0e-4);
    CHECK_NEAR(draw_opacity(handoff.frame(), true, near_id), 1.0f, 1.0e-4);
}

TEST_CASE(hlod_unresident_proxies_keep_source_meshes_visible) {
    std::vector<HlodSourceItem> sources = make_cluster(6);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    REQUIRE(!proxies.empty());

    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, proxies));
    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({400.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }

    const HlodFrame& output = handoff.frame();
    CHECK(output.draws.size() == sources.size());
    CHECK(output.stats.rendered_sources == sources.size());
    CHECK(output.stats.rendered_near == 0);
    CHECK(output.stats.rendered_far == 0);
    CHECK(output.collisions.empty());
    for (const HlodDraw& draw : output.draws) {
        CHECK(!draw.proxy);
        CHECK_NEAR(draw.opacity, 1.0f, 1.0e-4);
    }
}

TEST_CASE(hlod_collision_stub_tracks_the_dominant_tier) {
    std::vector<HlodSourceItem> sources = make_cluster(5);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 near_id = proxy_at_level(proxies, 0);
    const u32 far_id = proxy_at_level(proxies, 1);
    REQUIRE(near_id != kInvalidHlodId);
    REQUIRE(far_id != kInvalidHlodId);

    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, proxies));
    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({150.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    REQUIRE(handoff.frame().collisions.size() == 1);
    const HlodCollisionDraw* near_collision = find_collision(handoff.frame(), near_id);
    REQUIRE(near_collision != nullptr);
    CHECK(near_collision->level == 1);
    CHECK(near_collision->sources.size() == 5);
    CHECK_NEAR(near_collision->bounds.min.x, proxies[0].collision.bounds.min.x, 1.0e-5);

    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({400.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    REQUIRE(handoff.frame().collisions.size() == 1);
    const HlodCollisionDraw* far_collision = find_collision(handoff.frame(), far_id);
    REQUIRE(far_collision != nullptr);
    CHECK(far_collision->level == 2);
    CHECK(far_collision->opacity > 0.99f);

    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({0.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(handoff.frame().collisions.empty());
}

TEST_CASE(hlod_reports_draw_reduction_for_a_large_cluster) {
    std::vector<HlodSourceItem> sources;
    for (u32 index = 0; index < 100; ++index) {
        sources.push_back(
            make_source(index + 1, static_cast<f32>(index % 10) * 0.2f, static_cast<f32>(index / 10) * 0.2f));
    }
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    REQUIRE(proxies.size() == 2);

    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, proxies));
    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({0.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(handoff.frame().stats.drawables == 100);
    CHECK(handoff.frame().stats.rendered_sources == 100);

    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({150.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(handoff.frame().stats.drawables == 1);
    CHECK(handoff.frame().stats.rendered_near == 1);
    CHECK(handoff.frame().stats.rendered_sources == 0);

    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({400.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(handoff.frame().stats.drawables == 1);
    CHECK(handoff.frame().stats.rendered_far == 1);
    CHECK(handoff.frame().stats.rendered_near == 0);
}

TEST_CASE(hlod_r6_provider_interface_supplies_resident_proxies) {
    std::vector<HlodSourceItem> sources = make_cluster(4);
    std::vector<HlodProxy> built = HlodProxyBuilder::build(sources);
    REQUIRE(built.size() == 2);

    FakeProxyProvider provider;
    provider.list = built;
    provider.resident = true;
    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, provider));
    for (u32 frame = 0; frame < 30; ++frame) {
        handoff.update({150.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(handoff.frame().stats.rendered_near == 1);
    CHECK(handoff.frame().stats.rendered_sources == 0);

    provider.resident = false;
    HlodHandoff fallback;
    REQUIRE(fallback.set_scene(sources, provider));
    for (u32 frame = 0; frame < 30; ++frame) {
        fallback.update({150.0f, 1.0f, 0.0f}, 1.0f / 60.0f);
    }
    CHECK(fallback.frame().stats.rendered_near == 0);
    CHECK(fallback.frame().stats.rendered_sources == sources.size());
}

TEST_CASE(hlod_rejects_invalid_scene_descriptions) {
    std::vector<HlodSourceItem> sources = make_cluster(4);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    REQUIRE(proxies.size() == 2);

    HlodHandoff handoff;
    std::vector<HlodSourceItem> duplicate_sources = sources;
    duplicate_sources.push_back(sources[0]);
    CHECK(!handoff.set_scene(duplicate_sources, proxies));
    CHECK(!handoff.valid());

    std::vector<HlodProxy> unknown_source = proxies;
    unknown_source[0].sources.push_back(9999);
    CHECK(!handoff.set_scene(sources, unknown_source));

    std::vector<HlodProxy> bad_parent = proxies;
    bad_parent[0].parent = 1234;
    CHECK(!handoff.set_scene(sources, bad_parent));

    std::vector<HlodProxy> duplicate_proxy = proxies;
    duplicate_proxy.push_back(proxies[0]);
    CHECK(!handoff.set_scene(sources, duplicate_proxy));

    CHECK(handoff.set_scene(sources, proxies));
    CHECK(!handoff.set_proxy_resident(9999, true));
}

TEST_CASE(hlod_rebuild_preserves_proxy_fade) {
    std::vector<HlodSourceItem> sources = make_cluster(8);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 near_id = proxy_at_level(proxies, 0);
    REQUIRE(near_id != kInvalidHlodId);

    HlodHandoff handoff;
    const f32 dt = 1.0f / 60.0f;
 // Streaming rebuilds the scene every frame. Restarting the fade on each
 // rebuild would leave the proxy at one frame's step (~0.17) forever.
    for (u32 frame = 0; frame < 120; ++frame) {
        REQUIRE(handoff.set_scene(sources, proxies));
        handoff.update({200.0f, 1.0f, 0.0f}, dt);
    }
    CHECK_NEAR(handoff.proxy_weight(near_id), 1.0f, 1.0e-3f);
    CHECK_NEAR(draw_opacity(handoff.frame(), true, near_id), 1.0f, 1.0e-3f);
}

TEST_CASE(hlod_rebuild_does_not_borrow_fade_across_a_shifted_cell) {
    std::vector<HlodSourceItem> sources = make_cluster(4);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 near_id = proxy_at_level(proxies, 0);
    REQUIRE(near_id != kInvalidHlodId);

    HlodHandoff handoff;
    const f32 dt = 1.0f / 60.0f;
    for (u32 frame = 0; frame < 60; ++frame) {
        REQUIRE(handoff.set_scene(sources, proxies));
        handoff.update({200.0f, 1.0f, 0.0f}, dt);
    }
    REQUIRE(handoff.proxy_weight(near_id) > 0.9f);

 // A ring shift reuses the ordinal id for a different cell. The identity check
 // must start the new cell at zero instead of inheriting the old fade.
    std::vector<HlodProxy> shifted = proxies;
    for (HlodProxy& proxy : shifted) {
        proxy.bounds.min.x += 128.0f;
        proxy.bounds.max.x += 128.0f;
    }
    REQUIRE(handoff.set_scene(sources, shifted));
    CHECK_NEAR(handoff.proxy_weight(near_id), 0.0f, 1.0e-6f);
}


// the reference's threshold swap is measured against the surface of the geometry, because a
// centre-measured threshold lets a wide cluster switch long before anything is
// the threshold distance away, so a building and a crate swap at two different
// places. Whale measures in metres already; the port adds the surface-referenced
// measurement as an opt-in, leaving the documented centre behaviour alone.

namespace {

// Sources spread across one 256 m far cell, so the far proxy spans over 105 m
// and its centre sits half that span past its own surface.
std::vector<HlodSourceItem> make_wide_cluster() {
    std::vector<HlodSourceItem> sources;
    for (u32 index = 0; index < 8; ++index) {
        const f32 x = 100.0f + static_cast<f32>(index) * 15.0f;
        sources.push_back(make_source(index + 1, x, 100.0f));
    }
    return sources;
}

// Settles `proxy_id` at a fixed camera position and returns its blended weight.
// The camera sits on the proxy's centre in y/z, so the distance is measured along
// x alone: the two rules then differ by exactly the bounds' half extent.
f32 settled_proxy_weight(HlodTransitionMeasure measure, const std::vector<HlodSourceItem>& sources,
                         const std::vector<HlodProxy>& proxies, u32 proxy_id,
                         const HlodProxy& proxy, f32 camera_x) {
    HlodHandoff handoff;
    handoff.set_transition_measure(measure);
    if (!handoff.set_scene(sources, proxies)) {
        return -1.0f;
    }
    const Vec3 camera{camera_x, proxy.bounds.center().y, proxy.bounds.center().z};
    for (u32 frame = 0; frame < 240; ++frame) {
        handoff.update(camera, 1.0f / 60.0f);
    }
    return handoff.proxy_weight(proxy_id);
}

const HlodProxy* find_proxy(const std::vector<HlodProxy>& proxies, u32 id) {
    for (const HlodProxy& proxy : proxies) {
        if (proxy.id == id) {
            return &proxy;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE(hlod_transition_distance_defaults_to_the_bounds_centre) {
    std::vector<HlodSourceItem> sources = make_cluster(4);
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);

    HlodHandoff handoff;
    REQUIRE(handoff.set_scene(sources, proxies));
 // Default is the v1 measurement, so every existing number is unchanged.
    CHECK(handoff.transition_measure() == HlodTransitionMeasure::Centre);

    const u32 near_id = proxy_at_level(proxies, 0);
    const HlodProxy* near = find_proxy(proxies, near_id);
    REQUIRE(near != nullptr);
    const f32 engagement = near->bounds.center().x + near->transition_distance;

 // Half a metre inside the switch point keeps the sources; at it the proxy
 // takes over, exactly as before this gate existed.
    CHECK(settled_proxy_weight(HlodTransitionMeasure::Centre, sources, proxies, near_id, *near,
                               engagement - 0.5f) < 0.01f);
    CHECK(settled_proxy_weight(HlodTransitionMeasure::Centre, sources, proxies, near_id, *near,
                               engagement) > 0.99f);
}

TEST_CASE(hlod_transition_measure_reaches_the_bounds_surface) {
    std::vector<HlodSourceItem> sources = make_wide_cluster();
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 far_id = proxy_at_level(proxies, 1);
    const HlodProxy* far = find_proxy(proxies, far_id);
    REQUIRE(far != nullptr);
    REQUIRE(far->level == 1);

 // The cluster's centre sits half its span past its own surface, so the two
 // measurements disagree by exactly that much.
    const f32 centre_engagement = far->bounds.center().x + far->transition_distance;
    const f32 surface_engagement = far->bounds.max.x + far->transition_distance;
    const f32 half_span = 0.5f * (far->bounds.max.x - far->bounds.min.x);
    CHECK_NEAR(surface_engagement - centre_engagement, half_span, 1.0e-4);
    CHECK(half_span > 50.0f); // the fixture is wide enough for the gap to matter

 // Centre (v1): the proxy is already engaged half a span before anything is
 // the threshold distance away from the cluster.
    CHECK(settled_proxy_weight(HlodTransitionMeasure::Centre, sources, proxies, far_id, *far,
                              centre_engagement - 0.5f) < 0.01f);
    CHECK(settled_proxy_weight(HlodTransitionMeasure::Centre, sources, proxies, far_id, *far,
                               centre_engagement) > 0.99f);

 // Nearest point: the same threshold now names a distance from geometry, so
 // the cluster keeps its detail until the camera is that far from its surface.
    CHECK(settled_proxy_weight(HlodTransitionMeasure::NearestPoint, sources, proxies, far_id, *far,
                               surface_engagement - 0.5f) < 0.01f);
    CHECK(settled_proxy_weight(HlodTransitionMeasure::NearestPoint, sources, proxies, far_id, *far,
                               surface_engagement) > 0.99f);
    CHECK(settled_proxy_weight(HlodTransitionMeasure::NearestPoint, sources, proxies, far_id, *far,
                               centre_engagement) < 0.01f);

 // Inside the bounds the nearest point is zero, so the gate cannot be reached
 // by a camera standing on the cluster (the centre path also keeps sources).
    CHECK(settled_proxy_weight(HlodTransitionMeasure::NearestPoint, sources, proxies, far_id, *far,
                               far->bounds.min.x - 0.5f) < 0.01f);
}

// Sum of every draw that can represent one source: its own mesh plus each near
// proxy that lists it plus the far tier. The wide cluster spans several near
// cells, so this is the form of the invariant that does not assume one of each.
f32 full_representation(const HlodFrame& frame, u32 source_id, const std::vector<HlodProxy>& proxies,
                        u32 far_id) {
    f32 total = draw_opacity(frame, false, source_id);
    for (const HlodProxy& proxy : proxies) {
        if (proxy.level != 0) {
            continue;
        }
        for (const u32 owned : proxy.sources) {
            if (owned == source_id) {
                total += draw_opacity(frame, true, proxy.id);
                break;
            }
        }
    }
    return total + draw_opacity(frame, true, far_id);
}

TEST_CASE(hlod_nearest_point_measure_keeps_complementary_fade) {
    std::vector<HlodSourceItem> sources = make_wide_cluster();
    std::vector<HlodProxy> proxies = HlodProxyBuilder::build(sources);
    make_resident(proxies);
    const u32 near_id = proxy_at_level(proxies, 0);
    const u32 far_id = proxy_at_level(proxies, 1);
    REQUIRE(near_id != kInvalidHlodId);
    REQUIRE(far_id != kInvalidHlodId);

    HlodHandoff handoff;
    handoff.set_transition_measure(HlodTransitionMeasure::NearestPoint);
    REQUIRE(handoff.set_scene(sources, proxies));
    CHECK(handoff.transition_measure() == HlodTransitionMeasure::NearestPoint);

    const f32 dt = 1.0f / 60.0f;
    const f32 max_step = dt / 0.1f;
    f32 previous_near = 0.0f;
    f32 previous_far = 0.0f;
    for (u32 frame = 0; frame <= 600; ++frame) {
        handoff.update({static_cast<f32>(frame), 0.5f, 100.0f}, dt);
        const HlodFrame& output = handoff.frame();
        const f32 near_weight = handoff.proxy_weight(near_id);
        const f32 far_weight = handoff.proxy_weight(far_id);
 // The 0.1 s cross-fade still steps at most one frame's worth, so no
 // cluster is ever dropped between tiers.
        CHECK(std::fabs(near_weight - previous_near) <= max_step + 1.0e-4f);
        CHECK(std::fabs(far_weight - previous_far) <= max_step + 1.0e-4f);
        previous_near = near_weight;
        previous_far = far_weight;
        for (const HlodSourceItem& source : sources) {
            CHECK_NEAR(full_representation(output, source.id, proxies, far_id), 1.0f, 1.0e-4);
        }
    }
}
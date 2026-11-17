#include "whale/net/NetInterest.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

struct Lcg {
    u64 state = 0x9E3779B97F4A7C15ull;

    u32 next() {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<u32>(state >> 33);
    }

    f32 range(f32 low, f32 high) {
        const f32 unit = static_cast<f32>(next() & 0xFFFFFFu) / static_cast<f32>(0x1000000u);
        return low + (high - low) * unit;
    }
};

std::vector<NetId> sorted(std::vector<NetId> ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

} // namespace

TEST_CASE(net_interest_grid_matches_bruteforce) {
    Lcg random;
    std::vector<InterestEntity> entities;
    entities.reserve(600);
    for (u32 index = 0; index < 600; ++index) {
        entities.push_back(InterestEntity{
            NetId(index + 1u, 1u),
            Vec3(random.range(-500.0f, 500.0f), random.range(-10.0f, 10.0f),
                 random.range(-500.0f, 500.0f)),
        });
    }

    InterestSettings settings;
    settings.cell_size = 32.0f;
    settings.world_half_extent = 512.0f;
    settings.radius = 75.0f;
    settings.leave_radius = 85.0f;

    InterestGrid grid;
    grid.rebuild(entities, settings);
    CHECK(grid.entity_count() == entities.size());

    for (u32 sample = 0; sample < 24; ++sample) {
        InterestView view;
        view.position = Vec3(random.range(-480.0f, 480.0f), 0.0f,
                             random.range(-480.0f, 480.0f));
        view.forward = Vec3(random.range(-1.0f, 1.0f), 0.0f, random.range(-1.0f, 1.0f));
        if (std::fabs(view.forward.x) + std::fabs(view.forward.z) < 1.0e-3f) {
            view.forward = Vec3(1.0f, 0.0f, 0.0f);
        }
        std::vector<NetId> from_grid;
        grid.query(view, settings, from_grid);
        const std::vector<NetId> expected = interest_query_bruteforce(entities, view, settings);
        CHECK(sorted(from_grid) == expected);
    }
}

TEST_CASE(net_interest_view_cone_and_near_radius) {
    std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(0.0f, 0.0f, 20.0f)},   // in front
        InterestEntity{NetId(2u, 1u), Vec3(0.0f, 0.0f, -20.0f)},  // behind
        InterestEntity{NetId(3u, 1u), Vec3(0.0f, 0.0f, -1.0f)},   // behind but near
    };

    InterestSettings settings;
    settings.radius = 40.0f;
    settings.leave_radius = 44.0f;
    settings.view_cone_cos = 0.5f; // 60 degree half-angle
    settings.view_cone_near_radius = 2.0f;

    InterestGrid grid;
    grid.rebuild(entities, settings);

    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    view.forward = Vec3(0.0f, 0.0f, 1.0f);

    std::vector<NetId> result;
    grid.query(view, settings, result);
    CHECK(result.size() == 2u);
    CHECK(std::find(result.begin(), result.end(), NetId(1u, 1u)) != result.end());
    CHECK(std::find(result.begin(), result.end(), NetId(3u, 1u)) != result.end());
    CHECK(std::find(result.begin(), result.end(), NetId(2u, 1u)) == result.end());
}

TEST_CASE(net_interest_leave_radius_keeps_known_entity) {
    InterestSettings settings;
    settings.radius = 50.0f;
    settings.leave_radius = 60.0f;

    const InterestEntity entity{NetId(7u, 2u), Vec3(55.0f, 0.0f, 0.0f)};
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);

    CHECK(!interest_relevant(entity, view, settings, false, false, false));
    CHECK(interest_relevant(entity, view, settings, true, false, false));
    CHECK(interest_relevant(entity, view, settings, false, true, false));
    CHECK(interest_relevant(entity, view, settings, false, false, true));
}

TEST_CASE(net_interest_out_of_world_entities_are_clamped_not_lost) {
    std::vector<InterestEntity> entities{
        InterestEntity{NetId(1u, 1u), Vec3(0.0f, 0.0f, 0.0f)},
        InterestEntity{NetId(2u, 1u), Vec3(5000.0f, 0.0f, 5000.0f)},
    };
    InterestSettings settings;
    settings.radius = 10.0f;
    settings.leave_radius = 12.0f;
    settings.world_half_extent = 64.0f;

    InterestGrid grid;
    grid.rebuild(entities, settings);
    InterestView view;
    view.position = Vec3(0.0f, 0.0f, 0.0f);
    std::vector<NetId> result;
    grid.query(view, settings, result);
    CHECK(result.size() == 1u);
    CHECK(result.front() == NetId(1u, 1u));
}

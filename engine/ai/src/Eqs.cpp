#include "whale/ai/Eqs.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace whale::ai {

namespace {

constexpr f32 kScoreEpsilon = 1.0e-6f;

[[nodiscard]] f32 horizontal_squared(const Vec3& a, const Vec3& b) noexcept {
    const f32 dx = a.x - b.x;
    const f32 dz = a.z - b.z;
    return dx * dx + dz * dz;
}

[[nodiscard]] f32 raw_distance(const EqsTest& test, const Vec3& from, const Vec3& to) noexcept {
    if (test.use_2d) {
        return std::sqrt(horizontal_squared(from, to));
    }
    return distance(from, to);
}

[[nodiscard]] f32 clamp01(f32 value) noexcept {
    return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
}

[[nodiscard]] f32 normalize_score(const EqsTest& test, f32 raw) noexcept {
    if (test.score_max > test.score_min) {
        const f32 t = clamp01((raw - test.score_min) / (test.score_max - test.score_min));
        return test.high_is_better ? t : 1.0f - t;
    }
    const bool above = raw >= test.score_max;
    return test.high_is_better ? (above ? 1.0f : 0.0f) : (above ? 0.0f : 1.0f);
}

struct Projected {
    Vec3 location{};
    bool available = false;
};

// A grid step count must be clamped in floating point BEFORE the cast: a tiny spacing
// against a large extent makes extent / spacing exceed u32, and converting an
// out-of-range float to u32 is undefined behaviour (measured: a 1e9 extent with a 1e-9
// spacing produced one point instead of the capped grid).
[[nodiscard]] u32 grid_steps(f32 extent, f32 spacing) noexcept {
    const f32 ratio = extent / spacing;
    if (!(ratio > 0.0f)) {
        return 0u; // zero extent, or a NaN ratio
    }
    const f32 capped = std::min(ratio, static_cast<f32>(kEqsMaxItems));
    return static_cast<u32>(std::floor(capped));
}

[[nodiscard]] bool finite_vec3(const Vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// Scores are compared in buckets of kScoreEpsilon so that "within epsilon" becomes a real
// equivalence relation. Comparing the raw difference is NOT transitive: scores 0.5000000,
// 0.5000006 and 0.5000012 with generation indices 0, 1, 2 give a < b (by index), b < c (by
// index) and c < a (by score) - a cycle, which is undefined behaviour for std::stable_sort.
// Bucketing gives every item one rank, so the order is total: bucket descending, then
// generation index ascending.
[[nodiscard]] i64 score_bucket(f32 score) noexcept {
    // No integer-literal suffix here: `1'000'000'000'000i64` is not a C++ suffix (GCC
    // rejects it as "invalid suffix 'i64' on integer constant"), and the value fits in
    // i64, so the declared type already carries the width.
    constexpr i64 kBucketLimit = 1'000'000'000'000;
    if (std::isnan(score)) {
        return -kBucketLimit; // a NaN score has no rank: sort it last
    }
    const f64 scaled = static_cast<f64>(score) / static_cast<f64>(kScoreEpsilon);
    if (!std::isfinite(scaled)) {
        return scaled > 0.0 ? kBucketLimit : -kBucketLimit;
    }
    if (scaled >= static_cast<f64>(kBucketLimit)) {
        return kBucketLimit;
    }
    if (scaled <= -static_cast<f64>(kBucketLimit)) {
        return -kBucketLimit;
    }
    return static_cast<i64>(std::llround(scaled));
}

[[nodiscard]] Projected project_if_needed(const EqsContext& context, const Vec3& position,
                                          bool project) {
    Projected result;
    result.location = position;
    result.available = true;
    if (!project || context.navmesh == nullptr) {
        return result;
    }
    const navigation::NavClosestPoint closest = context.navmesh->closest_point(position, 2.0f);
    if (!closest.found) {
        result.available = false;
        return result;
    }
    result.location = closest.point;
    return result;
}

// The generator's own item kind. A ring/grid projected onto the navmesh produces
// navmesh locations, so its kind follows the projection flag; NavRandom always
// samples the mesh. A Composite reports the kind its children share, or Plane when
// it is empty or mismatched (both produce nothing).
[[nodiscard]] EqsItemKind generator_item_kind(const EqsGenerator& generator) noexcept {
    switch (generator.type) {
    case EqsGeneratorType::NavRandom:
        return EqsItemKind::Nav;
    case EqsGeneratorType::Composite: {
        if (generator.children.empty()) {
            return EqsItemKind::Plane;
        }
        const EqsItemKind first = generator_item_kind(generator.children.front());
        for (usize index = 1; index < generator.children.size(); ++index) {
            if (generator_item_kind(generator.children[index]) != first) {
                return EqsItemKind::Plane;
            }
        }
        return first;
    }
    case EqsGeneratorType::Ring:
    case EqsGeneratorType::Grid:
        break;
    }
    return generator.project_to_nav ? EqsItemKind::Nav : EqsItemKind::Plane;
}

} // namespace

EqsItemKind eqs_generator_item_kind(const EqsGenerator& generator) noexcept {
    return generator_item_kind(generator);
}

bool eqs_composite_is_flattened(const EqsGenerator& composite) noexcept {
    if (composite.type != EqsGeneratorType::Composite) {
        return true; // a leaf always flattens
    }
    if (composite.children.empty()) {
        return false;
    }
    const EqsItemKind kind = generator_item_kind(composite.children.front());
    for (const EqsGenerator& child : composite.children) {
        // Nested composites first, then the enclosing one: a mismatching child stops
        // its parent whatever the parent's other children agree on.
        if (!eqs_composite_is_flattened(child)) {
            return false;
        }
        if (generator_item_kind(child) != kind) {
            return false;
        }
    }
    return true;
}

EqsCompositeReport eqs_inspect_composite(const EqsGenerator& composite) noexcept {
    EqsCompositeReport report;
    if (composite.type != EqsGeneratorType::Composite) {
        return report; // a leaf is not a composite and has nothing to report
    }
    // What each DIRECT child produces, composite children included: a composite's
    // own kind is the kind its children share, which is what an author needs to see.
    report.child_kinds.reserve(composite.children.size());
    for (const EqsGenerator& child : composite.children) {
        report.child_kinds.push_back(generator_item_kind(child));
    }
    // Composites and mismatches at every depth, nested first - the same order
    // eqs_composite_is_flattened verifies them in, so the counts and the verdict
    // can never come from two different traversals.
    const auto walk = [&report](const EqsGenerator& generator, const auto& self) -> void {
        if (generator.type != EqsGeneratorType::Composite) {
            return;
        }
        ++report.composite_count;
        if (!eqs_composite_is_flattened(generator)) {
            ++report.mismatch_count;
        }
        for (const EqsGenerator& child : generator.children) {
            self(child, self);
        }
    };
    walk(composite, walk);
    report.flattened = eqs_composite_is_flattened(composite);
    return report;
}

namespace {

// Recursive generation. Each child projects with its OWN flag, so a composite's
// items are exactly the items each child would have produced on its own.
void generate_items(const EqsGenerator& generator, const EqsContext& context,
                    u32& composite_mismatches, Array<Vec3>& positions,
                    Array<EqsItemKind>& kinds) {
    const auto emit = [&](const Vec3& position) {
        if (positions.size() >= kEqsMaxItems) {
            return;
        }
        const Projected projected =
            project_if_needed(context, position, generator.project_to_nav);
        if (projected.available) {
            positions.push_back(projected.location);
            kinds.push_back(generator_item_kind(generator));
        }
    };

    switch (generator.type) {
    case EqsGeneratorType::Ring: {
        if (generator.points == 0 || !finite_vec3(generator.center) ||
            !std::isfinite(generator.radius)) {
            break; // a NaN centre/radius would emit NaN points that poison every test
        }
        const u32 count = std::min(generator.points, kEqsMaxItems);
        const f32 step = (2.0f * std::numbers::pi_v<f32>) / static_cast<f32>(count);
        for (u32 index = 0; index < count; ++index) {
            const f32 angle = step * static_cast<f32>(index);
            emit(Vec3{generator.center.x + std::cos(angle) * generator.radius, generator.center.y,
                      generator.center.z + std::sin(angle) * generator.radius});
        }
        break;
    }
    case EqsGeneratorType::Grid: {
        if (!(generator.spacing > 0.0f) || !finite_vec3(generator.center) ||
            !std::isfinite(generator.extent.x) || !std::isfinite(generator.extent.z)) {
            break;
        }
        const f32 extent_x = std::fabs(generator.extent.x);
        const f32 extent_z = std::fabs(generator.extent.z);
        const u32 steps_x = grid_steps(extent_x, generator.spacing);
        const u32 steps_z = grid_steps(extent_z, generator.spacing);
        // Keep the candidate cap deterministic: X-major iteration and a hard
        // stop once the cap is reached.
        for (u32 ix = 0; ix <= steps_x * 2 && positions.size() < kEqsMaxItems; ++ix) {
            const f32 x = generator.center.x - extent_x +
                          static_cast<f32>(ix) * generator.spacing;
            for (u32 iz = 0; iz <= steps_z * 2 && positions.size() < kEqsMaxItems; ++iz) {
                const f32 z = generator.center.z - extent_z +
                              static_cast<f32>(iz) * generator.spacing;
                emit(Vec3{x, generator.center.y, z});
            }
        }
        break;
    }
    case EqsGeneratorType::NavRandom: {
        if (context.navmesh == nullptr || generator.count == 0 ||
            !finite_vec3(generator.center) || !std::isfinite(generator.nav_radius)) {
            break;
        }
        u32 seed = generator.seed;
        const u32 wanted = std::min(generator.count, kEqsMaxItems);
        const u32 max_attempts = wanted * 4u + 16u;
        u32 attempts = 0;
        while (positions.size() < wanted && attempts < max_attempts) {
            ++attempts;
            const navigation::NavRandomPoint random = context.navmesh->random_point(&seed);
            if (!random.found) {
                continue;
            }
            if (generator.nav_radius > 0.0f &&
                horizontal_squared(random.point, generator.center) >
                    generator.nav_radius * generator.nav_radius) {
                continue;
            }
            if (positions.size() >= kEqsMaxItems) {
                break;
            }
            positions.push_back(random.point);
            kinds.push_back(EqsItemKind::Nav);
        }
        break;
    }
    case EqsGeneratorType::Composite: {
        // The same rule the inspection API reports: a composite whose children
        // disagree produces nothing, and the count is what tells an author the query
        // is malformed rather than the world being empty.
        if (!eqs_composite_is_flattened(generator)) {
            ++composite_mismatches;
            break;
        }
        for (const EqsGenerator& child : generator.children) {
            if (positions.size() >= kEqsMaxItems) {
                break;
            }
            generate_items(child, context, composite_mismatches, positions, kinds);
        }
        break;
    }
    }
}

} // namespace

EqsGenerator make_ring_generator(const Vec3& center, f32 radius, u32 points) {
    EqsGenerator generator;
    generator.type = EqsGeneratorType::Ring;
    generator.center = center;
    generator.radius = radius;
    generator.points = points;
    return generator;
}

EqsGenerator make_grid_generator(const Vec3& center, const Vec3& extent, f32 spacing) {
    EqsGenerator generator;
    generator.type = EqsGeneratorType::Grid;
    generator.center = center;
    generator.extent = extent;
    generator.spacing = spacing;
    return generator;
}

EqsGenerator make_nav_random_generator(const Vec3& center, u32 count, f32 radius, u32 seed) {
    EqsGenerator generator;
    generator.type = EqsGeneratorType::NavRandom;
    generator.center = center;
    generator.count = count;
    generator.nav_radius = radius;
    generator.seed = seed;
    return generator;
}

EqsGenerator make_composite_generator(Array<EqsGenerator> children) {
    EqsGenerator generator;
    generator.type = EqsGeneratorType::Composite;
    generator.children = std::move(children);
    return generator;
}

EqsTest make_distance_test(f32 score_max, f32 weight) {
    EqsTest test;
    test.type = EqsTestType::Distance;
    test.mode = EqsTestMode::FilterAndScore;
    test.weight = weight;
    test.score_min = 0.0f;
    test.score_max = score_max;
    test.high_is_better = false;
    return test;
}

EqsTest make_dot_test(const Vec3& direction, f32 weight) {
    EqsTest test;
    test.type = EqsTestType::Dot;
    test.mode = EqsTestMode::FilterAndScore;
    test.weight = weight;
    test.score_min = -1.0f;
    test.score_max = 1.0f;
    test.high_is_better = true;
    test.direction = direction;
    return test;
}

EqsTest make_path_distance_test(f32 score_max, f32 weight) {
    EqsTest test;
    test.type = EqsTestType::PathDistance;
    test.mode = EqsTestMode::FilterAndScore;
    test.weight = weight;
    test.score_min = 0.0f;
    test.score_max = score_max;
    test.high_is_better = false;
    return test;
}

EqsTest make_visibility_test(f32 weight) {
    EqsTest test;
    test.type = EqsTestType::Visibility;
    test.mode = EqsTestMode::FilterAndScore;
    test.weight = weight;
    test.score_min = 0.0f;
    test.score_max = 1.0f;
    test.high_is_better = true;
    test.require_visible = true;
    return test;
}

EqsResult run_eqs(const EqsQuery& query, const EqsContext& context) {
    EqsResult result;
    Array<Vec3> positions;
    Array<EqsItemKind> kinds;
    positions.reserve(kEqsMaxItems);
    kinds.reserve(kEqsMaxItems);

    generate_items(query.generator, context, result.composite_mismatches, positions, kinds);

    result.generated = static_cast<u32>(positions.size());
    if (positions.empty()) {
        return result;
    }

    Array<EqsItem> items;
    items.reserve(positions.size());

    for (usize item_index = 0; item_index < positions.size(); ++item_index) {
        const Vec3& location = positions[item_index];
        EqsItem item;
        item.location = location;
        item.kind = kinds[item_index];
        item.index = static_cast<u32>(item_index);
        item.test_scores.resize(query.tests.size());
        for (f32& score : item.test_scores) {
            score = 0.0f;
        }

        bool passes = true;
        f32 weighted_sum = 0.0f;
        f32 total_weight = 0.0f;

        for (usize test_index = 0; test_index < query.tests.size(); ++test_index) {
            const EqsTest& test = query.tests[test_index];
            bool available = true;
            f32 raw = 0.0f;

            switch (test.type) {
            case EqsTestType::Distance:
                raw = raw_distance(test, context.location, location);
                break;
            case EqsTestType::Dot: {
                Vec3 to_item = location - context.location;
                if (test.use_2d) {
                    to_item.y = 0.0f;
                }
                Vec3 reference = test.direction;
                if (test.use_2d) {
                    reference.y = 0.0f;
                }
                const f32 item_length = length(to_item);
                const f32 reference_length = length(reference);
                if (item_length <= kScoreEpsilon || reference_length <= kScoreEpsilon) {
                    raw = 0.0f;
                } else {
                    raw = dot(to_item / item_length, reference / reference_length);
                    if (test.absolute) {
                        raw = std::fabs(raw);
                    }
                }
                break;
            }
            case EqsTestType::PathDistance: {
                if (context.navmesh == nullptr) {
                    available = false;
                    break;
                }
                navigation::NavPathQuerySettings settings;
                const navigation::NavPath path =
                    context.navmesh->find_path(context.location, location, settings);
                if (path.status != navigation::NavPathStatus::Success) {
                    available = false;
                    break;
                }
                raw = path.length();
                break;
            }
            case EqsTestType::Visibility:
                raw = context.visible && context.visible(context.location, location) ? 1.0f : 0.0f;
                break;
            }

            if (!available) {
                passes = false;
                break;
            }

            const bool filters = test.mode == EqsTestMode::Filter ||
                                 test.mode == EqsTestMode::FilterAndScore;
            if (filters) {
                if (test.type == EqsTestType::Visibility && test.require_visible && raw < 0.5f) {
                    passes = false;
                    break;
                }
                if (raw + kScoreEpsilon < test.min_value ||
                    raw - kScoreEpsilon > test.max_value) {
                    passes = false;
                    break;
                }
            }

            const bool scores = test.mode == EqsTestMode::Score ||
                                test.mode == EqsTestMode::FilterAndScore;
            if (scores && test.weight > 0.0f) {
                const f32 score = normalize_score(test, raw);
                item.test_scores[test_index] = score;
                weighted_sum += score * test.weight;
                total_weight += test.weight;
            }
        }

        if (!passes) {
            continue;
        }
        item.score = total_weight > 0.0f ? weighted_sum / total_weight : 1.0f;
        items.push_back(std::move(item));
    }

    result.passed = static_cast<u32>(items.size());
    result.filtered = result.generated - result.passed;

    std::stable_sort(items.begin(), items.end(), [](const EqsItem& a, const EqsItem& b) {
        const i64 bucket_a = score_bucket(a.score);
        const i64 bucket_b = score_bucket(b.score);
        if (bucket_a != bucket_b) {
            return bucket_a > bucket_b;
        }
        return a.index < b.index;
    });

    if (query.best_n > 0 && items.size() > query.best_n) {
        items.resize(query.best_n);
        result.truncated = true;
    }

    result.items = std::move(items);
    return result;
}

} // namespace whale::ai

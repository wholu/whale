#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/navigation/NavMesh.h"

#include <functional>

namespace whale::ai {

// Hard cap on generated candidates per query. Query execution stays bounded no
// matter how the grid or ring is authored.
inline constexpr u32 kEqsMaxItems = 1024;

// The kind of item a generator produces: what a caller may assume about it.
// Plane - a point on the generator's XZ plane. It may lie off the navmesh, so a
// path test on it only means something after a projection.
// Nav - a point sampled from, or projected onto, the navmesh, so EVERY item of
// that generator is on it and reachable.
// A Composite generator flattens its children only when every child produces the
// SAME kind:
// a composite whose children disagree would hand its caller items whose guarantees
// differ, and the path/visibility tests would then mean different things per item.
enum class EqsItemKind : u8 {
    Plane = 0,
    Nav = 1,
};

enum class EqsGeneratorType : u8 {
    Ring = 0,
    Grid = 1,
    NavRandom = 2,
    Composite = 3,
};

enum class EqsTestType : u8 {
    Distance = 0,
    Dot = 1,
    PathDistance = 2,
    Visibility = 3,
};

// Filter removes candidates outside [min_value, max_value]; Score adds a
// normalized [0, 1] contribution with `weight`. FilterAndScore does both.
enum class EqsTestMode : u8 {
    Filter = 0,
    Score = 1,
    FilterAndScore = 2,
};

struct EqsGenerator {
    EqsGeneratorType type = EqsGeneratorType::Ring;
    Vec3 center{};

 // Ring. Points lie in the XZ plane at center.y.
    f32 radius = 4.0f;
    u32 points = 12;

 // Grid. XZ plane at center.y, inclusive of +/- extent.
    Vec3 extent{4.0f, 0.0f, 4.0f};
    f32 spacing = 1.0f;

 // NavRandom. If nav_radius > 0, points beyond that horizontal distance
 // from center are rejected.
    u32 count = 16;
    u32 seed = 0x9E3779B9u;
    f32 nav_radius = 0.0f;

 // Ring/Grid projection. NavRandom is always on the navmesh.
    bool project_to_nav = false;

 // Composite. Flattened in order when every child, at every depth, produces the
 // same item kind (see eqs_composite_is_flattened); a mismatching composite
 // produces nothing and is counted in EqsResult::composite_mismatches.
    Array<EqsGenerator> children{};
};

struct EqsTest {
    EqsTestType type = EqsTestType::Distance;
    EqsTestMode mode = EqsTestMode::FilterAndScore;
    f32 weight = 1.0f;

 // Distance/PathDistance: horizontal (XZ) instead of full 3D.
    bool use_2d = false;

 // Filter range. The default is unbounded. For Visibility the raw value is
 // 0 (blocked) or 1 (clear).
    f32 min_value = -1.0e30f;
    f32 max_value = 1.0e30f;

 // Score normalization: raw at/below score_min maps to the low end and raw
 // at/above score_max maps to the high end.
    f32 score_min = 0.0f;
    f32 score_max = 10.0f;
    bool high_is_better = false;

 // Dot: absolute value, and the world-space reference direction.
    bool absolute = false;
    Vec3 direction{0.0f, 0.0f, -1.0f};

 // Visibility: when true, blocked candidates are filtered out.
    bool require_visible = true;
};

struct EqsQuery {
    EqsGenerator generator{};
    Array<EqsTest> tests;
 // Zero keeps every passing candidate.
    u32 best_n = 4;
};

struct EqsContext {
    Vec3 location{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    const navigation::NavMesh* navmesh = nullptr;
 // Optional line-of-sight hook. Without it, visibility tests see everything
 // as blocked.
    std::function<bool(const Vec3& from, const Vec3& to)> visible;
};

struct EqsItem {
    Vec3 location{};
    f32 score = 0.0f;
    Array<f32> test_scores;
 // What the generator guaranteed about this item, so a caller can tell a
 // navmesh location from a free plane point without re-deriving it.
    EqsItemKind kind = EqsItemKind::Plane;
 // Generation index, used for deterministic tie-breaking.
    u32 index = 0;
};

struct EqsResult {
    Array<EqsItem> items;
    u32 generated = 0;
    u32 passed = 0;
    u32 filtered = 0;
 // Composites that produced nothing because their children's item kinds did not
 // match. A non-zero count with generated == 0 is a query-authoring mistake, not
 // an empty world: the EQS editor reports the same mismatch in the reference.
    u32 composite_mismatches = 0;
    bool truncated = false;
};

// Convenience constructors keep the field soup out of gameplay code.
[[nodiscard]] EqsGenerator make_ring_generator(const Vec3& center, f32 radius, u32 points);
[[nodiscard]] EqsGenerator make_grid_generator(const Vec3& center, const Vec3& extent, f32 spacing);
[[nodiscard]] EqsGenerator make_nav_random_generator(const Vec3& center, u32 count, f32 radius,
                                                     u32 seed);
[[nodiscard]] EqsGenerator make_composite_generator(Array<EqsGenerator> children);

// The kind of item this generator produces. Recursive: a Composite reports the kind
// its flattened children share, or Plane when it is empty or mismatched (it produces
// nothing in both cases, so that kind is never observed on an item).
[[nodiscard]] EqsItemKind eqs_generator_item_kind(const EqsGenerator& generator) noexcept;

// The one rule every path consults before flattening a Composite: every child, at
// every depth, must produce the same item kind. Nested composites are verified
// first and their enclosing ones after - the order the reference's verify-on-edit uses, and the
// reason a mismatching inner composite also stops its outer one.
[[nodiscard]] bool eqs_composite_is_flattened(const EqsGenerator& composite) noexcept;

// Authoring/debug view of that same rule, so a tool and the query itself can never
// disagree about what a composite will do. the reference's defect was exactly that
// disagreement: the per-generator timing path used its own flattening decision, so a
// mismatched composite still wrote items into the query's layout and read back as
// meaningless points.
struct EqsCompositeReport {
    bool flattened = false;
    u32 composite_count = 0; // composites at any depth
    u32 mismatch_count = 0;  // composites that will produce nothing
    Array<EqsItemKind> child_kinds; // the direct children's kinds, in order
};
[[nodiscard]] EqsCompositeReport eqs_inspect_composite(const EqsGenerator& composite) noexcept;
[[nodiscard]] EqsTest make_distance_test(f32 score_max = 10.0f, f32 weight = 1.0f);
[[nodiscard]] EqsTest make_dot_test(const Vec3& direction, f32 weight = 1.0f);
[[nodiscard]] EqsTest make_path_distance_test(f32 score_max = 10.0f, f32 weight = 1.0f);
[[nodiscard]] EqsTest make_visibility_test(f32 weight = 1.0f);

// Deterministic: candidates are generated in a fixed order and ties are broken
// by generation index (lower wins). Scores are bucketed by kScoreEpsilon, so "within
// epsilon" is an equivalence relation and the order is total (the raw-difference rule
// was not transitive and fed std::stable_sort a cyclic comparator). A Composite
// generator's children are flattened in declaration order, so the order is the
// composite's own contract.
//
// A generator whose geometry is not finite (NaN/infinite centre, radius, extent or
// spacing) produces nothing: such a generator would otherwise emit NaN candidates that
// every filter accepts and every score poisons.
[[nodiscard]] EqsResult run_eqs(const EqsQuery& query, const EqsContext& context);

} // namespace whale::ai

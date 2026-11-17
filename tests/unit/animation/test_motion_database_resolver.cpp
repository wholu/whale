// GetDatabaseFromAsset +


// resolver path is opt-in and the default keeps the v1 single-database path
// byte-for-byte.

#include "test_framework.h"
#include "whale/animation/MotionDatabase.h"
#include "whale/animation/MotionMatcher.h"
#include "whale/animation/MotionQuery.h"
#include "whale/animation/Player.h"
#include "whale/animation/Skeleton.h"

#include <vector>

using namespace whale;
using namespace whale::anim;

namespace {

// The 7-bone locomotion skeleton used by the motion-matching tests: the default
// schema needs named pelvis/head/hands/feet bones to avoid zero-weight foot and
// pose groups.
Skeleton make_skeleton() {
    std::vector<BoneDesc> descriptions(7);
    descriptions[0].name_hash = hash_name("root");
    descriptions[0].parent = kInvalidBone;
    descriptions[1].name_hash = hash_name("pelvis");
    descriptions[1].parent = 0;
    descriptions[1].bind_local.position = {0.0f, 0.9f, 0.0f};
    descriptions[2].name_hash = hash_name("head");
    descriptions[2].parent = 1;
    descriptions[2].bind_local.position = {0.0f, 0.5f, 0.0f};
    descriptions[3].name_hash = hash_name("hand_l");
    descriptions[3].parent = 1;
    descriptions[3].bind_local.position = {-0.3f, 0.4f, 0.0f};
    descriptions[4].name_hash = hash_name("hand_r");
    descriptions[4].parent = 1;
    descriptions[4].bind_local.position = {0.3f, 0.4f, 0.0f};
    descriptions[5].name_hash = hash_name("foot_l");
    descriptions[5].parent = 0;
    descriptions[5].bind_local.position = {-0.15f, 0.05f, 0.0f};
    descriptions[6].name_hash = hash_name("foot_r");
    descriptions[6].parent = 0;
    descriptions[6].bind_local.position = {0.15f, 0.05f, 0.0f};
    Skeleton skeleton;
    CHECK(skeleton.build(descriptions));
    return skeleton;
}

Clip make_clip(const char* name) {
    Clip clip;
    clip.name = name;
    clip.duration = 1.0f;
    clip.loop = true;
    clip.root_bone = 0;
    Track root;
    root.bone = 0;
    root.path = TrackPath::Translation;
    root.interpolation = Interpolation::Linear;
    root.times = {0.0f, 1.0f};
    root.values = {Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{0.0f, 0.0f, 1.0f, 0.0f}};
    clip.tracks.push_back(root);
    return clip;
}

MotionDatabase make_database(const Skeleton& skeleton, const char* name) {
    const std::vector<Clip> clips = {make_clip(name)};
    MotionDatabase database = bake_motion_database(skeleton, clips, make_default_motion_schema(skeleton));
    CHECK(database.valid());
    return database;
}

// Models branch-in notify walk: the FIRST notify carrying a database wins;
// null-database notifies are logged and skipped. Whale core only sees the
// callback, so this table lives in the test's user data.
struct BranchInNotify {
    const MotionDatabase* database = nullptr;
};

struct BranchInState {
    std::vector<BranchInNotify> notifies;
    u32 calls = 0;
};

const MotionDatabase* branch_in_resolver(void* user, const MotionAsset*) {
    auto* state = static_cast<BranchInState*>(user);
    if (state != nullptr) {
        ++state->calls;
        for (const BranchInNotify& notify : state->notifies) {
            if (notify.database != nullptr) {
                return notify.database;
            }
        }
    }
    return nullptr;
}

MotionIntent forward_intent() {
    MotionIntent intent;
    intent.desired_velocity = {0.0f, 0.0f, 1.0f};
    return intent;
}

} // namespace

// (a) A database asset resolves to itself without ever consulting the resolver.
TEST_CASE(motion_database_resolver_direct_asset_resolves_to_itself) {
    const Skeleton skeleton = make_skeleton();
    const MotionDatabase direct = make_database(skeleton, "direct");
    const MotionDatabase named = make_database(skeleton, "named");

    BranchInState state;
    state.notifies = {BranchInNotify{&named}};
    MotionMatcher matcher;
    matcher.set_database_resolver(branch_in_resolver, &state);

    MotionAsset animation;
    animation.name_hash = hash_name("animation");
    MotionSearchAsset direct_input;
    direct_input.database = &direct;
    direct_input.role = 11u;
    MotionSearchAsset animation_input;
    animation_input.asset = &animation;
    animation_input.role = 22u;

    const std::vector<MotionSearchAsset> inputs = {direct_input, animation_input};
    REQUIRE(matcher.resolve_search_assets(inputs));

    REQUIRE(matcher.search_databases().size() == 2);
    CHECK(matcher.search_databases()[0] == &direct);
    CHECK(matcher.search_databases()[1] == &named);
    CHECK(state.calls == 1u); // only the animation asset went through the resolver
    CHECK(matcher.default_schema() == &direct.schema);
    CHECK(matcher.default_role() == 11u);
}

// (b) An animation asset resolves to its first non-null branch-in notify db; a
// null-database notify is skipped.
TEST_CASE(motion_database_resolver_animation_uses_first_notify_database) {
    const Skeleton skeleton = make_skeleton();
    const MotionDatabase first = make_database(skeleton, "first");
    const MotionDatabase later = make_database(skeleton, "later");

    BranchInState state;
    state.notifies = {BranchInNotify{nullptr}, BranchInNotify{&first}, BranchInNotify{&later}};
    MotionMatcher matcher;
    matcher.set_database_resolver(branch_in_resolver, &state);

    MotionAsset animation;
    animation.name_hash = hash_name("walk");
    MotionSearchAsset input;
    input.asset = &animation;
    input.role = 7u;

    const std::vector<MotionSearchAsset> inputs = {input};
    REQUIRE(matcher.resolve_search_assets(inputs));
    REQUIRE(matcher.search_databases().size() == 1);
    CHECK(matcher.search_databases()[0] == &first);
    CHECK(state.calls == 1u);
    CHECK(matcher.default_schema() == &first.schema);
    CHECK(matcher.default_role() == 7u);
}

// (c) An unresolvable asset is filtered out before search: the compacted list
// contains only the real database, and update() issues exactly one search.
TEST_CASE(motion_database_resolver_filters_unresolvable_before_search) {
    const Skeleton skeleton = make_skeleton();
    const MotionDatabase good = make_database(skeleton, "good");
    const std::vector<Clip> clips = {make_clip("good")};

    Player player;
    player.bind(&skeleton, &clips);
    player.play(0, 0.0f, true);

    BranchInState state;
    state.notifies = {BranchInNotify{nullptr}, BranchInNotify{nullptr}};
    MotionMatcher matcher;
    matcher.set_database_resolver(branch_in_resolver, &state);

    MotionAsset animation;
    MotionSearchAsset unresolvable;
    unresolvable.asset = &animation;
    unresolvable.role = 99u;
    MotionSearchAsset direct;
    direct.database = &good;
    direct.role = 5u;

    const std::vector<MotionSearchAsset> inputs = {unresolvable, direct};
    REQUIRE(matcher.bind(inputs, &skeleton, &player));
    REQUIRE(matcher.search_databases().size() == 1);
    CHECK(matcher.search_databases()[0] == &good);
    CHECK(matcher.default_schema() == &good.schema);
    CHECK(matcher.default_role() == 5u);

    REQUIRE(matcher.update(1.0f / 60.0f, forward_intent()));
    CHECK(matcher.search_count() == 1u);
}

// (d) The common default role/schema comes from the FIRST resolvable asset,
// ignoring leading unsearchable entries.
TEST_CASE(motion_database_resolver_first_resolvable_role_and_schema) {
    const Skeleton skeleton = make_skeleton();
    const MotionDatabase first = make_database(skeleton, "first");
    const MotionDatabase second = make_database(skeleton, "second");

    BranchInState state; // empty notify table => the animation asset is unresolvable
    MotionMatcher matcher;
    matcher.set_database_resolver(branch_in_resolver, &state);

    MotionAsset animation;
    MotionSearchAsset unresolvable;
    unresolvable.asset = &animation;
    unresolvable.role = 1u;
    MotionSearchAsset first_input;
    first_input.database = &first;
    first_input.role = 101u;
    MotionSearchAsset second_input;
    second_input.database = &second;
    second_input.role = 202u;

    const std::vector<MotionSearchAsset> inputs = {unresolvable, first_input, second_input};
    REQUIRE(matcher.resolve_search_assets(inputs));
    REQUIRE(matcher.search_databases().size() == 2);
    CHECK(matcher.search_databases()[0] == &first);
    CHECK(matcher.search_databases()[1] == &second);
    CHECK(matcher.default_schema() == &first.schema);
    CHECK(matcher.default_role() == 101u);
}

// (e) With no resolver the v1 path is unchanged: a single search of the bound
// database, and uninstalling a resolver discards any cached compacted list.
TEST_CASE(motion_database_resolver_null_keeps_v1_behavior) {
    const Skeleton skeleton = make_skeleton();
    const MotionDatabase database = make_database(skeleton, "v1");
    const MotionDatabase other = make_database(skeleton, "other");
    const std::vector<Clip> clips = {make_clip("v1")};

    Player baseline_player;
    baseline_player.bind(&skeleton, &clips);
    baseline_player.play(0, 0.0f, true);
    MotionMatcher baseline;
    REQUIRE(baseline.bind(&database, &skeleton, &baseline_player));
    CHECK(baseline.database_resolver() == nullptr);
    CHECK(baseline.search_databases().empty());
    REQUIRE(baseline.update(1.0f / 60.0f, forward_intent()));
    CHECK(baseline.search_count() == 1u);

    // Populate a compacted list that would otherwise change the search set,
    // then uninstall the resolver and bind through the v1 overload again.
    BranchInState state;
    state.notifies = {BranchInNotify{&other}};
    Player switched_player;
    switched_player.bind(&skeleton, &clips);
    switched_player.play(0, 0.0f, true);
    MotionMatcher switched;
    switched.set_database_resolver(branch_in_resolver, &state);
    MotionAsset animation;
    MotionSearchAsset animation_input;
    animation_input.asset = &animation;
    const std::vector<MotionSearchAsset> probe = {animation_input};
    REQUIRE(switched.resolve_search_assets(probe));
    REQUIRE(switched.search_databases().size() == 1);
    switched.set_database_resolver(nullptr, nullptr);
    CHECK(switched.search_databases().empty());
    CHECK(switched.default_schema() == nullptr);
    REQUIRE(switched.bind(&database, &skeleton, &switched_player));
    REQUIRE(switched.update(1.0f / 60.0f, forward_intent()));
    CHECK(switched.search_count() == baseline.search_count());
    CHECK(switched.selection().valid == baseline.selection().valid);
    CHECK(switched.selection().pose == baseline.selection().pose);
    CHECK(switched.selection().clip == baseline.selection().clip);
}

// (f) Every compacted database is searched, and each one is searched with a
// query normalized for its OWN baked variance.
//
// MEASURED (before): two database assets bound through the multi-asset overload,
// the player posed half way up the second database's foot rise. Without a
// resolver update() searched only search_databases().front(), so it reported the
// first database's pose - sample 29, cost 0.116736 - although the second database
// holds a pose at sample 15 with cost 0.05 for a query normalized for it. With a
// resolver the multi-database loop did run, but it re-used the first database's
// normalized query: frames are stored pre-scaled by sqrt(weight), and the weight
// comes from each database's own baked variance, so the two "costs" were measured
// in different units and the first database still won with 0.116736.
//
// AFTER: both searches happen (search_count() == 2) and each database builds its
// own query, so the second database's sample 15 / cost 0.05 wins.
TEST_CASE(motion_matcher_searches_every_database_with_its_own_query_normalization) {
    const Skeleton skeleton = make_skeleton();
    Clip low;
    low.name = "low_rise";
    low.duration = 1.0f;
    low.loop = true;
    low.root_bone = 0;
    Track low_foot;
    low_foot.bone = 5;
    low_foot.path = TrackPath::Translation;
    low_foot.interpolation = Interpolation::Linear;
    low_foot.times = {0.0f, 1.0f};
    low_foot.values = {Vec4{-0.15f, 0.05f, 0.0f, 0.0f}, Vec4{-0.15f, 0.30f, 0.0f, 0.0f}};
    low.tracks.push_back(low_foot);
    Clip high = low;
    high.name = "high_rise";
    high.tracks[0].values = {Vec4{-0.15f, 0.05f, 0.0f, 0.0f}, Vec4{-0.15f, 1.05f, 0.0f, 0.0f}};

    const std::vector<Clip> clips = {low, high};
    const std::vector<Clip> low_clips = {low};
    const std::vector<Clip> high_clips = {high};
    const MotionSchema schema = make_default_motion_schema(skeleton);
    const MotionDatabase first = bake_motion_database(skeleton, low_clips, schema);
    const MotionDatabase second = bake_motion_database(skeleton, high_clips, schema);
    REQUIRE(first.valid());
    REQUIRE(second.valid());
    REQUIRE(first.pose_count() > 0u);
    REQUIRE(second.pose_count() > 0u);

    Player player;
    player.bind(&skeleton, &clips);
    player.play(1, 0.0f, true);
    player.update(0.5f); // half way up the rise: only the second database matches

    // Reference: each database's best pose for a query normalized for itself.
    MotionQuery first_query;
    MotionQuery second_query;
    REQUIRE(build_motion_query(first, skeleton, player.pre_rig_pose(), forward_intent(), first_query,
                               nullptr, 0.0f));
    REQUIRE(build_motion_query(second, skeleton, player.pre_rig_pose(), forward_intent(), second_query,
                               nullptr, 0.0f));
    const MotionSearchOptions options;
    const MotionSearchResult first_best = search_motion_database(first, first_query, options);
    const MotionSearchResult second_best = search_motion_database(second, second_query, options);
    REQUIRE(first_best.valid);
    REQUIRE(second_best.valid);
    // The scenario only proves anything while the second database is the better match in its own
    // units and the two databases disagree about which sample is best.
    REQUIRE(second_best.cost < first_best.cost);
    REQUIRE(second_best.sample != first_best.sample);

    const std::vector<MotionSearchAsset> assets = {
        MotionSearchAsset{&first, nullptr, 0},
        MotionSearchAsset{&second, nullptr, 0},
    };
    MotionMatcher matcher;
    REQUIRE(matcher.bind(assets, &skeleton, &player));
    CHECK(matcher.search_databases().size() == 2);
    CHECK(matcher.default_schema() == &first.schema);

    REQUIRE(matcher.update(1.0f / 60.0f, forward_intent()));
    CHECK(matcher.search_count() == 2u); // both databases were searched, not just the front one
    REQUIRE(matcher.selection().valid);
    CHECK(matcher.selection().sample == second_best.sample);
    CHECK_NEAR(matcher.selection().cost, second_best.cost, 1.0e-6f);
}

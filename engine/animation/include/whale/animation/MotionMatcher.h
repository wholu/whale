#pragma once

#include "whale/animation/MotionDatabase.h"
#include "whale/animation/MotionQuery.h"
#include "whale/animation/Player.h"

#include <span>
#include <vector>

namespace whale::anim {

// GetDatabaseFromAsset +


// path is opt-in and keeps the v1 single-database behavior when no resolver is
// installed.
//
// A search input is either a database asset (it resolves to itself) or an
// animation asset (it resolves to the database named by its first branch-in
// notify that carries a database; null-database notifies are skipped). Whale
// core does not own the branch-in notify table: the embedder supplies a
// resolver that maps the opaque animation handle to the database it names.
// `MotionAsset` is reused here as that opaque input-asset handle.
struct MotionSearchAsset {
    const MotionDatabase* database = nullptr; // non-null: database asset, resolves to itself
    const MotionAsset* asset = nullptr;       // non-null: animation asset, passed to the resolver
    u32 role = 0;                              // role (hash) of the common default
};

using DatabaseResolver = const MotionDatabase* (*)(void* user, const MotionAsset* asset);

// MM1 selector. It owns no clock: the M10 Player remains the single fade and
// playback owner. Each update builds a query from the current pre-IK pose,
// searches, and calls Player::play_at() when the selection changes. A repeated
// selection leaves the player untouched so its clock keeps running.
class MotionMatcher {
public:
    bool bind(const MotionDatabase* database, const Skeleton* skeleton, Player* player);

    // multi-asset binding. Databases resolve to themselves; animation
    // assets resolve through the installed DatabaseResolver. Unresolvable inputs
    // are filtered out before any search. The first resolvable input supplies the
    // common default role/schema. With no resolver this keeps only direct
    // databases, and update() still follows the byte-identical v1 path.
    bool bind(std::span<const MotionSearchAsset> assets, const Skeleton* skeleton, Player* player);

    // Installs the animation -> database resolver. Null restores v1 behavior and
    // drops any cached compacted list so update() uses the single bound database.
    void set_database_resolver(DatabaseResolver resolver, void* user) noexcept;

    // Compacts `assets` to the searchable subset and caches the first resolvable
    // role/schema. Returns true when at least one asset resolved to a database.
    // Exposed so embedders/tests can inspect resolution without running a search.
    bool resolve_search_assets(std::span<const MotionSearchAsset> assets);

    [[nodiscard]] const std::vector<const MotionDatabase*>& search_databases() const noexcept {
        return search_databases_;
    }
    [[nodiscard]] const MotionSchema* default_schema() const noexcept { return default_schema_; }
    [[nodiscard]] u32 default_role() const noexcept { return default_role_; }
    [[nodiscard]] DatabaseResolver database_resolver() const noexcept { return database_resolver_; }

    // Resets selection history and the "previous pose" used for foot velocity.
    void reset();

    // Runs before Player::update in the same fixed step. Returns true when the
    // selection changed and a play_at request was issued.
    bool update(f32 dt, const MotionIntent& intent);

    void set_search_interval(u32 interval) noexcept { search_interval_ = interval; }
    void set_blend_time(f32 seconds) noexcept { blend_time_ = seconds; }
    void set_play_rate_range(f32 minimum, f32 maximum) noexcept;
    void set_backend(MotionSearchBackend backend) noexcept { backend_ = backend; }
    void set_options(MotionSearchOptions options) noexcept { options_ = options; }

    // Opt-in wanted-play-rate publishing (default off, so v1 keeps
    // `play_rate()` as a read-back of the last search's ratio and the player's
    // clip clock stays at 1.0).
    //

    // 0 when the motion matching search is throttled
    // When on, the wanted ratio
    // is re-estimated **only** by an update that actually searched, and is
    // handed to Player::set_play_rate; a throttled update re-estimates nothing,
    // so the rate a search produced is kept instead of collapsing.
    void set_wanted_play_rate_enabled(bool enabled) noexcept {
        wanted_play_rate_enabled_ = enabled;
    }
    [[nodiscard]] bool wanted_play_rate_enabled() const noexcept {
        return wanted_play_rate_enabled_;
    }

    [[nodiscard]] const MotionSearchResult& selection() const noexcept { return selection_; }
    [[nodiscard]] const MotionQuery& query() const noexcept { return query_; }
    [[nodiscard]] f32 play_rate() const noexcept { return play_rate_; }
    [[nodiscard]] u32 search_count() const noexcept { return search_count_; }
    [[nodiscard]] bool bound() const noexcept { return database_ != nullptr && player_ != nullptr; }

private:
    [[nodiscard]] bool select(const Pose& previous_pose, f32 dt, const MotionIntent& intent);
    // Sample -> clip time. The rate is the owning database's: a pose sample is a clip sample
    // index, so mapping it with another database's rate plays the clip at the wrong phase.
    [[nodiscard]] f32 selected_time(u16 sample, u16 sample_rate) const;
    [[nodiscard]] const MotionDatabase* resolve_database(const MotionSearchAsset& asset) const;

    DatabaseResolver database_resolver_ = nullptr;
    void* resolver_user_ = nullptr;
    std::vector<const MotionDatabase*> search_databases_;
    const MotionSchema* default_schema_ = nullptr;
    u32 default_role_ = 0;

    const MotionDatabase* database_ = nullptr;
    // Database the current selection's pose index belongs to. Pose indices are per database,
    // so the index is only meaningful together with the database it was found in.
    const MotionDatabase* selection_database_ = nullptr;
    const Skeleton* skeleton_ = nullptr;
    Player* player_ = nullptr;

    MotionSearchOptions options_{};
    MotionSearchBackend backend_ = MotionSearchBackend::BruteForce;
    MotionSearchResult selection_{};
    MotionQuery query_{};
    std::vector<MotionHistoryEntry> history_;
    Pose previous_pose_;
    bool have_previous_pose_ = false;

    f32 blend_time_ = kMotionBlendTime;
    f32 play_rate_ = 1.0f;
    bool wanted_play_rate_enabled_ = false;
    f32 clock_ = 0.0f;
    u32 search_interval_ = 1;
    u32 throttle_ = 0;
    u32 search_count_ = 0;
};

} // namespace whale::anim

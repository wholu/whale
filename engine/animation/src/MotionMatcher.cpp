#include "whale/animation/MotionMatcher.h"

#include <algorithm>

namespace whale::anim {

bool MotionMatcher::bind(const MotionDatabase* database, const Skeleton* skeleton, Player* player) {
    database_ = database;
    skeleton_ = skeleton;
    player_ = player;
    // A v1 bind drops the compacted list rather than leaving a stale one behind: update()
    // searches whatever the list holds, so a previous bind(assets) would otherwise keep
    // searching databases this bind never mentioned (and default_schema()/default_role() would
    // keep reporting the old set). An empty list is what makes update() take the v1 single
    // search of `database_`.
    search_databases_.clear();
    default_schema_ = nullptr;
    default_role_ = 0;
    reset();
    if (skeleton_ != nullptr) {
        previous_pose_.reset_to_bind(*skeleton_);
    }
    return database_ != nullptr && skeleton_ != nullptr && player_ != nullptr && database_->valid();
}

const MotionDatabase* MotionMatcher::resolve_database(const MotionSearchAsset& asset) const {
    if (asset.database != nullptr) {
        // Database asset: GetDatabaseFromAsset resolves it to itself.
        return asset.database;
    }
    if (database_resolver_ != nullptr && asset.asset != nullptr) {
        // Animation asset: the resolver walks branch-in notifies and returns the
        // first one that names a database (null-database notifies are skipped).
        return database_resolver_(resolver_user_, asset.asset);
    }
    return nullptr;
}

bool MotionMatcher::resolve_search_assets(std::span<const MotionSearchAsset> assets) {
    search_databases_.clear();
    default_schema_ = nullptr;
    default_role_ = 0;

    for (const MotionSearchAsset& asset : assets) {
        const MotionDatabase* database = resolve_database(asset);
        if (database == nullptr) {
            // logs and skips a null-database notify. Whale filters the whole
            // asset out here so it is never searched with a null/empty database.
            continue;
        }
        if (search_databases_.empty()) {
            // Common default role/schema comes from the FIRST resolvable asset,
            // ignoring any leading unsearchable entries.
            default_schema_ = &database->schema;
            default_role_ = asset.role;
        }
        search_databases_.push_back(database);
    }
    return !search_databases_.empty();
}

void MotionMatcher::set_database_resolver(DatabaseResolver resolver, void* user) noexcept {
    database_resolver_ = resolver;
    resolver_user_ = user;
    if (resolver == nullptr) {
        // Restore the byte-identical v1 path: a cached compacted list must not
        // survive an uninstalled resolver.
        search_databases_.clear();
        default_schema_ = nullptr;
        default_role_ = 0;
    }
}

bool MotionMatcher::bind(std::span<const MotionSearchAsset> assets, const Skeleton* skeleton,
                         Player* player) {
    // The first resolvable asset's database also drives query construction and
    // sample -> time mapping (it owns the common default schema).
    database_ = resolve_search_assets(assets) ? search_databases_.front() : nullptr;
    skeleton_ = skeleton;
    player_ = player;
    reset();
    if (skeleton_ != nullptr) {
        previous_pose_.reset_to_bind(*skeleton_);
    }
    return database_ != nullptr && skeleton_ != nullptr && player_ != nullptr && database_->valid();
}

void MotionMatcher::reset() {
    options_ = MotionSearchOptions{};
    selection_ = MotionSearchResult{};
    selection_database_ = nullptr;
    query_ = MotionQuery{};
    history_.clear();
    have_previous_pose_ = false;
    play_rate_ = 1.0f;
    // The published rate follows the wanted one, so a reset puts the player's
    // clock back at 1.0. Gated, so a matcher that never publishes leaves the
    // player's own rate exactly as it found it.
    if (wanted_play_rate_enabled_ && player_ != nullptr) {
        player_->set_play_rate(1.0f);
    }
    clock_ = 0.0f;
    throttle_ = 0;
    search_count_ = 0;
}

void MotionMatcher::set_play_rate_range(f32 minimum, f32 maximum) noexcept {
    if (minimum > maximum) {
        std::swap(minimum, maximum);
    }
    options_.min_play_rate = std::max(minimum, 0.01f);
    options_.max_play_rate = std::max(maximum, options_.min_play_rate);
}

f32 MotionMatcher::selected_time(u16 sample, u16 sample_rate) const {
    // The winning pose may live in a database other than the default one, and each database
    // bakes its own sample rate: mapping the sample with the default rate plays the clip at the
    // wrong phase (and, when the mismatch is large, wraps it into an unrelated frame).
    const f32 rate = static_cast<f32>(sample_rate);
    return rate > 0.0f ? static_cast<f32>(sample) / rate : 0.0f;
}

bool MotionMatcher::update(f32 dt, const MotionIntent& intent) {
    if (!bound()) {
        return false;
    }

    const Pose& current = player_->pre_rig_pose();
    const Pose query_pose = current;
    if (!build_motion_query(*database_, *skeleton_, current, intent, query_,
                            have_previous_pose_ ? &previous_pose_ : nullptr, dt)) {
        return false;
    }
    query_.continuing_pose = selection_.valid ? selection_.pose : kInvalidMotionPose;

    options_.continuing_pose = query_.continuing_pose;
    options_.now = clock_;
    options_.history = &history_;

    bool should_search = !selection_.valid;
    if (selection_.valid && search_interval_ != 0 && throttle_ == 0) {
        should_search = true;
    }

    bool changed = false;
    if (should_search) {
        MotionSearchResult result;
        const MotionDatabase* winner = nullptr;
        // unresolvable assets were filtered out by resolve_search_assets,
        // so every entry here is a real database. Search each compacted
        // database and keep the lowest-cost valid result.
        //
        // Each database needs its own normalized query: baked frames are stored
        // pre-scaled by sqrt(weight) with the weight derived from that database's
        // own baked variance, so one query scaled with the default database's
        // weights is measured in a different unit than another database's frames.
        // A zero-variance dimension is weighted out of its own database but still
        // carried by the default database's query, which silently made a database
        // that cannot express a feature - or one that matches it exactly - win or
        // lose for the wrong reason.
        const auto consider_database = [&](const MotionDatabase* database) {
            if (database == nullptr || !database->valid()) {
                return;
            }
            MotionQuery database_query;
            if (database == database_) {
                database_query = query_;
            } else if (!build_motion_query(*database, *skeleton_, current, intent, database_query,
                                           have_previous_pose_ ? &previous_pose_ : nullptr, dt)) {
                return;
            }
            MotionSearchOptions database_options = options_;
            // Pose indices are per database: only the database that produced the
            // selection can be handed back its own continuing pose.
            database_options.continuing_pose =
                database == selection_database_ ? selection_.pose : kInvalidMotionPose;
            database_query.continuing_pose = database_options.continuing_pose;
            database_options.now = clock_;
            database_options.history = &history_;

            const MotionSearchResult candidate =
                search_motion_database(*database, database_query, database_options, backend_);
            ++search_count_;
            if (candidate.valid && (!result.valid || candidate.cost < result.cost)) {
                result = candidate;
                winner = database;
            }
        };
        if (search_databases_.empty()) {
            // v1 path: exactly one bound database.
            consider_database(database_);
        } else {
            for (const MotionDatabase* database : search_databases_) {
                consider_database(database);
            }
        }
        if (result.valid) {
            const bool same_selection = selection_.valid && selection_database_ == winner &&
                                        result.pose == selection_.pose && result.clip == selection_.clip;
            if (!same_selection) {
                selection_ = result;
                selection_database_ = winner;
                play_rate_ = result.play_rate;
                player_->play_at(result.clip, selected_time(result.sample, winner->schema.sample_rate),
                                 blend_time_);
                history_.push_back(MotionHistoryEntry{result.asset, result.sample, clock_});
                if (history_.size() > kMotionMaxHistory) {
                    history_.erase(history_.begin());
                }
                changed = true;
            } else {
                selection_.cost = result.cost;
                // The same pose was picked again by a *fresh* query, so its speed
                // ratio is re-estimated here rather than only when the pose changes:

                play_rate_ = result.play_rate;
            }
        }
    }

    // Published only inside a searching update. A throttled update never reaches
    // this point, so the rate the last search produced is kept instead of
    // collapsing to a default.
    if (wanted_play_rate_enabled_ && player_ != nullptr) {
        player_->set_play_rate(play_rate_);
    }

    if (search_interval_ > 0) {
        throttle_ = (throttle_ + 1) % search_interval_;
    } else {
        throttle_ = 0;
    }

    previous_pose_ = query_pose;
    have_previous_pose_ = true;
    clock_ += std::max(dt, 0.0f);
    return changed;
}

} // namespace whale::anim

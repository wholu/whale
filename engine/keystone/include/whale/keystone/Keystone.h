#pragma once

// Keystone: a registry of authored world slots (a "keystone definition" placed
// in the world) that gameplay code can find, reserve, occupy, and release.
//
// The registry describes, locates, and reserves slots; it never executes
// behavior. A claim is a priority-preemptive reservation; occupancy ends
// preemption; only teardown (or a later invalidation) clears an occupied slot.
// Single-threaded contract: all calls run on the caller's thread.
//
// Behavior contract (claim gate, tag policies, handle rules, budgets) is
// specified in docs/design/keystone-notes.md, which is the two-room reference
// reading this implementation was built from.

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/core/HashMap.h"
#include "whale/math/AABB.h"
#include "whale/math/Vec.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace whale::keystone {

// A slot index of 0xFFFFFFFF is the "no slot" sentinel (handles, not data).
inline constexpr u32 kInvalidSlotIndex = 0xFFFFFFFFu;
inline constexpr u32 kInvalidUserId = 0;
inline constexpr u64 kInvalidObjectId = 0;

// Hard caps. Exceeding any of them is refused at registration with a logged
// error rather than silently truncated.
inline constexpr u32 kMaxSlotsPerObject = 255;
inline constexpr u32 kMaxObjects = 65536;
inline constexpr u32 kMaxEnableReasons = 16;
inline constexpr u32 kMaxTagQueryTerms = 64;
inline constexpr u32 kMaxBehaviorKeys = 64;

// Broad-phase defaults. One uniform grid over XZ; the cell size only trades
// candidate count for per-cell cost, never query semantics.
inline constexpr f32 kGridCellSize = 8.0f;

// Query output bound. `find` never returns more than this many results.
inline constexpr u32 kMaxQueryResults = 4096;

// Ordered claim priority. None is the hidden minimum and can never preempt.
enum class ClaimPriority : u8 {
    None = 0,
    Low,
    BelowNormal,
    Normal,
    AboveNormal,
    High,
};

// Runtime state of one slot. Disabled is orthogonal state (see below).
enum class SlotState : u8 {
    Free = 0,   // slot is available
    Claimed,    // reserved, interaction not active
    Occupied,   // claimed and active
};

// Object-level disable reasons share one 16-bit mask; the enum occupies the
// low bits, and the cap below is enforced on every toggle.
enum class EnableReason : u16 {
    Gameplay = 1u << 0,
    Scripting = 1u << 1,
    Streaming = 1u << 2,
    Debug = 1u << 3,
};

// A required/excluded tag filter. An empty query is permissive and matches
// everything (never filters).
struct TagQuery {
    Array<std::string> require_all;
    Array<std::string> exclude_any;

    [[nodiscard]] bool is_empty() const {
        return require_all.empty() && exclude_any.empty();
    }
};

// How object and slot activity tags combine for a request.
enum class TagMergePolicy : u8 {
    Combine = 0,  // union of object and slot tags
    Override,     // slot tags replace object tags only when the slot has any
};

// How object and slot user-tag queries are applied to a request's user tags.
enum class TagFilterPolicy : u8 {
    NoFilter = 0,  // user-tag queries are ignored entirely
    Combine,       // both the object and the slot query must pass
    Override,      // the slot query, when non-empty; otherwise the object query
};

// A sorted, deduplicated tag list.
using TagSet = Array<std::string>;

// One authored slot: an offset from the object position, its tags, its
// user-tag query, the behavior keys it can hand off, and its initial enable.
struct SlotDefinition {
    Vec3 offset{};
    TagSet tags;
    TagQuery user_query;
    Array<std::string> behavior_keys;
    bool enabled = true;
};

// A shareable place definition. `bounds_extent` is the object's broad-phase
// footprint around its position.
struct Definition {
    Array<SlotDefinition> slots;
    TagSet tags;
    TagQuery user_query;
    TagMergePolicy merge_policy = TagMergePolicy::Override;
    TagFilterPolicy filter_policy = TagFilterPolicy::Override;
    Vec3 bounds_extent{1.0f, 1.0f, 1.0f};

    [[nodiscard]] bool is_valid() const;
};

// Opaque object identity: a monotonic id minted by the registry.
using ObjectId = u64;

// (object id, slot index). The slot index is 0-based and below the
// definition's slot count.
struct SlotHandle {
    ObjectId object = kInvalidObjectId;
    u32 slot_index = kInvalidSlotIndex;

    [[nodiscard]] bool is_valid() const {
        return object != kInvalidObjectId && slot_index != kInvalidSlotIndex;
    }

    [[nodiscard]] bool operator==(const SlotHandle& other) const {
        return object == other.object && slot_index == other.slot_index;
    }
    [[nodiscard]] bool operator!=(const SlotHandle& other) const {
        return !(*this == other);
    }
};

// (object id, slot index, user id). The user id is minted by a successful
// claim, never reused, and is the only release token that works.
struct ClaimHandle {
    ObjectId object = kInvalidObjectId;
    u32 slot_index = kInvalidSlotIndex;
    u32 user = kInvalidUserId;

    [[nodiscard]] bool is_valid() const {
        return object != kInvalidObjectId && slot_index != kInvalidSlotIndex &&
               user != kInvalidUserId;
    }

    [[nodiscard]] bool operator==(const ClaimHandle& other) const {
        return object == other.object && slot_index == other.slot_index && user == other.user;
    }
    [[nodiscard]] bool operator!=(const ClaimHandle& other) const {
        return !(*this == other);
    }
};

// Fired before an aborted slot is reset to Free, with the slot's state at the
// moment of the abort (Claimed or Occupied) and the handle that held it.
using InvalidatedCallback = std::function<void(const ClaimHandle& handle, SlotState previous_state)>;

// A find request. `user_tags` are the requester's tags; `activity_requirements`
// filter the effective activity tags; `claim_priority` gates preemption (only
// slots claimed at a strictly lower priority are eligible), which also doubles
// as "include claimed slots".
struct SlotQuery {
    TagQuery activity_requirements;
    TagSet user_tags;
    Array<std::string> behavior_keys;
    ClaimPriority claim_priority = ClaimPriority::Normal;
};

class KeystoneRegistry {
public:
    KeystoneRegistry() = default;

    // Registration is a snapshot of `position`; see update_position().
    // Returns kInvalidObjectId with a logged error when the definition is
    // invalid (no enabled slots, non-finite geometry, over budget) or when the
    // registry is full.
    [[nodiscard]] ObjectId register_object(const Definition& definition, const Vec3& position);
    bool unregister_object(ObjectId id);
    // The resetting form of the removal above: the object goes away AND the caller's
    // handle variable is set to kInvalidObjectId, so the value that named the entry
    // can no longer be mistaken for a live one.
    //

    // the "no index" sentinel, " now
    // resets the handle to INDEX_NONE, matching the other spatial partition
    // structures"): two of the four structures already did this, and the one that did
    // not is what left "callers ... [unable] to tell a removed handle from a live

    //
    // A refused removal (the handle named no live object) leaves the caller's value
    // alone rather than clearing state it may still need; the reset is only what a
    // removal actually performed.
    //
    // This is a separate name rather than an overload on `ObjectId&`: an lvalue
    // argument would then resolve to the resetting form silently, changing the
    // behaviour of every existing caller that passes a variable.
    bool unregister_object_and_reset(ObjectId& id);
    [[nodiscard]] bool is_object_valid(ObjectId id) const;
    [[nodiscard]] u32 object_count() const;

    // Re-inserts the object under the recomputed bounds. Never aborts a claim.
    bool update_position(ObjectId id, const Vec3& position);

    // Enable/disable never cancels an in-flight claim; it only removes the
    // object (and its slots) from future queries.
    bool set_object_enabled(ObjectId id, bool enabled);
    bool set_object_enabled_for_reason(ObjectId id, EnableReason reason, bool enabled);
    [[nodiscard]] bool is_object_enabled(ObjectId id) const;
    [[nodiscard]] bool is_enabled_for_reason(ObjectId id, EnableReason reason) const;
    // Returns the previous combined enable state; false only for invalid handles.
    bool set_slot_enabled(const SlotHandle& handle, bool enabled);

    // Claim gate: enabled AND (Free OR Claimed at a strictly lower priority).
    [[nodiscard]] bool can_be_claimed(const SlotHandle& handle, ClaimPriority priority) const;
    // Preemptive reservation. Aborts the previous claim (firing its invalidation
    // callback with the pre-release state) when the priority is strictly higher.
    [[nodiscard]] ClaimHandle claim(const SlotHandle& handle, ClaimPriority priority);
    // Ends preemption. Returns false for a foreign/expired handle.
    bool occupy(const ClaimHandle& handle);
    // Owner-bound release. A state or user mismatch is a hard error that
    // changes nothing.
    bool release(const ClaimHandle& handle);

    [[nodiscard]] std::optional<SlotState> slot_state(const SlotHandle& handle) const;
    [[nodiscard]] bool is_claim_valid(const ClaimHandle& handle) const;
    [[nodiscard]] Vec3 slot_position(const SlotHandle& handle) const;

    // Installs the invalidation callback for an outstanding claim. A slot
    // invalidated later (preemption or teardown) calls it once, then forgets it.
    bool install_invalidation_callback(const ClaimHandle& handle, InvalidatedCallback callback);

    // Runtime instance tags, evaluated exactly like authored object tags.
    bool add_tag(ObjectId id, std::string_view tag);
    bool remove_tag(ObjectId id, std::string_view tag);

    // Queries. Results are sorted by (object id, slot index) and bounded by
    // kMaxQueryResults. `find` requires a valid box (an invalid box is a logged
    // error and returns nothing); `find_all` scans every object in id order.
    [[nodiscard]] Array<SlotHandle> find(const AABB& box, const SlotQuery& filter) const;
    [[nodiscard]] Array<SlotHandle> find_all(const SlotQuery& filter) const;
    [[nodiscard]] Array<SlotHandle> find_slots(ObjectId id, const SlotQuery& filter) const;

private:
    struct RuntimeSlot {
        SlotState state = SlotState::Free;
        u32 user = kInvalidUserId;
        ClaimPriority claimed_priority = ClaimPriority::None;
        bool slot_enabled = true;
        InvalidatedCallback on_invalidated;
    };

    struct Runtime {
        Vec3 position{};
        TagSet instance_tags;
        u16 disable_reasons = 0;
        Array<RuntimeSlot> slots;
    };

    struct CellKey {
        i32 x = 0;
        i32 z = 0;

        [[nodiscard]] bool operator==(const CellKey& other) const {
            return x == other.x && z == other.z;
        }
    };

    struct CellKeyHash {
        [[nodiscard]] usize operator()(const CellKey& key) const {
            return static_cast<usize>(key.x) * 73856093u ^ static_cast<usize>(key.z) * 19349663u;
        }
    };

    struct QueryOutput {
        Array<SlotHandle> result;
        bool truncated = false;
    };

    [[nodiscard]] const Runtime* find_runtime(ObjectId id) const;
    [[nodiscard]] Runtime* find_runtime(ObjectId id);
    [[nodiscard]] bool slot_matches(ObjectId id, const Runtime& runtime, u32 slot_index,
                                    const SlotQuery& filter) const;
    void append_matching_slots(ObjectId id, QueryOutput& output, const SlotQuery& filter) const;
    void collect_grid_candidates(const AABB& box, Array<ObjectId>& ids) const;
    void grid_insert(ObjectId id, const AABB& bounds);
    void grid_remove(ObjectId id, const AABB& bounds);
    void abort_slot(ObjectId id, u32 slot_index, Runtime& runtime);

    Array<Definition> definitions_;
    HashMap<ObjectId, Runtime> runtimes_;
    // Object ids in ascending order (ids only ever increase), used so find_all
    // does not depend on the hash map's iteration order.
    Array<ObjectId> order_;
    HashMap<CellKey, Array<ObjectId>, CellKeyHash> cells_;
    u32 next_user_ = 1;
};

} // namespace whale::keystone

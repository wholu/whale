#include "whale/keystone/Keystone.h"
#include "test_framework.h"

#include <cstdio>

namespace {

using namespace whale;
using namespace whale::keystone;

// A three-slot definition: slot 0 is plain, slot 1 carries a local tag and a
// local user query, slot 2 carries a different behavior key.
Definition make_definition() {
    Definition definition;
    definition.bounds_extent = Vec3{1.0f, 1.0f, 1.0f};
    definition.tags.push_back("work");

    SlotDefinition plain;
    plain.offset = Vec3{0.0f, 0.0f, 0.0f};
    plain.behavior_keys.push_back("sit");
    definition.slots.push_back(plain);

    SlotDefinition corner;
    corner.offset = Vec3{2.0f, 0.0f, 0.0f};
    corner.tags.push_back("corner");
    corner.user_query.require_all.push_back("skilled");
    corner.behavior_keys.push_back("use_console");
    definition.slots.push_back(corner);

    SlotDefinition shelf;
    shelf.offset = Vec3{-2.0f, 0.0f, 0.0f};
    shelf.behavior_keys.push_back("sit");
    shelf.behavior_keys.push_back("rest");
    definition.slots.push_back(shelf);
    return definition;
}

// The fixture's slot 1 carries a slot-level user query requiring "skilled", so
// a requester that wants the whole fixture to match carries that tag. An empty
// query is permissive everywhere, but a non-empty slot query still runs against
// the request's tags (the reference contract).
SlotQuery default_query() {
    SlotQuery query;
    query.user_tags.push_back("skilled");
    return query;
}

SlotQuery query_requiring(std::string tag) {
    SlotQuery query;
    query.activity_requirements.require_all.push_back(std::move(tag));
    query.user_tags.push_back("skilled");
    return query;
}

SlotHandle first_slot(ObjectId id) {
    return SlotHandle{id, 0};
}

u32 count_free(KeystoneRegistry& registry) {
    return static_cast<u32>(registry.find_all(default_query()).size());
}

} // namespace

TEST_CASE(keystone_register_and_find_returns_every_slot) {
    KeystoneRegistry registry;
    const Definition definition = make_definition();
    const ObjectId first = registry.register_object(definition, Vec3{0.0f, 0.0f, 0.0f});
    const ObjectId second = registry.register_object(definition, Vec3{10.0f, 0.0f, 0.0f});
    CHECK(first != kInvalidObjectId);
    CHECK(second != kInvalidObjectId);
    CHECK(registry.object_count() == 2);

    const Array<SlotHandle> found = registry.find_all(default_query());
    // Every slot of every object, sorted by (object id, slot index).
    CHECK(found.size() == 6);
    CHECK(found[0].object == first);
    CHECK(found[0].slot_index == 0);
    CHECK(found[1].slot_index == 1);
    CHECK(found[2].slot_index == 2);
    CHECK(found[3].object == second);
    CHECK(found[3].slot_index == 0);

    // Slot positions are the object position plus the slot offset.
    const Vec3 corner = registry.slot_position(SlotHandle{first, 1});
    CHECK_NEAR(corner.x, 2.0f, 1e-6f);
    CHECK_NEAR(corner.y, 0.0f, 1e-6f);
    const Vec3 shelf = registry.slot_position(SlotHandle{second, 2});
    CHECK_NEAR(shelf.x, 8.0f, 1e-6f);
}

TEST_CASE(keystone_claim_and_release_changes_availability) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    CHECK(count_free(registry) == 3);

    const SlotHandle handle = first_slot(id);
    const ClaimHandle claim = registry.claim(handle, ClaimPriority::Normal);
    CHECK(claim.is_valid());
    CHECK(count_free(registry) == 2);
    CHECK(registry.slot_state(handle).value() == SlotState::Claimed);

    // A second user is handed a different slot: the next matching slot.
    const Array<SlotHandle> available = registry.find_all(default_query());
    CHECK(available.size() == 2);
    const ClaimHandle second_claim = registry.claim(available[0], ClaimPriority::Normal);
    CHECK(second_claim.is_valid());
    CHECK(second_claim.slot_index != claim.slot_index);

    CHECK(registry.release(claim));
    // One claim is still outstanding, so only two slots stay available.
    CHECK(count_free(registry) == 2);
    CHECK(registry.release(second_claim));
    CHECK(count_free(registry) == 3);
    // Releasing a free slot is a hard error that changes nothing.
    CHECK(!registry.release(claim));
    CHECK(registry.slot_state(handle).value() == SlotState::Free);
}

TEST_CASE(keystone_same_priority_double_claim_fails) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const SlotHandle handle{id, 0};
    const ClaimHandle first = registry.claim(handle, ClaimPriority::Normal);
    CHECK(first.is_valid());
    const ClaimHandle second = registry.claim(handle, ClaimPriority::Normal);
    CHECK(!second.is_valid());
    CHECK(registry.is_claim_valid(first));
    // None can never preempt, not even an invisible claim.
    CHECK(!registry.claim(handle, ClaimPriority::None).is_valid());
}

TEST_CASE(keystone_override_claim_aborts_the_previous_claim) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const SlotHandle handle{id, 0};

    const ClaimHandle normal = registry.claim(handle, ClaimPriority::Normal);
    CHECK(normal.is_valid());

    // A lower priority cannot preempt.
    CHECK(!registry.claim(handle, ClaimPriority::Low).is_valid());
    CHECK(registry.is_claim_valid(normal));

    // A strictly higher priority can, and the aborted claim's callback fires
    // with the pre-release state.
    SlotState observed = SlotState::Free;
    bool fired = false;
    CHECK(registry.install_invalidation_callback(normal, [&](const ClaimHandle& handle_arg,
                                                            SlotState previous_state) {
        fired = true;
        observed = previous_state;
        CHECK(handle_arg == normal);
    }));
    const ClaimHandle override_claim = registry.claim(handle, ClaimPriority::High);
    CHECK(override_claim.is_valid());
    CHECK(fired);
    CHECK(observed == SlotState::Claimed);
    CHECK(!registry.is_claim_valid(normal));
    CHECK(registry.is_claim_valid(override_claim));

    // Foreign release fails and changes nothing.
    CHECK(!registry.release(normal));
    CHECK(registry.slot_state(handle).value() == SlotState::Claimed);
    CHECK(registry.release(override_claim));
}

TEST_CASE(keystone_find_claim_priority_gate) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const SlotHandle handle{id, 0};
    const ClaimHandle claim = registry.claim(handle, ClaimPriority::Normal);
    CHECK(claim.is_valid());

    SlotQuery normal_filter = default_query();
    normal_filter.claim_priority = ClaimPriority::Normal;
    const Array<SlotHandle> normal_found = registry.find_all(normal_filter);
    CHECK(normal_found.size() == 2);
    for (const SlotHandle& entry : normal_found) {
        CHECK(entry != handle);
    }

    // A responder asking with a higher priority sees the claimed slot too.
    SlotQuery high_filter = default_query();
    high_filter.claim_priority = ClaimPriority::High;
    CHECK(registry.find_all(high_filter).size() == 3);
}

TEST_CASE(keystone_occupy_ends_preemption) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const SlotHandle handle{id, 0};
    const ClaimHandle claim = registry.claim(handle, ClaimPriority::Normal);
    CHECK(claim.is_valid());
    CHECK(registry.occupy(claim));
    CHECK(registry.slot_state(handle).value() == SlotState::Occupied);

    // Even the highest priority cannot take an occupied slot.
    CHECK(!registry.claim(handle, ClaimPriority::High).is_valid());
    // A foreign handle cannot occupy either.
    CHECK(!registry.occupy(ClaimHandle{id, 0, 9999}));

    SlotQuery query = default_query();
    query.claim_priority = ClaimPriority::High;
    CHECK(registry.find_all(query).size() == 2);

    CHECK(registry.release(claim));
    CHECK(registry.slot_state(handle).value() == SlotState::Free);

    // Two independent slots can be occupied at once.
    const ClaimHandle a = registry.claim(SlotHandle{id, 1}, ClaimPriority::Normal);
    const ClaimHandle b = registry.claim(SlotHandle{id, 2}, ClaimPriority::Normal);
    CHECK(registry.occupy(a));
    CHECK(registry.occupy(b));
    CHECK(registry.is_claim_valid(a));
    CHECK(registry.is_claim_valid(b));
    CHECK(registry.release(a));
    CHECK(registry.release(b));
}

TEST_CASE(keystone_teardown_aborts_every_slot_with_state) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const ClaimHandle claimed = registry.claim(SlotHandle{id, 0}, ClaimPriority::Normal);
    const ClaimHandle occupied = registry.claim(SlotHandle{id, 2}, ClaimPriority::Normal);
    CHECK(registry.occupy(occupied));

    SlotState observed_occupied = SlotState::Free;
    SlotState observed_claimed = SlotState::Free;
    int calls = 0;
    CHECK(registry.install_invalidation_callback(occupied, [&](const ClaimHandle&,
                                                               SlotState previous) {
        ++calls;
        observed_occupied = previous;
    }));
    CHECK(registry.install_invalidation_callback(claimed, [&](const ClaimHandle&,
                                                              SlotState previous) {
        ++calls;
        observed_claimed = previous;
    }));

    CHECK(registry.unregister_object(id));
    CHECK(calls == 2);
    CHECK(observed_occupied == SlotState::Occupied);
    CHECK(observed_claimed == SlotState::Claimed);
    CHECK(!registry.is_object_valid(id));
    CHECK(!registry.is_claim_valid(occupied));
    CHECK(!registry.is_claim_valid(claimed));
    CHECK(!registry.release(occupied));
    CHECK(count_free(registry) == 0);
    CHECK(!registry.unregister_object(id));
}

// A removal resets the caller's handle, so the value that named the entry can no

// spatial-partition Remove that sets the handle to the "no index" sentinel, which is
// what the other structures of that family already did and the NSquared one did not;
// without it a caller holding a removed handle cannot tell it from a live one by
// looking at what it holds.
TEST_CASE(keystone_removal_resets_the_callers_handle) {
    KeystoneRegistry registry;
    ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    ObjectId other = registry.register_object(make_definition(), Vec3{8.0f, 0.0f, 0.0f});
    CHECK(id != kInvalidObjectId);
    CHECK(other != kInvalidObjectId);

    // The resetting removal: the object goes, and the caller's variable goes with it.
    CHECK(registry.unregister_object_and_reset(id));
    CHECK(id == kInvalidObjectId);
    CHECK(!registry.is_object_valid(id));
    CHECK(registry.object_count() == 1);

    // Everything the stale value could still be fed to now reads it as the sentinel,
    // and the surviving object is untouched by the reset.
    CHECK(!registry.update_position(id, Vec3{1.0f, 0.0f, 0.0f}));
    CHECK(!registry.set_object_enabled(id, false));
    CHECK(registry.find_slots(id, default_query()).empty());
    CHECK(registry.slot_position(SlotHandle{id, 0}).x == 0.0f);
    CHECK(registry.is_object_valid(other));
    CHECK(registry.find_slots(other, default_query()).size() == 3);
    CHECK(!registry.unregister_object_and_reset(id));

    // A refused reset leaves the caller's value alone: a handle that never named a live
    // object is not the same situation as one that did, and clearing it would destroy
    // state the caller may still be about to register again.
    ObjectId never_registered = 99;
    CHECK(!registry.unregister_object_and_reset(never_registered));
    CHECK(never_registered == 99);

    // The by-value form is unchanged: a caller that passes a variable keeps the value,
    // and the double removal is still a clean no-op.
    ObjectId third = registry.register_object(make_definition(), Vec3{16.0f, 0.0f, 0.0f});
    CHECK(registry.unregister_object(third));
    CHECK(third != kInvalidObjectId);
    CHECK(!registry.unregister_object(third));

    // Ids never repeat inside a registry, so a reset handle stays structurally dead
    // rather than coming back as some later object's identity.
    const ObjectId fourth = registry.register_object(make_definition(), Vec3{24.0f, 0.0f, 0.0f});
    CHECK(fourth != third);
    CHECK(!registry.is_object_valid(third));
    CHECK(registry.unregister_object_and_reset(other));
    CHECK(other == kInvalidObjectId);
    CHECK(registry.object_count() == 1);
}

TEST_CASE(keystone_disable_removes_eligibility_only) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const SlotHandle handle{id, 0};
    const ClaimHandle claim = registry.claim(handle, ClaimPriority::Normal);
    CHECK(claim.is_valid());

    CHECK(registry.set_object_enabled(id, false));
    CHECK(!registry.is_object_enabled(id));
    CHECK(count_free(registry) == 0);
    // Disabling never cancels an in-flight claim.
    CHECK(registry.is_claim_valid(claim));
    CHECK(registry.is_object_valid(id));
    CHECK(registry.release(claim));

    CHECK(registry.set_object_enabled(id, true));
    CHECK(registry.is_object_enabled(id));
    CHECK(count_free(registry) == 3);
}

TEST_CASE(keystone_enable_reason_bitmask) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    CHECK(registry.set_object_enabled_for_reason(id, EnableReason::Gameplay, false));
    CHECK(registry.set_object_enabled_for_reason(id, EnableReason::Streaming, false));
    CHECK(!registry.is_object_enabled(id));
    CHECK(!registry.is_enabled_for_reason(id, EnableReason::Gameplay));
    CHECK(!registry.is_enabled_for_reason(id, EnableReason::Streaming));
    CHECK(registry.is_enabled_for_reason(id, EnableReason::Debug));

    // A blanket enable must not clear per-reason bits: it only owns its bit, so
    // the object stays disabled by the other reason.
    CHECK(registry.set_object_enabled(id, true));
    CHECK(!registry.is_object_enabled(id));
    CHECK(registry.set_object_enabled_for_reason(id, EnableReason::Streaming, true));
    CHECK(registry.is_object_enabled(id));
    CHECK(count_free(registry) == 3);
}

TEST_CASE(keystone_activity_tag_merge_policies) {
    // Object tag "work" on every slot, plus slot 1's local "corner".
    KeystoneRegistry registry;
    const ObjectId combine_id =
        registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    CHECK(combine_id != kInvalidObjectId);

    // Default Override: slot 0 and slot 2 have no local tags, so "work"
    // survives; slot 1's local tag replaces it.
    SlotQuery override_query = query_requiring("work");
    CHECK(registry.find_all(override_query).size() == 2);
    CHECK(registry.find_all(query_requiring("corner")).size() == 1);

    // Combine: every slot inherits the object tag.
    Definition combine_definition = make_definition();
    combine_definition.merge_policy = TagMergePolicy::Combine;
    const ObjectId combined = registry.register_object(combine_definition, Vec3{10.0f, 0.0f, 0.0f});
    CHECK(combined != kInvalidObjectId);
    CHECK(registry.find_slots(combined, query_requiring("work")).size() == 3);
    CHECK(registry.find_slots(combined, query_requiring("corner")).size() == 1);

    // Empty requirements are permissive.
    CHECK(registry.find_slots(combined, default_query()).size() == 3);
    // Exclusions filter the same tag space.
    SlotQuery excluded;
    excluded.activity_requirements.exclude_any.push_back("work");
    excluded.user_tags.push_back("skilled");
    CHECK(registry.find_slots(combined, excluded).empty());
    CHECK(registry.find_slots(combine_id, excluded).size() == 1);
}

TEST_CASE(keystone_user_tag_filter_policies) {
    Definition definition = make_definition();
    definition.user_query.require_all.push_back("qualified");
    definition.filter_policy = TagFilterPolicy::Combine;
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(definition, Vec3{0.0f, 0.0f, 0.0f});
    CHECK(id != kInvalidObjectId);

    // Combine: the object query and the slot query must both pass. Slot 1 also
    // requires "skilled".
    SlotQuery neither;
    neither.user_tags.push_back("visitor");
    CHECK(registry.find_slots(id, neither).size() == 0);

    SlotQuery qualified;
    qualified.user_tags.push_back("qualified");
    CHECK(registry.find_slots(id, qualified).size() == 2);

    SlotQuery qualified_and_skilled;
    qualified_and_skilled.user_tags.push_back("qualified");
    qualified_and_skilled.user_tags.push_back("skilled");
    CHECK(registry.find_slots(id, qualified_and_skilled).size() == 3);

    // NoFilter ignores user-tag queries entirely.
    Definition unfiltered = definition;
    unfiltered.filter_policy = TagFilterPolicy::NoFilter;
    const ObjectId plain_id = registry.register_object(unfiltered, Vec3{10.0f, 0.0f, 0.0f});
    CHECK(registry.find_slots(plain_id, neither).size() == 3);

    // Override: the slot query replaces the object query when non-empty.
    Definition override_definition = definition;
    override_definition.filter_policy = TagFilterPolicy::Override;
    // Slot 1 requires "skilled", slots 0/2 inherit the object "qualified".
    SlotQuery skilled_only;
    skilled_only.user_tags.push_back("skilled");
    const ObjectId override_id =
        registry.register_object(override_definition, Vec3{20.0f, 0.0f, 0.0f});
    CHECK(override_id != kInvalidObjectId);
    CHECK(registry.find_slots(override_id, skilled_only).size() == 1);
}

TEST_CASE(keystone_behavior_key_filter) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});

    SlotQuery console_query = default_query();
    console_query.behavior_keys.clear();
    console_query.behavior_keys.push_back("use_console");
    CHECK(registry.find_slots(id, console_query).size() == 1);

    SlotQuery rest_query = default_query();
    rest_query.behavior_keys.clear();
    rest_query.behavior_keys.push_back("rest");
    CHECK(registry.find_slots(id, rest_query).size() == 1);

    SlotQuery sit_query = default_query();
    sit_query.behavior_keys.clear();
    sit_query.behavior_keys.push_back("sit");
    CHECK(registry.find_slots(id, sit_query).size() == 2);

    // An empty behavior-key list does not filter.
    CHECK(registry.find_slots(id, default_query()).size() == 3);
}

TEST_CASE(keystone_instance_tags_participate_in_matching) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    // Default Override: slots 0/2 inherit object tags; slot 1 overrides.
    CHECK(registry.find_all(query_requiring("work")).size() == 2);
    CHECK(registry.add_tag(id, "powered"));
    CHECK(registry.find_all(query_requiring("powered")).size() == 2);
    CHECK(registry.remove_tag(id, "powered"));
    CHECK(registry.find_all(query_requiring("powered")).size() == 0);
    CHECK(!registry.add_tag(id, ""));
    CHECK(!registry.add_tag(kInvalidObjectId, "powered"));
}

TEST_CASE(keystone_slot_enable_toggle) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const SlotHandle handle{id, 0};
    CHECK(registry.set_slot_enabled(handle, false));
    CHECK(count_free(registry) == 2);
    CHECK(!registry.claim(handle, ClaimPriority::High).is_valid());
    CHECK(registry.set_slot_enabled(handle, true) == false);
    CHECK(count_free(registry) == 3);
    CHECK(!registry.set_slot_enabled(SlotHandle{id, 99}, false));
    CHECK(!registry.set_slot_enabled(SlotHandle{kInvalidObjectId, 0}, false));

    Definition disabled_definition = make_definition();
    disabled_definition.slots[0].enabled = false;
    const ObjectId disabled_id =
        registry.register_object(disabled_definition, Vec3{10.0f, 0.0f, 0.0f});
    CHECK(registry.find_slots(disabled_id, default_query()).size() == 2);
}

TEST_CASE(keystone_grid_is_exact_about_the_object_origin) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{20.0f, 0.0f, 20.0f});
    CHECK(id != kInvalidObjectId);

    // A box that overlaps the object's grid cell but not its origin excludes it.
    const AABB near_miss = AABB::from_min_max(Vec3{16.0f, -1.0f, 16.0f}, Vec3{19.9f, 1.0f, 19.9f});
    CHECK(registry.find(near_miss, default_query()).empty());

    const AABB hits = AABB::from_min_max(Vec3{19.0f, -1.0f, 19.0f}, Vec3{21.0f, 1.0f, 21.0f});
    CHECK(registry.find(hits, default_query()).size() == 3);

    // An invalid box is refused loudly, not treated as a match-all.
    CHECK(registry.find(AABB{}, default_query()).empty());
}

TEST_CASE(keystone_update_position_reinserts_and_keeps_claims) {
    KeystoneRegistry registry;
    const ObjectId id = registry.register_object(make_definition(), Vec3{0.0f, 0.0f, 0.0f});
    const SlotHandle handle{id, 0};
    const ClaimHandle claim = registry.claim(handle, ClaimPriority::Normal);
    CHECK(claim.is_valid());

    CHECK(registry.update_position(id, Vec3{50.0f, 0.0f, 50.0f}));
    // The old box no longer reports the object.
    const AABB old_box = AABB::from_min_max(Vec3{-1.0f, -1.0f, -1.0f}, Vec3{1.0f, 1.0f, 1.0f});
    CHECK(registry.find(old_box, default_query()).empty());

    const AABB new_box = AABB::from_min_max(Vec3{49.0f, -1.0f, 49.0f}, Vec3{51.0f, 1.0f, 51.0f});
    const Array<SlotHandle> moved = registry.find(new_box, default_query());
    // Two free slots plus the claimed one (a Normal filter sees lower claims,
    // but this one is claimed at Normal, so only the free pair reports).
    CHECK(moved.size() == 2);
    CHECK(registry.is_claim_valid(claim));
    // A position update aborts no claim and moves the slot geometry.
    const Vec3 moved_position = registry.slot_position(handle);
    CHECK_NEAR(moved_position.x, 50.0f, 1e-6f);
    CHECK(!registry.update_position(kInvalidObjectId, Vec3{}));
    CHECK(registry.release(claim));
}

TEST_CASE(keystone_find_is_deterministic_across_registries) {
    KeystoneRegistry first;
    KeystoneRegistry second;
    for (int index = 0; index < 8; ++index) {
        const Vec3 position{static_cast<f32>(index) * 3.0f, 0.0f, 0.0f};
        CHECK(first.register_object(make_definition(), position) != kInvalidObjectId);
        CHECK(second.register_object(make_definition(), position) != kInvalidObjectId);
    }
    SlotQuery query;
    query.activity_requirements.require_all.push_back("work");
    const Array<SlotHandle> first_found = first.find_all(query);
    const Array<SlotHandle> second_found = second.find_all(query);
    CHECK(first_found.size() == second_found.size());
    CHECK(first_found.size() == 16); // eight objects, slots 0 and 2 only.
    bool same = true;
    for (usize index = 0; index < first_found.size() && index < second_found.size(); ++index) {
        if (first_found[index] != second_found[index]) {
            same = false;
        }
    }
    CHECK(same);

    // Ids are monotonic and never reused: a released object's id does not come
    // back, and claim user ids only advance.
    const ObjectId extra = second.register_object(make_definition(), Vec3{});
    CHECK(extra > 8);
    const ClaimHandle user_a = second.claim(SlotHandle{extra, 0}, ClaimPriority::Normal);
    const ClaimHandle user_b = second.claim(SlotHandle{extra, 1}, ClaimPriority::Normal);
    CHECK(user_b.user > user_a.user);
    CHECK(second.release(user_a));
    const ClaimHandle user_c = second.claim(SlotHandle{extra, 2}, ClaimPriority::Normal);
    CHECK(user_c.user > user_b.user);
    CHECK(second.release(user_b));
    CHECK(second.release(user_c));
}

TEST_CASE(keystone_query_output_is_bounded) {
    Definition wide = make_definition();
    // 255 slots per object, twenty objects: 5100 matching slots in total.
    for (u32 index = 0; index < 250; ++index) {
        SlotDefinition slot;
        slot.offset = Vec3{0.0f, 0.0f, static_cast<f32>(index) * 0.1f};
        wide.slots.push_back(slot);
        wide.tags.push_back("tile");
    }
    KeystoneRegistry registry;
    for (u32 object_index = 0; object_index < 20; ++object_index) {
        const Vec3 position{static_cast<f32>(object_index) * 8.0f, 0.0f, 0.0f};
        CHECK(registry.register_object(wide, position) != kInvalidObjectId);
    }
    const Array<SlotHandle> found = registry.find_all(default_query());
    CHECK(found.size() == kMaxQueryResults);
}

TEST_CASE(keystone_register_guards) {
    KeystoneRegistry registry;
    Definition empty_definition;
    CHECK(!empty_definition.is_valid());
    CHECK(registry.register_object(empty_definition, Vec3{}) == kInvalidObjectId);

    Definition oversized;
    for (u32 index = 0; index <= kMaxSlotsPerObject; ++index) {
        SlotDefinition slot;
        slot.offset = Vec3{};
        oversized.slots.push_back(slot);
    }
    CHECK(!oversized.is_valid());
    CHECK(registry.register_object(oversized, Vec3{}) == kInvalidObjectId);

    Definition non_finite = make_definition();
    non_finite.slots[0].offset = Vec3{std::numeric_limits<f32>::infinity(), 0.0f, 0.0f};
    CHECK(!non_finite.is_valid());
    CHECK(registry.register_object(non_finite, Vec3{}) == kInvalidObjectId);

    CHECK(registry.register_object(make_definition(), Vec3{
        std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f}) == kInvalidObjectId);
    CHECK(registry.object_count() == 0);

    // Invalid handles behave like missing data everywhere.
    const SlotHandle ghost{kInvalidObjectId, 0};
    CHECK(registry.slot_state(ghost) == std::nullopt);
    CHECK(!registry.can_be_claimed(ghost, ClaimPriority::High));
    CHECK(!registry.claim(ghost, ClaimPriority::High).is_valid());
    CHECK(!registry.occupy(ClaimHandle{kInvalidObjectId, 0, 1}));
    CHECK(!registry.release(ClaimHandle{kInvalidObjectId, 0, 1}));
    CHECK(!registry.is_claim_valid(ClaimHandle{}));
    CHECK(registry.find_slots(kInvalidObjectId, default_query()).empty());
    CHECK(!registry.set_object_enabled(kInvalidObjectId, false));
    CHECK(!registry.is_object_enabled(kInvalidObjectId));
    CHECK(!registry.is_enabled_for_reason(kInvalidObjectId, EnableReason::Gameplay));
    CHECK(!registry.remove_tag(kInvalidObjectId, "work"));
    CHECK(!registry.install_invalidation_callback(ClaimHandle{}, [](const ClaimHandle&, SlotState) {}));
    CHECK_NEAR(registry.slot_position(ghost).x, 0.0f, 0.0f);
    CHECK(registry.find_all(default_query()).empty());
}


// blackboard behavior,
// ). Every case here enables the opt-in explicitly; the legacy
// Blackboard tests remain untouched.

#include "whale/ai/Blackboard.h"
#include "test_framework.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using whale::usize;
using whale::ai::Blackboard;
using whale::ai::BlackboardDefinition;
using whale::ai::BlackboardKeyType;
using whale::ai::BlackboardValue;
using whale::ai::validate_definition;

[[nodiscard]] bool contains(const std::vector<std::string>& messages, const std::string& needle) {
    return std::any_of(messages.begin(), messages.end(), [&](const std::string& message) {
        return message.find(needle) != std::string::npos;
    });
}

} // namespace

TEST_CASE(ai_blackboard_edit_grow_after_attach) {
    BlackboardDefinition definition;
    definition.add("count", BlackboardKeyType::Int, BlackboardValue::make_int(1));
    definition.add("ready", BlackboardKeyType::Bool);

    Blackboard board(&definition);
    board.set_definition_edit_tracking(true);

    int count_fires = 0;
    (void)board.add_observer("count", [&](Blackboard&, std::string_view, const BlackboardValue&,
                                          const BlackboardValue&) { ++count_fires; });

    // Before the opt-in reconcile the definition grew, but the live arrays did not.
    CHECK(!board.set_bool("new", true));

    definition.add("new", BlackboardKeyType::Bool, BlackboardValue::make_bool(false));
    board.reconcile_definition();

    REQUIRE(board.values().size() == 3);
    CHECK(board.has_key("new"));

    int new_fires = 0;
    (void)board.add_observer(
        "new", [&](Blackboard&, std::string_view key, const BlackboardValue&,
                   const BlackboardValue&) {
            CHECK(key == "new");
            ++new_fires;
        });

    REQUIRE(board.set_bool("new", true));
    CHECK(new_fires == 1);
    CHECK(count_fires == 0); // growing the definition must not spuriously notify "count"
}

TEST_CASE(ai_blackboard_edit_reorder_keeps_observer_on_name) {
    BlackboardDefinition before;
    before.add("count", BlackboardKeyType::Int, BlackboardValue::make_int(1));
    before.add("ready", BlackboardKeyType::Bool);

    Blackboard board(&before);
    board.set_definition_edit_tracking(true);

    std::vector<std::string> fired_keys;
    (void)board.add_observer("count", [&](Blackboard&, std::string_view key, const BlackboardValue&,
                                          const BlackboardValue&) { fired_keys.emplace_back(key); });

    // "count" moves from index 0 to index 1; "ready" takes index 0.
    BlackboardDefinition after;
    after.add("ready", BlackboardKeyType::Bool);
    after.add("count", BlackboardKeyType::Int, BlackboardValue::make_int(1));
    board.reconcile_definition(&after);

    REQUIRE(board.set_bool("ready", true));
    CHECK(fired_keys.empty()); // the stale index 0 observer must NOT retarget to "ready"

    REQUIRE(board.set_int("count", 5));
    REQUIRE(fired_keys.size() == 1);
    CHECK(fired_keys[0] == "count");
}

TEST_CASE(ai_blackboard_edit_remove_drops_observers_keeps_order) {
    BlackboardDefinition definition;
    definition.add("a", BlackboardKeyType::Int, BlackboardValue::make_int(0));
    definition.add("b", BlackboardKeyType::Int, BlackboardValue::make_int(0));
    definition.add("c", BlackboardKeyType::Int, BlackboardValue::make_int(0));

    Blackboard board(&definition);
    board.set_definition_edit_tracking(true);

    std::vector<std::string> trace;
    auto record = [&](const char* label) {
        return [&trace, label](Blackboard&, std::string_view, const BlackboardValue&,
                               const BlackboardValue& value) {
            trace.push_back(std::string(label) + ":" + std::to_string(value.int_value));
        };
    };
    (void)board.add_observer("a", record("a"));
    (void)board.add_observer("b", record("b"));
    (void)board.add_observer("c", record("c"));

    // Remove "b" and reorder the survivors: "c" is now index 0, "a" index 1.
    BlackboardDefinition after;
    after.add("c", BlackboardKeyType::Int, BlackboardValue::make_int(0));
    after.add("a", BlackboardKeyType::Int, BlackboardValue::make_int(0));
    board.reconcile_definition(&after);

    REQUIRE(board.observer_count() == 2); // "b" observer dropped
    REQUIRE(board.set_int("a", 1));
    REQUIRE(board.set_int("c", 2));
    REQUIRE(trace.size() == 2);
    CHECK(trace[0] == "a:1"); // registration order preserved: "a" before "c"
    CHECK(trace[1] == "c:2");
}

TEST_CASE(ai_blackboard_edit_validation_warnings_are_non_fatal) {
    BlackboardDefinition bad;
    bad.add_unchecked("", BlackboardKeyType::Bool, BlackboardValue::make_bool(false));
    bad.add_unchecked("dup", BlackboardKeyType::Int, BlackboardValue::make_int(0));
    bad.add_unchecked("dup", BlackboardKeyType::Int, BlackboardValue::make_int(0));
    bad.add_unchecked("no_type", static_cast<BlackboardKeyType>(200),
                      BlackboardValue::make_bool(false));
    bad.add_unchecked("mismatch", BlackboardKeyType::Float, BlackboardValue::make_int(0));

    std::vector<std::string> warnings;
    const std::vector<std::string> returned = validate_definition(bad, warnings);
    CHECK(warnings == returned);
    CHECK(warnings.size() >= 4);
    CHECK(contains(warnings, "empty"));
    CHECK(contains(warnings, "duplicate"));
    CHECK(contains(warnings, "type"));

    // Warnings are advisory: the malformed definition is still usable.
    Blackboard board(&bad);
    CHECK(board.has_key("dup"));
    CHECK(board.values().size() == bad.size());

    BlackboardDefinition well_formed;
    well_formed.add("ok", BlackboardKeyType::Bool);
    well_formed.add("value", BlackboardKeyType::Int, BlackboardValue::make_int(7));
    CHECK(validate_definition(well_formed).empty());
}

TEST_CASE(ai_blackboard_edit_parent_cycle_and_rebuild_before_notify) {
    BlackboardDefinition base;
    base.set_debug_name("Base");
    base.add("x", BlackboardKeyType::Int, BlackboardValue::make_int(0));

    BlackboardDefinition old_definition;
    old_definition.add("x", BlackboardKeyType::Int, BlackboardValue::make_int(0));

    Blackboard board(&old_definition);
    board.set_definition_edit_tracking(true);

    BlackboardDefinition edited;
    edited.set_debug_name("Edited");
    edited.add("x", BlackboardKeyType::Int, BlackboardValue::make_int(0)); // duplicate from parent
    edited.add("new", BlackboardKeyType::Bool, BlackboardValue::make_bool(false));
    edited.add("extra", BlackboardKeyType::Float, BlackboardValue::make_float(0.0f));
    edited.set_parent(&base);
    base.set_parent(&edited); // close the cycle

    bool notified = false;
    (void)board.add_observer("x", [&](Blackboard& instance, std::string_view key,
                                      const BlackboardValue&, const BlackboardValue&) {
        CHECK(key == "x");
        // Reconciliation and derived-state rebuild must already have happened.
        CHECK(instance.derived_key_count() == 3);
        CHECK(instance.has_key("new"));
        CHECK(instance.values().size() == 3);
        notified = true;
    });

    const std::vector<std::string> warnings = board.apply_definition_edit(&edited, true);

    CHECK(notified);
    CHECK(contains(warnings, "cycle"));
    CHECK(contains(warnings, "parent"));
    CHECK(contains(warnings, "duplicate"));
    CHECK(base.parent() == nullptr); // the cycle-closing link was cleared
    CHECK(edited.parent() == &base);
    CHECK(board.derived_key_count() == 3);
}

TEST_CASE(ai_blackboard_edit_sync_tracking_balances) {
    BlackboardDefinition a;
    a.add("x", BlackboardKeyType::Bool);
    BlackboardDefinition b;
    b.add("y", BlackboardKeyType::Bool);

    Blackboard::reset_sync_registration_count();
    CHECK(Blackboard::sync_registration_count() == 0);

    {
        Blackboard board;
        board.set_sync_tracking_enabled(true);
        CHECK(!board.sync_tracked());

        board.attach(&a);
        CHECK(board.sync_tracked());
        CHECK(Blackboard::sync_registration_count() == 1);

        board.attach(&b); // swap: unregister + register must net to zero
        CHECK(board.sync_tracked());
        CHECK(Blackboard::sync_registration_count() == 1);

        board.attach(&a); // swap back
        CHECK(board.sync_tracked());
        CHECK(Blackboard::sync_registration_count() == 1);

        board.attach(nullptr); // detach without any AI system present
        CHECK(!board.sync_tracked());
        CHECK(Blackboard::sync_registration_count() == 0);

        board.attach(&b);
        CHECK(board.sync_tracked());
        CHECK(Blackboard::sync_registration_count() == 1);
    } // destructor unregisters

    CHECK(Blackboard::sync_registration_count() == 0);
}

TEST_CASE(ai_blackboard_copy_assignment_does_not_retarget_observers_to_the_wrong_key) {
    BlackboardDefinition first;
    first.add("a", BlackboardKeyType::Bool, BlackboardValue::make_bool(false));
    first.add("b", BlackboardKeyType::Int, BlackboardValue::make_int(0));

    BlackboardDefinition second;
    second.add("x", BlackboardKeyType::Bool, BlackboardValue::make_bool(false));
    second.add("y", BlackboardKeyType::Int, BlackboardValue::make_int(0));

    Blackboard target(&first);
    Blackboard source(&second);

    int b_calls = 0;
    int y_calls = 0;
    (void)target.add_observer("b", [&b_calls](Blackboard&, std::string_view, const BlackboardValue&,
                                        const BlackboardValue&) { ++b_calls; });
    (void)source.add_observer("y", [&y_calls](Blackboard&, std::string_view, const BlackboardValue&,
                                        const BlackboardValue&) { ++y_calls; });

    // Copy construction: observers are per-instance and are not copied.
    Blackboard copied(target);
    CHECK(copied.observer_count() == 0u);

    // Copy assignment: the definition changes underneath the target's observers.
    // "b" no longer exists, and index 1 now means "y", so the observer must not be
    // delivered for a different key.
    target = source;
    CHECK(target.definition() == &second);
    CHECK(target.set_int("y", 5));
    CHECK(b_calls == 0);
    CHECK(y_calls == 0); // observers are per-instance: source's observer stays on source

    // The observer for the removed key is gone, not silently re-pointed.
    CHECK(target.observer_count() == 0u);
}

TEST_CASE(ai_blackboard_copy_assignment_keeps_an_observer_for_a_key_that_moved_index) {
    BlackboardDefinition before;
    before.add("m", BlackboardKeyType::Bool, BlackboardValue::make_bool(false));
    before.add("v", BlackboardKeyType::Int, BlackboardValue::make_int(0));

    BlackboardDefinition after;
    after.add("v", BlackboardKeyType::Int, BlackboardValue::make_int(0)); // "v" is now index 0
    after.add("m", BlackboardKeyType::Bool, BlackboardValue::make_bool(false));

    Blackboard target(&before);
    Blackboard source(&after);

    int calls = 0;
    whale::i64 seen = 0;
    (void)target.add_observer("v", [&calls, &seen](Blackboard&, std::string_view name,
                                             const BlackboardValue&, const BlackboardValue& value) {
        ++calls;
        CHECK(name == "v");
        seen = value.int_value;
    });

    target = source;
    // A surviving key keeps its observer: the name still resolves, only the index moved.
    CHECK(target.observer_count() == 1u);
    CHECK(target.set_int("v", 42));
    CHECK(calls == 1);
    CHECK(seen == 42);

    // Writing the key that now sits at the observer's old index must not fire it.
    CHECK(target.set_bool("m", true));
    CHECK(calls == 1);
}

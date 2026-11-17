#include "whale/editor/MultiEdit.h"
#include "whale/editor/UndoStack.h"
#include "test_framework.h"

#include <span>
#include <vector>

using namespace whale;
using namespace whale::editor;

TEST_CASE(editor_undo_roundtrip) {
    UndoStack stack;
    int value = 0;
    CHECK(!stack.can_undo());
    CHECK(!stack.undo());
    CHECK(!stack.redo());

    stack.record("increment", [&value]() { --value; }, [&value]() { ++value; });
    ++value;
    stack.record("increment again", [&value]() { value -= 2; }, [&value]() { value += 2; });
    value += 2;
    CHECK(value == 3);
    CHECK(stack.can_undo());
    CHECK(stack.undo_name() == "increment again");

    CHECK(stack.undo());
    CHECK(value == 1);
    CHECK(stack.can_redo());
    CHECK(stack.redo_name() == "increment again");
    CHECK(stack.redo());
    CHECK(value == 3);

    CHECK(stack.undo());
    CHECK(stack.undo());
    CHECK(value == 0);
    CHECK(!stack.can_undo());
    CHECK(stack.redo());
    CHECK(value == 1);
}

TEST_CASE(editor_undo_clears_redo_on_record) {
    UndoStack stack;
    int value = 0;
    stack.record("a", [&value]() { value = 0; }, [&value]() { value = 1; });
    value = 1;
    CHECK(stack.undo());
    CHECK(stack.can_redo());
    stack.record("b", [&value]() { value = 0; }, [&value]() { value = 2; });
    CHECK(!stack.can_redo());
    value = 2;
    CHECK(stack.undo());
    CHECK(value == 0);
    CHECK(stack.redo());
    CHECK(value == 2);
}

TEST_CASE(editor_undo_generation_tracks_every_mutation) {
    UndoStack stack;
    CHECK(stack.generation() == 0u);
    stack.record("a", []() {}, []() {});
    CHECK(stack.generation() == 1u);
    CHECK(stack.undo());
    CHECK(stack.generation() == 2u);
    CHECK(stack.redo());
    CHECK(stack.generation() == 3u);
    stack.clear();
    CHECK(stack.generation() == 4u);
    // A failed undo/redo must not look like a human edit.
    CHECK(!stack.undo());
    CHECK(!stack.redo());
    CHECK(stack.generation() == 4u);
}

TEST_CASE(editor_undo_capacity_and_reentrancy) {
    UndoStack stack;
    int value = 0;
    for (whale::usize index = 0; index < UndoStack::kMaxEntries + 10; ++index) {
        stack.record("set", [&value, index]() { value = static_cast<int>(index); },
                     [&value, index]() { value = static_cast<int>(index) + 1; });
    }
    CHECK(stack.undo_size() == UndoStack::kMaxEntries);

    int calls = 0;
    UndoStack recursive;
    recursive.record("outer", [&recursive, &calls]() {
        ++calls;
        (void)recursive.undo();
    }, [&calls]() { ++calls; });
    CHECK(recursive.undo());
    CHECK(calls == 1);
    CHECK(recursive.can_redo());
    CHECK(recursive.redo());
    CHECK(calls == 2);

    stack.clear();
    CHECK(!stack.can_undo());
    CHECK(!stack.can_redo());
    (void)value;
}

TEST_CASE(editor_undo_byte_budget_evicts_the_oldest_entry) {
    UndoStack stack;
    const usize cost = 100u * 1024u * 1024u;
    stack.record("a", []() {}, []() {}, cost);
    stack.record("b", []() {}, []() {}, cost);
    CHECK(stack.undo_size() == 2u);
    CHECK(stack.undo_bytes() == 2u * cost);
    stack.record("c", []() {}, []() {}, cost);
    // 300 MiB > 256 MiB: the oldest entry is dropped.
    CHECK(stack.undo_size() == 2u);
    CHECK(stack.undo_name() == "c");
    CHECK(stack.undo_bytes() == 2u * cost);

    // A single entry larger than the budget is retained (the newest edit must
    // remain undoable); the next one evicts it.
    UndoStack huge;
    huge.record("huge", []() {}, []() {}, UndoStack::kMaxBytes + 1u);
    CHECK(huge.undo_size() == 1u);
    huge.record("small", []() {}, []() {}, 1u);
    CHECK(huge.undo_size() == 1u);
    CHECK(huge.undo_name() == "small");
}

TEST_CASE(editor_undo_byte_budget_drops_redo_cost) {
    UndoStack stack;
    const usize cost = 100u * 1024u * 1024u;
    stack.record("a", []() {}, []() {}, cost);
    CHECK(stack.undo());
    CHECK(stack.undo_bytes() == cost);
    stack.record("b", []() {}, []() {}, cost);
    CHECK(!stack.can_redo());
    CHECK(stack.undo_size() == 1u);
    CHECK(stack.undo_bytes() == cost);
}

// for the completion-event cases below: commit
// (affected objects on Undo/Redo completion),
// with Entity/u64 ids.

TEST_CASE(editor_undo_completion_reports_affected_ids_after_restore) {
    UndoStack stack;
    int value = 0;
    int notifications = 0;
    UndoStack::CompletionDirection seen_direction = UndoStack::CompletionDirection::Redo;
    std::vector<u64> seen_ids;
    stack.set_completion_observer(
        [&](UndoStack::CompletionDirection direction, std::span<const u64> ids) {
            ++notifications;
            seen_direction = direction;
            seen_ids.assign(ids.begin(), ids.end());
            // The closure has already restored the value and `applying_` is clear.
            CHECK(value == 1);
            CHECK(!stack.applying());
        });

    const std::vector<u64> ids{7u, 9u};
    stack.record_affected("edit", [&value]() { value -= 2; }, [&value]() { value += 2; }, ids);
    value = 3;
    REQUIRE(stack.undo());
    CHECK(notifications == 1);
    CHECK(seen_direction == UndoStack::CompletionDirection::Undo);
    CHECK(seen_ids == std::vector<u64>({7u, 9u}));
    CHECK(value == 1);
}

TEST_CASE(editor_undo_completion_reports_redo_with_post_edit_values) {
    UndoStack stack;
    int value = 0;
    int notifications = 0;
    UndoStack::CompletionDirection seen_direction = UndoStack::CompletionDirection::Undo;
    std::vector<u64> seen_ids;
    stack.set_completion_observer(
        [&](UndoStack::CompletionDirection direction, std::span<const u64> ids) {
            ++notifications;
            seen_direction = direction;
            seen_ids.assign(ids.begin(), ids.end());
            CHECK(!stack.applying());
        });

    const std::vector<u64> ids{7u, 9u};
    stack.record_affected("edit", [&value]() { value -= 2; }, [&value]() { value += 2; }, ids);
    value = 3;
    REQUIRE(stack.undo());
    CHECK(notifications == 1);
    CHECK(value == 1);

    // The redo closure has already re-applied the edit when the observer runs.
    stack.set_completion_observer(
        [&](UndoStack::CompletionDirection direction, std::span<const u64> ids) {
            ++notifications;
            seen_direction = direction;
            seen_ids.assign(ids.begin(), ids.end());
            CHECK(value == 3);
            CHECK(!stack.applying());
        });
    REQUIRE(stack.redo());
    CHECK(notifications == 2);
    CHECK(seen_direction == UndoStack::CompletionDirection::Redo);
    CHECK(seen_ids == std::vector<u64>({7u, 9u}));
    CHECK(value == 3);
}

TEST_CASE(editor_undo_completion_is_silent_for_noops_and_failed_calls) {
    UndoStack stack;
    int notifications = 0;
    stack.set_completion_observer([&](UndoStack::CompletionDirection, std::span<const u64> ids) {
        ++notifications;
        (void)ids;
    });

    // A commit that records nothing must not notify.
    MultiEditTransaction transaction; // never begun: commit() is a no-op
    CHECK(!transaction.commit(stack, "noop"));
    CHECK(notifications == 0);
    CHECK(stack.generation() == 0u);

    // Empty stacks and a failed call preserve the generation and stay silent.
    CHECK(!stack.undo());
    CHECK(!stack.redo());
    CHECK(notifications == 0);
    CHECK(stack.generation() == 0u);

    const std::vector<u64> ids{7u};
    stack.record_affected("a", []() {}, []() {}, ids);
    const u64 after_record = stack.generation();
    REQUIRE(stack.undo());
    CHECK(notifications == 1);
    const u64 after_undo = stack.generation();
    CHECK(!stack.undo()); // bottom of the stack
    CHECK(notifications == 1);
    CHECK(stack.generation() == after_undo);

    stack.clear();
    CHECK(notifications == 1); // clear() is not a completion
    CHECK(stack.generation() == after_undo + 1u);
    CHECK(!stack.undo());
    CHECK(!stack.redo());
    CHECK(notifications == 1);
    CHECK(stack.generation() == after_undo + 1u);
    CHECK(after_record + 1u == after_undo);
}

TEST_CASE(editor_undo_completion_survives_scoped_undo_isolation) {
    UndoStack outer;
    int notifications = 0;
    std::vector<u64> seen_ids;
    outer.set_completion_observer([&](UndoStack::CompletionDirection direction,
                                      std::span<const u64> ids) {
        ++notifications;
        seen_ids.assign(ids.begin(), ids.end());
        CHECK(direction == UndoStack::CompletionDirection::Undo);
        CHECK(!outer.applying());
    });

    const std::vector<u64> ids{7u, 9u};
    {
        ScopedUndoIsolation scope(outer);
        REQUIRE(scope.active());
        // Lives on the observed stack but is routed into the private buffer.
        outer.record_affected("isolated", []() {}, []() {}, ids);
        CHECK(scope.private_stack().undo_size() == 1u);
        REQUIRE(outer.undo());
        CHECK(notifications == 1);
        CHECK(seen_ids == ids);
        CHECK(scope.private_stack().redo_size() == 1u);
    }
    // The private history was discarded; the observed stack's own history never
    // changed, but the completion still reached its observer.
    CHECK(outer.undo_size() == 0u);
    CHECK(outer.redo_size() == 0u);
    CHECK(notifications == 1);
    CHECK(seen_ids == ids);
}

TEST_CASE(editor_undo_completion_deduplicates_ids_in_first_seen_order) {
    UndoStack stack;
    std::vector<u64> seen_ids;
    stack.set_completion_observer([&](UndoStack::CompletionDirection, std::span<const u64> ids) {
        seen_ids.assign(ids.begin(), ids.end());
    });

    const std::vector<u64> ids{9u, 7u, 9u};
    stack.record_affected("edit", []() {}, []() {}, ids);
    REQUIRE(stack.undo());
    CHECK(seen_ids == std::vector<u64>({9u, 7u}));
    seen_ids.clear();
    REQUIRE(stack.redo());
    CHECK(seen_ids == std::vector<u64>({9u, 7u}));
}

TEST_CASE(editor_undo_completion_default_off_matches_v1_bookkeeping) {
    // No observer installed: counters and retained bytes must match v1 exactly.
    UndoStack legacy;
    const usize cost = 64u;
    legacy.record("a", []() {}, []() {}, cost);
    CHECK(legacy.generation() == 1u);
    CHECK(legacy.undo_size() == 1u);
    CHECK(legacy.undo_bytes() == cost);
    CHECK(legacy.undo());
    CHECK(legacy.generation() == 2u);
    CHECK(legacy.redo());
    CHECK(legacy.generation() == 3u);
    CHECK(legacy.undo_size() == 1u);
    CHECK(legacy.undo_bytes() == cost);

    // Installing an observer does not change plain record()/undo()/redo(): the
    // completion still carries zero ids while all bookkeeping is identical.
    UndoStack observed;
    int notifications = 0;
    usize observed_ids = 1u;
    observed.set_completion_observer([&](UndoStack::CompletionDirection,
                                         std::span<const u64> ids) {
        ++notifications;
        observed_ids = ids.size();
    });
    observed.record("a", []() {}, []() {}, cost);
    CHECK(observed.undo());
    CHECK(observed.redo());
    CHECK(notifications == 2);
    CHECK(observed_ids == 0u);
    CHECK(observed.generation() == legacy.generation());
    CHECK(observed.undo_size() == legacy.undo_size());
    CHECK(observed.redo_size() == legacy.redo_size());
    CHECK(observed.undo_bytes() == legacy.undo_bytes());
}

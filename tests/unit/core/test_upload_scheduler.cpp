// Upload scheduling policy: a bounded per-frame plan under byte/item budgets,
// with priority, FIFO fairness, generation-aware dedup and explicit completion.

#include "test_framework.h"
#include "whale/core/UploadScheduler.h"

#include <vector>

using namespace whale;

namespace {

UploadRequest request(u64 key, usize bytes, i32 priority = 0, u64 generation = 0) {
    return UploadRequest{key, bytes, priority, generation};
}

// The gate is process-wide, so every test restores the previous value on exit.
class GenerationCompletionGate {
public:
    explicit GenerationCompletionGate(bool enabled) noexcept
        : previous_(generation_completion_enabled()) {
        set_generation_completion_enabled(enabled);
    }
    GenerationCompletionGate(const GenerationCompletionGate&) = delete;
    GenerationCompletionGate& operator=(const GenerationCompletionGate&) = delete;
    ~GenerationCompletionGate() { set_generation_completion_enabled(previous_); }

private:
    bool previous_;
};

u64 g_stale_observer_calls = 0;
u64 g_observer_pending_generation = 0;
u64 g_observer_completion_generation = 0;

void record_stale_completion(u64 key, u64 pending_generation, u64 completion_generation) {
    (void)key;
    ++g_stale_observer_calls;
    g_observer_pending_generation = pending_generation;
    g_observer_completion_generation = completion_generation;
}

} // namespace

TEST_CASE(upload_scheduler_honors_byte_and_item_budgets) {
    UploadScheduler scheduler;
    scheduler.set_byte_budget(100u);
    scheduler.set_max_items(2u);
    scheduler.submit(request(1u, 40u));
    scheduler.submit(request(2u, 40u));
    scheduler.submit(request(3u, 40u));

    std::vector<UploadPlanItem> plan;
    CHECK(scheduler.plan(plan) == 2u);
    CHECK(plan.size() == 2u);
    CHECK(plan[0].key == 1u);
    CHECK(plan[1].key == 2u);
    CHECK(scheduler.stats().pending_items == 3u);
    CHECK(scheduler.stats().deferred_bytes == 120u);
    CHECK(scheduler.stats().planned_bytes == 80u);
    CHECK(scheduler.pending(3u));

 // Items stay pending until the owner reports the real upload complete.
    scheduler.complete(1u);
    scheduler.complete(2u);
    CHECK(scheduler.stats().completed == 2u);
    CHECK(scheduler.stats().pending_items == 1u);
}

TEST_CASE(upload_scheduler_orders_by_priority_then_fifo) {
    UploadScheduler scheduler;
    scheduler.set_byte_budget(0u);
    scheduler.set_max_items(0u);
    scheduler.submit(request(1u, 10u, 0));
    scheduler.submit(request(2u, 10u, 5));
    scheduler.submit(request(3u, 10u, 5));
    scheduler.submit(request(4u, 10u, -1));

    std::vector<UploadPlanItem> plan;
    scheduler.plan(plan);
    REQUIRE(plan.size() == 4u);
    CHECK(plan[0].key == 2u);
    CHECK(plan[1].key == 3u);
    CHECK(plan[2].key == 1u);
    CHECK(plan[3].key == 4u);
}

TEST_CASE(upload_scheduler_dedups_and_rejects_stale_generations) {
    UploadScheduler scheduler;
    scheduler.set_byte_budget(1000u);
    scheduler.submit(request(7u, 10u, 0, 3u));
    scheduler.submit(request(7u, 25u, 9u, 5u)); // newer: replaces bytes and priority
    scheduler.submit(request(7u, 99u, 9u, 4u)); // stale: dropped

    CHECK(scheduler.stats().pending_items == 1u);
    CHECK(scheduler.stats().superseded == 1u);
    std::vector<UploadPlanItem> plan;
    scheduler.plan(plan);
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].bytes == 25u);
    CHECK(plan[0].priority == 9u);
    CHECK(plan[0].generation == 5u);
}

TEST_CASE(upload_scheduler_replacement_refreshes_priority) {
    UploadScheduler scheduler;
    scheduler.set_byte_budget(0u);
    scheduler.submit(request(1u, 10u, 0));
    scheduler.submit(request(2u, 10u, 1));

    std::vector<UploadPlanItem> plan;
    scheduler.plan(plan);
    REQUIRE(plan.size() == 2u);
    CHECK(plan[0].key == 2u);

 // Same generation, new priority: the old heap entry must be invalidated.
    scheduler.submit(request(1u, 10u, 5));
    scheduler.plan(plan);
    REQUIRE(plan.size() == 2u);
    CHECK(plan[0].key == 1u);
    CHECK(scheduler.stats().pending_items == 2u); // no duplicate entry leaked
}

TEST_CASE(upload_scheduler_oversized_item_still_makes_progress) {
    UploadScheduler scheduler;
    scheduler.set_byte_budget(10u);
    scheduler.set_max_items(4u);
    scheduler.submit(request(1u, 1000u));
    scheduler.submit(request(2u, 5u));

    std::vector<UploadPlanItem> plan;
 // The small upload is not starved by the oversized one.
    CHECK(scheduler.plan(plan) == 1u);
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].key == 2u);

 // Once the small one finishes, the oversized item makes progress on its own.
    scheduler.complete(2u);
    CHECK(scheduler.plan(plan) == 1u);
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].key == 1u);
    CHECK(plan[0].bytes == 1000u);
}

TEST_CASE(upload_scheduler_cancel_clear_and_capacity_reuse) {
    UploadScheduler scheduler;
    scheduler.set_byte_budget(0u);
    scheduler.submit(request(1u, 1u));
    scheduler.submit(request(2u, 1u));
    scheduler.cancel(1u);
    CHECK(scheduler.stats().cancelled == 1u);
    CHECK(!scheduler.pending(1u));

    std::vector<UploadPlanItem> plan(8u);
    const usize capacity = plan.capacity();
    scheduler.plan(plan);
    CHECK(plan.size() == 1u);
    CHECK(plan.capacity() >= capacity);

    scheduler.clear();
    CHECK(scheduler.stats().pending_items == 0u);
    CHECK(scheduler.stats().deferred_bytes == 0u);
    CHECK(scheduler.plan(plan) == 0u);
}


// and process-wide; these cases restore its value with GenerationCompletionGate.

TEST_CASE(upload_scheduler_generation_completion_accepts_matching_generation) {
    GenerationCompletionGate gate(true);
    UploadScheduler scheduler;
    scheduler.submit(request(11u, 64u, 0, 1u));

    std::vector<UploadPlanItem> plan;
    REQUIRE(scheduler.plan(plan) == 1u);
    CHECK(plan[0].key == 11u);
    CHECK(plan[0].generation == 1u);

    scheduler.complete(plan[0].key, plan[0].generation);
    CHECK(!scheduler.pending(11u));
    CHECK(scheduler.stats().completed == 1u);
    CHECK(scheduler.stats().accepted_completions == 1u);
    CHECK(scheduler.stats().stale_completions == 0u);
    CHECK(scheduler.stats().deferred_bytes == 0u);
}

TEST_CASE(upload_scheduler_stale_completion_keeps_refreshed_pending_entry) {
    GenerationCompletionGate gate(true);
    UploadScheduler scheduler;
    scheduler.submit(request(12u, 40u, 0, 1u));

    std::vector<UploadPlanItem> plan;
    REQUIRE(scheduler.plan(plan) == 1u);
    CHECK(plan[0].generation == 1u);

 // Source changed in flight: the newer submit replaces bytes and priority.
    scheduler.submit(request(12u, 70u, 3, 2u));
    scheduler.complete(12u, 1u);

    CHECK(scheduler.pending(12u));
    CHECK(scheduler.stats().completed == 0u);
    CHECK(scheduler.stats().accepted_completions == 0u);
    CHECK(scheduler.stats().stale_completions == 1u);
    CHECK(scheduler.stats().deferred_bytes == 70u);
    CHECK(scheduler.stats().pending_items == 1u);

    scheduler.plan(plan);
    REQUIRE(plan.size() == 1u);
    CHECK(plan[0].generation == 2u);
    CHECK(plan[0].bytes == 70u);
    CHECK(plan[0].priority == 3u);
}

TEST_CASE(upload_scheduler_older_and_future_completions_are_both_rejected) {
    GenerationCompletionGate gate(true);
    UploadScheduler scheduler;
    scheduler.submit(request(13u, 50u, 0, 2u));

    scheduler.complete(13u, 1u); // stale: source generation already retired
    CHECK(scheduler.pending(13u));
    CHECK(scheduler.stats().stale_completions == 1u);

    scheduler.complete(13u, 3u); // future: no such submission has happened
    CHECK(scheduler.pending(13u));
    CHECK(scheduler.stats().stale_completions == 2u);
    CHECK(scheduler.stats().completed == 0u);
    CHECK(scheduler.stats().deferred_bytes == 50u);
    CHECK(scheduler.stats().pending_items == 1u);

    scheduler.complete(13u, 2u);
    CHECK(!scheduler.pending(13u));
    CHECK(scheduler.stats().completed == 1u);
    CHECK(scheduler.stats().accepted_completions == 1u);
    CHECK(scheduler.stats().stale_completions == 2u);
}

TEST_CASE(upload_scheduler_equal_generation_refresh_allows_one_completion) {
    GenerationCompletionGate gate(true);
    UploadScheduler scheduler;
    scheduler.submit(request(14u, 20u, 0, 2u));
 // the reference "id unchanged" parity: same generation, newer payload/priority replaces
 // the entry but leaves the generation that completion validates.
    scheduler.submit(request(14u, 35u, 4, 2u));

    std::vector<UploadPlanItem> plan;
    REQUIRE(scheduler.plan(plan) == 1u);
    CHECK(plan[0].generation == 2u);
    CHECK(plan[0].bytes == 35u);
    CHECK(scheduler.stats().pending_items == 1u);

    scheduler.complete(14u, 2u);
    CHECK(!scheduler.pending(14u));
    CHECK(scheduler.stats().completed == 1u);
    CHECK(scheduler.stats().accepted_completions == 1u);
    CHECK(scheduler.stats().stale_completions == 0u);
    CHECK(scheduler.stats().deferred_bytes == 0u);
}

TEST_CASE(upload_scheduler_stale_observer_fires_only_on_rejection) {
    GenerationCompletionGate gate(true);
    g_stale_observer_calls = 0u;
    g_observer_pending_generation = 0u;
    g_observer_completion_generation = 0u;

    UploadScheduler scheduler;
    scheduler.set_stale_completion_observer(&record_stale_completion);
    scheduler.submit(request(15u, 30u, 0, 4u));

    scheduler.complete(15u, 3u);
    CHECK(g_stale_observer_calls == 1u);
    CHECK(g_observer_pending_generation == 4u);
    CHECK(g_observer_completion_generation == 3u);

    scheduler.complete(15u, 5u);
    CHECK(g_stale_observer_calls == 2u);
    CHECK(g_observer_completion_generation == 5u);

    scheduler.complete(15u, 4u); // accepted: observer must stay silent
    CHECK(g_stale_observer_calls == 2u);
    CHECK(scheduler.stats().accepted_completions == 1u);
    CHECK(scheduler.stats().stale_completions == 2u);

    scheduler.complete(15u, 1u); // no pending entry: not a real rejection
    CHECK(g_stale_observer_calls == 2u);
    CHECK(scheduler.stats().stale_completions == 2u);

    scheduler.set_stale_completion_observer(nullptr);
    scheduler.submit(request(16u, 10u, 0, 7u));
    scheduler.complete(16u, 9u);
    CHECK(g_stale_observer_calls == 2u);
    CHECK(scheduler.stats().stale_completions == 3u);
    CHECK(scheduler.pending(16u));
}

TEST_CASE(upload_scheduler_gate_off_keeps_legacy_completion_parity) {
    GenerationCompletionGate gate(false);
    CHECK(!generation_completion_enabled());

    UploadScheduler scheduler;
    scheduler.submit(request(17u, 33u, 0, 7u));
    scheduler.complete(17u); // legacy path erases regardless of generation
    CHECK(!scheduler.pending(17u));
    CHECK(scheduler.stats().completed == 1u);
    CHECK(scheduler.stats().accepted_completions == 0u);
    CHECK(scheduler.stats().stale_completions == 0u);

    scheduler.submit(request(18u, 12u, 0, 2u));
    scheduler.complete(18u, 99u); // overload with the gate OFF behaves like legacy
    CHECK(!scheduler.pending(18u));
    CHECK(scheduler.stats().completed == 2u);
    CHECK(scheduler.stats().accepted_completions == 0u);
    CHECK(scheduler.stats().stale_completions == 0u);

    scheduler.submit(request(19u, 5u, 0, 1u));
    scheduler.reset_completion_counters();
    CHECK(scheduler.stats().accepted_completions == 0u);
    CHECK(scheduler.stats().stale_completions == 0u);
}

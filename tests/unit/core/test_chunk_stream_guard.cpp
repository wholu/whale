#include "test_framework.h"
#include "whale/terrain/ChunkStreamGuard.h"

using namespace whale;
using namespace whale::terrain;

TEST_CASE(terrain_chunk_guard_skips_missing_and_logs_once) {
    ChunkStreamGuard guard(true);
    CHECK(guard.try_begin(1u, true)); // present -> proceed
    CHECK(guard.skipped() == 0u);

    CHECK(!guard.try_begin(2u, false, 42u)); // missing -> skip
    CHECK(!guard.try_begin(2u, false, 42u)); // same chunk again -> skip, no new event
    CHECK(guard.skipped() == 2u);
    CHECK(guard.reported_count() == 1u);
    REQUIRE(guard.events().size() == 1u);
    CHECK(guard.events()[0].key == 2u);
    CHECK(guard.events()[0].reason == 42u);

    CHECK(!guard.try_begin(3u, false)); // different chunk -> new event
    CHECK(guard.reported_count() == 2u);
    CHECK(guard.events().size() == 2u);

    guard.clear_events();
    CHECK(guard.events().empty());
    CHECK(guard.reported_count() == 2u); // still remembered
    guard.reset();
    CHECK(guard.reported_count() == 0u);
    CHECK(guard.skipped() == 0u);
}

TEST_CASE(terrain_chunk_guard_disabled_is_transparent) {
    ChunkStreamGuard guard(false);
    CHECK(guard.try_begin(9u, false)); // v1: no guard, proceed anyway
    CHECK(guard.skipped() == 0u);
    CHECK(guard.reported_count() == 0u);
    CHECK(guard.events().empty());
    guard.set_enabled(true);
    CHECK(!guard.try_begin(9u, false));
    CHECK(guard.skipped() == 1u);
}

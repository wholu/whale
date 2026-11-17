// Achievements, stats and analytics seam tests.
//
// These cover the rules a vendor adapter and the desktop backend both inherit:
// catalog validation, unlock idempotence, stat typing, saturation, the event
// buffer cap, and the refusal to revoke an unlock on restore.

#include "whale/platform/Achievements.h"
#include "test_framework.h"

#include <cmath>
#include <string>

using namespace whale;
using namespace whale::platform;

namespace {

ServicesCatalog make_catalog() {
    ServicesCatalog catalog;
    std::string error;
    CHECK(catalog.add_achievement({"first_steps", "First Steps", "Move once.", false}, &error));
    CHECK(catalog.add_achievement({"hidden_one", "Secret", "Hidden.", true}, &error));
    CHECK(catalog.add_stat({"jumps", StatKind::Int, 0.0}, &error));
    CHECK(catalog.add_stat({"distance", StatKind::Float, 1.5}, &error));
    return catalog;
}

} // namespace

TEST_CASE(achievements_catalog_rejects_duplicates_and_bad_ids) {
    ServicesCatalog catalog;
    std::string error;
    CHECK(catalog.add_achievement({"first_steps", "First Steps", "", false}, &error));
    CHECK(!catalog.add_achievement({"first_steps", "Again", "", false}, &error));
    CHECK(error.find("declared twice") != std::string::npos);

    error.clear();
    CHECK(!catalog.add_achievement({"", "Empty id", "", false}, &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(!catalog.add_achievement({"bad id", "Space", "", false}, &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(!catalog.add_achievement({"ok_id", "", "", false}, &error));
    CHECK(!error.empty());

    error.clear();
    const std::string too_long(kServicesMaxIdLength + 1, 'a');
    CHECK(!catalog.add_achievement({too_long, "Long", "", false}, &error));
    CHECK(!error.empty());

    // The catalog is unchanged by the failures.
    CHECK(catalog.achievement_count() == 1);
    CHECK(catalog.find_achievement("first_steps") != nullptr);
}

TEST_CASE(achievements_catalog_rejects_bad_stat_defaults) {
    ServicesCatalog catalog;
    std::string error;
    CHECK(!catalog.add_stat({"fractional", StatKind::Int, 2.5}, &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(!catalog.add_stat({"nan", StatKind::Float, std::nan("")}, &error));
    CHECK(!error.empty());

    error.clear();
    CHECK(catalog.add_stat({"ok", StatKind::Int, 3.0}, &error));
    CHECK(catalog.stat_count() == 1);
}

TEST_CASE(achievements_unlock_is_idempotent_and_catalog_bounded) {
    MemoryServices services(make_catalog());
    CHECK(services.unlocked_count() == 0);

    CHECK(services.unlock("not_in_catalog") == ServicesStatus::UnknownId);
    CHECK(!services.unlocked("not_in_catalog"));
    CHECK(services.unlocked_count() == 0);

    CHECK(services.unlock("first_steps") == ServicesStatus::Ok);
    CHECK(services.unlocked("first_steps"));
    CHECK(services.unlock("first_steps") == ServicesStatus::AlreadyUnlocked);
    CHECK(services.unlocked_count() == 1);

    CHECK(services.unlock("hidden_one") == ServicesStatus::Ok);
    CHECK(services.unlocked_count() == 2);
}

TEST_CASE(achievements_stats_enforce_type_and_defaults) {
    MemoryServices services(make_catalog());

    // Declared default is visible before the first write.
    CHECK_NEAR(services.stat_float("distance"), 1.5, 1e-6);
    CHECK(services.stat_int("jumps") == 0);
    // An unknown stat reads as zero rather than failing, so HUD code stays simple.
    CHECK(services.stat_int("nope") == 0);

    CHECK(services.set_stat_int("jumps", 4) == ServicesStatus::Ok);
    CHECK(services.stat_int("jumps") == 4);

    CHECK(services.set_stat_int("distance", 4) == ServicesStatus::TypeMismatch);
    CHECK(services.set_stat_float("jumps", 1.0) == ServicesStatus::TypeMismatch);
    CHECK(services.set_stat_float("distance", std::nan("")) == ServicesStatus::InvalidArgument);

    CHECK(services.add_stat_int("jumps", 3) == ServicesStatus::Ok);
    CHECK(services.stat_int("jumps") == 7);

    CHECK(services.set_stat_float("distance", 12.25) == ServicesStatus::Ok);
    CHECK_NEAR(services.stat_float("distance"), 12.25, 1e-6);
}

TEST_CASE(achievements_add_stat_saturates) {
    ServicesCatalog catalog;
    std::string error;
    CHECK(catalog.add_stat({"huge", StatKind::Int, 0.0}, &error));
    MemoryServices services(catalog);

    CHECK(services.set_stat_int("huge", 9223372036854775807LL) == ServicesStatus::Ok);
    // A counter that would wrap must clamp: a negative total in a shipping build
    // is worse than a saturated one.
    CHECK(services.add_stat_int("huge", 10) == ServicesStatus::Ok);
    CHECK(services.stat_int("huge") == 9223372036854775807LL);

    CHECK(services.set_stat_int("huge", -9223372036854775807LL - 1) == ServicesStatus::Ok);
    CHECK(services.add_stat_int("huge", -5) == ServicesStatus::Ok);
    CHECK(services.stat_int("huge") == -9223372036854775807LL - 1);
}

TEST_CASE(achievements_restore_never_revokes) {
    MemoryServices services(make_catalog());
    CHECK(services.unlock("first_steps") == ServicesStatus::Ok);

    // A state document from a build that had not unlocked it yet must not take
    // the achievement away.
    services.restore_achievement("first_steps", false);
    CHECK(services.unlocked("first_steps"));

    // Unknown ids are ignored, not created.
    services.restore_achievement("retired_in_a_newer_build", true);
    CHECK(services.unlocked_count() == 1);

    // A stat whose kind disagrees with the catalog is dropped.
    services.restore_stat_int("distance", 3);
    CHECK_NEAR(services.stat_float("distance"), 1.5, 1e-6);
    services.restore_stat_float("jumps", 3.0);
    CHECK(services.stat_int("jumps") == 0);
}

TEST_CASE(achievements_event_buffer_is_bounded) {
    MemoryServices services(make_catalog());
    for (usize index = 0; index < kServicesMaxBufferedEvents; ++index) {
        CHECK(services.event("tick_event", static_cast<f64>(index)) == ServicesStatus::Ok);
    }
    CHECK(services.buffered_events().size() == kServicesMaxBufferedEvents);
    // Refuse rather than grow without bound; a caller that never flushes is a bug.
    CHECK(services.event("one_too_many") == ServicesStatus::Full);

    CHECK(services.event("") == ServicesStatus::InvalidArgument);
    CHECK(services.event("bad", std::nan("")) == ServicesStatus::InvalidArgument);
    CHECK(services.event("bad", 0.0, std::string(kServicesMaxTextLength + 1, 'x')) ==
                                     ServicesStatus::InvalidArgument);

    std::string error;
    CHECK(services.flush(&error));
    CHECK(error.empty());
    CHECK(services.buffered_events().empty());
}

TEST_CASE(achievements_null_services_never_blocks_gameplay) {
    NullServices services;
    CHECK(std::string(services.backend_name()) == "null");
    CHECK(services.user_id().empty());

    // Every call succeeds so no gameplay branch can depend on a backend.
    CHECK(services.unlock("anything") == ServicesStatus::Ok);
    CHECK(services.set_stat_int("anything", 1) == ServicesStatus::Ok);
    CHECK(services.set_stat_float("anything", 1.0) == ServicesStatus::Ok);
    CHECK(services.add_stat_int("anything", 1) == ServicesStatus::Ok);
    CHECK(services.event("anything", 0.0, {}) == ServicesStatus::Ok);
    CHECK(services.buffered_events().empty());
    CHECK(services.flush(nullptr));
    // ...but nothing is remembered, so a missing backend cannot fake progress.
    CHECK(!services.unlocked("anything"));
    CHECK(services.stat_int("anything") == 0);
}

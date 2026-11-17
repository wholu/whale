// Pending-destination arbitration for the async save writer and backup recovery.
//


// reference; every case below was, no code copied.
// the reference drops stale pending operations for a destination at atomic publish time.
// Whale has no remote host path map / POSIX overlay, so the analogue is a
// lexically normalized destination key plus pending-operation arbitration.
// POSIX case sensitivity is deliberately left unchanged, and no shipped
// gameplay host calls SaveManager (the host here is the test/editor harness).

#include "test_framework.h"
#include "whale/core/Config.h"
#include "whale/game/AsyncSaveWriter.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SaveIo.h"
#include "whale/game/SaveManager.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>

using namespace whale;
using namespace whale::game;

namespace {

namespace fs = std::filesystem;

std::atomic<int> g_directory_counter{0};

fs::path make_temp_directory(std::string_view label) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path path = fs::temp_directory_path() /
                          ("whale_save_arbitration_" + std::string(label) + "_" + std::to_string(stamp) + "_" +
                           std::to_string(g_directory_counter.fetch_add(1)));
    std::error_code code;
    fs::remove_all(path, code);
    fs::create_directories(path, code);
    return path;
}

struct TempDirectory {
    fs::path path;

    explicit TempDirectory(std::string_view label) : path(make_temp_directory(label)) {}
    ~TempDirectory() {
        std::error_code code;
        fs::remove_all(path, code);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
};

void write_bytes(const fs::path& path, std::string_view bytes) {
    std::error_code code;
    if (!path.parent_path().empty()) {
        fs::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

std::string read_bytes(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

bool file_exists(const fs::path& path) {
    std::error_code code;
    return fs::exists(path, code);
}

SaveGame make_state(std::string_view checkpoint, u64 tick) {
    SaveGame state;
    state.tick_count = tick;
    state.checkpoint = std::string(checkpoint);
    return state;
}

// The process-wide gate and counters must never leak into another case, even
// after an early REQUIRE. The guard resets on entry and on exit.
struct GateGuard {
    explicit GateGuard(bool enabled) {
        reset_save_writer_arbitration_stats();
        set_save_writer_arbitration_enabled(enabled);
    }
    ~GateGuard() {
        set_save_writer_arbitration_enabled(false);
        reset_save_writer_arbitration_stats();
    }
    GateGuard(const GateGuard&) = delete;
    GateGuard& operator=(const GateGuard&) = delete;
};

// Deterministic worker parking: `write_atomic` publishes through the existing
// replace seam, so holding one job there keeps later jobs of that writer
// queued. The hook is uninstalled before any recovery publish so the test's
// own synchronous promotion is real while the worker stays parked.
std::mutex g_block_mutex;
std::condition_variable g_block_cv;
int g_block_calls = 0;
bool g_block_release = false;

bool blocking_replace(const fs::path&, const fs::path&, std::string* error) {
    {
        std::unique_lock lock(g_block_mutex);
        ++g_block_calls;
        g_block_cv.notify_all();
        g_block_cv.wait(lock, [] { return g_block_release; });
    }
    if (error != nullptr) {
 *error = "parked by test";
    }
    return false; // the parked job must not publish anything
}

void arm_block() {
    {
        std::lock_guard lock(g_block_mutex);
        g_block_calls = 0;
        g_block_release = false;
    }
    save_io::set_replace_function(blocking_replace);
}

void unarm_block() {
    save_io::set_replace_function(nullptr);
}

void wait_for_block(int count) {
    std::unique_lock lock(g_block_mutex);
    g_block_cv.wait(lock, [count] { return g_block_calls >= count; });
}

void release_block() {
    {
        std::lock_guard lock(g_block_mutex);
        g_block_release = true;
    }
    g_block_cv.notify_all();
}

struct BlockGuard {
    BlockGuard() { arm_block(); }
    ~BlockGuard() {
        release_block();
        unarm_block();
    }
    BlockGuard(const BlockGuard&) = delete;
    BlockGuard& operator=(const BlockGuard&) = delete;
};

void check_all_zero() {
    const auto stats = save_writer_arbitration_stats();
    CHECK(stats.cancelled_queued_writes == 0u);
    CHECK(stats.normalized_key_hits == 0u);
    CHECK(stats.in_flight_refusals == 0u);
    CHECK(stats.preserved_payloads == 0u);
}

} // namespace

// ---- (1) gate-off parity ----------------------------------------------------
TEST_CASE(save_writer_arbitration_gate_off_parity) {
    GateGuard guard(false);
    BlockGuard block;
    CHECK(!save_writer_arbitration_enabled());

    TempDirectory directory("gate_off");
    SaveManager manager(directory.path);
    const fs::path slot = manager.slot_path(0);

 // Park the manager's worker and a second writer's worker so the jobs under
 // test are definitely still queued when load()/cancel_path() runs.
    REQUIRE(manager.save_async(9, make_state("blocker-manager", 900)));
    AsyncSaveWriter writer;
    REQUIRE(writer.enqueue(directory.path / "blocker2.bin", "block"));
    wait_for_block(2);
    unarm_block();

 // Exact-string cancel only: a spelling-equivalent path must NOT cancel.
    const fs::path canonical = directory.path / "cancel.json";
    const fs::path dotted = fs::path((directory.path / ".").string()) / "cancel.json";
    REQUIRE(writer.enqueue(canonical, "x"));
    CHECK(writer.cancel_path(dotted) == 0u);
    CHECK(writer.cancel_path(canonical) == 1u);

 // Recovery-then-stale-write: with the gate off the stale job survives and
 // overwrites the promoted document, exactly as before the port.
    write_bytes(slot, "{ broken primary }");
    write_bytes(save_io::backup_path(slot), make_state("backup", 10).to_json());
    std::atomic<int> stale_completions{0};
    REQUIRE(manager.save_async(0, make_state("stale", 11), [&](const SaveWriteResult& result) {
        if (result.ok) {
            ++stale_completions;
        }
    }));

    const SaveLoadResult recovered = manager.load(0);
    CHECK(recovered.status == SaveSlotStatus::Recovered);
    CHECK(recovered.state.checkpoint == "backup");

    release_block();
    manager.flush();
    writer.flush();

    CHECK(stale_completions.load() == 1);
    CHECK(!file_exists(canonical));
    SaveGame final;
    std::string error;
    REQUIRE(final.load(slot, &error));
    CHECK(final.checkpoint == "stale");
    check_all_zero();
}

// ---- (2) gate-on recovery cancels stale queued writes -----------------------
TEST_CASE(save_writer_arbitration_recovery_cancels_stale_write) {
    GateGuard guard(true);
    BlockGuard block;
    CHECK(save_writer_arbitration_enabled());

    TempDirectory directory("recovery");
    SaveManager manager(directory.path);
    const fs::path slot = manager.slot_path(0);

    REQUIRE(manager.save_async(9, make_state("blocker", 900)));
    wait_for_block(1);
    unarm_block();

    write_bytes(slot, "{ broken primary }");
    write_bytes(save_io::backup_path(slot), make_state("recovered", 20).to_json());

    std::atomic<int> stale_completions{0};
    REQUIRE(manager.save_async(0, make_state("stale", 21), [&](const SaveWriteResult& result) {
        if (result.ok) {
            ++stale_completions;
        }
    }));

    const SaveLoadResult loaded = manager.load(0);
    REQUIRE(loaded.ok());
    CHECK(loaded.status == SaveSlotStatus::Recovered);
    CHECK(loaded.state.checkpoint == "recovered");

    release_block();
    manager.flush();

    CHECK(stale_completions.load() == 0);
    const auto stats = save_writer_arbitration_stats();
    CHECK(stats.cancelled_queued_writes == 1u);
    CHECK(stats.preserved_payloads == 0u);
    CHECK(stats.in_flight_refusals == 0u);

    SaveGame final;
    std::string error;
    REQUIRE(final.load(slot, &error));
    CHECK(final.checkpoint == "recovered");
}

// ---- (3) normalized destination key ----------------------------------------
TEST_CASE(save_writer_arbitration_normalized_key) {
    GateGuard guard(true);
    BlockGuard block;

    TempDirectory directory("normalized");
    AsyncSaveWriter writer;
    REQUIRE(writer.enqueue(directory.path / "blocker.bin", "block"));
    wait_for_block(1);
    unarm_block();

    const fs::path canonical = directory.path / "sub" / "slot.json";
    const fs::path dotted = fs::path((directory.path / "sub" / ".").string()) / "slot.json";
    const fs::path redundant = fs::path((directory.path / "sub").string() + "//slot.json");

    REQUIRE(writer.enqueue(canonical, "payload"));
    CHECK(writer.cancel_path(dotted) == 1u);
    CHECK(save_writer_arbitration_stats().normalized_key_hits >= 1u);

    REQUIRE(writer.enqueue(canonical, "payload-again"));
    CHECK(writer.cancel_path(redundant) == 1u);

    if (kPlatformWindows) {
        REQUIRE(writer.enqueue(directory.path / "Parent" / "slot.json", "case"));
        CHECK(writer.cancel_path(directory.path / "parent" / "slot.json") == 1u);
    } else {
 // Case folding is Windows-only: an upper-case spelling must not match
 // under the gate on POSIX. The exact spelling then cleans up the job.
        REQUIRE(writer.enqueue(directory.path / "case-target.json", "case"));
        CHECK(writer.cancel_path(directory.path / "CASE-TARGET.JSON") == 0u);
        CHECK(writer.cancel_path(directory.path / "case-target.json") == 1u);
    }

    release_block();
    writer.flush();
    CHECK(!file_exists(canonical));

    const auto stats = save_writer_arbitration_stats();
    CHECK(stats.cancelled_queued_writes == 3u);
    CHECK(stats.in_flight_refusals == 0u);
    CHECK(stats.preserved_payloads == 0u);
}

// ---- (4) reused destination: earliest payload preserved ---------------------
TEST_CASE(save_writer_arbitration_path_reuse_preserves_earliest) {
    GateGuard guard(true);
    BlockGuard block;

    TempDirectory directory("reuse");
    SaveManager manager(directory.path);
    const fs::path slot = manager.slot_path(0);
    write_bytes(slot, "{ broken primary }");
    write_bytes(save_io::backup_path(slot), make_state("backup", 30).to_json());

    REQUIRE(manager.save_async(9, make_state("blocker", 900)));
    wait_for_block(1);
    unarm_block();

    std::atomic<int> earliest_done{0};
    std::atomic<int> stale_done{0};
    REQUIRE(manager.save_async(0, make_state("earliest", 31), [&](const SaveWriteResult& result) {
        if (result.ok) {
            ++earliest_done;
        }
    }));
    REQUIRE(manager.save_async(0, make_state("stale", 32), [&](const SaveWriteResult& result) {
        if (result.ok) {
            ++stale_done;
        }
    }));

    const SaveLoadResult loaded = manager.load(0);
    CHECK(loaded.status == SaveSlotStatus::Recovered);
    CHECK(loaded.state.checkpoint == "backup");

    release_block();
    manager.flush();

    CHECK(earliest_done.load() == 1);
    CHECK(stale_done.load() == 0);
    const auto stats = save_writer_arbitration_stats();
    CHECK(stats.cancelled_queued_writes == 1u);
    CHECK(stats.preserved_payloads == 1u);
    CHECK(stats.in_flight_refusals == 0u);

    SaveGame final;
    std::string error;
    REQUIRE(final.load(slot, &error));
    CHECK(final.checkpoint == "earliest");
    CHECK(final.tick_count == 31u);
}

// ---- (5) in-flight fence and explicit flush ---------------------------------
TEST_CASE(save_writer_arbitration_in_flight_fence) {
    GateGuard guard(true);
    BlockGuard block;

    TempDirectory directory("fence");
    SaveManager manager(directory.path);
    const fs::path slot = manager.slot_path(0);
    const std::string corrupt = "{ broken primary }";
    write_bytes(slot, corrupt);
    write_bytes(save_io::backup_path(slot), make_state("backup", 40).to_json());

 // The parked job targets the SAME slot, so its key fences that destination.
    REQUIRE(manager.save_async(0, make_state("in-flight", 41)));
    wait_for_block(1);
    unarm_block();

    const SaveLoadResult refused = manager.load(0);
    CHECK(refused.status == SaveSlotStatus::Corrupt);
    CHECK(refused.error.find("recovery refused") != std::string::npos);
    CHECK(refused.error.find("in flight") != std::string::npos);
    CHECK(read_bytes(slot) == corrupt); // no quarantine, no promotion
    CHECK(save_writer_arbitration_stats().in_flight_refusals == 1u);
    CHECK(save_writer_arbitration_stats().cancelled_queued_writes == 0u);

    release_block();
    manager.flush(); // clears the fence

    const SaveLoadResult recovered = manager.load(0);
    REQUIRE(recovered.ok());
    CHECK(recovered.status == SaveSlotStatus::Recovered);
    CHECK(recovered.state.checkpoint == "backup");
    CHECK(save_writer_arbitration_stats().in_flight_refusals == 1u);
}

// ---- (6) remove() finality, counter reset/repeat, POSIX case parity ---------
TEST_CASE(save_writer_arbitration_remove_reset_and_case_parity) {
    TempDirectory directory("remove");
    SaveManager manager(directory.path);
    const fs::path slot = manager.slot_path(0);

    {
        GateGuard guard(true);
        BlockGuard block;
        check_all_zero();

        write_bytes(slot, "{}");
        REQUIRE(manager.save_async(9, make_state("blocker", 900)));
        wait_for_block(1);
        unarm_block();

        std::atomic<int> stale{0};
        REQUIRE(manager.save_async(0, make_state("stale-on", 50), [&](const SaveWriteResult& result) {
            if (result.ok) {
                ++stale;
            }
        }));
        CHECK(manager.remove(0));
        CHECK(save_writer_arbitration_stats().cancelled_queued_writes == 1u);
        release_block();
        manager.flush();
        CHECK(stale.load() == 0);
        CHECK(!file_exists(slot));

        reset_save_writer_arbitration_stats();
        check_all_zero();

 // Repeat under the same gate state after an explicit reset.
        write_bytes(slot, "{}");
        arm_block();
        REQUIRE(manager.save_async(9, make_state("blocker-2", 901)));
        wait_for_block(1);
        unarm_block();
        std::atomic<int> stale_again{0};
        REQUIRE(manager.save_async(0, make_state("stale-on-2", 51), [&](const SaveWriteResult& result) {
            if (result.ok) {
                ++stale_again;
            }
        }));
        CHECK(manager.remove(0));
        release_block();
        manager.flush();
        CHECK(stale_again.load() == 0);
        CHECK(save_writer_arbitration_stats().cancelled_queued_writes == 1u);
    }

    {
        GateGuard guard(false);
        BlockGuard block;
        check_all_zero(); // the previous guard reset on exit

        write_bytes(slot, "{}");
        REQUIRE(manager.save_async(9, make_state("blocker-3", 902)));
        wait_for_block(1);
        unarm_block();
        std::atomic<int> stale{0};
        REQUIRE(manager.save_async(0, make_state("stale-off", 52), [&](const SaveWriteResult& result) {
            if (result.ok) {
                ++stale;
            }
        }));
        CHECK(manager.remove(0));
        release_block();
        manager.flush();
        CHECK(stale.load() == 0); // exact-string cancel unchanged
        CHECK(!file_exists(slot));
        check_all_zero(); // gate-off does not count cancellations

 // Case sensitivity is unchanged on POSIX: a differently-cased spelling
 // does not cancel a queued job when the gate is on or off.
        reset_save_writer_arbitration_stats();
        AsyncSaveWriter writer;
        const fs::path canonical = directory.path / "case.json";
        arm_block();
        REQUIRE(writer.enqueue(directory.path / "blocker-4.bin", "block"));
        wait_for_block(1);
        unarm_block();
        REQUIRE(writer.enqueue(canonical, "payload"));
        if constexpr (!kPlatformWindows) {
            CHECK(writer.cancel_path(directory.path / "CASE.JSON") == 0u);
        }
        release_block();
        writer.flush();
        CHECK(file_exists(canonical));
        check_all_zero();
    }
}

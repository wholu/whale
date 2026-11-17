#include "whale/core/Log.h"
#include "test_framework.h"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

using namespace whale;

namespace {

// A sentinel large enough that its low 32 bits differ from the full width.
// (5 << 30) + 9 == 5,368,709,129; truncated to 32 bits it becomes 1,073,741,833.
constexpr u64 kHugeSize = (5ULL << 30) + 9ULL;

class TempDirectory {
public:
    TempDirectory() {
        path_ = std::filesystem::temp_directory_path() /
                ("whale-log-fullwidth-" +
                 std::to_string(static_cast<unsigned long long>(
                     std::chrono::steady_clock::now().time_since_epoch().count())) +
                 "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        std::error_code code;
        std::filesystem::create_directories(path_, code);
    }
    ~TempDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path_, code);
    }
    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

// Creates a sparse (set-end-of-file) file of `size` bytes. Returns false when the
// filesystem cannot represent the size so callers can skip gracefully without
// ever writing gigabytes of real data.
bool make_sparse_file(const std::filesystem::path& path, u64 size) {
    std::error_code code;
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
    }
    std::filesystem::resize_file(path, static_cast<std::uintmax_t>(size), code);
    if (code) {
        return false;
    }
    const auto reported = std::filesystem::file_size(path, code);
    return !code && reported == static_cast<std::uintmax_t>(size);
}

void skip_unsupported(const char* name) {
    test::report_skip(name, "filesystem cannot create/query a >2 GiB sparse file");
}

// Logging is process-wide. An earlier case (logger_accepts_messages in
// tests/test_core.cpp) raises the minimum level to Error, and log_shutdown()
// does not restore it. An Info-level line would then be filtered out before
// the file sink ever sees it, so no rotation happens and this test fails only
// in the full suite. Snapshot the level, force Info for this case, and put
// everything back on exit (including on an early unsupported-filesystem skip).
class ScopedLogState {
public:
    ScopedLogState() : previous_level_(log_level()) { log_set_level(LogLevel::Info); }
    ~ScopedLogState() {
        log_close_file();
        log_set_level(previous_level_);
    }
    ScopedLogState(const ScopedLogState&) = delete;
    ScopedLogState& operator=(const ScopedLogState&) = delete;

private:
    LogLevel previous_level_;
};

} // namespace

TEST_CASE(core_log_position_helper_reads_full_64bit_size) {
    constexpr const char* kName = "core_log_position_helper_reads_full_64bit_size";
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "huge.log";
    if (!make_sparse_file(path, kHugeSize)) {
        skip_unsupported(kName);
        return;
    }

    std::FILE* file = nullptr;
#if defined(_WIN32)
    REQUIRE(fopen_s(&file, path.string().c_str(), "rb") == 0);
#else
    file = std::fopen(path.string().c_str(), "rb");
#endif
    REQUIRE(file != nullptr);
    const u64 length = log_probe_file_length_bytes(file);
    std::fclose(file);

    CHECK(length == kHugeSize);
    // Guard against the old C-runtime long/int truncation past 2 GiB.
    CHECK(length != (kHugeSize & 0xFFFFFFFFULL));
}

TEST_CASE(core_log_rotation_threshold_uses_full_width) {
    constexpr const char* kName = "core_log_rotation_threshold_uses_full_width";
    ScopedLogState scoped_log_state; // ensure the Info-line below is not filtered by a prior test
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "huge.log";
    if (!make_sparse_file(path, kHugeSize)) {
        skip_unsupported(kName);
        return;
    }

    // This threshold sits between the wrapped low-32-bit value (~1 GiB) and the
    // true size (~5 GiB). With 32-bit truncation the rotation would not trigger;
    // with full-width tracking it must.
    constexpr u64 kThreshold = 2ULL << 30;
    const std::string path_string = path.string();
    REQUIRE(log_open_file({path_string, kThreshold, 2u}));
    CHECK(log_file_path() == path_string);
    CHECK(log_file_tracked_size_bytes() == kHugeSize);
    CHECK(log_file_tracked_size_bytes() > kThreshold);

    // One line must rotate the already-over-limit active file. Close the sink
    // before inspecting the files so no handle is held by this process.
    log_write(LogLevel::Info, "test", "trigger full-width rotation");
    log_close_file();

    std::error_code code;
    const std::filesystem::path backup = path.string() + ".1";
    CHECK(std::filesystem::exists(backup, code));
    CHECK(!code);
    CHECK(std::filesystem::file_size(backup, code) == static_cast<std::uintmax_t>(kHugeSize));
    CHECK(!code);

    CHECK(std::filesystem::exists(path, code));
    CHECK(!code);
    // The new active file holds only the freshly written line.
    CHECK(std::filesystem::file_size(path, code) < 1024u);
    CHECK(!code);
}

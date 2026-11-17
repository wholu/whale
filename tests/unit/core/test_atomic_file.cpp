#include "whale/core/AtomicFile.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace whale;
using namespace whale::core;

namespace {

class TempDirectory {
public:
    TempDirectory() {
        path_ = std::filesystem::temp_directory_path() /
                ("whale-atomic-" +
                 std::to_string(static_cast<unsigned long long>(std::hash<std::string>{}(
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())))));
        std::filesystem::create_directories(path_);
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

std::vector<u8> read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::vector<u8>(std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>());
}

u32 temporary_siblings(const std::filesystem::path& directory) {
    std::error_code code;
    u32 count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory, code)) {
        if (code) {
            break;
        }
        if (is_atomic_temp(entry.path())) {
            ++count;
        }
    }
    return count;
}

// Restores the opt-in switch on scope exit so the CPU cases never leak state into each other.
class OptInGuard {
public:
    explicit OptInGuard(bool enabled) : previous_(long_path_prefix_enabled()) {
        set_long_path_prefix_enabled(enabled);
    }
    ~OptInGuard() { set_long_path_prefix_enabled(previous_); }
    OptInGuard(const OptInGuard&) = delete;
    OptInGuard& operator=(const OptInGuard&) = delete;

private:
    bool previous_;
};

// A drive-absolute path with exactly `length` UTF-16 code units (single component after `C:\`).
[[nodiscard]] std::filesystem::path drive_path(usize length) {
    std::wstring text = L"C:\\";
    text.append(length - text.size(), L'a');
    return std::filesystem::path(text);
}

// Same, with one extra component inserted after the drive so trailing dot/space cases are real
// name components rather than incidental characters of the padded component.
[[nodiscard]] std::filesystem::path drive_path_with_component(usize length,
                                                             const std::wstring& component) {
    std::wstring text = std::wstring(L"C:\\") + component + L"\\";
    text.append(length - text.size(), L'a');
    return std::filesystem::path(text);
}

[[nodiscard]] std::filesystem::path root_relative_path(usize length) {
    std::wstring text(1u, L'\\');
    text.append(length - text.size(), L'a');
    return std::filesystem::path(text);
}

[[nodiscard]] std::filesystem::path unc_path(usize length) {
    std::wstring text = L"\\\\server\\share\\";
    text.append(length - text.size(), L'a');
    return std::filesystem::path(text);
}

#if defined(_WIN32)
[[nodiscard]] bool is_prefixed(const std::filesystem::path& path) {
    return path.wstring().rfind(L"\\\\?\\", 0) == 0;
}

// Byte-for-byte replica of the pre-opt-in algorithm. `extended_path(path)` must keep matching it.
[[nodiscard]] std::filesystem::path legacy_extended_path(const std::filesystem::path& path) {
    const std::wstring native = path.wstring();
    if (native.rfind(L"\\\\?\\", 0) == 0 || native.rfind(L"\\\\.\\", 0) == 0) {
        return path;
    }
    const std::filesystem::path absolute =
        path.is_absolute() ? path : std::filesystem::absolute(path);
    std::wstring text = absolute.wstring();
    if (text.size() < 230) {
        return path;
    }
    std::replace(text.begin(), text.end(), L'/', L'\\');
    if (text.rfind(L"\\\\", 0) == 0) {
        return std::filesystem::path(std::wstring(L"\\\\?\\UNC\\") + text.substr(2));
    }
    return std::filesystem::path(std::wstring(L"\\\\?\\") + text);
}
#endif

} // namespace

TEST_CASE(core_atomic_write_creates_parents_and_replaces) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "nested" / "deep" / "asset.bin";
    const std::vector<u8> first = {1u, 2u, 3u};
    const std::vector<u8> second = {9u, 8u, 7u, 6u, 5u};

    std::string error;
    REQUIRE(write_file_atomic(path, first, &error));
    CHECK(error.empty());
    CHECK(read_bytes(path) == first);
    CHECK(!is_atomic_temp(path));

    REQUIRE(write_file_atomic(path, second, &error));
    CHECK(read_bytes(path) == second);
    CHECK(temporary_siblings(directory.path() / "nested" / "deep") == 0u);
}

TEST_CASE(core_atomic_non_durable_write_publishes_atomically) {
    // A regenerable cache writes without the durability flush: the publish is
    // still a replace-in-place (no partial file, no temp leftovers), the new
    // content is visible immediately, and repeated writes replace cleanly.
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "cache.bin";
    const std::vector<u8> first = {1u, 2u, 3u};
    const std::vector<u8> second = {9u, 8u, 7u, 6u, 5u};

    std::string error;
    REQUIRE(write_file_atomic(path, first, &error, /*durable=*/false));
    CHECK(error.empty());
    CHECK(read_bytes(path) == first);
    CHECK(temporary_siblings(directory.path()) == 0u);

    REQUIRE(write_file_atomic(path, second, &error, /*durable=*/false));
    CHECK(read_bytes(path) == second);
    CHECK(temporary_siblings(directory.path()) == 0u);
}

TEST_CASE(core_atomic_write_accepts_an_empty_payload) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "empty.bin";
    REQUIRE(write_file_atomic(path, std::span<const u8>{}, nullptr));
    CHECK(std::filesystem::is_regular_file(path));
    CHECK(std::filesystem::file_size(path) == 0u);
}

TEST_CASE(core_atomic_write_leaves_a_destination_that_cannot_be_replaced) {
    TempDirectory directory;
    const std::filesystem::path destination = directory.path() / "occupied";
    REQUIRE(std::filesystem::create_directories(destination));

    const u8 value = 0x5Au;
    std::string error;
    // A directory is not replaceable by a file. The write must fail without deleting it and
    // without leaving a temp sibling behind.
    CHECK(!write_file_atomic(destination, std::span<const u8>(&value, 1u), &error));
    CHECK(!error.empty());
    CHECK(std::filesystem::is_directory(destination));
    CHECK(temporary_siblings(directory.path()) == 0u);
}

TEST_CASE(core_atomic_temp_names_are_unique_and_recognized) {
    const std::filesystem::path destination = "C:/some/root/asset.whalebin";
    const std::filesystem::path first = unique_sibling_path(destination);
    const std::filesystem::path second = unique_sibling_path(destination);
    CHECK(first != second);
    CHECK(is_atomic_temp(first));
    CHECK(is_atomic_temp(second));
    CHECK(first.parent_path() == destination.parent_path());
    CHECK(!is_atomic_temp(destination));
    CHECK(is_atomic_temp("C:/some/root/legacy.tmp"));
}

TEST_CASE(core_atomic_concurrent_writers_publish_whole_files) {
    TempDirectory directory;
    const std::filesystem::path path = directory.path() / "contended.bin";
    std::array<std::vector<u8>, 2> payloads;
    payloads[0].assign(64u * 1024u, 0x11u);
    payloads[1].assign(64u * 1024u, 0x22u);

    const auto writer = [&](usize slot) {
        for (u32 iteration = 0; iteration < 32u; ++iteration) {
            (void)write_file_atomic(path, payloads[slot], nullptr);
        }
    };
    std::thread first(writer, 0u);
    std::thread second(writer, 1u);
    first.join();
    second.join();

    // The last rename wins, but it must be one complete payload, never a mixture.
    const std::vector<u8> result = read_bytes(path);
    REQUIRE(result.size() == payloads[0].size());
    CHECK((result == payloads[0] || result == payloads[1]));
    CHECK(temporary_siblings(directory.path()) == 0u);
}

TEST_CASE(core_atomic_write_handles_extended_length_paths) {
    TempDirectory directory;
    std::filesystem::path path = directory.path();
    for (u32 index = 0; index < 4u; ++index) {
        path /= std::string(64u, static_cast<char>('a' + index));
    }
    path /= "asset.bin";
#if defined(_WIN32)
    REQUIRE(path.wstring().size() > 260u);
#endif
    const std::vector<u8> bytes = {1u, 2u, 3u, 4u};
    REQUIRE(write_file_atomic(path, bytes, nullptr));

#if defined(_WIN32)
    std::wstring native = path.wstring();
    if (native.rfind(L"\\\\?\\", 0) != 0) {
        native = L"\\\\?\\" + native;
    }
    std::ifstream file(std::filesystem::path(native), std::ios::binary);
#else
    std::ifstream file(path, std::ios::binary);
#endif
    REQUIRE(file.good());
    const std::vector<u8> read{std::istreambuf_iterator<char>(file),
                               std::istreambuf_iterator<char>()};
    CHECK(read == bytes);
}

// Opt-in long-path rules. The first four cases are pure CPU:
// they only build path strings and call the parameterized helper, never touching the filesystem.
TEST_CASE(core_atomic_long_path_drive_directory_thresholds) {
#if defined(_WIN32)
    const std::array<usize, 4u> lengths{247u, 248u, 259u, 260u};
    const std::array<bool, 4u> expected{false, true, true, true};
    u32 prefixed = 0u;
    for (usize index = 0u; index < lengths.size(); ++index) {
        const std::filesystem::path resolved =
            extended_path(drive_path(lengths[index]), /*is_filename=*/false);
        CHECK(resolved.wstring().size() == lengths[index] ||
              is_prefixed(resolved)); // prefix adds 4 (or 8 for UNC) code units
        if (is_prefixed(resolved)) {
            ++prefixed;
        }
        CHECK(is_prefixed(resolved) == expected[index]);
    }
    CHECK(prefixed == 3u);
#else
    // Non-Windows identity: the length rules have no effect.
    for (const usize length : {247u, 248u, 259u, 260u}) {
        const std::filesystem::path original = drive_path(length);
        CHECK(extended_path(original, /*is_filename=*/false) == original);
    }
#endif
}

TEST_CASE(core_atomic_long_path_file_threshold) {
#if defined(_WIN32)
    // Files use 260, not 248: the whole [248, 259] band stays on the classic path.
    CHECK(!is_prefixed(extended_path(drive_path(248u), /*is_filename=*/true)));
    CHECK(!is_prefixed(extended_path(drive_path(259u), /*is_filename=*/true)));
    CHECK(is_prefixed(extended_path(drive_path(260u), /*is_filename=*/true)));
#else
    CHECK(extended_path(drive_path(248u), /*is_filename=*/true) == drive_path(248u));
    CHECK(extended_path(drive_path(260u), /*is_filename=*/true) == drive_path(260u));
#endif
}

TEST_CASE(core_atomic_long_path_drive_unc_and_root_relative) {
#if defined(_WIN32)
    // A root-relative path in [248, 259] must not gain a drive via the prefix form.
    CHECK(!is_prefixed(extended_path(root_relative_path(248u), /*is_filename=*/false)));

    // A drive path in the same band is prefixed with `\\?\` (no UNC segment).
    const std::filesystem::path driven =
        extended_path(drive_path(248u), /*is_filename=*/false);
    CHECK(driven.wstring().rfind(L"\\\\?\\", 0) == 0);
    CHECK(driven.wstring().find(L"UNC") == std::wstring::npos);

    // UNC gets the dedicated `\\?\UNC\` form.
    const std::filesystem::path networked =
        extended_path(unc_path(248u), /*is_filename=*/false);
    CHECK(networked.wstring().rfind(L"\\\\?\\UNC\\", 0) == 0);
#else
    for (const std::filesystem::path& original :
         {root_relative_path(248u), drive_path(248u), unc_path(248u)}) {
        CHECK(extended_path(original, /*is_filename=*/false) == original);
    }
#endif
}

TEST_CASE(core_atomic_long_path_rejects_trailing_dot_or_space) {
#if defined(_WIN32)
    // The extended prefix disables Win32's trailing-character trimming, so a path that relies on
    // it must not be prefixed even at 248 characters.
    CHECK(!is_prefixed(
        extended_path(drive_path_with_component(248u, L"name."), /*is_filename=*/false)));
    CHECK(!is_prefixed(
        extended_path(drive_path_with_component(248u, L"name "), /*is_filename=*/false)));

    // Interior dots and spaces are fine: trimming never applied to them.
    CHECK(is_prefixed(
        extended_path(drive_path_with_component(248u, L"na.me"), /*is_filename=*/false)));
    CHECK(is_prefixed(
        extended_path(drive_path_with_component(248u, L"na me"), /*is_filename=*/false)));
#else
    CHECK(extended_path(drive_path_with_component(248u, L"name."), false) ==
          drive_path_with_component(248u, L"name."));
    CHECK(extended_path(drive_path_with_component(248u, L"name "), false) ==
          drive_path_with_component(248u, L"name "));
#endif
}

TEST_CASE(core_atomic_long_path_opt_in_off_and_windows_round_trip) {
    // Opt-in is off until a host enables it. The historical single-argument helper must keep its
    // output byte-for-byte for every path exercised above, and writers must still use it.
    OptInGuard off(false);
    CHECK(!long_path_prefix_enabled());
    const std::array<std::filesystem::path, 9u> paths{
        drive_path(247u),
        drive_path(248u),
        drive_path(259u),
        drive_path(260u),
        root_relative_path(248u),
        unc_path(248u),
        drive_path_with_component(248u, L"name."),
        drive_path_with_component(248u, L"name "),
        drive_path_with_component(248u, L"na.me"),
    };
#if defined(_WIN32)
    for (const std::filesystem::path& path : paths) {
        CHECK(extended_path(path).wstring() == legacy_extended_path(path).wstring());
    }

    // Real filesystem work is Windows-gated. With the opt-in ON, a 248-character directory is
    // created/published through the prefixed form, the file round-trips, and no `.whaletmp`
    // sibling survives.
    OptInGuard on(true);
    CHECK(long_path_prefix_enabled());
    TempDirectory directory;
    std::wstring long_directory = directory.path().wstring();
    REQUIRE(long_directory.size() < 248u);
    long_directory += L"\\";
    long_directory.append(248u - long_directory.size(), L'd');
    const std::filesystem::path destination = std::filesystem::path(long_directory) / "a.bin";

    const std::vector<u8> bytes = {1u, 2u, 3u, 4u, 5u};
    std::string error;
    REQUIRE(write_file_atomic(destination, bytes, &error));
    CHECK(error.empty());
    CHECK(read_bytes(destination) == bytes);
    CHECK(temporary_siblings(std::filesystem::path(long_directory)) == 0u);
#else
    for (const std::filesystem::path& path : paths) {
        CHECK(extended_path(path) == path);
    }
#endif
}

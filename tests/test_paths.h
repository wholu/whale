#pragma once

// Helpers for paths injected by tests/CMakeLists.txt.
//
// Default builds inject absolute paths. Build-speed lanes configure with
// -DWHALE_SHARED_PATHS=ON, which injects paths relative to the CTest working
// directory (the tests binary directory) so the ccache key does not contain the
// worktree location. Anything handed to a child process or to .NET's
// assembly/config loading APIs must be absolute, so tests call these helpers
// before crossing a process or runtime boundary.

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace test {

inline std::filesystem::path absolute_path(const char* path) {
    return std::filesystem::absolute(std::filesystem::path(path));
}

inline std::string absolute_string(const char* path) {
    return absolute_path(path).string();
}

inline unsigned long long process_id() {
#if defined(_WIN32)
    return static_cast<unsigned long long>(_getpid());
#else
    return static_cast<unsigned long long>(getpid());
#endif
}

// Returns a directory that belongs to this process only. Several worktrees can
// run `whale_tests` at the same time and CTest's RUN_SERIAL only serialises tests
// inside one CTest invocation, so a fixed %TEMP% name collides across lanes.
// The same prefix returns the same path for the lifetime of the process, which
// keeps the existing "write here, read it back by name" test helpers working.
inline const std::filesystem::path& process_temp_directory(std::string_view prefix) {
    static std::mutex mutex;
    static std::map<std::string, std::filesystem::path> directories;
    const std::string key(prefix);
    std::lock_guard<std::mutex> lock(mutex);
    const auto existing = directories.find(key);
    if (existing != directories.end()) {
        return existing->second;
    }
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        (key + "-" + std::to_string(process_id()));
    std::error_code ignored;
    std::filesystem::remove_all(path, ignored);
    std::filesystem::create_directories(path, ignored);
    return directories.emplace(key, path).first->second;
}

} // namespace test

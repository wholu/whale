#pragma once

#include "whale/asset/Hash.h"

#include <cstddef>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace whale::asset {

enum class FileChangeKind : u8 {
    Added,
    Modified,
    Removed,
};

struct FileChange {
    std::filesystem::path path;
    FileChangeKind kind = FileChangeKind::Modified;
    Hash128 hash; // content hash after the change; zero when removed
};

struct FileWatcherConfig {
    // Rehash every watched file on every poll. The default fast path compares
    // size and mtime first and only reads the file when either differs. Set
    // this for filesystems with coarse timestamps that may miss same-size
    // changes written within one timestamp tick.
    bool hash_every_poll = false;
};

// Portable polling watcher: no OS-specific notification API, no threads. The
// caller owns the cadence and calls poll() from its update loop.
//
// A watch seeds the current state so the first poll does not report the file.
// Writes that change mtime but not content are suppressed by hashing. At most
// one change is reported per watched path per poll, so a burst of writes is
// naturally coalesced.
class FileWatcher {
public:
    explicit FileWatcher(FileWatcherConfig config = {});

    void watch(const std::filesystem::path& path);
    void unwatch(const std::filesystem::path& path);
    void clear();

    // Forces a content recheck on the next poll even when mtime/size match.
    // Used by readers that saw a partial write and want a retry.
    void invalidate(const std::filesystem::path& path);

    [[nodiscard]] bool watching(const std::filesystem::path& path) const;
    [[nodiscard]] std::size_t watched_count() const;

    [[nodiscard]] std::vector<FileChange> poll();

private:
    struct Entry {
        bool exists = false;
        bool has_hash = false;
        bool dirty = false;
        std::filesystem::file_time_type mtime{};
        u64 size = 0;
        Hash128 hash;
    };

    static std::string normalize(const std::filesystem::path& path);

    FileWatcherConfig config_;
    std::map<std::string, Entry> entries_;
};

} // namespace whale::asset
